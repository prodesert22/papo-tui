"""Repeat a CI job, or one scenario, on a frozen copy of the checkout and record every result.

tools/ci.py stability and tools/ci.py stress run this on the host, in the same image and with
the same limits as a CI job. No result is ever replaced by another attempt. Each attempt of a
series ends in one of these outcomes, decided before any of them was run:

clean        every expected case ran once and passed, or skipped itself as it declares
failed       anything else: a failed, missing, repeated, unexpected or never started case, a
             process killed for lack of memory, unreadable results or a failing command
interrupted  it did not finish; its cases prove nothing, and it ends a streak of clean runs
not-started  Docker could not start the container; it does not count, and stops the series
"""

from collections import Counter
from contextlib import contextmanager
import datetime
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import xml.etree.ElementTree as ET

import ci
from ci_windows import tracked_files
from test_report import read_results, stability_report

OUTPUT = Path("build/stability")
# Long series must not fill the disk of the machine that runs them.
FREE_SPACE = 20 * 2**30
# "docker run" exits with this when the daemon fails, before any command of ours starts.
DOCKER_FAILED = 125
# The container's own cgroup tells the peak and any kill, whatever version of the job it runs.
MEASURED = (
    '"$@"; status=$?; '
    "for file in memory.peak memory.events; do "
    'cat "/sys/fs/cgroup/$file" > "/papo-run/$file" || true; done; exit $status'
)


def git(root, *arguments):
    return subprocess.check_output(["git", "-C", str(root), *arguments], text=True).strip()


def now():
    return datetime.datetime.now(datetime.timezone.utc).isoformat(timespec="seconds")


def source_digest(source):
    """The hash of every file a commit of the checkout would hold."""
    digest = hashlib.sha256()
    for name in sorted(tracked_files(source)):
        path = source / name
        digest.update(name.encode() + (b"\0x" if os.access(path, os.X_OK) else b"\0-"))
        digest.update(hashlib.sha256(path.read_bytes()).digest())
    return digest.hexdigest()


def freeze(root, ref=None):
    """Copy ref, or the checkout with its uncommitted files, where later edits cannot reach it.

    Nothing is committed: the digest of the files identifies the copy, and a later call for the
    same files finds it again together with its build trees.
    """
    commit = git(root, "rev-parse", "--verify", (ref or "HEAD") + "^{commit}")
    dirty = ref is None and bool(git(root, "status", "--porcelain"))
    wanted = source_digest(root) if dirty else None
    key = f"{commit[:12]}-{wanted[:12]}" if dirty else commit[:12]
    base = root / OUTPUT / "sources"
    base.mkdir(parents=True, exist_ok=True)
    source, record = base / key, base / f"{key}.json"
    if not source.exists():
        partial = Path(tempfile.mkdtemp(dir=base, prefix="partial-"))
        copy = partial / "source"
        clone = ["git", "clone", "--quiet", "--no-hardlinks", str(root), str(copy)]
        subprocess.run(clone, check=True)
        git(copy, "checkout", "--quiet", "--detach", commit)
        if dirty:
            names = set(tracked_files(root))
            for name in set(tracked_files(copy)) - names:
                (copy / name).unlink()
            for name in names:
                (copy / name).parent.mkdir(parents=True, exist_ok=True)
                shutil.copy2(root / name, copy / name)
        facts = {"commit": commit, "source_digest": source_digest(copy), "dirty": dirty}
        if dirty and facts["source_digest"] != wanted:
            raise SystemExit(f"{copy} does not hold the same files as {root}")
        record.write_text(json.dumps(facts, indent=2) + "\n", encoding="utf-8")
        copy.rename(source)
        partial.rmdir()
    facts = json.loads(record.read_text(encoding="utf-8"))
    if source_digest(source) != facts["source_digest"]:
        raise SystemExit(f"{source} changed since it was frozen, so it cannot be measured")
    return source, facts


@contextmanager
def exclusive(source):
    """Two commands would mix their results in one build tree."""
    import fcntl

    with open(source.with_name(source.name + ".lock"), "w") as lock:
        try:
            fcntl.flock(lock, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except BlockingIOError:
            raise SystemExit(f"Another measurement is using {source}") from None
        yield


def require_space(path):
    free = shutil.disk_usage(path).free
    if free < FREE_SPACE:
        raise SystemExit(
            f"Only {free / 2**30:.1f} GiB are free; a measurement needs {FREE_SPACE / 2**30:.0f}"
        )


def in_container(frozen, arguments, volumes=(), name=None):
    """A command of ours in the job's container, with the job's limits and environment."""
    command = ci.container_command(
        "linux-release",
        "test",
        frozen["toolchain"],
        frozen["source"],
        arch=frozen["arch"],
        name=name,
        identity=frozen["identity"],
    )
    command = command[: command.index(frozen["toolchain"])]
    for volume in volumes:
        command += ["--volume", volume]
    return [*command, frozen["toolchain"], *arguments]


def prepare(args, job):
    """Freeze the source, find its image and build the job once; yields what identifies it."""
    root = ci.ROOT
    require_space(root)
    source, facts = freeze(root, args.ref)
    # Building an image takes most of an hour and several GB: never as a side effect.
    tag = ci.ensure_image(args.arch, source, build=False)
    return {
        **facts,
        "source": source,
        "job": job,
        "arch": args.arch,
        "toolchain": tag,
        "identity": ci.image_identity(tag),
    }


def build(frozen, log):
    command = ci.container_command(
        frozen["job"],
        "build",
        frozen["toolchain"],
        frozen["source"],
        arch=frozen["arch"],
        identity=frozen["identity"],
    )
    print(f"Building {frozen['job']} of {frozen['source'].name}; {log}", flush=True)
    with log.open("ab") as output:
        if subprocess.run(command, stdout=output, stderr=subprocess.STDOUT).returncode:
            raise SystemExit(f"The build failed; see {log}")


def build_directory(frozen):
    return Path("build/toolchain") / frozen["arch"] / frozen["job"].removeprefix("linux-")


def expected_cases(frozen):
    """The cases the job selects, from the build itself and not from a run's results."""
    sys.path.insert(0, str(ci.ROOT / "dist"))
    from build import layer_filter

    command = ["ctest", "--test-dir", str(build_directory(frozen)), "-N", "--show-only=json-v1"]
    layers = layer_filter("all", frozen["job"].removeprefix("linux-"), False)
    if layers:
        command += ["-L", layers]
    listing = subprocess.run(
        in_container(frozen, command), stdout=subprocess.PIPE, text=True, check=True
    ).stdout
    names = sorted(test["name"] for test in json.loads(listing)["tests"])
    if not names:
        raise SystemExit("The build registers no tests")
    return names


def append(path, records):
    """Add whole lines, after ending one that a stopped host left unfinished."""
    with path.open("ab+") as output:
        if output.tell():
            output.seek(-1, os.SEEK_END)
            if output.read(1) != b"\n":
                output.write(b"\n")
        output.write("".join(json.dumps(record) + "\n" for record in records).encode())
        output.flush()
        os.fsync(output.fileno())


def read_lines(path):
    records = []
    if path.is_file():
        for line in path.read_text(encoding="utf-8").splitlines():
            try:
                records.append(json.loads(line))
            except json.JSONDecodeError:
                continue  # The host stopped while writing it; its attempt has no end either.
    return records


def read_attempts(path):
    """Every attempt that began, in order: one without an end was interrupted."""
    attempts = {}
    for record in read_lines(path):
        if record["event"] == "started":
            attempts[record["run"]] = {
                **record,
                "outcome": "interrupted",
                "reasons": ["the host stopped before the attempt ended"],
            }
        else:
            attempts[record["run"]] = record
    return [attempts[run] for run in sorted(attempts)]


def set_aside(build_tree, destination):
    """Move a run's results out of the build tree, so no other run can take them for its own.

    It also takes CTest's recorded durations. With them CTest starts the slowest tests first,
    so a reused tree would run tests in another order, and beside others, than the fresh
    checkout of a GitHub runner does.
    """
    for name in ("Testing/Temporary", "ci-logs"):
        path = build_tree / name
        if path.exists():
            target = destination / name.replace("/", "-")
            target.parent.mkdir(parents=True, exist_ok=True)
            path.rename(target)


def evaluate(directory, expected, code):
    """The cases of a finished attempt and every reason it is not clean."""
    reasons = []
    try:
        results = read_results(directory / "ci-logs/results.xml")
    except (OSError, ET.ParseError) as error:
        results = []
        reasons.append(f"unreadable results: {type(error).__name__}")
    count = Counter(case["name"] for case in results)
    results += [
        {"name": name, "seconds": 0.0, "status": "missing"} for name in expected if not count[name]
    ]
    statuses = Counter(case["status"] for case in results)
    for status in ("failed", "not_run", "missing"):
        if statuses[status]:
            reasons.append(f"{statuses[status]} {status}")
    repeated = [name for name, times in count.items() if times > 1]
    unexpected = set(count) - set(expected)
    if repeated:
        reasons.append(f"{len(repeated)} repeated")
    if unexpected:
        reasons.append(f"{len(unexpected)} unexpected")
    kills = oom_kills(directory)
    if kills:
        reasons.append(f"{kills} killed for lack of memory")
    if code:
        reasons.append(f"exit code {code}")
    return results, reasons


def oom_kills(directory):
    path = directory / "memory.events"
    text = path.read_text(encoding="utf-8") if path.is_file() else ""
    match = re.search(r"^oom_kill (\d+)$", text, re.MULTILINE)
    return int(match[1]) if match else 0


def memory_peak(directory):
    path = directory / "memory.peak"
    text = path.read_text(encoding="utf-8").strip() if path.is_file() else ""
    return int(text) if text.isdigit() else None


def silent_timeouts(directory):
    """Waits of the harness that ran out unnoticed, for each case that had any."""
    found = {}
    for path in sorted((directory / "Testing-Temporary/cases").glob("*/result.json")):
        kinds = json.loads(path.read_text(encoding="utf-8")).get("silent_timeouts")
        if kinds:
            found[path.parent.name] = kinds
    return found


def run_attempt(series, frozen, facts, expected, number):
    directory = series / "runs" / f"{number:04d}"
    directory.mkdir(parents=True)
    tree = frozen["source"] / build_directory(frozen)
    # What an earlier command left there is kept, but belongs to no attempt of this series.
    set_aside(tree, directory / "before")
    name = f"papo-stability-{series.name}"
    job = ["python", "tools/ci.py", "inside", frozen["job"], "--stage", "test"]
    command = in_container(
        frozen,
        ["sh", "-c", MEASURED, "sh", *job, "--arch", frozen["arch"]],
        [f"{directory}:/papo-run"],
        name,
    )
    start = {"event": "started", "run": number, "started": now(), "load": os.getloadavg()}
    append(series / "attempts.jsonl", [start])
    began = time.monotonic()
    interrupted = False
    with (directory / "test.log").open("wb") as log:
        try:
            code = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT).returncode
        except KeyboardInterrupt:
            ci.quiet(["docker", "kill", name])
            interrupted, code = True, None
    elapsed = time.monotonic() - began
    set_aside(tree, directory)
    results, reasons = [], []
    if interrupted:
        outcome, reasons = "interrupted", ["stopped by the user"]
    elif code == DOCKER_FAILED:
        outcome, reasons = "not-started", ["Docker could not start the container"]
    else:
        results, reasons = evaluate(directory, expected, code)
        outcome = "failed" if reasons else "clean"
    # The cases come first: an attempt without its end never counts them.
    shared = {"series": series.name, "run": number, "load": start["load"], **facts}
    append(
        series / "cases.jsonl",
        [
            {**shared, "case": case["name"], "status": case["status"], "seconds": case["seconds"]}
            for case in results
        ],
    )
    end = {
        **start,
        "event": "finished",
        "finished": now(),
        "outcome": outcome,
        "reasons": reasons,
        "exit_code": code,
        "elapsed_seconds": elapsed,
        "load_after": os.getloadavg(),
        "memory_peak": memory_peak(directory),
        "oom_kills": oom_kills(directory),
        "silent_timeouts": silent_timeouts(directory),
    }
    append(series / "attempts.jsonl", [end])
    return end


def stop(*_):
    raise KeyboardInterrupt


def stability(args):
    """Repeat a whole job until the series holds that many clean or failed attempts."""
    # It names a directory and a container.
    if args.name and not re.fullmatch(r"[A-Za-z0-9][A-Za-z0-9_.-]*", args.name):
        raise SystemExit("A series name has only letters, digits, dots, hyphens and underscores")
    frozen = prepare(args, args.job)
    with exclusive(frozen["source"]):
        series = ci.ROOT / OUTPUT / "series" / (args.name or f"{args.job}-{frozen['source'].name}")
        series.mkdir(parents=True, exist_ok=True)
        build(frozen, series / "build.log")
        expected = expected_cases(frozen)
        facts = {
            "commit": frozen["commit"],
            "source_digest": frozen["source_digest"],
            "dirty": frozen["dirty"],
            "job": frozen["job"],
            "toolchain": frozen["toolchain"],
            "toolchain_identity": frozen["identity"],
            "layout": f"1 part, {ci.RUNNER_CPUS} CPUs, {ci.RUNNER_CPUS} tests at once",
        }
        host = {"kernel": platform.release(), "cpus": os.cpu_count()}
        description = {"facts": facts, "host": host, "expected": expected}
        record = series / "series.json"
        if record.exists():
            earlier = json.loads(record.read_text(encoding="utf-8"))
            different = [key for key in description if earlier.get(key) != description[key]]
            if different:
                raise SystemExit(
                    f"{series} measured something else ({', '.join(different)} differ); "
                    "start another series with --name"
                )
        else:
            record.write_text(json.dumps(description, indent=2) + "\n", encoding="utf-8")
        signal.signal(signal.SIGTERM, stop)
        print(f"{len(expected)} cases per run; results in {series}", flush=True)
        while True:
            attempts = read_attempts(series / "attempts.jsonl")
            if sum(a["outcome"] in ("clean", "failed") for a in attempts) >= args.runs:
                break
            require_space(series)
            number = attempts[-1]["run"] + 1 if attempts else 1
            end = run_attempt(series, frozen, facts, expected, number)
            print(
                f"Run {number}: {end['outcome']}, {end['elapsed_seconds']:.0f}s"
                + "".join(f"; {reason}" for reason in end["reasons"]),
                flush=True,
            )
            if end["outcome"] in ("interrupted", "not-started"):
                write_report(series)
                raise SystemExit(f"Stopped; see {series}. The same command continues the series")
        report = write_report(series)
    if report["failed"] or report["interrupted"]:
        raise SystemExit(1)


def write_report(series):
    report = stability_report(
        read_attempts(series / "attempts.jsonl"), read_lines(series / "cases.jsonl")
    )
    (series / "summary.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({k: v for k, v in report.items() if k != "cases"}, indent=2))
    for name, case in report["cases"].items():
        print(f"{case['failures']:4}  {name}  (runs {', '.join(map(str, case['runs']))})")
    return report


def stress(args):
    """Run one scenario many times, many at once, on the four CPUs of a CI job."""
    frozen = prepare(args, args.job)
    with exclusive(frozen["source"]):
        slug = re.sub(r"[^A-Za-z0-9.]+", "-", args.case).strip("-")[-100:]
        moment = datetime.datetime.now().strftime("%Y%m%d-%H%M%S")
        directory = ci.ROOT / OUTPUT / "stress" / f"{moment}-{frozen['source'].name}-{slug}"
        directory.mkdir(parents=True)
        build(frozen, directory / "build.log")
        facts = {key: str(value) for key, value in frozen.items()}
        facts |= {"case": args.case, "copies": args.copies, "runs": args.runs}
        facts |= {"started": now(), "load": os.getloadavg()}
        (directory / "stress.json").write_text(json.dumps(facts, indent=2) + "\n", "utf-8")
        driver = ["python", "/papo-stress.py", "--build", str(build_directory(frozen))]
        driver += ["--case", args.case, "--copies", str(args.copies), "--runs", str(args.runs)]
        # Mounted from this checkout: an older revision has no such driver.
        mounted = Path(__file__).with_name("stress_case.py")
        name = f"papo-stress-{os.getpid()}"
        command = in_container(
            frozen,
            ["sh", "-c", MEASURED, "sh", *driver, "--output", "/papo-run"],
            [f"{mounted}:/papo-stress.py:ro", f"{directory}:/papo-run"],
            name,
        )
        signal.signal(signal.SIGTERM, stop)
        try:
            code = subprocess.run(command).returncode
        except KeyboardInterrupt:
            ci.quiet(["docker", "kill", name])
            raise SystemExit(f"Interrupted; what finished is in {directory}") from None
        kills = oom_kills(directory)
        peak = memory_peak(directory)
        print(f"Results in {directory}; memory peak {peak}, {kills} killed for lack of it")
    raise SystemExit(code or (1 if kills else 0))
