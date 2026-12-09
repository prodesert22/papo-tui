"""Distribution invariants: reject incomplete releases, unsafe archives and bad locks."""

from contextlib import redirect_stdout
import hashlib
import importlib.util
import io
import json
import os
from pathlib import Path, PureWindowsPath
import re
import shlex
import shutil
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest.mock import patch
import urllib.error
import urllib.request

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "dist"))
import bootstrap  # noqa: E402 - path and test arguments are prepared above
import macos_bundle  # noqa: E402 - path and test arguments are prepared above
import package  # noqa: E402 - path and test arguments are prepared above
import release  # noqa: E402 - path and test arguments are prepared above

spec = importlib.util.spec_from_file_location("flatpak_manifest", ROOT / "dist/flatpak/manifest.py")
flatpak = importlib.util.module_from_spec(spec)
spec.loader.exec_module(flatpak)


class DistributionTests(unittest.TestCase):
    @unittest.skipUnless(sys.platform.startswith("linux"), "Linux ELF runtime bundling")
    def test_runtime_bundle_installs_once_with_and_without_destdir(self):
        for tool in ("cmake", "cc", "objdump", "patchelf"):
            if not shutil.which(tool):
                self.skipTest(f"Runtime bundle fixture requires {tool}")
        with tempfile.TemporaryDirectory(prefix="papo bundle staging ") as directory:
            root = Path(directory)
            source, build = root / "source", root / "build"
            source.mkdir()
            (source / "runtime.c").write_text("int bundle_value(void) { return 7; }\n")
            (source / "main.c").write_text(
                "int bundle_value(void);\nint main(void) { return bundle_value() != 7; }\n"
            )
            (source / "module.c").write_text(
                "int bundle_value(void);\nint module_value(void) { return bundle_value(); }\n"
            )
            (source / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.21)\n"
                "project(bundle_fixture C)\n"
                "set(CMAKE_INSTALL_LIBDIR lib)\n"
                "set(CMAKE_INSTALL_BINDIR bin)\n"
                "set(CMAKE_INSTALL_DATADIR share)\n"
                'set(CMAKE_INSTALL_RPATH "$ORIGIN/../lib/papo-tui")\n'
                "add_library(papo_bundle_fixture SHARED runtime.c)\n"
                "set_target_properties(papo_bundle_fixture PROPERTIES VERSION 1.0 SOVERSION 1)\n"
                "foreach(target papo-tui papo-media-worker)\n"
                "  add_executable(${target} main.c)\n"
                "  target_link_libraries(${target} PRIVATE papo_bundle_fixture)\n"
                "  install(TARGETS ${target} RUNTIME DESTINATION bin)\n"
                "endforeach()\n"
                "foreach(target papo_image_codec papo_video_player papo_sound_player)\n"
                "  add_library(${target} MODULE module.c)\n"
                "  target_link_libraries(${target} PRIVATE papo_bundle_fixture)\n"
                "endforeach()\n"
                'set(PAPO_RUNTIME_SEARCH_DIRS "\\"${CMAKE_BINARY_DIR}\\"")\n'
                f'configure_file("{ROOT.as_posix()}/cmake/BundleRuntime.cmake.in" '
                '"${CMAKE_BINARY_DIR}/BundleRuntime.in" @ONLY)\n'
                'file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/BundleRuntime.cmake" '
                'INPUT "${CMAKE_BINARY_DIR}/BundleRuntime.in")\n'
                'install(SCRIPT "${CMAKE_BINARY_DIR}/BundleRuntime.cmake")\n'
            )
            subprocess.run(
                ["cmake", "-S", str(source), "-B", str(build)], check=True, capture_output=True
            )
            subprocess.run(["cmake", "--build", str(build)], check=True, capture_output=True)
            for staged in (False, True):
                with self.subTest(destdir=staged):
                    stage = root / ("destdir" if staged else "standalone")
                    prefix = "/usr" if staged else str(stage)
                    environment = dict(os.environ)
                    environment.pop("DESTDIR", None)
                    environment.pop("LD_LIBRARY_PATH", None)
                    if staged:
                        environment["DESTDIR"] = str(stage)
                    subprocess.run(
                        ["cmake", "--install", str(build), "--prefix", prefix],
                        env=environment,
                        check=True,
                        capture_output=True,
                    )
                    installed = stage / "usr" if staged else stage
                    library = installed / "lib/papo-tui/libpapo_bundle_fixture.so.1.0"
                    self.assertEqual(list(stage.rglob(library.name)), [library])
                    self.assertEqual(
                        subprocess.check_output(
                            ["patchelf", "--print-rpath", str(library)], text=True
                        ).strip(),
                        "$ORIGIN",
                    )
                    self.assertTrue((library.parent / "libpapo_bundle_fixture.so.1").is_symlink())
                    records = json.loads(
                        (installed / "share/doc/papo-tui/runtime-libraries.json").read_text()
                    )
                    record = next(
                        item
                        for item in records
                        if Path(item["source"]).resolve().name == library.name
                    )
                    self.assertEqual(
                        record["sha256"],
                        hashlib.sha256(Path(record["source"]).read_bytes()).hexdigest(),
                    )
                    subprocess.run([str(installed / "bin/papo-tui")], env=environment, check=True)

    def test_msys2_sources_run_the_toolchains_bash_not_the_wsl_launcher(self):
        # Named alone, Windows finds a program in System32 before PATH, and the
        # WSL launcher there failed the Windows packages of 1.0.1.
        import system_sources

        with tempfile.TemporaryDirectory(prefix="papo msys ") as directory:
            root = Path(directory)
            tools = root / "msys64/usr/bin"
            tools.mkdir(parents=True)
            (tools / "cygpath.exe").touch()
            (tools / "bash.exe").touch()
            destination = root / "system-sources"
            destination.mkdir()
            commands = []

            def which(name):
                return str(tools / "cygpath.exe") if name == "cygpath" else None

            def capture(*args):
                if args[:2] == ("pacman", "-Q"):
                    return "mingw-w64-clang-x86_64-brotli 1.2.1-1"
                if args[0] == "bsdtar":
                    return "pkgbase = mingw-w64-brotli\npkgver = 1.2.1-1"
                return "/" + Path(args[-1]).name

            def run(*args, cwd=None):
                commands.append(args)
                if args[:2] == ("pacman", "-Sw"):
                    cache = destination / "binary-package-cache"
                    (cache / "mingw-w64-clang-x86_64-brotli-1.2.1-1-any.pkg.tar.zst").touch()
                elif args[:2] == ("bsdtar", "-xf"):
                    recipe = Path(args[-1]) / "mingw-w64-brotli"
                    recipe.mkdir()
                    (recipe / "PKGBUILD").touch()
                    (recipe / ".SRCINFO").write_text("\tvalidpgpkeys = ABCD\n", encoding="utf-8")
                elif "makepkg-mingw" in str(args[2]):
                    recipe = destination / "mingw-w64-brotli-sources/mingw-w64-brotli"
                    (recipe / "mingw-w64-brotli-1.2.1-1.src.tar.zst").touch()

            with (
                patch.object(system_sources.shutil, "which", which),
                patch.object(system_sources, "capture", capture),
                patch.object(system_sources, "run", run),
                patch.object(
                    system_sources.urllib.request, "urlopen", lambda *a, **k: io.BytesIO(b"x")
                ),
            ):
                system_sources.collect_msys("mingw-w64-clang-x86_64-brotli", destination)
            shells = [c for c in commands if "-lc" in c]
            self.assertEqual(len(shells), 2, commands)  # The recipe's keys, then makepkg.
            for command in shells:
                self.assertEqual(command[0], tools / "bash.exe")
            self.assertTrue((destination / "mingw-w64-brotli-1.2.1-1.src.tar.zst").is_file())
            (tools / "bash.exe").unlink()
            with patch.object(system_sources.shutil, "which", which):
                with self.assertRaisesRegex(RuntimeError, "bash"):
                    system_sources.msys_bash()

    def test_checksums_and_unique_sources(self):
        lock = json.loads((ROOT / "dist/dependencies.json").read_text(encoding="utf-8"))
        self.assertEqual(len(lock["sources"]), len({x["name"] for x in lock["sources"]}))
        for entry in lock["sources"]:
            self.assertRegex(entry["sha256"], r"^[a-f0-9]{64}$")
            self.assertTrue(entry["url"].startswith("https://"))
            self.assertNotIn("latest", entry["url"])
            self.assertNotIn("continuous", entry["url"])

    def test_ncurses_source_is_shared_by_linux_windows_and_flatpak(self):
        sources = json.loads((ROOT / "dist/dependencies.json").read_text(encoding="utf-8"))[
            "sources"
        ]
        ncurses = next(entry for entry in sources if entry["name"] == "ncurses")
        self.assertEqual(ncurses["version"], "6.6")
        self.assertTrue(
            {"linux", "macos", "nt"} <= set(ncurses.get("platforms", ("linux", "macos", "nt")))
        )
        manifest = flatpak.manifest({"path": "/tmp/source.tar.gz"}, "a" * 64)
        module = next(item for item in manifest["modules"] if item["name"] == "ncurses")
        self.assertEqual(module["sources"][0]["sha256"], ncurses["sha256"])
        self.assertIn("--enable-widec", module["config-opts"])
        self.assertIn("--with-shared", module["config-opts"])
        self.assertNotIn("--enable-term-driver", module["config-opts"])
        self.assertNotIn("--disable-home-terminfo", module["config-opts"])
        # Windows packages ship terminfo in hex directories (78/xterm-256color).
        self.assertIn("--disable-mixed-case", bootstrap.ncurses_options("C:/deps", windows=True))
        # macOS builds ncurses' own database and searches it before the system's from 2008;
        # Linux keeps the distribution's.
        macos = bootstrap.ncurses_options("/deps", macos=True)
        self.assertNotIn("--disable-db-install", macos)
        self.assertNotIn("--without-progs", macos)
        self.assertIn("--with-terminfo-dirs=/deps/share/terminfo:/usr/share/terminfo", macos)
        linux = bootstrap.ncurses_options("/deps")
        self.assertIn("--disable-db-install", linux)
        self.assertIn("--with-default-terminfo-dir=/usr/share/terminfo", linux)

    def test_flatpak_uses_locked_sources_and_restricted_permissions(self):
        manifest = flatpak.manifest({"path": "/tmp/source.tar.gz"}, "a" * 64)
        names = {x["name"] for x in manifest["modules"]}
        self.assertTrue({"papo-tui", "mpv", "ffmpeg", "libsecret", "emoji-font"} <= names)
        self.assertNotIn("--filesystem=home", manifest["finish-args"])
        self.assertNotIn("--filesystem=host", manifest["finish-args"])
        self.assertEqual(manifest["command"], "papo-tui")
        ffmpeg = next(x for x in manifest["modules"] if x["name"] == "ffmpeg")
        self.assertIn("--disable-gpl", ffmpeg["config-opts"])
        self.assertIn("--disable-nonfree", ffmpeg["config-opts"])
        self.assertIn("--enable-vaapi", ffmpeg["config-opts"])
        self.assertEqual(
            ffmpeg["config-opts"].count("--disable-protocols"), 1, "only listed protocols are built"
        )
        protocols = next(x for x in ffmpeg["config-opts"] if x.startswith("--enable-protocol="))
        # The player reads files, and HTTP only from its loopback relay of a video still being
        # downloaded; nothing else reaches the network.
        self.assertEqual(
            set(protocols.split("=", 1)[1].split(",")) & {"http", "tcp", "https", "tls", "udp"},
            {"http", "tcp"},
        )
        mpv = next(x for x in manifest["modules"] if x["name"] == "mpv")
        self.assertIn("-Dvaapi=enabled", mpv["config-opts"])
        self.assertIn("-Dvaapi-drm=enabled", mpv["config-opts"])
        self.assertIn("--device=dri", manifest["finish-args"])
        self.assertLess(
            [x["name"] for x in manifest["modules"]].index("libdisplay-info"),
            [x["name"] for x in manifest["modules"]].index("mpv"),
        )
        libplacebo = next(x for x in manifest["modules"] if x["name"] == "libplacebo")
        self.assertEqual(
            libplacebo["build-options"]["env"]["PYTHONPATH"],
            "/app/lib/python3/site-packages",
        )
        python_tools = [
            x for x in manifest["modules"] if x["name"] in ("python-markupsafe", "python-jinja2")
        ]
        self.assertEqual([x["name"] for x in python_tools], ["python-markupsafe", "python-jinja2"])
        self.assertLess(
            [x["name"] for x in manifest["modules"]].index("python-jinja2"),
            [x["name"] for x in manifest["modules"]].index("libplacebo"),
        )
        self.assertIn("/lib/python3/site-packages/jinja2", manifest["cleanup"])
        locked = json.loads((ROOT / "dist/dependencies.json").read_text(encoding="utf-8"))[
            "sources"
        ]
        modules = {x["name"]: x for x in manifest["modules"]}
        for entry in locked:
            if "linux" not in entry.get("platforms", ["linux"]):
                self.assertNotIn(entry["name"], modules)
                continue
            self.assertEqual(
                modules[entry["name"]]["sources"][0]["dest-filename"], entry["archive"]
            )
        flatpak_tools = json.loads(
            (ROOT / "dist/flatpak/build-dependencies.json").read_text(encoding="utf-8")
        )["sources"]
        for entry in flatpak_tools:
            self.assertRegex(entry["sha256"], r"^[a-f0-9]{64}$")
            self.assertEqual(
                modules[entry["name"]]["sources"][0]["dest-filename"], entry["archive"]
            )

    def test_windows_libsixel_patch_is_repeatable_and_uses_native_timer(self):
        with tempfile.TemporaryDirectory() as directory:
            source = Path(directory)
            (source / "src").mkdir()
            encoder = source / "src/encoder.c"
            encoder.write_text('#include "rgblookup.h"\nvoid encode(void) { nanosleep(0, 0); }\n')
            bootstrap.patch_windows_libsixel(source)
            first = encoder.read_text(encoding="utf-8")
            bootstrap.patch_windows_libsixel(source)
            self.assertEqual(encoder.read_text(encoding="utf-8"), first)
            self.assertIn("CreateWaitableTimer", first)
            self.assertIn("#define nanosleep sixel_windows_nanosleep", first)

    def test_windows_mpv_uses_native_threading(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source, work = (root / name for name in ("source", "work"))
            prefix = PureWindowsPath(r"C:\Users\Pedro\Documents\papo-tui\build\release-deps")
            source.mkdir()
            calls = []

            def capture(args, **kwargs):
                calls.append((args, kwargs))
                return bootstrap.subprocess.CompletedProcess(args=args, returncode=0)

            with (
                patch.object(bootstrap.os, "name", "nt"),
                patch.object(bootstrap.subprocess, "run", side_effect=capture),
            ):
                bootstrap.build(
                    {"name": "mpv", "buildsystem": "meson"},
                    source,
                    work,
                    prefix,
                    4,
                    {"PATH": ""},
                )
            setup = next(args for args, _ in calls if args[:2] == ["meson", "setup"])
            self.assertIn("-Dwin32-threads=enabled", setup)
            self.assertIn("-Dd3d-hwaccel=enabled", setup)
            self.assertIn("--prefix=C:/Users/Pedro/Documents/papo-tui/build/release-deps", setup)

    def macos_commands(self, entry):
        """Commands that bootstrap.build runs for entry on a simulated Apple Silicon Mac."""
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source, work = root / "source", root / "work"
            source.mkdir()
            work.mkdir()
            calls = []

            def capture(args, **kwargs):
                calls.append(args)
                return bootstrap.subprocess.CompletedProcess(args=args, returncode=0)

            with (
                patch.object(bootstrap.os, "name", "posix"),
                patch.object(bootstrap.sys, "platform", "darwin"),
                patch.object(bootstrap, "macos_keg", return_value="/opt/homebrew/opt/openssl@3"),
                patch.object(bootstrap.subprocess, "run", side_effect=capture),
            ):
                bootstrap.build(entry, source, work, root / "prefix", 4, {"PATH": ""})
            return calls

    def test_macos_uses_system_frameworks_instead_of_linux_backends(self):
        ffmpeg = next(
            args
            for args in self.macos_commands({"name": "ffmpeg", "buildsystem": "ffmpeg"})
            if args[0] == "sh"
        )
        self.assertIn("--enable-videotoolbox", ffmpeg)
        self.assertIn("--enable-audiotoolbox", ffmpeg)
        self.assertNotIn("--enable-vaapi", ffmpeg)
        mpv = next(
            args
            for args in self.macos_commands({"name": "mpv", "buildsystem": "meson"})
            if args[:2] == ["meson", "setup"]
        )
        self.assertIn("-Dcoreaudio=enabled", mpv)
        for option in ("-Dpulse=enabled", "-Dalsa=enabled", "-Dvaapi=enabled", "-Ddrm=enabled"):
            self.assertNotIn(option, mpv)
        # Core Audio without Cocoa needs mpv's CoreFoundation string helpers built as well.
        patches = [
            Path(args[-1]).name
            for args in self.macos_commands({"name": "mpv", "buildsystem": "meson"})
            if args[0] == "patch"
        ]
        self.assertEqual(patches, ["mpv-macos-coreaudio-utils.patch"])
        for name, expected, unwanted in (
            ("gst-plugins-good", "-Dosxaudio=enabled", "-Dpulse=enabled"),
            ("gst-plugins-good", "-Dvpx=enabled", "-Dximagesrc=enabled"),
            ("gst-plugins-base", "-Dopus=enabled", "-Dalsa=enabled"),
            # applemedia captures the displays and needs GStreamer's OpenGL library.
            ("gst-plugins-base", "-Dgl_winsys=cocoa", "-Dalsa=enabled"),
            ("gst-plugins-bad", "-Dapplemedia=enabled", "-Dva=enabled"),
            # Its own GL option finds GStreamer's OpenGL library for applemedia.
            ("gst-plugins-bad", "-Dgl=enabled", "-Dva=enabled"),
        ):
            setup = next(
                args
                for args in self.macos_commands({"name": name, "buildsystem": "meson"})
                if args[:2] == ["meson", "setup"]
            )
            self.assertIn(expected, setup)
            self.assertNotIn(unwanted, setup)

    def test_macos_curl_uses_the_keg_only_openssl(self):
        configure = next(
            args
            for args in self.macos_commands({"name": "curl", "buildsystem": "cmake"})
            if args[0] == "cmake" and "-S" in args
        )
        self.assertIn("-DCURL_USE_OPENSSL=ON", configure)
        self.assertIn("-DOPENSSL_ROOT_DIR=/opt/homebrew/opt/openssl@3", configure)

    def test_linux_recipes_keep_their_backends(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            source, work = root / "source", root / "work"
            source.mkdir()
            work.mkdir()
            calls = []

            def capture(args, **kwargs):
                calls.append(args)
                return bootstrap.subprocess.CompletedProcess(args=args, returncode=0)

            with (
                patch.object(bootstrap.os, "name", "posix"),
                patch.object(bootstrap.sys, "platform", "linux"),
                patch.object(bootstrap.subprocess, "run", side_effect=capture),
            ):
                bootstrap.build(
                    {"name": "ffmpeg", "buildsystem": "ffmpeg"}, source, work, root, 4, {}
                )
                bootstrap.build({"name": "mpv", "buildsystem": "meson"}, source, work, root, 4, {})
            ffmpeg = next(args for args in calls if args[0] == "sh")
            mpv = next(args for args in calls if args[:2] == ["meson", "setup"])
            self.assertIn("--enable-vaapi", ffmpeg)
            self.assertNotIn("--enable-videotoolbox", ffmpeg)
            self.assertIn("-Dpulse=enabled", mpv)
            self.assertNotIn("-Dcoreaudio=enabled", mpv)
            self.assertFalse(any(args[0] == "patch" for args in calls))

    def test_dependency_platform_filter_distinguishes_linux_and_macos(self):
        entry = {"name": "libsecret", "platforms": ["linux"]}
        everywhere = {"name": "ncurses"}
        for system, name, expected in (
            ("linux", "posix", True),
            ("darwin", "posix", False),
            ("win32", "nt", False),
        ):
            with (
                patch.object(bootstrap.os, "name", name),
                patch.object(bootstrap.sys, "platform", system),
            ):
                self.assertEqual(bootstrap.builds_here(entry), expected, system)
                self.assertTrue(bootstrap.builds_here(everywhere), system)

    def test_only_macos_adds_keg_only_pkg_config_paths(self):
        with (
            patch.object(bootstrap.os, "name", "posix"),
            patch.object(bootstrap.sys, "platform", "linux"),
            patch.object(bootstrap.subprocess, "check_output", side_effect=AssertionError),
        ):
            self.assertEqual(bootstrap.macos_pkg_config_dirs(), [])
        with tempfile.TemporaryDirectory() as directory:
            keg = Path(directory) / "openssl@3"
            (keg / "lib/pkgconfig").mkdir(parents=True)

            def brew(command, **kwargs):
                return str(keg) if command[-1] == "openssl@3" else str(Path(directory) / "none")

            with (
                patch.object(bootstrap.os, "name", "posix"),
                patch.object(bootstrap.sys, "platform", "darwin"),
                patch.object(bootstrap.subprocess, "check_output", side_effect=brew),
            ):
                self.assertEqual(bootstrap.macos_pkg_config_dirs(), [str(keg / "lib/pkgconfig")])

    def test_macos_otool_listing_drops_the_library_own_name(self):
        listings = {
            ("otool", "-D"): "lib.dylib:\n@rpath/libown.1.dylib\n",
            ("otool", "-L"): "lib.dylib:\n\t@rpath/libown.1.dylib (compatibility version 1.0.0)\n"
            "\t/opt/homebrew/opt/glib/lib/libglib-2.0.0.dylib (compatibility version 1.0.0)\n"
            "\t/usr/lib/libSystem.B.dylib (compatibility version 1.0.0)\n",
        }
        with patch.object(macos_bundle, "output", lambda *args: listings[args[:2]]):
            self.assertEqual(
                macos_bundle.install_names(Path("lib.dylib")),
                ["/opt/homebrew/opt/glib/lib/libglib-2.0.0.dylib", "/usr/lib/libSystem.B.dylib"],
            )

    def test_macos_app_check_names_each_library_that_dyld_refuses(self):
        with tempfile.TemporaryDirectory() as directory:
            app = Path(directory) / "Papo TUI.app"
            magic = b"\xcf\xfa\xed\xfe" + bytes(28)
            files = ("bin/papo-tui", "bin/papo-backends/image.so", "bin/papo-backends/video.so")
            for name in (*files, "lib/papo-tui/libmpv.2.dylib"):
                path = app / "Contents/Resources/papo-tui" / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(magic)
            (app / "Contents/Resources/papo-tui/lib/papo-tui/notes.so").write_text("not Mach-O")
            loaded = []

            def load(args, **kwargs):
                loaded.append(Path(args[-1]).name)
                refused = Path(args[-1]).name in ("video.so", "libmpv.2.dylib")
                error = (
                    "OSError: dlopen(...): symbol not found in flat namespace '_cfstr_from_cstr'"
                )
                return macos_bundle.subprocess.CompletedProcess(
                    args, 1 if refused else 0, "", error if refused else ""
                )

            with patch.object(macos_bundle.subprocess, "run", side_effect=load):
                with self.assertRaises(SystemExit) as raised:
                    macos_bundle.check_loading(app)
            # Programs are not loaded as libraries, and each library loads on its own.
            self.assertEqual(sorted(loaded), ["image.so", "libmpv.2.dylib", "video.so"])
            message = str(raised.exception)
            self.assertIn("bin/papo-backends/video.so: OSError", message)
            self.assertIn("lib/papo-tui/libmpv.2.dylib: OSError", message)
            self.assertNotIn("image.so", message)
            with patch.object(
                macos_bundle.subprocess,
                "run",
                side_effect=lambda args, **kwargs: macos_bundle.subprocess.CompletedProcess(
                    args, 0, "", ""
                ),
            ):
                macos_bundle.check_loading(app)

    def test_macos_app_copies_libraries_once_and_names_them_relatively(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            tree = root / "Papo TUI.app/Contents/Resources/papo-tui"
            external = root / "homebrew"
            external.mkdir()
            magic = b"\xcf\xfa\xed\xfe" + bytes(28)
            for path in (tree / "bin/papo-tui", tree / "bin/papo-backends/image.so"):
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_bytes(magic)
            for name in ("libglib-2.0.0.dylib", "libintl.8.dylib"):
                (external / name).write_bytes(magic)
            glib, intl = (
                str(external / name) for name in ("libglib-2.0.0.dylib", "libintl.8.dylib")
            )
            loads = {
                "papo-tui": [glib, "/usr/lib/libSystem.B.dylib"],
                "image.so": [glib],
                "libglib-2.0.0.dylib": ["@loader_path/libintl.8.dylib"],
                "libintl.8.dylib": [],
            }
            calls = []
            with (
                patch.object(macos_bundle, "install_names", lambda path: loads[path.name]),
                patch.object(macos_bundle, "rpaths", lambda path: []),
                patch.object(macos_bundle, "run", lambda *args: calls.append(args)),
            ):
                copies = macos_bundle.bundle_libraries(tree, [external])
            libraries = tree / "lib/papo-tui"
            self.assertEqual(
                sorted(path.name for path in copies.values()),
                ["libglib-2.0.0.dylib", "libintl.8.dylib"],
            )
            changes = {Path(args[-1]).name: args[1:-1] for args in calls}
            self.assertEqual(
                changes["papo-tui"],
                ("-change", glib, "@loader_path/../lib/papo-tui/libglib-2.0.0.dylib"),
            )
            self.assertEqual(
                changes["image.so"],
                ("-change", glib, "@loader_path/../../lib/papo-tui/libglib-2.0.0.dylib"),
            )
            # The copy keeps its relative reference; only its own name changes.
            self.assertEqual(changes["libglib-2.0.0.dylib"], ("-id", "@rpath/libglib-2.0.0.dylib"))
            self.assertEqual(changes["libintl.8.dylib"], ("-id", "@rpath/libintl.8.dylib"))
            self.assertTrue((libraries / "libintl.8.dylib").is_file())

    def test_static_libvpx_links_with_its_thread_libraries(self):
        with tempfile.TemporaryDirectory() as directory:
            prefix = Path(directory) / "prefix with spaces"
            pc = prefix / "lib/pkgconfig"
            pc.mkdir(parents=True)
            (pc / "vpx.pc").write_text(
                "prefix=/usr\nlibdir=${prefix}/lib\nincludedir=${prefix}/include\n"
                "Name: vpx\nDescription: synthetic libvpx metadata\nVersion: 1.17.0\n"
                "Libs: -L${libdir} -lvpx -lm\nLibs.private: -lm -lpthread\n"
                "Cflags: -I${includedir}\n"
            )
            bootstrap.link_vpx_threads(prefix)
            # Cached prefixes pass through the same change again.
            bootstrap.link_vpx_threads(prefix)
            flags = shlex.split(
                subprocess.check_output(
                    ["pkg-config", "--libs", "vpx"], env={"PKG_CONFIG_LIBDIR": str(pc)}, text=True
                )
            )
            # Without --static, as the GStreamer plugin's build asks.
            self.assertEqual(flags.count("-lpthread"), 1)
            self.assertEqual(flags.count("-lm"), 1)
            self.assertIn("-lvpx", flags)

    def test_ncurses_pkg_config_uses_native_relocatable_paths(self):
        with tempfile.TemporaryDirectory() as directory:
            prefix = Path(directory) / "prefix with spaces"
            pc = prefix / "lib/pkgconfig"
            pc.mkdir(parents=True)
            for name in ("ncursesw", "formw", "menuw", "panelw"):
                (pc / (name + ".pc")).write_text(
                    "prefix=/d/cache/deps\nlibdir=${prefix}/lib\n"
                    f"Name: {name}\nDescription: synthetic ncurses metadata\nVersion: 6.6\n"
                    "Cflags: -I/d/cache/deps/include\nLibs: -L/d/cache/deps/lib -lncursesw\n"
                )
            with patch.object(bootstrap, "unix_path", return_value="/d/cache/deps"):
                bootstrap.relocate_ncurses_pc(prefix)
                # Cached prefixes pass through the same normalization again.
                bootstrap.relocate_ncurses_pc(prefix)
            env = {"PKG_CONFIG_LIBDIR": str(pc)}
            for name in ("ncursesw", "formw"):
                flags = shlex.split(
                    subprocess.check_output(
                        ["pkg-config", "--cflags", "--libs", name], env=env, text=True
                    )
                )
                self.assertIn("-I" + str(prefix / "include"), flags)
                self.assertIn("-L" + str(prefix / "lib"), flags)
                self.assertNotIn("/d/cache/deps", (pc / (name + ".pc")).read_text(encoding="utf-8"))

    def test_the_build_without_voice_defines_everything_the_voice_header_declares(self):
        # The Termux package is built without voice calls, which no CI job is: a function the
        # interface calls and that build lacks shows only when that package is linked.
        header = (ROOT / "src/net/voice/client.h").read_text(encoding="utf-8")
        stub = (ROOT / "src/net/voice/stub.c").read_text(encoding="utf-8")
        declared = set(re.findall(r"\b(voice_[a-z_0-9]+)\s*\(", header))
        defined = set(
            re.findall(
                r"^[A-Za-z_][A-Za-z_0-9 \*]*?\b(voice_[a-z_0-9]+)\s*\([^;{]*\)\s*\{", stub, re.M
            )
        )
        self.assertGreater(len(declared), 40)
        self.assertEqual(sorted(declared - defined), [])

    def test_termux_recipe_bundles_unicode_segmentation_library(self):
        recipe = (ROOT / "dist/termux/build.sh").read_text(encoding="utf-8")
        depends = re.search(r'TERMUX_PKG_DEPENDS="([^"]*)"', recipe)
        self.assertIsNotNone(depends)
        packages = [name.strip() for name in depends.group(1).split(",")]
        self.assertTrue(packages)
        self.assertEqual(len(packages), len(set(packages)))
        # Termux does not publish the Unicode segmentation library on every
        # repository, so the package must not depend on it.
        self.assertNotIn("libunibreak", packages)
        # The library is built from the locked source and linked statically.
        self.assertIn("dist/dependencies.json", recipe)
        self.assertIn("--disable-shared", recipe)
        self.assertIn("--enable-static", recipe)
        self.assertIn("CMAKE_FIND_ROOT_PATH", recipe)
        lock = json.loads((ROOT / "dist/dependencies.json").read_text(encoding="utf-8"))
        entry = next(item for item in lock["sources"] if item["name"] == "libunibreak")
        self.assertRegex(entry["sha256"], r"^[a-f0-9]{64}$")
        self.assertTrue(entry["url"].startswith("https://"))

    def test_archive_rejects_traversal_and_external_symlinks(self):
        for name, link in [
            ("../escaped", None),
            ("/absolute", None),
            ("source/link", "../../escaped"),
        ]:
            with self.subTest(name=name), tempfile.TemporaryDirectory() as directory:
                root = Path(directory)
                archive = root / "source.tar"
                with tarfile.open(archive, "w") as output:
                    member = tarfile.TarInfo(name)
                    if link:
                        member.type = tarfile.SYMTYPE
                        member.linkname = link
                    output.addfile(member, io.BytesIO(b""))
                with self.assertRaises(RuntimeError):
                    bootstrap.unpack(archive, root / "out")
                self.assertFalse((root / "escaped").exists())

    def test_bad_checksum_does_not_replace_a_cached_file(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            original = root / "original"
            original.write_bytes(b"upstream")
            target = root / "target"
            target.write_bytes(b"existing")
            with patch.object(bootstrap, "RETRY_SECONDS", (0, 0)), redirect_stdout(io.StringIO()):
                with self.assertRaises(RuntimeError):
                    bootstrap.download(original.as_uri(), "0" * 64, target)
            self.assertEqual(target.read_bytes(), b"existing")
            self.assertFalse((root / "target.part").exists())

    def test_download_survives_a_mirror_that_fails_before_it_answers(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            original = root / "original"
            original.write_bytes(b"upstream")
            digest = hashlib.sha256(b"upstream").hexdigest()
            opened = urllib.request.urlopen
            attempts = []

            def flaky(url, timeout):
                attempts.append(url)
                if len(attempts) == 1:
                    raise urllib.error.URLError("timed out")
                return opened(url, timeout=timeout)

            with (
                patch.object(bootstrap, "RETRY_SECONDS", (0, 0)),
                patch.object(bootstrap.urllib.request, "urlopen", flaky),
                redirect_stdout(io.StringIO()) as output,
            ):
                bootstrap.download(original.as_uri(), digest, root / "target")
            self.assertEqual((root / "target").read_bytes(), b"upstream")
            self.assertEqual(len(attempts), 2)
            self.assertIn("Retrying target", output.getvalue())

    def test_dependency_kit_only_contains_declared_release_fonts(self):
        with tempfile.TemporaryDirectory() as folder:
            root = Path(folder)
            (root / "dist/patches").mkdir(parents=True)
            (root / "build/resources/test-fonts").mkdir(parents=True)
            (root / "build/resources/NotoColorEmoji.ttf").write_bytes(b"release font")
            (root / "build/resources/test-fonts/NotoSans.ttf").write_bytes(b"test font")
            (root / "dist/dependencies.json").write_text('{"sources": []}', encoding="utf-8")
            (root / "dist/resources.json").write_text(
                '{"files": [{"name": "NotoColorEmoji.ttf"}]}', encoding="utf-8"
            )
            for name in ("bootstrap.py", "resources.py", "voice_dependencies.py"):
                (root / "dist" / name).write_text("# synthetic fixture", encoding="utf-8")
            with (
                patch.object(package, "ROOT", root),
                patch.object(package, "collect"),
                patch.object(package.shutil, "which", return_value=None),
            ):
                archive = package.dependency_sources(
                    root, "0.1.0", "x86_64", "test", root / "prefix", root / "cache", root / "stage"
                )
            with tarfile.open(archive) as source:
                files = source.getnames()
                self.assertIn("dependency-sources/font-resources/NotoColorEmoji.ttf", files)
                self.assertIn("dependency-sources/dist/voice_dependencies.py", files)
                self.assertFalse(any("test-fonts" in name for name in files))

    def test_source_archive_marks_container_checkout_safe(self):
        with tempfile.TemporaryDirectory() as directory:
            output = Path(directory)
            completed = package.subprocess.CompletedProcess(
                args=["git"], returncode=0, stdout=b"tar"
            )
            with (
                patch.dict(package.os.environ, {"GITHUB_ACTIONS": "true"}),
                patch.object(package.subprocess, "run", return_value=completed) as run,
            ):
                package.source_archive(output, "0.2.0")
            args = run.call_args.args[0]
            self.assertEqual(args[:3], ["git", "-c", f"safe.directory={ROOT}"])
            self.assertIn("dist/flatpak/build-dependencies.json", args)

    def test_semver_and_incomplete_assets_fail_closed(self):
        version = release.project_version()
        self.assertEqual(release.validate_tag("v" + version), version)
        major, minor, patch = (int(part) for part in version.partition("-")[0].split("."))
        wrong_version = f"v{major + 1}.{minor}.{patch}"
        for tag in (
            "0.1.2",
            "v01.1.0",
            "v0.1",
            "v0.1.0-beta",
            "v0.1.0-beta.0",
            "v0.1.0-preview.1",
            wrong_version,
        ):
            with self.subTest(tag=tag), self.assertRaises(ValueError):
                release.validate_tag(tag)
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            with self.assertRaises(ValueError):
                release.check_assets(root, version)
            self.assertFalse((root / "SHA256SUMS").exists())
            for name in release.assets(version):
                (root / name).write_bytes(name.encode())
            release.check_assets(root, version)
            for line in (root / "SHA256SUMS").read_text(encoding="utf-8").splitlines():
                digest, name = line.split("  ", 1)
                self.assertEqual(digest, hashlib.sha256((root / name).read_bytes()).hexdigest())

    def test_machine_detection_rejects_wrong_architecture(self):
        import struct

        with tempfile.TemporaryDirectory() as directory:
            path = Path(directory) / "binary"
            header = bytearray(64)
            header[:6] = b"\x7fELF\x02\x01"
            struct.pack_into("<H", header, 18, 183)
            path.write_bytes(header)
            self.assertEqual(package.binary_arch(path), "aarch64")
            path.write_bytes(b"not a binary")
            self.assertIsNone(package.binary_arch(path))

    def test_package_requires_matching_media_helper(self):
        import struct

        with tempfile.TemporaryDirectory() as directory:
            stage = Path(directory)
            modules = stage / "bin/papo-backends"
            modules.mkdir(parents=True)
            (stage / "share/terminfo").mkdir(parents=True)
            (stage / "etc/fonts").mkdir(parents=True)
            (stage / "etc/fonts/fonts.conf").touch()
            header = bytearray(64)
            header[:6] = b"\x7fELF\x02\x01"
            struct.pack_into("<H", header, 18, 62)
            for path in (
                stage / "bin/papo-tui",
                modules / "image.so",
                modules / "video.so",
                modules / "sound.so",
            ):
                path.write_bytes(header)
            with (
                patch.object(package.subprocess, "check_output", return_value="papo-tui test\n"),
                patch.object(package.subprocess, "run"),
            ):
                with self.assertRaisesRegex(RuntimeError, "missing the media helper"):
                    package.smoke(stage, "test", "x86_64")
                worker = modules / "papo-media-worker"
                struct.pack_into("<H", header, 18, 183)
                worker.write_bytes(header)
                with self.assertRaisesRegex(RuntimeError, "Media helper architecture mismatch"):
                    package.smoke(stage, "test", "x86_64")
                struct.pack_into("<H", header, 18, 62)
                worker.write_bytes(header)
                package.smoke(stage, "test", "x86_64")
                # The test executable and its signal never reach a package.
                (stage / "bin/papo-tui-test").write_bytes(header)
                with self.assertRaisesRegex(RuntimeError, "contains the test executable"):
                    package.smoke(stage, "test", "x86_64")
                (stage / "bin/papo-tui-test").unlink()
                (stage / "bin/papo-tui").write_bytes(bytes(header) + b"\0PAPO_TEST_SYNC\0")
                with self.assertRaisesRegex(RuntimeError, "synchronization signal"):
                    package.smoke(stage, "test", "x86_64")

    def test_a_linux_package_takes_va_api_from_the_system_and_keeps_the_cards_plugin_apart(self):
        with tempfile.TemporaryDirectory() as directory:
            stage = Path(directory)
            libraries = stage / "lib/papo-tui"
            plugins = stage / "bin/papo-backends/gstreamer-1.0"
            (libraries / "fallback").mkdir(parents=True)
            (plugins / "hardware").mkdir(parents=True)
            with self.assertRaisesRegex(RuntimeError, "missing the graphics card's plugin"):
                package.graphics_layout(stage)
            (plugins / "hardware/libgstva.so").touch()
            with self.assertRaisesRegex(RuntimeError, "missing the fallback libva.so.2"):
                package.graphics_layout(stage)
            (libraries / "fallback/libva.so.2").touch()
            with self.assertRaisesRegex(RuntimeError, "missing the fallback libva-drm.so.2"):
                package.graphics_layout(stage)
            (libraries / "fallback/libva-drm.so.2").touch()
            package.graphics_layout(stage)
            # Beside the others, the build's copy would be found before the system's.
            (libraries / "libva.so.2").touch()
            with self.assertRaisesRegex(RuntimeError, "instead of the system's"):
                package.graphics_layout(stage)
            (libraries / "libva.so.2").unlink()
            # Loaded with the others, the plugin would open the card in every call.
            (plugins / "libgstva.so").touch()
            with self.assertRaisesRegex(RuntimeError, "beside the ones loaded at once"):
                package.graphics_layout(stage)
            (plugins / "libgstva.so").unlink()
            package.graphics_layout(stage)
        # The packages that can say what they need name the library; the AppImage's launcher
        # chooses between the system's and the fallback.
        recipe = (ROOT / "dist/arch/PKGBUILD.in").read_text(encoding="utf-8")
        self.assertRegex(recipe, r"depends=\(.*'libva'.*\)")
        packaging = (ROOT / "cmake/Packaging.cmake").read_text(encoding="utf-8")
        self.assertIn("libva2 (>= ${PAPO_LIBVA_VERSION}), libva-drm2", packaging)
        self.assertIn("libva >= ${PAPO_LIBVA_VERSION}", packaging)
        launcher = (ROOT / "dist/appimage/AppRun").read_text(encoding="utf-8")
        self.assertIn("usr/lib/papo-tui/fallback", launcher)
        self.assertIn("LD_LIBRARY_PATH", launcher)
        # Flatpak builds the plugin against its runtime's library, which is the system's there.
        self.assertIn("-Dva=enabled", bootstrap.voice_meson_options("gst-plugins-bad"))
        self.assertNotIn(
            "-Dva=enabled", bootstrap.voice_meson_options("gst-plugins-bad", windows=True)
        )

    def test_each_package_is_marked_with_a_channel_the_program_knows(self):
        # The words written by the packaging script are the ones the program reads.
        source = (ROOT / "src/platform/install.c").read_text(encoding="utf-8")
        known = set(re.findall(r'\[INSTALL_[A-Z_]+\] = \{"([a-z-]+)"', source))
        self.assertTrue(set(package.CHANNELS.values()) <= known, known)
        # Flatpak and Termux are not made by this script.
        self.assertEqual(known - set(package.CHANNELS.values()), {"flatpak", "termux"})
        with tempfile.TemporaryDirectory(prefix="papo-channel-") as directory:
            stage = Path(directory)
            marker = stage / "share/papo-tui/install-channel"
            for (fmt, flavor), token in package.CHANNELS.items():
                with self.subTest(fmt=fmt, flavor=flavor):
                    self.assertEqual(package.mark_channel(stage, fmt, flavor or "ubuntu"), token)
                    self.assertEqual(marker.read_text(encoding="ascii"), token + "\n")
            # One stage makes several packages: a format without a word of its
            # own must not inherit the previous one.
            self.assertIsNone(package.mark_channel(stage, "deb", "linux"))
            self.assertFalse(marker.exists())
            self.assertIsNone(package.mark_channel(stage, "rpm", "ubuntu"))
            self.assertFalse(marker.exists())

    def test_portable_archive_is_one_marked_folder_named_after_the_version(self):
        with tempfile.TemporaryDirectory(prefix="papo-tarball-") as directory:
            root = Path(directory)
            stage, output = root / "stage", root / "out"
            (stage / "bin").mkdir(parents=True)
            (stage / "lib/papo-tui").mkdir(parents=True)
            output.mkdir()
            (stage / "bin/papo-tui").write_bytes(b"program")
            (stage / "bin/papo-tui").chmod(0o755)
            (stage / "lib/papo-tui/libx.so.1").write_bytes(b"library")
            (stage / "lib/papo-tui/libx.so").symlink_to("libx.so.1")
            self.assertEqual(package.mark_channel(stage, "tarball", "ubuntu"), "tarball")
            target = package.tarball(stage, output, "1.2.3-beta.4", "x86_64")
            self.assertEqual(target.name, "papo-tui-1.2.3-beta.4-linux-x86_64.tar.gz")
            with tarfile.open(target) as bundle:
                members = {member.name: member for member in bundle.getmembers()}
                # Everything is under the one folder an installed copy expects.
                top = "papo-tui-1.2.3-beta.4"
                self.assertTrue(all(name == top or name.startswith(top + "/") for name in members))
                program = members[top + "/bin/papo-tui"]
                self.assertTrue(program.isfile() and program.mode & 0o100)
                self.assertEqual(
                    bundle.extractfile(top + "/share/papo-tui/install-channel").read(),
                    b"tarball\n",
                )
                link = members[top + "/lib/papo-tui/libx.so"]
                self.assertTrue(link.issym() and link.linkname == "libx.so.1")
                self.assertEqual(
                    {(m.uid, m.gid, m.uname) for m in members.values()}, {(0, 0, "root")}
                )


if __name__ == "__main__":
    unittest.main()
