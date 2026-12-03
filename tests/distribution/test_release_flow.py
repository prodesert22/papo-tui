"""Exercise the release workflow's real identity script against local Git remotes."""

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

from ruamel.yaml import YAML

ROOT = Path(__file__).resolve().parents[2]
yaml = YAML(typ="safe")
yaml.version = (1, 2)
WORKFLOW = yaml.load((ROOT / ".github/workflows/release.yml").read_text(encoding="utf-8"))
IDENTITY = WORKFLOW["jobs"]["identity"]["steps"][-1]["run"]
sys.path.insert(0, str(ROOT / "dist"))
import release  # noqa: E402


class ReleaseFlow(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="papo-release-test-")
        self.addCleanup(self.temporary.cleanup)
        self.folder = Path(self.temporary.name)
        self.source, self.remote = self.folder / "checkout", self.folder / "remote.git"
        subprocess.run(["git", "init", "--bare", str(self.remote)], check=True, capture_output=True)
        subprocess.run(
            ["git", "init", "-b", "main", str(self.source)], check=True, capture_output=True
        )
        for key, value in (
            ("user.name", "Synthetic release test"),
            ("user.email", "fixture@example.invalid"),
            ("commit.gpgSign", "false"),
            ("tag.gpgSign", "false"),
        ):
            self.git("config", key, value)
        (self.source / "dist").mkdir()
        for name in ("release.py", "bootstrap.py", "checksums.py"):
            shutil.copy2(ROOT / "dist" / name, self.source / "dist" / name)
        (self.source / "releases").mkdir()
        self.write_version("0.3.0")
        self.commit("Initial version")
        self.git("remote", "add", "origin", str(self.remote))
        self.git("push", "-u", "origin", "main")
        self.output = self.folder / "outputs"
        # A stand-in for gh: the signature GitHub verified for a tag, and the release's state.
        fake_bin = self.folder / "bin"
        fake_bin.mkdir()
        gh = fake_bin / "gh"
        gh.write_text(
            "#!/bin/sh\n"
            'if [ "$1" = api ]; then printf "%s\\n" "$FAKE_TAG_VERIFIED"; exit 0; fi\n'
            '[ "$FAKE_RELEASE_STATE" != missing ] || exit 1\n'
            'printf "%s\\n" "$FAKE_RELEASE_STATE"\n'
        )
        gh.chmod(0o755)
        self.env = dict(
            os.environ,
            PATH=str(fake_bin) + os.pathsep + os.environ["PATH"],
            GITHUB_REPOSITORY="example/papo-tui",
        )

    def git(self, *args):
        return subprocess.check_output(
            ["git", *args], cwd=self.source, text=True, stderr=subprocess.PIPE
        ).strip()

    def write_version(self, version, label=""):
        (self.source / "CMakeLists.txt").write_text(
            f"project(papo_tui VERSION {version} LANGUAGES C)\n"
            f'set(PAPO_VERSION_PRERELEASE "{label}")\n'
        )
        full = version + ("-" + label if label else "")
        if not label:
            (self.source / "CHANGELOG.md").write_text(f"## [{version}]\n")
        (self.source / "releases" / f"v{full}.md").write_text(f"# Version {full}\n")

    def commit(self, title):
        self.git("add", ".")
        self.git("commit", "-m", title)

    def merged(self, version="0.3.1", label=""):
        """A version prepared on dev and merged into main, as a pull request does."""
        self.git("switch", "-c", "dev")
        self.write_version(version, label)
        self.commit(f"Release {version}: Prepare the release")
        self.git("switch", "main")
        self.git("merge", "--no-ff", "dev", "-m", "Merge pull request from dev")
        self.git("push", "origin", "main", "dev")
        return self.git("rev-parse", "HEAD")

    def tag(self, name, *, annotated=True, at="HEAD"):
        if annotated:
            self.git("tag", "--annotate", name, at, "--message", name)
        else:
            self.git("tag", name, at)
        self.git("push", "origin", "refs/tags/" + name)

    def identity(self, *, event="push", ref, state="missing", verified="true"):
        self.output.unlink(missing_ok=True)
        if ref.startswith("refs/tags/"):
            self.git("checkout", "--quiet", "--detach", ref)
        result = subprocess.run(
            ["bash", "-e", "-o", "pipefail", "-c", IDENTITY],
            cwd=self.source,
            env=dict(
                self.env,
                RELEASE_EVENT=event,
                RELEASE_REF=ref,
                RELEASE_SHA=self.git("rev-parse", "HEAD"),
                FAKE_RELEASE_STATE=state,
                FAKE_TAG_VERIFIED=verified,
                GITHUB_OUTPUT=str(self.output),
            ),
            capture_output=True,
            text=True,
        )
        output = (
            dict(
                line.split("=", 1) for line in self.output.read_text(encoding="utf-8").splitlines()
            )
            if self.output.exists()
            else {}
        )
        return result, output

    def remote_tags(self):
        return self.git("ls-remote", "--tags", "origin")

    def test_only_tags_and_manual_rehearsals_start_the_workflow(self):
        """A merge into main no longer releases anything: the maintainer pushes a signed tag."""
        self.assertEqual(WORKFLOW["on"], {"push": {"tags": ["v*.*.*"]}, "workflow_dispatch": None})

    def test_signed_final_tag_on_main_releases_its_version(self):
        commit = self.merged()
        self.tag("v0.3.1")
        for state in ("missing", "true"):
            with self.subTest(state=state):
                result, output = self.identity(ref="refs/tags/v0.3.1", state=state)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual(
                    output,
                    {
                        "ref": "v0.3.1",
                        "tag": "v0.3.1",
                        "version": "0.3.1",
                        "prerelease": "false",
                        "publish": "true",
                    },
                )
                self.assertEqual(self.git("rev-parse", "v0.3.1^{commit}"), commit)

    def test_tags_without_a_verified_signature_release_nothing(self):
        self.merged()
        self.tag("v0.3.1", annotated=False)
        result, output = self.identity(ref="refs/tags/v0.3.1")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("must be annotated and signed", result.stdout)
        self.assertEqual(output, {})
        self.git("tag", "-d", "v0.3.1")
        self.git("push", "origin", ":refs/tags/v0.3.1")
        self.tag("v0.3.1")
        result, output = self.identity(ref="refs/tags/v0.3.1", verified="false")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("no verified signature", result.stdout)
        self.assertEqual(output, {})

    def test_final_tag_outside_main_releases_nothing(self):
        self.git("switch", "-c", "dev")
        self.write_version("0.3.1")
        self.commit("Release 0.3.1: Prepare an unmerged release")
        self.git("push", "origin", "dev")
        self.tag("v0.3.1")
        result, output = self.identity(ref="refs/tags/v0.3.1")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("merge-base", result.stderr)
        self.assertEqual(output, {})

    def test_tag_must_match_the_version_and_its_notes(self):
        merged = self.merged()
        for tag, emptied, reason in (
            ("v0.3.2", None, "Tag differs from the CMake version"),
            ("v0.3.1", "releases/v0.3.1.md", "Missing full release notes"),
            ("v0.3.1", "CHANGELOG.md", "Missing changelog entry"),
        ):
            with self.subTest(tag=tag, emptied=emptied):
                self.git("checkout", "--quiet", "main")
                self.git("reset", "--quiet", "--hard", merged)
                if emptied == "releases/v0.3.1.md":
                    (self.source / emptied).unlink()
                elif emptied:
                    (self.source / emptied).write_text("")
                if emptied:
                    self.commit("Break the release metadata")
                self.git("push", "--force", "origin", "main")
                self.tag(tag)
                result, output = self.identity(ref="refs/tags/" + tag)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn(reason, result.stderr)
                self.assertEqual(output, {})
                self.git("tag", "-d", tag)
                self.git("push", "origin", ":refs/tags/" + tag)

    def test_prerelease_tag_releases_from_any_branch(self):
        self.git("switch", "-c", "dev")
        self.write_version("0.4.0", "beta.1")
        self.commit("Prepare 0.4.0-beta.1")
        self.git("push", "origin", "dev")
        self.tag("v0.4.0-beta.1")
        result, output = self.identity(ref="refs/tags/v0.4.0-beta.1")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(output["version"], "0.4.0-beta.1")
        self.assertEqual(output["prerelease"], "true")
        self.assertEqual(output["publish"], "true")

    def test_published_release_is_never_replaced(self):
        self.merged()
        self.tag("v0.3.1")
        result, output = self.identity(ref="refs/tags/v0.3.1", state="false")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Refusing to replace a published release", result.stdout)
        self.assertEqual(output, {})

    def test_rehearsal_checks_the_branch_without_a_tag_or_a_release(self):
        self.git("switch", "-c", "dev")
        self.write_version("0.3.1")
        self.commit("Release 0.3.1: Prepare the release")
        before = self.remote_tags()
        result, output = self.identity(event="workflow_dispatch", ref="refs/heads/dev")
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertEqual(
            output,
            {
                "ref": self.git("rev-parse", "HEAD"),
                "tag": "",
                "version": "0.3.1",
                "prerelease": "false",
                "publish": "false",
            },
        )
        self.assertEqual(self.remote_tags(), before)
        (self.source / "releases/v0.3.1.md").unlink()
        result, output = self.identity(event="workflow_dispatch", ref="refs/heads/dev")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("Missing full release notes", result.stderr)
        self.assertEqual(output, {})

    def test_other_events_release_nothing(self):
        self.merged()
        for event, ref in (
            ("push", "refs/heads/main"),
            ("pull_request", "refs/pull/2/merge"),
            ("schedule", "refs/heads/main"),
        ):
            with self.subTest(event=event, ref=ref):
                result, output = self.identity(event=event, ref=ref)
                self.assertNotEqual(result.returncode, 0)
                self.assertIn("Not a release", result.stdout)
                self.assertEqual(output, {})
        self.assertEqual(self.remote_tags(), "")

    def test_workflow_stops_at_a_draft_and_never_tags(self):
        """Packages are signed by the maintainer before the draft is published."""
        jobs = WORKFLOW["jobs"]
        self.assertEqual(jobs["checks"]["with"]["version"], "${{ needs.identity.outputs.version }}")
        self.assertEqual(jobs["draft"]["if"], "needs.identity.outputs.publish == 'true'")
        commands = "\n".join(
            str(step.get("run", "")) for job in jobs.values() for step in job.get("steps", [])
        )
        self.assertNotIn("git tag", commands)
        self.assertNotIn("git push", commands)
        self.assertNotIn("--draft=false", commands)
        self.assertNotIn("--latest", commands)
        self.assertIn("--draft=true", commands)

    def test_notes_link_other_notes_at_the_tag(self):
        text = release.notes("v1.0.1", "example/papo-tui")
        self.assertIn("](https://github.com/example/papo-tui/blob/v1.0.1/releases/v1.0.0.md)", text)
        self.assertIn("](#verifying-the-downloads)", text)
        self.assertNotIn("](v1.0.0.md)", text)

    def test_dependency_sources_are_never_release_assets(self):
        names = release.assets("1.0.2")
        self.assertFalse([name for name in names if name.endswith("sources.tar.gz")])
        self.assertIn("papo-tui-1.0.2-source.tar.gz", names)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            for name in names:
                (root / name).write_bytes(name.encode())
            release.check_assets(root, "1.0.2")
            extra = root / "papo-tui-1.0.2-debian-x86_64-dependency-sources.tar.gz"
            extra.write_bytes(b"sources")
            with self.assertRaises(ValueError):
                release.check_assets(root, "1.0.2")


if __name__ == "__main__":
    unittest.main()
