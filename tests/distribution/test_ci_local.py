"""GitHub and a developer's machine must run the CI jobs with the same tools and commands."""

import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch
from ruamel.yaml import YAML

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import ci  # noqa: E402 - path is prepared above

WORKFLOW = YAML(typ="safe").load((ROOT / ".github/workflows/ci.yml").read_text(encoding="utf-8"))
DOCKERFILE = (ROOT / "dist/ci/Dockerfile").read_text(encoding="utf-8")
LINUX_JOBS = ("toolchain", "quality", "linux", "instrumentation")


def linux_steps():
    for name in LINUX_JOBS:
        for step in WORKFLOW["jobs"][name]["steps"]:
            if "matrix.platform == 'windows'" not in str(step.get("if", "")):
                yield name, step


def rows(job):
    """(platform, arch) of each row a job's matrix runs."""
    matrix = WORKFLOW["jobs"][job]["strategy"]["matrix"]
    include = matrix.get("include", [])
    if "arch" in matrix:
        # A list of architectures, with each runner's platform in include when it is not Linux.
        platform = next((row["platform"] for row in include if "platform" in row), "linux")
        return {(platform, arch) for arch in matrix["arch"]}
    return {(row["platform"], row["arch"]) for row in include}


class WorkflowParity(unittest.TestCase):
    def test_linux_ci_installs_nothing_on_the_runner(self):
        """Tools the runner image provides would differ from the developer's."""
        installers = re.compile(r"apt-get|pip install|linux-deps\.sh|setup-python|setup-go|go run")
        for job, step in linux_steps():
            text = str(step.get("run", "")) + str(step.get("uses", ""))
            self.assertIsNone(installers.search(text), (job, step.get("name")))
            self.assertNotIn("actions/cache", text, (job, step.get("name")))

    def test_every_linux_command_is_a_job_the_local_command_knows(self):
        commands = [
            str(step["run"])
            for _, step in linux_steps()
            if "tools/ci.py run" in str(step.get("run", ""))
        ]
        self.assertTrue(commands)
        for command in commands:
            names = re.findall(r"tools/ci\.py run \"?([\w$-]+)", command)
            for name in names:
                name = name.replace("$VARIANT", "sanitizers")
                self.assertIn(name, ci.JOBS, command)
        variants = {
            row["variant"]
            for row in WORKFLOW["jobs"]["instrumentation"]["strategy"]["matrix"]["include"]
        }
        self.assertTrue(all("linux-" + variant in ci.JOBS for variant in variants))

    def test_jobs_wait_for_the_published_toolchain_of_every_native_platform(self):
        for name in ("quality", "linux", "windows", "package", "instrumentation"):
            self.assertEqual(WORKFLOW["jobs"][name]["needs"], "toolchain")
        built = rows("toolchain")
        self.assertEqual(built, rows("linux") | rows("windows"))
        self.assertEqual(rows("package"), rows("linux"))
        self.assertEqual(
            {arch for platform, arch in built if platform == "linux"}, set(ci.PLATFORMS)
        )
        self.assertEqual(WORKFLOW["jobs"]["toolchain"]["permissions"]["packages"], "write")

    def test_windows_ci_runs_the_local_command_without_msys2_setup_or_caches(self):
        steps = [
            step
            for step in WORKFLOW["jobs"]["windows"]["steps"]
            if not step.get("uses", "").startswith(
                ("actions/checkout@", "actions/upload-artifact@")
            )
        ]
        self.assertTrue(steps)
        for step in steps:
            text = str(step.get("run", "")) + str(step.get("uses", ""))
            self.assertNotIn("setup-msys2", text, step.get("name"))
            self.assertNotIn("actions/cache", text, step.get("name"))
            self.assertNotIn("pip install", text, step.get("name"))
            if "run" in step:
                self.assertIn("tools/ci.py", step["run"], step.get("name"))
        for step in steps:
            for name in re.findall(r"tools/ci\.py run ([\w-]+)", str(step.get("run", ""))):
                self.assertIn(name, ci.WINDOWS_JOBS)

    def test_release_packages_on_demand_use_the_ci_commands_for_a_checked_tag(self):
        """The release's packages come from the same commands and runners as CI."""
        packages = YAML(typ="safe").load(
            (ROOT / ".github/workflows/release-packages.yml").read_text(encoding="utf-8")
        )
        self.assertEqual(set(packages["on"]), {"workflow_dispatch"})
        self.assertEqual(packages["permissions"], {"contents": "read", "packages": "read"})

        def rows(job):
            return {(row["runner"], row["arch"]) for row in job["strategy"]["matrix"]["include"]}

        for name in ("linux", "windows"):
            steps = packages["jobs"][name]["steps"]
            checkout = next(
                i
                for i, step in enumerate(steps)
                if step.get("uses", "").startswith("actions/checkout@")
            )
            # The tag is checked before anything uses it, and only through the environment.
            self.assertIn("=~", steps[0]["run"], name)
            self.assertLess(0, checkout, name)
            self.assertNotIn("inputs.", str(steps[checkout]["with"]["ref"]), name)
            for step in steps:
                self.assertNotIn("${{", str(step.get("run", "")), (name, step.get("name")))
        windows = packages["jobs"]["windows"]
        self.assertEqual(rows(windows), rows(WORKFLOW["jobs"]["windows"]))
        for step in windows["steps"][1:]:
            text = str(step.get("run", "")) + str(step.get("uses", ""))
            self.assertNotIn("setup-msys2", text, step.get("name"))
            self.assertNotIn("actions/cache", text, step.get("name"))
            self.assertNotIn("pip install", text, step.get("name"))
            # Besides the release.py of older tags, every command is the local one.
            if "run" in step and step["name"] not in (
                "Use this revision's release tooling",
                "Hide the WSL launcher from native programs",
            ):
                self.assertIn("tools/ci.py", step["run"], step.get("name"))
        for name in re.findall(r"tools/ci\.py run ([\w-]+)", str(windows["steps"])):
            self.assertIn(name, ci.WINDOWS_JOBS)
        # Linux repeats the release package job of CI step for step, caches included; the
        # tag comes from the job's environment once checked instead of the step's.
        linux, package = packages["jobs"]["linux"], WORKFLOW["jobs"]["package"]
        self.assertEqual(rows(linux), rows(package))

        def same(steps):
            return [
                {key: value for key, value in step.items() if key != "env"}
                for step in steps
                if "upload-artifact" not in step.get("uses", "")
            ]

        older_tags = {
            "Use this revision's release tooling",
            "Package without running the suite again",
        }
        tooling = {
            "dist/release.py",
            "dist/assemble.py",
            "dist/arch/verify.sh",
            "dist/windows/verify.py",
        }
        for name in ("linux", "windows"):
            # Only host-side release tooling comes from the workflow's revision, never sources.
            checkout = next(
                step
                for step in packages["jobs"][name]["steps"]
                if step.get("with", {}).get("path") == ".release-tooling"
            )
            self.assertEqual(checkout["with"]["ref"], "${{ github.sha }}")
            self.assertLessEqual(set(checkout["with"]["sparse-checkout"].split()), tooling)
        ours = [
            step
            for step in linux["steps"][2:]
            if step.get("name") not in older_tags
            and step.get("with", {}).get("path") != ".release-tooling"
        ]
        self.assertEqual(same(ours), same(package["steps"][1:]))
        build = next(step for step in package["steps"] if step.get("id") == "release-build")
        self.assertEqual(build["env"], {"RELEASE_VERSION": "${{ inputs.version }}"})


class WindowsToolchain(unittest.TestCase):
    def test_the_archive_is_named_after_every_file_the_recipe_reads(self):
        sys.path.insert(0, str(ROOT / "dist/windows"))
        import ci_windows
        import toolchain

        recipe = (ROOT / "dist/windows/toolchain.py").read_text(encoding="utf-8")
        # What it writes under build/ is output, not an input.
        read = [
            name
            for name in re.findall(r'ROOT / "([^"]+)"', recipe)
            if not name.startswith("build/")
        ]
        self.assertIn("dist/windows/toolchain.json", read)
        for name in read:
            self.assertTrue(
                any(
                    name == item or name.startswith(item + "/")
                    for item in ci_windows.TOOLCHAIN_INPUTS
                ),
                name,
            )
        for arch in ("x86_64", "aarch64"):
            self.assertRegex(
                ci_windows.toolchain_tag(arch), rf"^ghcr\.io/.+:windows-{arch}-[0-9a-f]{{16}}$"
            )
            packages = toolchain.packages(arch)
            self.assertIn("flex", packages)
            self.assertIn("bison", packages)
            self.assertFalse(any("{" in name for name in packages))

    def test_a_windows_checkout_names_the_same_toolchain(self):
        """Git for Windows sets core.autocrlf, which would change the hashed files."""
        import ci_windows

        exact = [
            line.split()[0]
            for line in (ROOT / ".gitattributes").read_text(encoding="utf-8").splitlines()
            if line.endswith(" -text")
        ]
        self.assertTrue(exact)
        inputs = (*ci_windows.TOOLCHAIN_INPUTS, ".gitattributes", *exact)
        with tempfile.TemporaryDirectory() as folder:
            origin, windows = Path(folder, "origin"), Path(folder, "windows")
            for name in ci_windows.tracked_files():
                if any(name == item or name.startswith(item + "/") for item in inputs):
                    (origin / name).parent.mkdir(parents=True, exist_ok=True)
                    shutil.copyfile(ROOT / name, origin / name)
            identity = ["-c", "user.name=Test", "-c", "user.email=test@example.invalid"]
            identity += ["-c", "commit.gpgsign=false"]
            for command in (
                ["init", "--quiet", str(origin)],
                ["-C", str(origin), "add", "."],
                ["-C", str(origin), *identity, "commit", "--quiet", "-m", "Inputs"],
                ["clone", "--quiet", "-c", "core.autocrlf=true", str(origin), str(windows)],
            ):
                subprocess.run(["git", *command], check=True)
            for arch in ("x86_64", "aarch64"):
                self.assertEqual(
                    ci_windows.toolchain_tag(arch, windows), ci_windows.toolchain_tag(arch)
                )
            for name in exact:
                self.assertEqual((windows / name).read_bytes(), (ROOT / name).read_bytes(), name)

    def test_downloads_are_pinned(self):
        lock = json.loads((ROOT / "dist/windows/toolchain.json").read_text(encoding="utf-8"))
        pinned = [lock["msys2"], *(system["python"] for system in lock["systems"].values())]
        for item in pinned:
            self.assertRegex(item["sha256"], r"^[0-9a-f]{64}$")
            self.assertTrue(item["url"].startswith("https://"))
        oras = json.loads((ROOT / "dist/tools.json").read_text(encoding="utf-8"))["oras"]
        for asset in oras["assets"]:
            self.assertRegex(asset["sha256"], r"^[0-9a-f]{64}$")

    def test_vm_jobs_carry_only_files_a_commit_would_hold(self):
        sys.path.insert(0, str(ROOT / "tools"))
        import ci_windows

        files = ci_windows.tracked_files()
        self.assertIn("tools/ci.py", files)
        self.assertFalse(any(name.startswith("build/") for name in files))


class ImageInputs(unittest.TestCase):
    def test_the_image_copies_only_files_its_tag_covers(self):
        copied = []
        for line in DOCKERFILE.splitlines():
            match = re.match(r"COPY (?:--\S+ )*(.+) \S+$", line.strip().rstrip("\\").strip())
            if match:
                copied += match.group(1).split()
        joined = "\n".join(DOCKERFILE.splitlines())
        for continuation in re.findall(r"COPY ([^\n]*\\\n[^\n]*)", joined):
            copied += continuation.replace("\\\n", " ").split()[:-1]
        sources = {item for item in copied if "/" in item and not item.startswith("/")}
        self.assertTrue(sources)
        covered = set(ci.IMAGE_INPUTS)
        for source in sources:
            self.assertTrue(
                any(source == name or source.startswith(name + "/") for name in covered), source
            )

    def test_the_builder_receives_exactly_the_hashed_files(self):
        ignore = (ROOT / "dist/ci/Dockerfile.dockerignore").read_text(encoding="utf-8")
        allowed = {line[1:] for line in ignore.splitlines() if line.startswith("!")}
        # The Dockerfile and its ignore file are read by the builder without being sent.
        self.assertEqual(
            allowed,
            set(ci.IMAGE_INPUTS) - {"dist/ci/Dockerfile", "dist/ci/Dockerfile.dockerignore"},
        )

    def test_base_image_and_downloads_are_pinned_by_digest(self):
        base = re.search(r"ARG UBUNTU=(\S+)", DOCKERFILE).group(1)
        self.assertRegex(base, r"@sha256:[0-9a-f]{64}$")
        for line in DOCKERFILE.splitlines():
            if line.startswith("ADD "):
                self.assertRegex(line, r"--checksum=sha256:[0-9a-f]{64}", line)
        self.assertRegex(DOCKERFILE, r"APT_SNAPSHOT=\d{8}T\d{6}Z")
        self.assertIn("Pin-Priority: 1001", DOCKERFILE)

    def test_tag_changes_with_any_input_and_ignores_caches(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for name in ci.IMAGE_INPUTS:
                source = ROOT / name
                target = root / name
                if source.is_dir():
                    shutil.copytree(source, target, ignore=shutil.ignore_patterns("__pycache__"))
                else:
                    target.parent.mkdir(parents=True, exist_ok=True)
                    shutil.copy2(source, target)
            self.assertEqual(ci.image_hash(root), ci.image_hash(ROOT))
            (root / "dist/patches/__pycache__").mkdir()
            (root / "dist/patches/__pycache__/x.pyc").write_bytes(b"cache")
            self.assertEqual(ci.image_hash(root), ci.image_hash(ROOT))
            (root / "dist/patches/new.patch").write_text("change", encoding="utf-8")
            self.assertNotEqual(ci.image_hash(root), ci.image_hash(ROOT))
        self.assertRegex(ci.image_tag("x86_64"), r"^ghcr\.io/.+:linux-x86_64-[0-9a-f]{16}$")


class Docker:
    """Docker with one local image, like its containerd store: a local build has a digest too."""

    def __init__(self, local=None, published=None, online=True):
        self.local, self.published, self.online = local, published, online
        self.pulls = self.pushes = 0

    def __call__(self, command, **_):
        result = subprocess.CompletedProcess(command, 0, "", "")
        if command[1:3] == ["image", "inspect"]:
            result.returncode = int(self.local is None)
            result.stdout = f'["{ci.REGISTRY}@sha256:{self.local}"] sha256:{self.local}\n'
        elif command[1] == "pull":
            self.pulls += 1
            result.returncode = int(not (self.online and self.published))
            self.local = self.local if result.returncode else self.published
        elif command[1:3] == ["manifest", "inspect"]:
            result.returncode = int(not (self.online and self.published))
        elif command[1] == "push":
            self.pushes += 1
            self.published = self.local
        else:
            raise AssertionError(command)
        return result


class ConfirmedImage(unittest.TestCase):
    def setUp(self):
        folder = tempfile.TemporaryDirectory()
        self.addCleanup(folder.cleanup)
        for change in (
            patch.object(ci, "ROOT", Path(folder.name)),
            patch.object(ci, "image_tag", return_value=ci.REGISTRY + ":tag"),
            patch("builtins.print"),
        ):
            change.start()
            self.addCleanup(change.stop)

    def ensure(self, docker, **options):
        def build(tag, arch, root):
            docker.local = "built"

        with (
            patch.object(ci, "quiet", docker),
            patch.object(ci.subprocess, "run", docker),
            patch.object(ci, "build_image", side_effect=build) as builder,
        ):
            tag = ci.ensure_image("x86_64", Path("/source"), **options)
            return ci.image_identity(tag), builder.call_count

    def test_a_pulled_image_is_used_without_the_registry_until_asked(self):
        docker = Docker(published="a")
        self.assertEqual(self.ensure(docker), ("sha256:a", 0))
        docker.online = False
        self.assertEqual(self.ensure(docker), ("sha256:a", 0))
        self.assertEqual(docker.pulls, 1)
        docker.online, docker.published = True, "b"
        self.assertEqual(self.ensure(docker, refresh=True), ("sha256:b", 0))
        self.assertEqual(docker.pulls, 2)

    def test_a_local_build_keeps_looking_for_the_published_image(self):
        """Its registry digest must not make it pass for the published one."""
        docker = Docker()
        self.assertEqual(self.ensure(docker), ("local:sha256:built", 1))
        self.assertEqual(self.ensure(docker), ("local:sha256:built", 0))
        self.assertEqual(docker.pulls, 2)
        docker.published = "a"
        self.assertEqual(self.ensure(docker), ("sha256:a", 0))

    def test_an_image_replaced_after_it_was_confirmed_is_pulled_again(self):
        docker = Docker(published="a")
        self.ensure(docker)
        docker.local = "rebuilt"
        with (
            patch.object(ci, "quiet", docker),
            patch.object(ci.subprocess, "run", docker),
        ):
            self.assertEqual(ci.image_identity(ci.REGISTRY + ":tag"), "local:sha256:rebuilt")
        self.assertEqual(self.ensure(docker), ("sha256:a", 0))
        self.assertEqual(docker.pulls, 2)

    def test_a_removed_image_is_pulled_and_a_damaged_record_is_ignored(self):
        docker = Docker(published="a")
        self.ensure(docker)
        docker.local = None
        self.assertEqual(self.ensure(docker), ("sha256:a", 0))
        (ci.ROOT / ci.CONFIRMED).write_text("{")
        self.assertEqual(self.ensure(docker), ("sha256:a", 0))
        self.assertEqual(docker.pulls, 3)

    def test_an_unconfirmed_image_is_used_without_the_registry_but_not_as_published(self):
        docker = Docker(local="a", published="a", online=False)
        self.assertEqual(self.ensure(docker), ("local:sha256:a", 0))

    def test_a_pushed_image_is_confirmed(self):
        docker = Docker(local="built")
        with (
            patch.object(ci, "quiet", docker),
            patch.object(ci.subprocess, "run", docker),
        ):
            ci.publish_image("x86_64", Path("/source"))
        self.assertEqual(self.ensure(docker), ("sha256:built", 0))
        self.assertEqual((docker.pushes, docker.pulls), (1, 0))


class ContainerCommand(unittest.TestCase):
    def command(self, **options):
        with patch.object(ci, "git_common_mount", return_value=[]):
            return ci.container_command(
                "linux-release",
                "test",
                "image:tag",
                Path("/checkout"),
                arch="x86_64",
                environment={"GITHUB_ACTIONS": "true", "GH_TOKEN": "secret", "HOME": "/home/x"},
                **options,
            )

    def test_jobs_get_a_runners_limits_and_the_shared_environment(self):
        command = self.command(slot=1)
        joined = " ".join(command)
        with patch.object(ci.os, "cpu_count", return_value=24):
            self.assertEqual(ci.cpu_set(1), "4-7")
        self.assertIn("--memory 16g", joined)
        self.assertTrue("--cpuset-cpus" in command or "--cpus" in command)
        for key, value in ci.ENVIRONMENT.items():
            self.assertIn(f"{key}={value}", command)
        self.assertIn("GITHUB_ACTIONS=true", command)
        self.assertIn("/checkout:/workspace", command)
        self.assertEqual(
            command[command.index("image:tag") + 1 :][:4],
            ["python", "tools/ci.py", "inside", "linux-release"],
        )

    def test_credentials_and_host_paths_stay_out_of_the_container(self):
        joined = " ".join(self.command())
        self.assertNotIn("secret", joined)
        self.assertNotIn("/home/x", joined)

    def test_fast_mode_removes_only_the_limits(self):
        fast = self.command(fast=True)
        self.assertNotIn("--memory", fast)
        self.assertNotIn("--cpuset-cpus", fast)
        self.assertIn("--fast", fast)

    def test_cpu_sets_never_overlap_while_jobs_run_together(self):
        with patch.object(ci.os, "cpu_count", return_value=24):
            sets = [ci.cpu_set(slot) for slot in range(len(ci.JOBS))]
        self.assertEqual(len(set(sets)), len(sets))
        with patch.object(ci.os, "cpu_count", return_value=4):
            self.assertEqual(ci.cpu_set(3), "0-3")
        with patch.object(ci.os, "cpu_count", return_value=2):
            self.assertIsNone(ci.cpu_set(0))

    def test_only_the_first_part_repeats_the_sensitive_scenarios(self):
        self.assertTrue(ci.first_part([]))
        self.assertTrue(ci.first_part(["--case", "x"]))
        self.assertTrue(ci.first_part(["--shard", "1/2"]))
        self.assertTrue(ci.first_part(["--shard=1/6"]))
        self.assertFalse(ci.first_part(["--shard", "2/2"]))
        self.assertFalse(ci.first_part(["--suite", "unit", "--shard=6/6"]))

    def test_a_coverage_run_starts_from_no_counts(self):
        """A build tree kept between runs would add each run's counts to the last one's."""
        with tempfile.TemporaryDirectory() as directory:
            tree = Path(directory) / "coverage"
            objects = tree / "CMakeFiles/papo.dir/src"
            objects.mkdir(parents=True)
            for name in ("main.c.gcda", "main.c.gcno", "main.c.o"):
                (objects / name).write_bytes(b"x")
            (tree / "top.gcda").write_bytes(b"x")
            ci.zero_counters(tree)
            kept = sorted(path.name for path in tree.rglob("*") if path.is_file())
            self.assertEqual(kept, ["main.c.gcno", "main.c.o"])
            # A tree that was never built has nothing to zero.
            ci.zero_counters(Path(directory) / "absent")

    @unittest.skipUnless(shutil.which("git"), "git is required")
    def test_worktree_objects_are_mounted_read_only(self):
        with tempfile.TemporaryDirectory() as directory:
            main = Path(directory) / "main"
            subprocess.run(["git", "init", "--quiet", str(main)], check=True)
            env = dict(os.environ, GIT_AUTHOR_NAME="t", GIT_AUTHOR_EMAIL="t@example.invalid")
            env.update(GIT_COMMITTER_NAME="t", GIT_COMMITTER_EMAIL="t@example.invalid")
            subprocess.run(
                ["git", "-C", str(main), "commit", "--quiet", "--allow-empty", "-m", "x"],
                check=True,
                env=env,
            )
            tree = Path(directory) / "tree"
            subprocess.run(
                ["git", "-C", str(main), "worktree", "add", "--quiet", str(tree)], check=True
            )
            mount = ci.git_common_mount(tree)
            self.assertEqual(mount[0], "--volume")
            self.assertTrue(mount[1].endswith(":ro"))
            self.assertEqual(ci.git_common_mount(main), [])


if __name__ == "__main__":
    unittest.main()
