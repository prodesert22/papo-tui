#!/usr/bin/env python3
"""Configure the same dependency prefix and CMake build in CI or locally."""

import argparse
import hashlib
import os
import json
import platform
import re
import time
from pathlib import Path
import subprocess
import sys
from bootstrap import ROOT, host_platform, macos_pkg_config_dirs


def build_variant(
    build,
    prefix,
    mode,
    jobs,
    test_jobs,
    log=None,
    *,
    suite="all",
    case=None,
    test_only=False,
    build_only=False,
    full_instrumentation=False,
    areas=(),
    changed=None,
    shard=None,
    group=None,
):
    env = dict(os.environ)
    env["PATH"] = str(prefix / "bin") + os.pathsep + env["PATH"]
    env["PKG_CONFIG_PATH"] = os.pathsep.join(
        [str(prefix / "lib/pkgconfig"), *macos_pkg_config_dirs(), env.get("PKG_CONFIG_PATH", "")]
    )
    env.update(PYTHONUTF8="1", PYTHONIOENCODING="utf-8", TZ="UTC")
    options = [
        "-DBUILD_TESTING=ON",
        "-DPAPO_SANITIZERS=" + ("ON" if mode == "sanitizers" else "OFF"),
        "-DPAPO_COVERAGE=" + ("ON" if mode == "coverage" else "OFF"),
        "-DCMAKE_PREFIX_PATH=" + str(prefix),
        "-DCMAKE_BUILD_TYPE=Debug" if mode != "release" else "-DCMAKE_BUILD_TYPE=Release",
        "-DPython3_EXECUTABLE=" + sys.executable,
        "-DPAPO_RELEASE_BUILD=ON",
        # The macOS bundle (Mach-O, install names, code signature) is not implemented yet.
        "-DPAPO_BUNDLE_RUNTIME=" + ("OFF" if host_platform() == "macos" else "ON"),
        "-DPAPO_DEPENDENCY_LICENSE_DIR=" + str(prefix / "share/licenses/papo-dependencies"),
        "-DPAPO_RUNTIME_SEARCH_DIRS="
        + str(prefix / "bin")
        + ";"
        + os.environ.get("PAPO_SYSTEM_BIN", ""),
    ]
    if os.name == "nt":
        options += ["-DCMAKE_INSTALL_BINDIR=."]
        platform_prefix = subprocess.check_output(
            ["cygpath", "-w", os.environ["MINGW_PREFIX"]], text=True
        ).strip()
        # The private ncurses library does not install its own terminal database.
        # Installed packages discover their bundled data through media_resources_init.
        env.setdefault("TERMINFO", str(Path(platform_prefix) / "share/terminfo"))
        options += ["-DPAPO_PLATFORM_DATA_PREFIX=" + platform_prefix]
    if mode == "sanitizers":
        options += ["-DPAPO_SANITIZERS=ON"]
    if mode == "coverage":
        options += ["-DPAPO_COVERAGE=ON"]
    reports = build / "ci-logs"
    reports.mkdir(parents=True, exist_ok=True)
    stages = []

    def run(stage, command):
        started = time.monotonic()
        print(f"[{mode}] Starting {stage}", flush=True)
        try:
            subprocess.run(
                command, env=env, check=True, stdout=log, stderr=subprocess.STDOUT if log else None
            )
        finally:
            seconds = time.monotonic() - started
            stages.append({"stage": stage, "seconds": seconds})
            print(f"[{mode}] Finished {stage} in {seconds:.2f}s", flush=True)
            (reports / ("build-stages.json" if build_only else "stages.json")).write_text(
                json.dumps(stages, indent=2), encoding="utf-8"
            )

    if not test_only:
        # Ask for the code model before configuring, so test selection can read it.
        query = build / ".cmake/api/v1/query/client-papo/codemodel-v2"
        query.parent.mkdir(parents=True, exist_ok=True)
        query.touch()
        run("configure", ["cmake", "-S", str(ROOT), "-B", str(build), "-G", "Ninja", *options])
        run("build", ["cmake", "--build", str(build), "--parallel", str(jobs)])
    run(
        "inventory",
        [sys.executable, str(ROOT / "tools/check_test_inventory.py"), "--build", str(build)],
    )
    if build_only:
        return
    metadata = {
        "platform": platform.platform(),
        "architecture": platform.machine(),
        "python": sys.version,
        "profile": mode,
        "suite": suite,
        "build_jobs": jobs,
        "test_jobs": test_jobs,
        "tools": {},
        "cache_hit": os.environ.get("PAPO_CI_CACHE_HIT", "unknown"),
        # Set by tools/ci.py: the image the job ran in, to compare a local run with GitHub's.
        "toolchain": {
            "image": os.environ.get("PAPO_TOOLCHAIN"),
            "digest": os.environ.get("PAPO_TOOLCHAIN_DIGEST"),
        },
        "instrumentation_options": {
            key: os.environ.get(key) for key in ("ASAN_OPTIONS", "UBSAN_OPTIONS")
        },
        "runner_image": {
            key: os.environ.get(key) for key in ("ImageOS", "ImageVersion", "RUNNER_OS")
        },
    }
    for tool, command in {
        "cmake": ["cmake", "--version"],
        "compiler": [os.environ.get("CC", "cc"), "--version"],
        "ffmpeg": ["ffmpeg", "-version"],
        "fonts": ["fc-match", "Sans Bold"],
        "commit": ["git", "rev-parse", "HEAD"],
        "python_dependencies": [sys.executable, "-m", "pip", "freeze"],
    }.items():
        try:
            value = subprocess.run(
                command,
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=10,
                env=env,
            )
            metadata["tools"][tool] = value.stdout.strip()
        except (OSError, subprocess.TimeoutExpired) as error:
            metadata["tools"][tool] = type(error).__name__
    difference = subprocess.run(["git", "diff", "HEAD", "--binary"], capture_output=True, cwd=ROOT)
    metadata["tracked_diff_sha256"] = hashlib.sha256(difference.stdout).hexdigest()
    metadata["tracked_source_dirty"] = bool(difference.stdout)
    (reports / "environment.json").write_text(json.dumps(metadata, indent=2), encoding="utf-8")
    command = [
        "ctest",
        "--test-dir",
        str(build),
        "--output-on-failure",
        "--no-tests=error",
        "--parallel",
        str(test_jobs),
        "--output-junit",
        str(reports / "results.xml"),
    ]
    # A list from an earlier selective run must not describe this one.
    (reports / "selected-tests.txt").unlink(missing_ok=True)
    layers = layer_filter(suite, mode, full_instrumentation)
    if areas or changed or shard or group:
        names = chosen_tests(
            build, layers, areas, changed, case, every=bool(shard or group), group=group
        )
        if group and names is not None:
            print(f"[{mode}] Group {group}: {len(names)} tests", flush=True)
        if shard and names:
            names = shard_names(names, *shard)
            print(f"[{mode}] Part {shard[0]} of {shard[1]}: {len(names)} tests", flush=True)
        if names == []:
            print(f"[{mode}] No tests are affected by this selection", flush=True)
            return
        if names is not None:
            command += names_filter(names, reports)
    else:
        if layers:
            command += ["-L", layers]
        if case:
            command += ["-R", "^" + re.escape(case) + "$"]
    for filename in ("results.xml", "timings.json", "summary.md"):
        (reports / filename).unlink(missing_ok=True)
    started = time.monotonic()
    try:
        run("test", command)
    finally:
        if (reports / "results.xml").is_file():
            sys.path.insert(0, str(ROOT / "tools"))
            from test_report import summarize

            summarize(reports / "results.xml", reports, time.monotonic() - started)


def default_test_jobs(cpus=None):
    """Half the native CPUs, never below four or above the CPU count.

    The full suite passed with 12 processes on 24 CPUs; 4-CPU CI runners keep 4.
    """
    cpus = cpus or os.cpu_count() or 2
    return min(cpus, max(4, cpus // 2))


LAYERS = ("all", "unit", "integration", "terminal", "media", "contract", "lifecycle")


def layer_filter(suite, mode, full_instrumentation):
    """CTest label regex for the layer selection, or None for every layer."""
    if suite != "all":
        return "^" + suite + "$"
    if not full_instrumentation:
        if mode == "sanitizers":
            return "^(unit|integration|lifecycle)$"
        if mode == "coverage":
            return "^(unit|integration)$"
    return None


def shard_names(names, part, parts):
    """Every parts-th of the sorted names, from the part-th: the parts together run each name once.

    Each suite's scenarios sit together in name order, so every part takes a slice of every
    suite and the parts last about as long without recorded timings.
    """
    return sorted(names)[part - 1 :: parts]


def shard_spec(value):
    """K/N: the K-th of N parts of the selected tests."""
    match = re.fullmatch(r"(\d+)/(\d+)", value)
    if not match or not 1 <= int(match[1]) <= int(match[2]):
        raise argparse.ArgumentTypeError("expected K/N with 1 <= K <= N")
    return int(match[1]), int(match[2])


def ci_groups(platform=None):
    """The CI test groups of a platform, in tests/ci_groups.json's order."""
    platform = platform or ("windows" if os.name == "nt" else "linux")
    data = json.loads((ROOT / "tests/ci_groups.json").read_text(encoding="utf-8"))
    return data[platform]


def group_of(areas, groups):
    """The first group, in the file's order, that lists one of a test's areas.

    A test of several areas runs in one group only, which the order of the file chooses.
    """
    return next((group["id"] for group in groups if set(group["areas"]) & set(areas)), None)


def group_spec(value):
    """A group of this platform's CI jobs."""
    known = [group["id"] for group in ci_groups()]
    if value not in known:
        raise argparse.ArgumentTypeError(f"expected one of {', '.join(known)}")
    return value


def chosen_tests(build, layers, areas, changed, case, every=False, group=None):
    """Names matching layers, areas, CI group, changed files and case.

    None stands for every test unless every is set, which lists them all instead.
    """
    sys.path.insert(0, str(ROOT / "tools"))
    import test_selection

    listing = json.loads(
        subprocess.check_output(
            ["ctest", "--test-dir", str(build), "-N", "--show-only=json-v1"], text=True
        )
    )
    tests = {}
    for test in listing["tests"]:
        labels = next(
            (item["value"] for item in test.get("properties", []) if item["name"] == "LABELS"), []
        )
        # Setup tests carry no area; CTest adds them for the fixtures selected tests require.
        if any(label.startswith("area:") for label in labels):
            tests[test["name"]] = set(labels)
    names = set(tests)
    if layers:
        names = {name for name in names if any(re.match(layers, label) for label in tests[name])}
    if areas:
        wanted = {"area:" + area for area in areas}
        names = {name for name in names if tests[name] & wanted}
    if group:
        groups = ci_groups()
        names = {
            name
            for name in names
            if group_of({label[5:] for label in tests[name] if label.startswith("area:")}, groups)
            == group
        }
    if changed:
        selected, reasons, indexed = test_selection.choose(build, changed)
        print(f"Tests affected by changes since {changed}:", flush=True)
        test_selection.report(selected, reasons, indexed)
        if selected != test_selection.ALL:
            names &= selected
    if case:
        names &= {case}
    return None if names == set(tests) and not every else sorted(names)


def names_filter(names, reports):
    """CTest arguments that run exactly these tests."""
    version = subprocess.check_output(["ctest", "--version"], text=True).split()[2]
    if tuple(int(part) for part in re.findall(r"\d+", version)[:2]) >= (3, 29):
        listing = reports / "selected-tests.txt"
        listing.write_text("\n".join(names) + "\n", encoding="utf-8")
        return ["--tests-from-file", str(listing)]
    return ["-R", "^(" + "|".join(re.escape(name) for name in names) + ")$"]


def positive(value):
    number = int(value)
    if number < 1:
        raise argparse.ArgumentTypeError("must be at least one")
    return number


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=ROOT / "build/release")
    parser.add_argument("--prefix", type=Path, default=ROOT / "build/deps")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--sanitizers", action="store_true")
    mode.add_argument("--coverage", action="store_true")
    mode.add_argument(
        "--variants", help="comma-separated release,sanitizers,coverage; --build is their parent"
    )
    parser.add_argument(
        "--jobs", type=positive, default=min(os.cpu_count() or 2, 4), help="total CPU budget"
    )
    parser.add_argument(
        "--test-jobs",
        type=positive,
        help="CTest process budget (default: half the native CPUs, at least four)",
    )
    parser.add_argument("--suite", choices=LAYERS, default="all")
    parser.add_argument(
        "--area",
        action="append",
        default=[],
        metavar="AREA",
        help="run tests of this feature area from tests/areas.json; repeatable",
    )
    parser.add_argument(
        "--changed",
        nargs="?",
        const="dev",
        metavar="BASE",
        help="run tests affected by files changed since BASE (default: dev)",
    )
    parser.add_argument("--case", help="exact CTest scenario identifier")
    parser.add_argument(
        "--group",
        type=group_spec,
        metavar="GROUP",
        help="run the tests of one CI job's group from tests/ci_groups.json",
    )
    parser.add_argument(
        "--shard",
        type=shard_spec,
        metavar="K/N",
        help="run only the K-th of N equal parts of the selected tests, as one CI runner does",
    )
    parser.add_argument(
        "--list-tests",
        action="store_true",
        help="list existing configured tests without building or running",
    )
    execution = parser.add_mutually_exclusive_group()
    execution.add_argument(
        "--test-only",
        action="store_true",
        help="test an existing build without preparing or compiling",
    )
    execution.add_argument(
        "--build-only", action="store_true", help="prepare and compile without executing tests"
    )
    parser.add_argument(
        "--full-instrumentation",
        action="store_true",
        help="also run every terminal scenario under instrumentation",
    )
    args = parser.parse_args()
    variants = (
        args.variants.split(",")
        if args.variants
        else ["sanitizers" if args.sanitizers else "coverage" if args.coverage else "release"]
    )
    if len(set(variants)) != len(variants) or set(variants) - {"release", "sanitizers", "coverage"}:
        parser.error("variants must be unique release,sanitizers,coverage names")
    known = set(json.loads((ROOT / "tests/areas.json").read_text(encoding="utf-8"))["areas"])
    if set(args.area) - known:
        parser.error(f"unknown areas {sorted(set(args.area) - known)}; see tests/areas.json")
    prefix, build = args.prefix.resolve(), args.build.resolve()
    if args.list_tests and (args.area or args.changed):
        directory = build / variants[0] if args.variants else build
        layers = layer_filter(args.suite, variants[0], args.full_instrumentation)
        names = chosen_tests(directory, layers, args.area, args.changed, args.case)
        if names is None:
            print("Every configured test is selected")
        else:
            print("\n".join(names) if names else "No tests are selected")
        return
    if args.list_tests:
        directory = build / variants[0] if args.variants else build
        command = ["ctest", "--test-dir", str(directory), "-N", "--show-only=json-v1"]
        if args.suite != "all":
            command += ["-L", "^" + args.suite + "$"]
        subprocess.run(command, check=True)
        return
    if not args.test_only:
        prefix.mkdir(parents=True, exist_ok=True)
        ready = prefix / ".papo-prepared"
        ready.unlink(missing_ok=True)
        started = time.monotonic()
        print("Preparing locked dependencies and resources", flush=True)
        subprocess.run(
            [
                sys.executable,
                str(ROOT / "dist/bootstrap.py"),
                "--prefix",
                str(prefix),
                "--jobs",
                str(args.jobs),
            ],
            check=True,
        )
        subprocess.run(
            [
                sys.executable,
                str(ROOT / "dist/resources.py"),
                "--manifest",
                str(ROOT / "dist/resources.json"),
                str(ROOT / "tests/fixtures/resources.json"),
            ],
            check=True,
        )
        build.mkdir(parents=True, exist_ok=True)
        (build / "ci-logs").mkdir(parents=True, exist_ok=True)
        (build / "ci-logs/preparation.json").write_text(
            json.dumps({"seconds": time.monotonic() - started}), encoding="utf-8"
        )
        print(
            f"Prepared dependencies and resources in {time.monotonic() - started:.2f}s", flush=True
        )
        ready.touch()
        if os.environ.get("GITHUB_OUTPUT"):
            with open(os.environ["GITHUB_OUTPUT"], "a", encoding="utf-8") as output:
                output.write("dependencies-ready=true\n")
    logs = build / "ci-logs"
    logs.mkdir(parents=True, exist_ok=True)
    passed = True
    # CI puts each variant on its own runner. Local variants run sequentially,
    # so CPU/memory budgets never multiply through nested concurrency.
    for variant in variants:
        directory = build / variant if args.variants else build
        suffix = "-build" if args.build_only else "-test" if args.test_only else ""
        path = logs / (variant + suffix + ".log")
        try:
            with path.open("w", encoding="utf-8") as log:
                build_variant(
                    directory,
                    prefix,
                    variant,
                    args.jobs,
                    args.test_jobs or default_test_jobs(),
                    log,
                    suite=args.suite,
                    case=args.case,
                    test_only=args.test_only,
                    build_only=args.build_only,
                    full_instrumentation=args.full_instrumentation,
                    areas=args.area,
                    changed=args.changed,
                    shard=args.shard,
                    group=args.group,
                )
        except (subprocess.CalledProcessError, OSError) as error:
            passed = False
            print(
                f"FAILED {variant}: {error}; {path}\n"
                + "\n".join(path.read_text(encoding="utf-8", errors="replace").splitlines()[-80:]),
                flush=True,
            )
        else:
            label = "Built" if args.build_only else "Passed"
            print(f"{label} {variant}; log={path}", flush=True)
    if not passed:
        raise SystemExit(1)


if __name__ == "__main__":
    main()
