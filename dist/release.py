#!/usr/bin/env python3
"""Validate release identity and assembled assets before publishing."""

import argparse
import os
from pathlib import Path
import re
import subprocess
from checksums import MANIFEST, write_manifest

ROOT = Path(__file__).resolve().parents[1]
SEMVER = re.compile(r"v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\Z")
# Pre-releases add a SemVer label: v0.6.0-beta.1. They are published from their
# tag, never from main, and order before the final version.
PRERELEASE = re.compile(
    r"v(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)-(alpha|beta|rc)\.([1-9][0-9]*)\Z"
)
STAGES = {"alpha": 0, "beta": 1, "rc": 2}


def git(*arguments):
    return subprocess.check_output(["git", *arguments], cwd=ROOT, text=True).strip()


def project_version(ref=None):
    text = git("show", f"{ref}:CMakeLists.txt") if ref else (ROOT / "CMakeLists.txt").read_text()
    match = re.search(r"project\(\s*papo_tui\s+VERSION\s+([^\s)]+)", text)
    if not match or not SEMVER.fullmatch("v" + match[1]):
        raise ValueError("CMake must declare a stable SemVer version")
    label = re.search(r'set\(\s*PAPO_VERSION_PRERELEASE\s+"([^"]*)"\s*\)', text)
    if not label or not label[1]:
        return match[1]
    version = match[1] + "-" + label[1]
    if not PRERELEASE.fullmatch("v" + version):
        raise ValueError("The pre-release label must be alpha.N, beta.N or rc.N")
    return version


def prerelease(version):
    return "-" in version


def precedence(version):
    """SemVer order: 0.6.0-alpha.1 < 0.6.0-beta.1 < 0.6.0-rc.1 < 0.6.0."""
    release, _, label = version.partition("-")
    numbers = tuple(map(int, release.split(".")))
    if not label:
        return numbers, (3, 0)
    stage, number = label.split(".")
    return numbers, (STAGES[stage], int(number))


def validate_tag(tag):
    if not SEMVER.fullmatch(tag) and not PRERELEASE.fullmatch(tag):
        raise ValueError("Use a SemVer tag: vMAJOR.MINOR.PATCH or vMAJOR.MINOR.PATCH-beta.N")
    version = tag[1:]
    if project_version() != version:
        raise ValueError("Tag differs from the CMake version")
    # The changelog lists final releases; a pre-release has its own notes.
    if not prerelease(version) and f"## [{version}]" not in (ROOT / "CHANGELOG.md").read_text():
        raise ValueError("Missing changelog entry")
    if not (ROOT / "releases" / f"{tag}.md").is_file():
        raise ValueError("Missing full release notes")
    return version


def version_change(base):
    """The version a change sets, checked as its tag would be, or None when it keeps the version."""
    previous, current = project_version(base), project_version()
    if previous == current:
        return None
    if precedence(current) <= precedence(previous):
        raise ValueError("The release version must increase")
    return validate_tag("v" + current)


def require_main():
    subprocess.run(
        ["git", "merge-base", "--is-ancestor", "HEAD", "refs/remotes/origin/main"],
        cwd=ROOT,
        check=True,
    )


def notes(tag, repository):
    """The release notes, with their links to other notes made absolute at the tag, as a release
    page needs them."""
    text = (ROOT / "releases" / f"{tag}.md").read_text(encoding="utf-8")
    base = f"https://github.com/{repository}/blob/{tag}/releases/"
    link = re.compile(r"\]\((v[0-9][^)#\s]*\.md)(#[^)\s]*)?\)")
    return link.sub(lambda match: f"]({base}{match[1]}{match[2] or ''})", text)


def assets(version):
    """The files a release publishes. The sources of the dependencies stay in the workflow's
    artifacts: they are never release assets."""
    names = {f"papo-tui-{version}-source.tar.gz", f"papo-tui-{version}-macos-aarch64.dmg"}
    for arch in ("x86_64", "aarch64"):
        for flavor, extension in (("ubuntu", "deb"), ("debian", "deb"), ("fedora", "rpm")):
            names.add(f"papo-tui-{version}-{flavor}-{arch}.{extension}")
        names.update(
            (
                f"papo-tui-{version}-arch-{arch}.pkg.tar.zst",
                f"PapoTUI-{version}-linux-{arch}.AppImage",
                f"papo-tui-{version}-linux-{arch}.tar.gz",
                f"papo-tui-{version}-flatpak-{arch}.flatpak",
                f"papo-tui-{version}-windows-{arch}.zip",
                f"papo-tui-{version}-windows-{arch}-setup.exe",
            )
        )
    return names


def check_assets(directory, version):
    expected = assets(version)
    actual = {p.name for p in directory.iterdir() if p.is_file() and p.name != MANIFEST}
    if expected != actual:
        raise ValueError(
            f"Assets differ: missing={sorted(expected - actual)}, extra={sorted(actual - expected)}"
        )
    for name in sorted(expected):
        path = directory / name
        if path.stat().st_size == 0:
            raise ValueError(f"Empty artifact: {name}")
    write_manifest(directory)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("tag", nargs="?")
    parser.add_argument("--assets", type=Path)
    parser.add_argument("--notes", type=Path, help="write the release page's notes here")
    parser.add_argument("--require-head", action="store_true")
    parser.add_argument("--require-main", action="store_true")
    parser.add_argument("--project-version", action="store_true", help="print the CMake version")
    parser.add_argument("--changed-since", help="print the new version, or nothing if unchanged")
    args = parser.parse_args()
    if args.changed_since:
        if args.tag or args.assets or args.notes or args.require_head or args.require_main:
            parser.error("--changed-since cannot be combined with tag operations")
        version = version_change(args.changed_since)
        if version:
            print(version)
        return
    if args.project_version:
        if args.tag or args.assets or args.notes or args.require_head or args.require_main:
            parser.error("--project-version cannot be combined with tag operations")
        print(project_version())
        return
    if not args.tag:
        parser.error("Provide a tag, --project-version or --changed-since")
    version = validate_tag(args.tag)
    if args.require_main:
        require_main()
    if args.require_head:
        head = git("rev-parse", "HEAD")
        # ^0 names the tag's commit like ^{commit}, without the braces that the MSYS2 git of
        # the Windows toolchain expands as a glob before reading them.
        target = git("rev-parse", "refs/tags/" + args.tag + "^0")
        if head != target:
            raise ValueError("Checkout differs from the requested tag")
    if args.assets:
        check_assets(args.assets, version)
    if args.notes:
        repository = os.environ.get("GITHUB_REPOSITORY", "prodesert22/papo-tui")
        args.notes.write_text(notes(args.tag, repository), encoding="utf-8")
    print(version)


if __name__ == "__main__":
    main()
