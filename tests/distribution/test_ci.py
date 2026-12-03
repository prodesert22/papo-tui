"""Concurrent release orchestration must retain every failure and isolate builds."""

from contextlib import redirect_stdout
import io
import json
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "dist"))
import build as ci_build  # noqa: E402
import ci_linux  # noqa: E402


class BuildOrchestration(unittest.TestCase):
    def test_default_test_jobs_use_half_the_cpus_but_keep_small_runners_at_four(self):
        for cpus, jobs in ((1, 1), (2, 2), (4, 4), (8, 4), (12, 6), (24, 12), (64, 32)):
            with self.subTest(cpus=cpus):
                self.assertEqual(ci_build.default_test_jobs(cpus), jobs)

    def test_parts_run_every_selected_test_exactly_once(self):
        names = [f"suite-{n % 7}/Case.test_{n:04d}" for n in range(1249)]
        for parts in (1, 2, 6, 7):
            with self.subTest(parts=parts):
                chosen = [ci_build.shard_names(names, part, parts) for part in range(1, parts + 1)]
                self.assertEqual(sorted(sum(chosen, [])), sorted(names))
                self.assertLessEqual(max(map(len, chosen)) - min(map(len, chosen)), 1)
                # Each suite is spread across the parts instead of filling one of them.
                for part in chosen:
                    self.assertEqual(len({name.split("/")[0] for name in part}), 7)
        self.assertEqual(ci_build.shard_names(["b", "a"], 1, 4), ["a"])
        self.assertEqual(ci_build.shard_names(["b", "a"], 4, 4), [])

    def test_source_archives_compressed_by_different_distributions_assemble_once(self):
        import gzip
        import zlib
        from assemble import assemble

        tar = b"papo-tui-1.0.0/README.md\0" * 4096

        def deflate(level, data=tar):
            compressor = zlib.compressobj(level, zlib.DEFLATED, 31)
            return compressor.compress(data) + compressor.flush()

        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for name, level in (("ubuntu", 9), ("fedora", 1)):
                (root / name).mkdir()
                (root / name / "papo-tui-1.0.0-source.tar.gz").write_bytes(deflate(level))
            self.assertNotEqual(
                (root / "ubuntu/papo-tui-1.0.0-source.tar.gz").read_bytes(),
                (root / "fedora/papo-tui-1.0.0-source.tar.gz").read_bytes(),
            )
            assemble(root / "ubuntu", root / "out")
            assemble(root / "fedora", root / "out")
            self.assertEqual(
                gzip.decompress((root / "out/papo-tui-1.0.0-source.tar.gz").read_bytes()), tar
            )
            # Another tar, or another kind of asset, is still a collision.
            (root / "debian").mkdir()
            (root / "debian/papo-tui-1.0.0-source.tar.gz").write_bytes(deflate(9, tar + b"x"))
            with self.assertRaises(RuntimeError):
                assemble(root / "debian", root / "out")
            (root / "a").mkdir()
            (root / "b").mkdir()
            (root / "a/papo-tui-1.0.0-linux-x86_64.tar.gz").write_bytes(deflate(9))
            (root / "b/papo-tui-1.0.0-linux-x86_64.tar.gz").write_bytes(deflate(1))
            assemble(root / "a", root / "out")
            with self.assertRaises(RuntimeError):
                assemble(root / "b", root / "out")

    def test_every_area_belongs_to_one_group_of_each_platform(self):
        """A test runs in one CI job: an area in no group, or in two, would lose or repeat it."""
        areas = set(json.loads((ROOT / "tests/areas.json").read_text(encoding="utf-8"))["areas"])
        for platform in ("linux", "windows"):
            with self.subTest(platform=platform):
                groups = ci_build.ci_groups(platform)
                listed = [area for group in groups for area in group["areas"]]
                self.assertEqual(sorted(listed), sorted(areas))
                ids = [group["id"] for group in groups]
                self.assertEqual(len(ids), len(set(ids)))
                for group in groups:
                    self.assertGreaterEqual(group["parts"], 1, group["id"])

    def test_a_test_of_several_areas_runs_in_the_first_group_listing_one(self):
        groups = [
            {"id": "media", "parts": 2, "areas": ["media"]},
            {"id": "calls", "parts": 1, "areas": ["voice", "dms"]},
        ]
        self.assertEqual(ci_build.group_of({"voice", "media"}, groups), "media")
        self.assertEqual(ci_build.group_of({"dms"}, groups), "calls")
        self.assertIsNone(ci_build.group_of({"admin"}, groups))
        self.assertIsNone(ci_build.group_of(set(), groups))

    def test_group_is_one_of_this_platforms(self):
        known = [group["id"] for group in ci_build.ci_groups()]
        self.assertEqual(ci_build.group_spec(known[0]), known[0])
        with self.assertRaises(Exception):
            ci_build.group_spec("no-such-group")

    def test_part_is_written_k_of_n(self):
        self.assertEqual(ci_build.shard_spec("3/6"), (3, 6))
        for value in ("0/6", "7/6", "3", "3/0", "a/b", "1/2/3"):
            with self.subTest(value=value), self.assertRaises(Exception):
                ci_build.shard_spec(value)

    def test_variants_prepare_once_and_run_sequentially_without_hiding_failure(self):
        attempts = []
        active = peak = 0

        def variant(directory, prefix, mode, jobs, test_jobs, log, **options):
            nonlocal active, peak
            active += 1
            peak = max(peak, active)
            attempts.append((directory.name, jobs, test_jobs))
            try:
                log.write(mode + "\n")
                if mode == "release":
                    raise subprocess.CalledProcessError(1, ["synthetic compiler"])
            finally:
                active -= 1

        with (
            tempfile.TemporaryDirectory() as directory,
            patch.object(
                sys,
                "argv",
                [
                    "build.py",
                    "--build",
                    directory,
                    "--prefix",
                    directory + "/deps",
                    "--variants",
                    "release,sanitizers,coverage",
                    "--jobs",
                    "2",
                    "--test-jobs",
                    "4",
                ],
            ),
            patch.object(ci_build.subprocess, "run") as prepare,
            patch.object(ci_build, "build_variant", side_effect=variant),
            redirect_stdout(io.StringIO()),
        ):
            with self.assertRaises(SystemExit) as result:
                ci_build.main()
            self.assertEqual(result.exception.code, 1)
            self.assertEqual(prepare.call_count, 2)  # bootstrap and resources, once each
            self.assertEqual(peak, 1)
            self.assertEqual(
                sorted(attempts), [(name, 2, 4) for name in ("coverage", "release", "sanitizers")]
            )
            self.assertEqual(len(list((Path(directory) / "ci-logs").glob("*.log"))), 3)

    def test_linux_target_failure_still_records_all_targets_and_blocks_assembly(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for name in ci_linux.TARGETS:
                (root / "build/release-tasks" / name / "source").mkdir(parents=True)

            def commands(name, source, architecture, version, jobs):
                code = 9 if name == "fedora" else 0
                return [[sys.executable, "-c", f"print('{name}'); raise SystemExit({code})"]], None

            with (
                patch.object(ci_linux, "ROOT", root),
                patch.object(ci_linux, "prepare"),
                patch.object(ci_linux, "commands", side_effect=commands),
                patch.object(ci_linux, "assemble") as assemble,
                patch.object(
                    sys,
                    "argv",
                    ["ci_linux.py", "--arch", "x86_64", "--version", "0.2.0", "--jobs", "2"],
                ),
                redirect_stdout(io.StringIO()),
            ):
                with self.assertRaises(SystemExit) as result:
                    ci_linux.main()
                self.assertEqual(result.exception.code, 1)
                assemble.assert_not_called()
            logs = root / "build/release-tasks/logs"
            report = json.loads((logs / "timings.json").read_text(encoding="utf-8"))
            self.assertEqual({row["target"] for row in report}, set(ci_linux.TARGETS))
            self.assertEqual(sum(row["exit_code"] != 0 for row in report), 1)
            self.assertEqual(
                next(row["exit_code"] for row in report if row["target"] == "fedora"), 9
            )
            for name in ci_linux.TARGETS:
                self.assertIn(name, (logs / (name + ".log")).read_text(encoding="utf-8"))


if __name__ == "__main__":
    unittest.main()
