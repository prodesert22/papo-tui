"""A measurement of flaky tests must not be able to lose, replace or excuse a failure."""

import argparse
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import ci  # noqa: E402 - path is prepared above
import ci_stability  # noqa: E402
import stress_case  # noqa: E402
from test_report import compare, read_results, stability_report  # noqa: E402


def junit(*cases):
    return "<testsuite>" + "".join(cases) + "</testsuite>"


def passed(name):
    return f'<testcase name="{name}" time="1" status="run"/>'


def attempt(run, outcome, **values):
    return {
        "event": "finished",
        "run": run,
        "outcome": outcome,
        "elapsed_seconds": 10.0 * run,
        "memory_peak": run,
        "silent_timeouts": {},
        **values,
    }


class Folder(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        self.folder = Path(folder.name)


class Results(Folder):
    def test_only_a_scenarios_own_skip_is_a_skip(self):
        """The messages are the ones CTest 3.31.6 writes."""
        path = self.folder / "results.xml"
        skipped = '<testcase name="{0}" status="notrun"><skipped message="{1}"/></testcase>'
        path.write_text(
            junit(
                passed("passed"),
                '<testcase name="failed" status="fail"><failure message="Timeout"/></testcase>',
                skipped.format("skipped", "SKIP_RETURN_CODE=77"),
                skipped.format("program", "Unable to find executable"),
                skipped.format("fixture", "Fixture dependency failed"),
                '<testcase name="disabled" status="disabled"/>',
            ),
            encoding="utf-8",
        )
        self.assertEqual(
            {case["name"]: case["status"] for case in read_results(path)},
            {
                "passed": "passed",
                "failed": "failed",
                "skipped": "skipped",
                "program": "not_run",
                "fixture": "not_run",
                "disabled": "not_run",
            },
        )

    def test_timing_comparison_rejects_cases_that_never_ran(self):
        path = self.folder / "timings.json"
        path.write_text(json.dumps({"cases": [{"name": "case", "status": "not_run"}]}))
        with self.assertRaisesRegex(ValueError, "Failed attempts"):
            compare([path, path])


class Evaluation(Folder):
    def evaluate(self, xml, expected=("a", "b"), code=0, events=None):
        (self.folder / "ci-logs").mkdir(exist_ok=True)
        if xml is not None:
            (self.folder / "ci-logs/results.xml").write_text(xml, encoding="utf-8")
        if events:
            (self.folder / "memory.events").write_text(events, encoding="utf-8")
        return ci_stability.evaluate(self.folder, list(expected), code)

    def test_every_expected_case_passing_once_is_clean(self):
        results, reasons = self.evaluate(junit(passed("a"), passed("b")), events="oom_kill 0\n")
        self.assertEqual(reasons, [])
        self.assertEqual(len(results), 2)

    def test_a_missing_case_is_a_failure(self):
        results, reasons = self.evaluate(junit(passed("a")))
        self.assertEqual(reasons, ["1 missing"])
        self.assertIn({"name": "b", "seconds": 0.0, "status": "missing"}, results)

    def test_repeated_and_unexpected_cases_are_failures(self):
        xml = junit(passed("a"), passed("a"), passed("b"), passed("c"))
        self.assertEqual(self.evaluate(xml)[1], ["1 repeated", "1 unexpected"])

    def test_a_case_that_never_ran_is_a_failure(self):
        xml = junit(passed("a"), '<testcase name="b" status="disabled"/>')
        self.assertEqual(self.evaluate(xml)[1], ["1 not_run"])

    def test_memory_kills_and_failing_commands_are_failures(self):
        xml = junit(passed("a"), passed("b"))
        _, reasons = self.evaluate(xml, code=8, events="oom 4\noom_kill 3\n")
        self.assertEqual(reasons, ["3 killed for lack of memory", "exit code 8"])

    def test_absent_or_cut_results_leave_every_case_missing(self):
        self.assertEqual(
            self.evaluate(None)[1], ["unreadable results: FileNotFoundError", "2 missing"]
        )
        self.assertEqual(
            self.evaluate("<testsuite><testcase")[1],
            ["unreadable results: ParseError", "2 missing"],
        )


class Records(Folder):
    def test_an_attempt_without_an_end_was_interrupted(self):
        path = self.folder / "attempts.jsonl"
        ci_stability.append(path, [{"event": "started", "run": 1}, attempt(1, "clean")])
        ci_stability.append(path, [{"event": "started", "run": 2}])
        with path.open("a", encoding="utf-8") as output:
            output.write('{"event": "finished", "run": 2, "outc')
        ci_stability.append(path, [{"event": "started", "run": 3}, attempt(3, "failed")])
        self.assertEqual(
            [(item["run"], item["outcome"]) for item in ci_stability.read_attempts(path)],
            [(1, "clean"), (2, "interrupted"), (3, "failed")],
        )

    def test_a_runs_results_and_recorded_durations_leave_the_build_tree(self):
        tree = self.folder / "tree"
        (tree / "Testing/Temporary").mkdir(parents=True)
        (tree / "Testing/Temporary/CTestCostData.txt").write_text("a 1 2.0\n")
        (tree / "ci-logs").mkdir()
        (tree / "ci-logs/results.xml").write_text(junit(passed("a")))
        ci_stability.set_aside(tree, self.folder / "run")
        self.assertFalse((tree / "Testing/Temporary").exists())
        self.assertFalse((tree / "ci-logs").exists())
        self.assertTrue((self.folder / "run/Testing-Temporary/CTestCostData.txt").is_file())
        # A run that then writes nothing cannot be judged by the earlier results.
        ci_stability.set_aside(tree, self.folder / "next")
        self.assertIn("1 missing", ci_stability.evaluate(self.folder / "next", ["a"], 0)[1])

    def test_silent_timeouts_are_collected_for_each_case(self):
        for name, kinds in (("one", ["startup", "resize"]), ("two", []), ("old", None)):
            case = self.folder / "Testing-Temporary/cases" / name
            case.mkdir(parents=True)
            record = {} if kinds is None else {"silent_timeouts": kinds}
            (case / "result.json").write_text(json.dumps(record))
        self.assertEqual(ci_stability.silent_timeouts(self.folder), {"one": ["startup", "resize"]})


class Report(unittest.TestCase):
    def test_a_failure_or_interruption_ends_a_streak_and_every_attempt_is_reported(self):
        outcomes = ["clean", "clean", "failed", "clean", "not-started", "clean", "clean"]
        outcomes += ["interrupted", "clean"]
        attempts = [attempt(run, outcome) for run, outcome in enumerate(outcomes, 1)]
        report = stability_report(attempts, [])
        self.assertEqual(report["attempts"], 9)
        self.assertEqual((report["clean"], report["failed"]), (6, 1))
        self.assertEqual((report["interrupted"], report["not-started"]), (1, 1))
        self.assertEqual((report["longest_streak"], report["current_streak"]), (3, 1))
        self.assertAlmostEqual(report["clean_rate"], 6 / 7)

    def test_the_lower_bound_needs_a_whole_series_without_failures(self):
        clean = [attempt(run, "clean") for run in range(1, 61)]
        self.assertAlmostEqual(
            stability_report(clean, [])["clean_rate_lower_bound_95"], 0.9513, places=4
        )
        for outcome in ("failed", "interrupted"):
            later = [attempt(0, outcome), *clean]
            report = stability_report(later, [])
            self.assertEqual(report["current_streak"], 60)
            self.assertIsNone(report["clean_rate_lower_bound_95"], outcome)
        self.assertIsNone(stability_report([], [])["clean_rate_lower_bound_95"])

    def test_cases_count_once_for_each_run_that_counts(self):
        attempts = [attempt(1, "failed"), attempt(2, "failed"), attempt(3, "interrupted")]
        attempts[0]["silent_timeouts"] = {"x": ["resize", "resize"], "y": ["startup"]}
        cases = [
            {"run": run, "case": name, "status": status, "seconds": 2.0}
            for run, name, status in (
                (1, "a", "failed"),
                (1, "b", "missing"),
                (1, "c", "skipped"),
                (2, "a", "not_run"),
                (2, "b", "passed"),
                (3, "a", "failed"),
            )
        ]
        report = stability_report(attempts, cases)
        self.assertEqual(report["case_results"], 5)
        self.assertEqual(report["case_failures"], 3)
        self.assertEqual(
            report["cases"],
            {"a": {"failures": 2, "runs": [1, 2]}, "b": {"failures": 1, "runs": [1]}},
        )
        self.assertEqual(report["median_summed_seconds"], 5.0)
        self.assertEqual(report["elapsed_seconds"], {"median": 15.0, "min": 10.0, "max": 20.0})
        self.assertEqual(report["silent_timeouts"], {"resize": 2, "startup": 1})


class Frozen(Folder):
    def setUp(self):
        super().setUp()
        self.root = self.folder / "checkout"
        self.root.mkdir()
        self.git("init", "--quiet")
        self.git("config", "user.name", "Test")
        self.git("config", "user.email", "test@example.invalid")
        self.git("config", "commit.gpgsign", "false")
        for name, text in ((".gitignore", "/build/\n"), ("kept", "1"), ("gone", "1")):
            (self.root / name).write_text(text)
        self.git("add", ".")
        self.git("commit", "--quiet", "-m", "First")
        self.head = self.git("rev-parse", "HEAD")

    def git(self, *arguments):
        return ci_stability.git(self.root, *arguments)

    def test_uncommitted_files_are_copied_without_a_commit(self):
        (self.root / "kept").write_text("2")
        (self.root / "gone").unlink()
        (self.root / "new").write_text("new")
        (self.root / "build").mkdir()
        (self.root / "build/ignored").write_text("ignored")
        source, facts = ci_stability.freeze(self.root)
        self.assertEqual((source / "kept").read_text(), "2")
        self.assertEqual((source / "new").read_text(), "new")
        self.assertFalse((source / "gone").exists())
        self.assertFalse((source / "build/ignored").exists())
        self.assertEqual((facts["commit"], facts["dirty"]), (self.head, True))
        self.assertEqual(self.git("rev-parse", "HEAD"), self.head)
        self.assertEqual(self.git("rev-list", "--all", "--count"), "1")
        # A later edit of the checkout is another source; the same files are the same one.
        self.assertEqual(ci_stability.freeze(self.root), (source, facts))
        (self.root / "kept").write_text("3")
        self.assertNotEqual(ci_stability.freeze(self.root)[0], source)
        self.assertEqual((source / "kept").read_text(), "2")

    def test_a_named_commit_ignores_uncommitted_files(self):
        (self.root / "kept").write_text("2")
        source, facts = ci_stability.freeze(self.root, "HEAD")
        self.assertEqual((source / "kept").read_text(), "1")
        self.assertFalse(facts["dirty"])
        self.assertEqual(source.name, self.head[:12])

    def test_a_frozen_source_that_changed_is_refused_but_its_build_may_grow(self):
        source, _ = ci_stability.freeze(self.root)
        (source / "build").mkdir()
        (source / "build/output").write_text("built")
        ci_stability.freeze(self.root)
        (source / "kept").write_text("edited")
        with self.assertRaisesRegex(SystemExit, "changed since it was frozen"):
            ci_stability.freeze(self.root)

    def test_one_measurement_uses_a_source_at_a_time(self):
        source, _ = ci_stability.freeze(self.root)
        with ci_stability.exclusive(source):
            with self.assertRaisesRegex(SystemExit, "Another measurement"):
                with ci_stability.exclusive(source):
                    self.fail("the source was shared")
        with ci_stability.exclusive(source):
            pass


class Commands(Folder):
    def test_a_measurement_never_builds_an_image(self):
        missing = subprocess.CompletedProcess([], 1, "", "")
        for refresh in (False, True):
            with (
                self.subTest(refresh=refresh),
                patch.object(ci, "quiet", return_value=missing),
                patch.object(ci.subprocess, "run", return_value=missing),
                patch.object(ci, "build_image") as build,
            ):
                with self.assertRaisesRegex(SystemExit, "neither published nor local"):
                    ci.ensure_image("x86_64", ROOT, refresh=refresh, build=False)
                build.assert_not_called()

    def test_a_full_disk_stops_a_measurement(self):
        usage = argparse.Namespace(free=ci_stability.FREE_SPACE - 1)
        with patch.object(ci_stability.shutil, "disk_usage", return_value=usage):
            with self.assertRaisesRegex(SystemExit, "GiB are free"):
                ci_stability.require_space(self.folder)

    def series(self, *outcomes, runs, name=None):
        """Run the stability command over attempts that end in these outcomes."""
        source = self.folder / "source"
        source.mkdir(exist_ok=True)
        frozen = {"source": source, "commit": "c", "source_digest": "d", "dirty": False}
        frozen |= {"job": "linux-release", "arch": "x86_64", "toolchain": "t", "identity": "i"}
        pending = list(outcomes)

        def run_attempt(series, frozen, facts, expected, number):
            end = attempt(number, pending.pop(0), reasons=[])
            started = {"event": "started", "run": number}
            ci_stability.append(series / "attempts.jsonl", [started, end])
            return end

        with (
            patch.object(ci, "ROOT", self.folder),
            patch.object(ci_stability, "prepare", return_value=frozen),
            patch.object(ci_stability, "build"),
            patch.object(ci_stability, "expected_cases", return_value=["a"]),
            patch.object(ci_stability, "require_space"),
            patch.object(ci_stability, "run_attempt", run_attempt),
            patch.object(ci_stability.signal, "signal"),
            patch("builtins.print"),
        ):
            try:
                ci_stability.stability(
                    argparse.Namespace(job="linux-release", runs=runs, name=name)
                )
                code = 0
            except SystemExit as error:
                code = error.code
        path = self.folder / "build/stability/series" / (name or "linux-release-source")
        return code, pending, json.loads((path / "summary.json").read_text(encoding="utf-8"))

    def test_a_failure_counts_as_a_run_and_fails_the_command(self):
        code, pending, report = self.series("clean", "failed", "clean", "clean", runs=3)
        self.assertEqual((code, pending), (1, ["clean"]))
        self.assertEqual((report["clean"], report["failed"]), (2, 1))

    def test_a_series_stops_when_interrupted_and_continues_without_forgetting_it(self):
        code, pending, _ = self.series("clean", "interrupted", "clean", runs=2)
        self.assertIn("Stopped", code)
        self.assertEqual(pending, ["clean"])
        code, _, report = self.series("clean", runs=2)
        self.assertEqual(code, 1)
        self.assertEqual((report["clean"], report["interrupted"]), (2, 1))
        self.assertEqual(report["longest_streak"], 1)

    def test_a_clean_series_succeeds_and_a_different_one_is_refused(self):
        self.assertEqual(self.series("clean", "clean", runs=2)[0], 0)
        with patch.object(ci, "RUNNER_CPUS", 8):
            code, pending, _ = self.series("clean", runs=3)
        self.assertIn("measured something else", code)
        self.assertEqual(pending, ["clean"])

    def test_a_series_name_cannot_leave_its_folder(self):
        for name in ("../other", "a/b", "-x", "a b"):
            with self.assertRaisesRegex(SystemExit, "series name"):
                ci_stability.stability(argparse.Namespace(job="linux-release", runs=1, name=name))


class Stress(Folder):
    def scenario(self, name, script, **values):
        return {
            "name": name,
            "command": ["/bin/sh", "-c", script],
            "properties": [{"name": key, "value": value} for key, value in values.items()],
        }

    def test_every_way_a_run_can_end_is_told_apart(self):
        log = self.folder / "log"
        for script, values, status in (
            ("exit 0", {}, "passed"),
            ("exit 1", {}, "failed"),
            ("exit 77", {"SKIP_RETURN_CODE": 77}, "skipped"),
            ("exit 77", {}, "failed"),
            ("kill -SEGV $$", {}, "failed"),
            ("sleep 30", {"TIMEOUT": 0.2}, "timeout"),
            ('test "$VALUE" = "a=b"', {"ENVIRONMENT": ["VALUE=a=b"]}, "passed"),
        ):
            with self.subTest(script=script, values=values):
                test = self.scenario("case", script, **values)
                self.assertEqual(stress_case.run_once(test, log)[0], status)

    def test_the_end_of_a_run_is_not_looked_for_at_intervals(self):
        """Popen.wait(timeout) sleeps up to 50 ms between looks and rounds durations up."""
        wait = subprocess.Popen.wait
        with patch.object(subprocess.Popen, "wait", autospec=True, side_effect=wait) as waits:
            test = self.scenario("case", "exit 0", TIMEOUT=60)
            self.assertEqual(stress_case.run_once(test, self.folder / "log")[0], "passed")
        self.assertTrue(waits.call_args_list)
        for call in waits.call_args_list:
            self.assertEqual((len(call.args), call.kwargs.get("timeout")), (1, None))

    def test_cases_that_cannot_run_beside_themselves_are_refused(self):
        for values in ({"RESOURCE_LOCK": ["voice"]}, {"RUN_SERIAL": True}):
            listing = {"tests": [self.scenario("case", "exit 0", **values)]}
            with self.assertRaisesRegex(SystemExit, "shares its resources"):
                stress_case.find(listing, "case", 2)
            self.assertEqual(stress_case.find(listing, "case", 1)[0]["name"], "case")
        with self.assertRaisesRegex(SystemExit, "Unknown case"):
            stress_case.find({"tests": []}, "case", 1)

    def command(self, *tests, runs):
        """The driver as the container starts it, with a ctest that lists these tests."""
        (self.folder / "listing.json").write_text(json.dumps({"tests": tests}))
        ctest = self.folder / "ctest"
        ctest.write_text(f'#!/bin/sh\ncat "{self.folder}/listing.json"\n')
        ctest.chmod(0o755)
        output = self.folder / "output"
        result = subprocess.run(
            [sys.executable, str(ROOT / "tools/stress_case.py"), "--build", ".", "--case", "case"]
            + ["--copies", "4", "--runs", str(runs), "--output", str(output)],
            env=dict(os.environ, PATH=f"{self.folder}{os.pathsep}{os.environ['PATH']}"),
            capture_output=True,
            text=True,
        )
        return result, output

    def test_a_deliberate_failure_is_recorded_once_and_fails_the_command(self):
        # The first copy to make the folder fails; a retry of it would pass.
        failing = f'mkdir "{self.folder}/first" 2>/dev/null && exit 1; exit 0'
        result, output = self.command(self.scenario("case", failing), runs=12)
        self.assertEqual(result.returncode, 1, result.stderr)
        lines = (output / "results.jsonl").read_text(encoding="utf-8").splitlines()
        records = [json.loads(line) for line in lines]
        self.assertEqual(sorted(record["run"] for record in records), list(range(1, 13)))
        self.assertEqual(sum(record["status"] == "failed" for record in records), 1)
        summary = json.loads((output / "summary.json").read_text(encoding="utf-8"))
        self.assertEqual((summary["passed"], summary["failed"]), (11, 1))

    def test_copies_keep_their_reports_apart_and_fixtures_run_first(self):
        setup = self.scenario("setup", f'touch "{self.folder}/ready"', FIXTURES_SETUP=["media"])
        case = self.scenario(
            "case",
            f'test -f "{self.folder}/ready" && mkdir "$PAPO_TEST_REPORTS"',
            FIXTURES_REQUIRED=["media"],
            ENVIRONMENT=["PAPO_TEST_REPORTS=/shared"],
        )
        result, output = self.command(setup, case, runs=8)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(len(list(output.glob("runs/*/cases"))), 8)

    def test_a_failed_fixture_or_a_skip_proves_nothing(self):
        setup = self.scenario("setup", "exit 1", FIXTURES_SETUP=["media"])
        case = self.scenario("case", "exit 0", FIXTURES_REQUIRED=["media"])
        result, output = self.command(setup, case, runs=1)
        self.assertIn("no run was made", result.stderr)
        self.assertEqual((result.returncode, (output / "runs").exists()), (1, False))
        result, _ = self.command(self.scenario("case", "exit 77", SKIP_RETURN_CODE=77), runs=1)
        self.assertEqual(result.returncode, 1)


if __name__ == "__main__":
    unittest.main()
