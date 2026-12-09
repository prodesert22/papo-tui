#!/usr/bin/env python3
"""Make the disk image of a macOS build: Papo TUI.app with its libraries, ad hoc signed.

CI makes one for every run, named -test, to try a branch on a Mac; with --release it is the
release asset, papo-tui-<version>-macos-aarch64.dmg. It is not notarized by Apple, so macOS asks
before opening it the first time, and it carries no update channel.

The tree that `cmake --install` writes keeps its Linux layout inside the bundle, under
Contents/Resources/papo-tui, so the program finds its media helper, modules, voice plugins and data
exactly as an unpacked Linux archive does. Every library outside macOS itself (the private prefix
and Homebrew) is copied to lib/papo-tui and every reference to it is rewritten relative to the file
that holds it, so the copy runs on a Mac without Homebrew. Double-clicking the app opens the
program in the default terminal.
"""

import argparse
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
APP_ID = "io.github.prodesert22.PapoTUI"
APP_NAME = "Papo TUI"
TREE = Path("Contents/Resources/papo-tui")
LIBRARIES = Path("lib/papo-tui")
# The dyld shared cache serves these; they have no file to copy.
SYSTEM = ("/usr/lib/", "/System/")
# 64-bit Mach-O (either byte order) and universal binaries.
MACHO = {b"\xcf\xfa\xed\xfe", b"\xfe\xed\xfa\xcf", b"\xca\xfe\xba\xbe", b"\xbe\xba\xfe\xca"}
# The same plugins as the Linux bundle (cmake/Packaging.cmake), with Core Audio for devices and
# applemedia, whose avfvideosrc captures the displays for sharing the screen.
VOICE_PLUGINS = (
    "coreelements",
    "audioconvert",
    "audioresample",
    "audiomixer",
    "volume",
    "opus",
    "level",
    "rtp",
    "rtpmanager",
    "dtls",
    "srtp",
    "sctp",
    "webrtc",
    "nice",
    "autodetect",
    "webrtcdsp",
    "app",
    "videoconvertscale",
    "videorate",
    "vpx",
    "openh264",
    "videoparsersbad",
    "osxaudio",
    "applemedia",
)
LAUNCHER = r"""#!/bin/sh
# Finder starts an app without a terminal, which a terminal program needs. Open the program in the
# terminal that macOS uses for command-line programs (Terminal unless another one was chosen).
program="$(cd "$(dirname "$0")/../Resources/papo-tui/bin" && pwd -P)/papo-tui"
link=/usr/local/bin/papo-tui

# Once per location of the app, offer the papo-tui command for terminals. Installing it in
# /usr/local/bin, which is on PATH, needs an administrator password, asked by macOS itself.
offered="$HOME/Library/Application Support/papo-tui/command-offered"
if [ "$(readlink "$link" 2>/dev/null)" != "$program" ] &&
    [ "$(cat "$offered" 2>/dev/null)" != "$program" ]; then
    mkdir -p "$(dirname "$offered")" && printf '%s' "$program" > "$offered"
    case "$(defaults read -g AppleLocale 2>/dev/null)" in
    pt*)
        question="Instalar o comando papo-tui, para abrir o Papo TUI digitando papo-tui no terminal? O macOS pedirá a senha de administrador."
        later="Agora não" install="Instalar" ;;
    *)
        question="Install the papo-tui command, to start Papo TUI by typing papo-tui in a terminal? macOS will ask for an administrator password."
        later="Not now" install="Install" ;;
    esac
    answer="$(/usr/bin/osascript - "$question" "$later" "$install" 2>/dev/null <<'EOF'
on run argv
    display dialog (item 1 of argv) buttons {item 2 of argv, item 3 of argv} default button 2 with title "Papo TUI"
    return button returned of result
end run
EOF
)"
    if [ "$answer" = "$install" ]; then
        /usr/bin/osascript - "$program" "$link" >/dev/null 2>&1 <<'EOF'
on run argv
    do shell script "mkdir -p /usr/local/bin && ln -sf " & quoted form of (item 1 of argv) & " " & quoted form of (item 2 of argv) with administrator privileges
end run
EOF
    fi
fi

/usr/bin/open "$program" || exec /usr/bin/open -a Terminal "$program"
"""
README = """Papo TUI for macOS (Apple Silicon){kind}
=================================================

1. Drag "Papo TUI" to Applications.
2. This build is not notarized by Apple. Before the first start, run this once in Terminal:

       xattr -dr com.apple.quarantine "/Applications/Papo TUI.app"

   (Or open it, then allow it in System Settings > Privacy & Security > "Open Anyway".)
3. Double-click "Papo TUI": it opens in your terminal.
4. The first time it opens, the app offers to install the `papo-tui` command for terminals
   (macOS asks for an administrator password). If you said no, do it by hand and open a new
   terminal window:

       sudo mkdir -p /usr/local/bin
       sudo ln -sf "/Applications/Papo TUI.app/Contents/Resources/papo-tui/bin/papo-tui" \
           /usr/local/bin/papo-tui

Notifications appear in Notification Center under "Papo TUI": allow them when macOS asks.
Voice calls ask for the Microphone, and sharing the screen or its sound for Screen Recording,
for your terminal application: allow them in System Settings > Privacy & Security, then reopen
the terminal. Sessions are kept in the login keychain. Images use terminal graphics in kitty,
Ghostty, WezTerm and iTerm2, and colored characters in Terminal. To update, download the new
disk image and drag the app over the old one.

---

Papo TUI para macOS (Apple Silicon){kind_pt}: arraste "Papo TUI" para Aplicativos e, antes
de abrir pela primeira vez, rode no Terminal:
    xattr -dr com.apple.quarantine "/Applications/Papo TUI.app"
Na primeira abertura, o app oferece instalar o comando papo-tui para o terminal.
"""


def run(*args, **kwargs):
    print("+", *map(str, args), flush=True)
    subprocess.run(list(map(str, args)), check=True, **kwargs)


def output(*args):
    return subprocess.run(list(map(str, args)), check=True, capture_output=True, text=True).stdout


def is_macho(path):
    if path.is_symlink() or not path.is_file():
        return False
    with path.open("rb") as stream:
        return stream.read(4) in MACHO


def install_names(path):
    """What path loads, as written in it (otool -L), without the library's own name."""
    own = output("otool", "-D", path).splitlines()[1:]
    own = own[0].strip() if own else None
    names = []
    for line in output("otool", "-L", path).splitlines()[1:]:
        line = line.strip()
        if not line or line.endswith(":"):
            continue
        name = line.split(" (compatibility version")[0]
        if name != own and name not in names:
            names.append(name)
    return names


def rpaths(path):
    text = output("otool", "-l", path)
    return re.findall(r"cmd LC_RPATH\n\s+cmdsize \d+\n\s+path (.+?) \(offset \d+\)", text)


def resolve(name, origin, search):
    """The file that name refers to, seen from origin, the file's own (unbundled) location."""
    here = origin.parent
    if name.startswith("@loader_path/") or name.startswith("@executable_path/"):
        candidates = [here / name.split("/", 1)[1]]
    elif name.startswith("@rpath/"):
        rest = name.split("/", 1)[1]
        candidates = [
            Path(entry.replace("@loader_path", str(here)).replace("@executable_path", str(here)))
            / rest
            for entry in rpaths(origin)
        ]
        candidates += [directory / rest for directory in search]
    else:
        candidates = [Path(name)]
    for candidate in candidates:
        if candidate.is_file():
            return candidate.resolve()
    raise SystemExit(f"{origin}: cannot find {name}")


def bundle_libraries(tree, search):
    """Copies every non-system library that the tree needs, then points each reference at it."""
    libraries = tree / LIBRARIES
    libraries.mkdir(parents=True, exist_ok=True)
    copies = {}  # resolved source -> its copy in the bundle
    references = {}  # file in the bundle -> [(name written in it, file it means)]
    pending = [(path, path) for path in sorted(tree.rglob("*")) if is_macho(path)]
    while pending:
        file, origin = pending.pop()
        for name in install_names(origin):
            if name.startswith(SYSTEM):
                continue
            source = resolve(name, origin, search)
            if source.is_relative_to(tree.resolve()):
                target = source
            elif source in copies:
                target = copies[source]
            else:
                target = libraries / Path(name).name
                if target.exists():
                    raise SystemExit(f"Two libraries named {target.name}: {source}")
                shutil.copyfile(source, target)
                target.chmod(0o755)
                copies[source] = target
                pending.append((target, source))
            references.setdefault(file, []).append((name, target))
    for file in sorted({*references, *copies.values()}):
        arguments = []
        if file.parent == libraries:
            arguments += ["-id", "@rpath/" + file.name]
        for name, target in references.get(file, []):
            relative = os.path.relpath(target.resolve(), file.resolve().parent)
            new = "@loader_path/" + relative
            if new != name:
                arguments += ["-change", name, new]
        if arguments:
            run("install_name_tool", *arguments, file)
    return copies


def check_references(app):
    """Fails when any Mach-O of the app still names a library outside the app or macOS."""
    for path in sorted(app.rglob("*")):
        if not is_macho(path):
            continue
        for name in install_names(path):
            if not name.startswith(SYSTEM) and not name.startswith("@loader_path/"):
                raise SystemExit(f"{path} still loads {name}")
            if name.startswith("@loader_path/"):
                target = path.parent / name.split("/", 1)[1]
                if not target.is_file():
                    raise SystemExit(f"{path} loads {name}, which is missing from the app")


def check_loading(app):
    """Fails when dyld refuses a library or module of the app, as it does with a symbol that no
    library defines. Each one loads in a fresh process, where nothing loaded before can supply
    a missing symbol."""
    loader = "import ctypes, sys; ctypes.CDLL(sys.argv[1], mode=ctypes.RTLD_LOCAL)"
    failures = []
    for path in sorted(app.rglob("*")):
        if not is_macho(path) or path.suffix not in (".dylib", ".so"):
            continue
        result = subprocess.run(
            [sys.executable, "-c", loader, path], capture_output=True, text=True, check=False
        )
        if result.returncode:
            lines = result.stderr.strip().splitlines()
            failures.append(f"{path.relative_to(app)}: {lines[-1] if lines else result.returncode}")
    if failures:
        raise SystemExit("dyld cannot load:\n" + "\n".join(failures))


def icon(resources):
    """PapoTUI.icns from the project's SVG, with the tools of librsvg and macOS."""
    svg = ROOT / "dist" / (APP_ID + ".svg")
    if not shutil.which("rsvg-convert") or not shutil.which("iconutil"):
        print("Skipping the app icon: rsvg-convert or iconutil is missing", flush=True)
        return None
    with tempfile.TemporaryDirectory() as directory:
        iconset = Path(directory) / "PapoTUI.iconset"
        iconset.mkdir()
        for size in (16, 32, 128, 256, 512):
            for scale in (1, 2):
                suffix = "" if scale == 1 else "@2x"
                run(
                    "rsvg-convert",
                    "-w",
                    size * scale,
                    "-h",
                    size * scale,
                    "-o",
                    iconset / f"icon_{size}x{size}{suffix}.png",
                    svg,
                )
        run("iconutil", "-c", "icns", "-o", resources / "PapoTUI.icns", iconset)
    return "PapoTUI"


def version(build):
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    match = re.search(r"^PAPO_PACKAGE_VERSION:INTERNAL=(.+)$", cache, re.MULTILINE)
    if not match:
        raise SystemExit(f"{build} is not a configured Papo TUI build")
    return match.group(1).strip()


def disk_image(staging, target):
    # hdiutil sometimes finds the new volume busy on CI machines; a later attempt succeeds.
    for attempt in range(3):
        try:
            run(
                "hdiutil",
                "create",
                "-volname",
                APP_NAME,
                "-srcfolder",
                staging,
                "-fs",
                "HFS+",
                "-format",
                "UDZO",
                "-ov",
                target,
            )
            return
        except subprocess.CalledProcessError:
            if attempt == 2:
                raise


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True, help="configured and built CMake tree")
    parser.add_argument("--prefix", type=Path, required=True, help="private dependency prefix")
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument(
        "--release", action="store_true", help="name and describe it as the release asset"
    )
    args = parser.parse_args()
    build, prefix = args.build.resolve(), args.prefix.resolve()
    full_version = version(build)
    homebrew = Path(output("brew", "--prefix").strip())
    args.output.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=args.output, prefix="macos-app-") as directory:
        staging = Path(directory)
        app = staging / (APP_NAME + ".app")
        tree = app / TREE
        run("cmake", "--install", build, "--prefix", tree)
        plugins = tree / "bin/papo-backends/gstreamer-1.0"
        plugins.mkdir(parents=True, exist_ok=True)
        for plugin in VOICE_PLUGINS:
            found = sorted((prefix / "lib/gstreamer-1.0").glob(f"libgst{plugin}.*"))
            found = [path for path in found if path.suffix in (".dylib", ".so")]
            if not found:
                raise SystemExit(f"GStreamer plugin {plugin} is missing from {prefix}")
            shutil.copyfile(found[0], plugins / found[0].name)
        # Homebrew's font configuration, links resolved: it lists the macOS font folders.
        shutil.copytree(
            homebrew / "etc/fonts",
            tree / "etc/fonts",
            symlinks=False,
            ignore_dangling_symlinks=True,
        )
        # ncurses' terminal database, which the program searches before macOS's older one.
        shutil.copytree(prefix / "share/terminfo", tree / "share/terminfo", symlinks=True)
        copies = bundle_libraries(tree, [prefix / "lib", homebrew / "lib"])
        print(f"Copied {len(copies)} libraries into the app", flush=True)
        macos = app / "Contents/MacOS"
        macos.mkdir(parents=True)
        launcher = macos / "papo-tui-launcher"
        launcher.write_text(LAUNCHER, encoding="utf-8")
        launcher.chmod(0o755)
        resources = app / "Contents/Resources"
        icon_name = icon(resources)
        # The notifier shows Papo TUI's icon in Notification Center.
        notifier = tree / "libexec/papo-tui/PapoTUINotifier.app"
        if icon_name and notifier.is_dir():
            (notifier / "Contents/Resources").mkdir(parents=True, exist_ok=True)
            shutil.copyfile(
                resources / "PapoTUI.icns", notifier / "Contents/Resources/PapoTUI.icns"
            )
        numeric = full_version.split("-", 1)[0]
        info = {
            "CFBundleDevelopmentRegion": "en",
            "CFBundleDisplayName": APP_NAME,
            "CFBundleExecutable": launcher.name,
            "CFBundleIdentifier": APP_ID,
            "CFBundleInfoDictionaryVersion": "6.0",
            "CFBundleName": APP_NAME,
            "CFBundlePackageType": "APPL",
            "CFBundleShortVersionString": numeric,
            "CFBundleVersion": numeric,
            "LSApplicationCategoryType": "public.app-category.social-networking",
            "LSMinimumSystemVersion": output("sw_vers", "-productVersion").strip().split(".")[0]
            + ".0",
            "NSHighResolutionCapable": True,
        }
        if icon_name:
            info["CFBundleIconFile"] = icon_name
        with (app / "Contents/Info.plist").open("wb") as stream:
            plistlib.dump(info, stream)
        check_references(app)
        # Rewriting a Mach-O voids its signature, and Apple Silicon refuses unsigned code: sign
        # every file again (ad hoc), then the app around them.
        for path in sorted(app.rglob("*")):
            if is_macho(path):
                run("codesign", "--force", "--sign", "-", path)
        # Nested applications, such as the notifier, are signed as bundles before the app.
        for nested in sorted(app.rglob("*.app"), key=lambda path: -len(path.parts)):
            if nested != app:
                run("codesign", "--force", "--sign", "-", nested)
        try:
            run("codesign", "--force", "--sign", "-", app)
        except subprocess.CalledProcessError:
            print("The app itself stays unsigned; each program and library is signed", flush=True)
        check_loading(app)
        run(tree / "bin/papo-tui", "--version")
        (staging / "Applications").symlink_to("/Applications")
        readme = README.replace("{kind}", "" if args.release else " - test build").replace(
            "{kind_pt}", "" if args.release else " - build de teste"
        )
        (staging / "READ ME FIRST.txt").write_text(readme, encoding="utf-8")
        suffix = "" if args.release else "-test"
        target = args.output / f"papo-tui-{full_version}-macos-aarch64{suffix}.dmg"
        disk_image(staging, target)
    print(f"Wrote {target}", flush=True)


if __name__ == "__main__":
    main()
