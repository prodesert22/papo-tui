#!/usr/bin/env python3
"""Run one CTest scenario many times, many at once; tools/ci.py stress mounts and starts it.

It uses only the standard library and what CTest reports about the build, so it can measure
revisions older than itself. Every run is recorded once. None is repeated or left out, and
anything but a pass makes the command fail.
"""

import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
import json
import os
from pathlib import Path
import select
import signal
import subprocess
import sys
import threading
import time


def properties(test):
    return {item["name"]: item["value"] for item in test.get("properties", [])}


def environment(values, base):
    result = dict(base)
    for item in values.get("ENVIRONMENT", []):
        name, _, value = item.partition("=")
        result[name] = value
    return result


def wait_for_end(process, limit):
    """Whether the process ended within limit seconds, or ever when there is no limit.

    Popen.wait() with a timeout looks again only every 50 ms, which would round the duration of
    every run up to the same few values. The kernel tells the end of a process at once.
    """
    descriptor = os.pidfd_open(process.pid)
    try:
        poll = select.poll()
        poll.register(descriptor, select.POLLIN)
        return bool(poll.poll(None if limit is None else limit * 1000))
    finally:
        os.close(descriptor)


def run_once(test, log, reports=None):
    """Run a test's command under its own time limit; returns its status, code and seconds."""
    values = properties(test)
    env = environment(values, os.environ)
    if reports:
        # Copies of one scenario would otherwise overwrite each other's report.
        env["PAPO_TEST_REPORTS"] = str(reports)
    started = time.monotonic()
    with log.open("wb") as output:
        process = subprocess.Popen(
            test["command"],
            cwd=values.get("WORKING_DIRECTORY"),
            env=env,
            stdin=subprocess.DEVNULL,
            stdout=output,
            stderr=subprocess.STDOUT,
            start_new_session=True,
        )
        ended = wait_for_end(process, values.get("TIMEOUT"))
        seconds = time.monotonic() - started
        if not ended:
            # It has not been waited for, so its number still belongs to it.
            os.killpg(process.pid, signal.SIGKILL)
        code = process.wait()
    if not ended:
        return "timeout", code, seconds
    if code and code == values.get("SKIP_RETURN_CODE"):
        return "skipped", code, seconds
    return "failed" if code else "passed", code, seconds


def find(listing, case, copies):
    """The case and the setup tests it needs; refuses what copies of it would invalidate."""
    tests = {test["name"]: test for test in listing["tests"]}
    if case not in tests:
        raise SystemExit(f"Unknown case: {case}")
    values = properties(tests[case])
    if "ENVIRONMENT_MODIFICATION" in values:
        raise SystemExit("ENVIRONMENT_MODIFICATION is not supported")
    if copies > 1 and (values.get("RESOURCE_LOCK") or values.get("RUN_SERIAL")):
        raise SystemExit("CTest never runs this case beside another that shares its resources")
    needed = set(values.get("FIXTURES_REQUIRED", []))
    setups = [
        test for test in tests.values() if needed & set(properties(test).get("FIXTURES_SETUP", []))
    ]
    return tests[case], setups


def positive(value):
    number = int(value)
    if number < 1:
        raise argparse.ArgumentTypeError("must be at least one")
    return number


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--case", required=True)
    parser.add_argument("--copies", type=positive, required=True)
    parser.add_argument("--runs", type=positive, required=True)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    listing = json.loads(
        subprocess.check_output(
            ["ctest", "--test-dir", str(args.build), "-N", "--show-only=json-v1"], text=True
        )
    )
    test, setups = find(listing, args.case, args.copies)
    args.output.mkdir(parents=True, exist_ok=True)
    for setup in setups:
        status, code, _ = run_once(setup, args.output / f"setup-{setup['name']}.log")
        if status != "passed":
            raise SystemExit(f"{setup['name']} {status} ({code}); no run was made")
    lock = threading.Lock()
    count = Counter()

    def run(number):
        directory = args.output / "runs" / f"{number:05d}"
        directory.mkdir(parents=True)
        status, code, seconds = run_once(test, directory / "output.log", directory / "cases")
        record = {"run": number, "case": args.case, "status": status, "exit_code": code}
        record |= {"seconds": round(seconds, 3)}
        with lock:
            count[status] += 1
            with (args.output / "results.jsonl").open("a", encoding="utf-8") as output:
                output.write(json.dumps(record) + "\n")

    started = time.monotonic()
    with ThreadPoolExecutor(max_workers=args.copies) as pool:
        # list() raises whatever kept a run from being recorded.
        list(pool.map(run, range(1, args.runs + 1)))
    summary = {
        "case": args.case,
        "runs": args.runs,
        "copies": args.copies,
        **{status: count[status] for status in ("passed", "failed", "timeout", "skipped")},
        "elapsed_seconds": round(time.monotonic() - started, 1),
    }
    (args.output / "summary.json").write_text(json.dumps(summary, indent=2) + "\n", "utf-8")
    print(json.dumps(summary), flush=True)
    sys.exit(0 if count["passed"] == args.runs else 1)


if __name__ == "__main__":
    main()
