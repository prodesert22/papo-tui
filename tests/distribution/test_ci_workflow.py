"""The native matrix and final gate are behavioral contracts, including cancelled jobs."""

from itertools import product
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from ruamel.yaml import YAML

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
from ci_timings import report  # noqa: E402

WORKFLOW = YAML(typ="safe").load((ROOT / ".github/workflows/ci.yml").read_text(encoding="utf-8"))


def matrix_rows(job):
    """The job's matrix as rows: the product of its lists, with include rows added or merged."""
    matrix = WORKFLOW["jobs"][job]["strategy"]["matrix"]
    lists = {key: value for key, value in matrix.items() if key not in ("include", "exclude")}
    rows = [dict(zip(lists, values)) for values in product(*lists.values())] if lists else []
    combinations = list(rows)
    for extra in matrix.get("include", []):
        # Only the combinations of the lists take an include row's values; others are new rows.
        matching = [
            row
            for row in combinations
            if all(row.get(k, v) == v for k, v in extra.items() if k in lists)
        ]
        if matching:
            for row in matching:
                row.update(extra)
        else:
            rows.append(dict(extra))
    return rows


def is_test(step):
    return str(step.get("name", "")).startswith("Test ")


class WorkflowTests(unittest.TestCase):
    def test_every_native_platform_is_required_and_variants_are_isolated(self):
        jobs = WORKFLOW["jobs"]
        windows = {(row["platform"], row["arch"]) for row in matrix_rows("windows")}
        linux = {("linux", row["arch"]) for row in matrix_rows("linux")}
        self.assertEqual(windows | linux, set(product(("linux", "windows"), ("x86_64", "aarch64"))))
        # A release packages the same Linux architectures the pull requests test.
        self.assertEqual({("linux", row["arch"]) for row in matrix_rows("package")}, linux)
        for name in ("linux", "windows", "package", "instrumentation"):
            self.assertFalse(jobs[name]["strategy"]["fail-fast"], name)
        self.assertEqual(
            {row["variant"] for row in matrix_rows("instrumentation")}, {"sanitizers", "coverage"}
        )
        self.assertEqual(
            set(jobs["required"]["needs"]),
            {"quality", "linux", "windows", "macos", "package", "instrumentation"},
        )
        # macOS tests every pull request on ARM64 and makes the release's disk image.
        self.assertNotIn("if", jobs["macos"])
        self.assertIn("!inputs.release", jobs["linux"]["if"])
        self.assertIn("inputs.release", jobs["package"]["if"])
        self.assertNotIn("!inputs.release", jobs["package"]["if"])

    def test_split_jobs_run_every_group_and_part(self):
        """A missing group or part would leave its tests unrun while the gate stays green."""
        groups = json.loads((ROOT / "tests/ci_groups.json").read_text(encoding="utf-8"))
        for job, platform in (("linux", "linux"), ("windows", "windows")):
            rows = matrix_rows(job)
            wanted = {
                (group["id"], part, group["parts"])
                for group in groups[platform]
                for part in range(1, group["parts"] + 1)
            }
            for arch in {row["arch"] for row in rows}:
                chosen = [
                    (
                        row["tests"]["group"],
                        row["tests"].get("part", 1),
                        row["tests"].get("parts", 1),
                    )
                    for row in rows
                    if row["arch"] == arch
                ]
                self.assertEqual(len(chosen), len(set(chosen)), (job, arch))
                self.assertEqual(set(chosen), wanted, (job, arch))
            test = next(step for step in WORKFLOW["jobs"][job]["steps"] if is_test(step))
            self.assertIn('--group "$GROUP"', test["run"], job)
            # Windows runs PowerShell by default, where $GROUP is not the environment variable.
            if job == "windows":
                self.assertEqual(test.get("shell"), "bash")
        linux = next(step for step in WORKFLOW["jobs"]["linux"]["steps"] if is_test(step))
        self.assertIn('--shard "$PART/$PARTS"', linux["run"])
        # A release packages each Windows architecture once, in one group's job.
        for arch in {row["arch"] for row in matrix_rows("windows")}:
            packaging = [
                row
                for row in matrix_rows("windows")
                if row["arch"] == arch and row["tests"].get("package")
            ]
            self.assertEqual(len(packaging), 1, arch)
        rows = matrix_rows("instrumentation")
        for variant in {row["variant"] for row in rows}:
            mine = [row for row in rows if row["variant"] == variant]
            self.assertEqual(len({row["parts"] for row in mine}), 1, variant)
            self.assertEqual(
                sorted(row["part"] for row in mine), list(range(1, mine[0]["parts"] + 1)), variant
            )
        test = next(step for step in WORKFLOW["jobs"]["instrumentation"]["steps"] if is_test(step))
        self.assertIn('--shard "$PART/$PARTS"', test["run"])

    def test_final_gate_rejects_failure_cancellation_and_unexpected_skips(self):
        gate = WORKFLOW["jobs"]["required"]["steps"][0]["run"]
        names = ("QUALITY", "LINUX", "WINDOWS", "MACOS", "PACKAGE", "INSTRUMENTATION")
        expected = {
            "false": ("success", "success", "success", "success", "skipped", "success"),
            "true": ("success", "skipped", "success", "success", "success", "skipped"),
        }
        for release, wanted in expected.items():
            for statuses in product(("success", "failure", "cancelled", "skipped"), repeat=6):
                env = dict(os.environ, RELEASE=release, **dict(zip(names, statuses)))
                result = subprocess.run(
                    ["bash", "-e", "-c", gate], env=env, capture_output=True, timeout=3
                )
                self.assertEqual(result.returncode == 0, statuses == wanted, (release, statuses))

    def test_checkouts_pin_the_event_commit_for_reproducible_reruns(self):
        for job in WORKFLOW["jobs"].values():
            for step in job.get("steps", []):
                if step.get("uses", "").startswith("actions/checkout@"):
                    self.assertEqual(step["with"]["ref"], "${{ inputs.ref || github.sha }}")

    def test_build_and_test_are_separate_steps_of_the_local_command(self):
        for job, stages in (
            ("linux", ("Linux Release",)),
            ("windows", ("Windows",)),
            ("instrumentation", ("isolated variant",)),
        ):
            steps = WORKFLOW["jobs"][job]["steps"]
            for stage in stages:
                build = next(step for step in steps if step.get("name") == "Build " + stage)
                test = next(step for step in steps if step.get("name") == "Test " + stage)
                self.assertIn("tools/ci.py run", build["run"])
                self.assertIn("--stage build", build["run"])
                self.assertIn("tools/ci.py run", test["run"])
                self.assertIn("--stage test", test["run"])

    def test_release_tests_use_only_the_containers_cpus_and_packaging_can_skip_them(self):
        """The container sees the host's CPUs, so the default would start more tests than it has.

        release-packages.yml edits this line of the script and stops when it cannot.
        """
        script = (ROOT / "dist/linux-release.sh").read_text(encoding="utf-8")
        self.assertIn('--test-jobs "$jobs" --jobs "$jobs" || status=$?\n', script)
        path = ROOT / ".github/workflows/release-packages.yml"
        data = YAML(typ="safe").load(path.read_text(encoding="utf-8"))
        step = next(
            step
            for step in data["jobs"]["linux"]["steps"]
            if step.get("name") == "Package without running the suite again"
        )
        with tempfile.TemporaryDirectory() as folder:
            copies = [
                Path(folder, "build/release-tasks", target, "source/dist/linux-release.sh")
                for target in ("ubuntu", "debian", "fedora")
            ]
            for copy in copies:
                copy.parent.mkdir(parents=True)
                copy.write_text(script, encoding="utf-8")
            subprocess.run(["bash", "-eo", "pipefail", "-c", step["run"]], cwd=folder, check=True)
            for copy in copies:
                edited = copy.read_text(encoding="utf-8")
                self.assertIn(
                    '--test-jobs "$jobs" --jobs "$jobs" --build-only || status=$?\n', edited
                )

    def test_tests_never_restore_compiled_dependencies_from_a_cache(self):
        """Dependencies come with the toolchain; a cache would bring another runner's build."""
        for name in ("quality", "linux", "windows", "instrumentation"):
            for step in WORKFLOW["jobs"][name]["steps"]:
                self.assertFalse(step.get("uses", "").startswith("actions/cache"), name)

    def test_flatpak_cache_is_saved_only_after_its_target_finished(self):
        """An exact match is never saved again, so a partial cache would never be completed."""
        finished = {"target": "flatpak", "exit_code": 0}
        failed = {"target": "flatpak", "exit_code": 1}
        fedora = {"target": "fedora", "exit_code": 1}
        reports = (
            ([finished], "true"),
            ([fedora, finished], "true"),
            ([failed], "false"),
            ([fedora], "false"),
            (None, "false"),
        )
        for workflow, job in (("ci.yml", "package"), ("release-packages.yml", "linux")):
            path = ROOT / ".github/workflows" / workflow
            data = YAML(typ="safe").load(path.read_text(encoding="utf-8"))
            steps = data["jobs"][job]["steps"]
            ids = [step.get("id") for step in steps]
            restore, check = (
                steps[ids.index(name)] for name in ("flatpak-cache", "flatpak-result")
            )
            save = next(
                step
                for step in steps
                if "cache/save" in str(step.get("uses")) and "flatpak" in step["with"]["path"]
            )
            # Keys from before this check may name a partial cache.
            self.assertTrue(restore["with"]["key"].startswith("flatpak-v2-"), workflow)
            for prefix in restore["with"]["restore-keys"].splitlines():
                self.assertTrue(prefix.startswith("flatpak-v2-"), (workflow, prefix))
            self.assertIn("steps.flatpak-result.outputs.complete == 'true'", save["if"])
            order = [ids.index("release-build"), steps.index(check), steps.index(save)]
            self.assertEqual(order, sorted(order), workflow)
            for report_data, expected in reports:
                with (
                    self.subTest(workflow=workflow, report=report_data),
                    tempfile.TemporaryDirectory() as folder,
                ):
                    logs = Path(folder, "build/release-tasks/logs")
                    logs.mkdir(parents=True)
                    if report_data is not None:
                        (logs / "timings.json").write_text(json.dumps(report_data))
                    output = Path(folder, "output")
                    subprocess.run(
                        ["bash", "-eo", "pipefail", "-c", check["run"]],
                        cwd=folder,
                        env=dict(os.environ, GITHUB_OUTPUT=str(output)),
                        check=True,
                    )
                    self.assertEqual(output.read_text(), f"complete={expected}\n")

    def test_matrix_report_distinguishes_elapsed_and_summed_job_time(self):
        run = dict(
            id=1,
            run_attempt=2,
            head_sha="fixture",
            status="completed",
            conclusion="failure",
            html_url="https://example.invalid/run",
            run_started_at="2026-01-01T00:00:00Z",
        )
        jobs = [
            dict(
                name="linux",
                conclusion="success",
                started_at="2026-01-01T00:00:00Z",
                completed_at="2026-01-01T00:02:00Z",
            ),
            dict(
                name="windows",
                conclusion="failure",
                started_at="2026-01-01T00:00:00Z",
                completed_at="2026-01-01T00:03:00Z",
            ),
        ]
        data = report(run, jobs)
        self.assertEqual(data["elapsed_seconds"], 180)
        self.assertEqual(data["summed_job_seconds"], 300)
        self.assertEqual(data["conclusion"], "failure")


if __name__ == "__main__":
    unittest.main()
