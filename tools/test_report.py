"""Summarize CTest JUnit results without treating retries or skips as passes."""

import argparse
from collections import Counter, defaultdict
import json
from pathlib import Path
import statistics
import xml.etree.ElementTree as ET


def case_status(case):
    """passed, failed, skipped (by the scenario itself) or not_run (CTest never started it).

    CTest also writes a missing program or a failed fixture as skipped, with that reason, and a
    disabled test with neither a failure nor a skip. None of them says the scenario works.
    """
    if case.find("failure") is not None or case.find("error") is not None:
        return "failed"
    skipped = case.find("skipped")
    if skipped is not None:
        return "skipped" if skipped.get("message") in (None, "SKIP_RETURN_CODE=77") else "not_run"
    return "not_run" if case.get("status") in ("notrun", "disabled") else "passed"


def read_results(path):
    root = ET.parse(path).getroot()
    return [
        {
            "name": case.get("name"),
            "seconds": float(case.get("time", "0")),
            "status": case_status(case),
        }
        for case in root.iter("testcase")
    ]


def summarize(path, output, elapsed=None):
    cases = read_results(path)
    budgets = json.loads(
        (Path(__file__).resolve().parents[1] / "tests/time_budgets.json").read_text(
            encoding="utf-8"
        )
    )
    for case in cases:
        if case["name"] in budgets:
            case["timing_reason"] = budgets[case["name"]]["reason"]
    grouped = defaultdict(float)
    for case in cases:
        grouped[case["name"].split("/", 1)[0]] += case["seconds"]
    report = {
        "cases": cases,
        "suite_seconds": dict(sorted(grouped.items())),
        "elapsed_seconds": elapsed,
        "summed_seconds": sum(c["seconds"] for c in cases),
        "over_30_seconds": [c for c in cases if c["seconds"] > 30],
    }
    output = Path(output)
    output.mkdir(parents=True, exist_ok=True)
    (output / "timings.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    lines = ["| Scenario | Seconds | Result |", "| --- | ---: | --- |"]
    lines += [
        f"| {c['name']} | {c['seconds']:.2f} | {c['status']} |"
        for c in sorted(cases, key=lambda c: c["seconds"], reverse=True)[:30]
    ]
    text = (
        f"{len(cases)} CTest cases; {len(report['over_30_seconds'])} above 30 seconds.\n\n"
        + "\n".join(lines)
        + "\n"
    )
    (output / "summary.md").write_text(text, encoding="utf-8")
    print(text)
    return report


def compare(paths):
    rows = [json.loads(Path(p).read_text(encoding="utf-8")) for p in paths]
    if any(
        case["status"] in ("failed", "not_run") for row in rows for case in row.get("cases", [])
    ):
        raise ValueError(
            "Failed attempts must not be included in successful-run timing comparisons"
        )
    inventories = [{case["name"]: case["status"] for case in row.get("cases", [])} for row in rows]
    if inventories and any(inventory != inventories[0] for inventory in inventories[1:]):
        raise ValueError(
            "Scenario inventories or completion states differ; compare equivalent runs"
        )
    elapsed = [row["elapsed_seconds"] for row in rows if row.get("elapsed_seconds") is not None]
    return {
        "runs": len(rows),
        "median_elapsed_seconds": statistics.median(elapsed) if elapsed else None,
        "median_summed_seconds": statistics.median(r["summed_seconds"] for r in rows),
    }


def stability_report(attempts, cases):
    """How often a series' attempts were clean, and which cases were not.

    attempts and cases are the records tools/ci_stability.py writes, which also defines the
    outcomes. Nothing is dropped: attempts that cannot count are still reported.
    """
    outcomes = Counter(attempt["outcome"] for attempt in attempts)
    counted = {a["run"]: a for a in attempts if a["outcome"] in ("clean", "failed")}
    streak = longest = 0
    for attempt in attempts:
        if attempt["outcome"] == "clean":
            streak += 1
        elif attempt["outcome"] != "not-started":
            streak = 0
        longest = max(longest, streak)
    runs = defaultdict(list)
    summed = defaultdict(float)
    results = 0
    for case in cases:
        if case["run"] in counted:
            results += 1
            summed[case["run"]] += case["seconds"]
            if case["status"] not in ("passed", "skipped"):
                runs[case["case"]].append(case["run"])
    failures = sum(map(len, runs.values()))
    elapsed = [attempt["elapsed_seconds"] for attempt in counted.values()]
    peaks = [a["memory_peak"] for a in counted.values() if a["memory_peak"] is not None]
    silent = Counter(
        kind
        for attempt in counted.values()
        for kinds in attempt["silent_timeouts"].values()
        for kind in kinds
    )
    return {
        "attempts": len(attempts),
        **{name: outcomes[name] for name in ("clean", "failed", "interrupted", "not-started")},
        "clean_rate": outcomes["clean"] / len(counted) if counted else None,
        "current_streak": streak,
        "longest_streak": longest,
        # One-sided, for independent runs under the same conditions: the rate that would give
        # this many clean runs and no other one time in twenty. It holds only for a whole
        # series: repeating a revision that failed until a streak is long enough would be
        # retrying it until it passes.
        "clean_rate_lower_bound_95": 0.05 ** (1 / outcomes["clean"])
        if outcomes["clean"] and not outcomes["failed"] and not outcomes["interrupted"]
        else None,
        "case_results": results,
        "case_failures": failures,
        "case_failure_rate": failures / results if results else None,
        "elapsed_seconds": {
            "median": statistics.median(elapsed),
            "min": min(elapsed),
            "max": max(elapsed),
        }
        if elapsed
        else None,
        "median_summed_seconds": statistics.median(summed.values()) if summed else None,
        "memory_peak": max(peaks, default=None),
        "silent_timeouts": dict(silent),
        "cases": {
            name: {"failures": len(numbers), "runs": sorted(numbers)}
            for name, numbers in sorted(runs.items(), key=lambda item: (-len(item[1]), item[0]))
        },
    }


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("junit", nargs="?", type=Path)
    parser.add_argument("--output", type=Path, default=Path("build/test-reports"))
    parser.add_argument("--compare", nargs="+", type=Path)
    args = parser.parse_args()
    if args.compare:
        print(json.dumps(compare(args.compare), indent=2))
    elif args.junit:
        summarize(args.junit, args.output)
    else:
        parser.error("provide a JUnit file or --compare timing reports")


if __name__ == "__main__":
    main()
