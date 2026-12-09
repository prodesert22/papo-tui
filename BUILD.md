# Building Papo TUI

This guide builds the Linux binary, the native Windows executable or the macOS
binary (Apple Silicon) from source.
For downloaded packages, use the [installation guide](docs/installation.md).
Run all project commands from the repository root. A source archive can be
extracted instead of cloning; Git is needed only for checkout and release tools.

Start with [Linux](#linux), [Windows](#windows-11) or [macOS](#macos), then choose a format under
[Packaging and releases](#packaging-and-releases).

## Requirements

Use a **C17** compiler, **CMake 3.21+**, Ninja, pkg-config/pkgconf and
**Python 3.10+**. The commands below build locked dependencies into
`build/release-deps`, leaving system libraries in place. Sources and hashes are
recorded in [dist/dependencies.json](dist/dependencies.json); Meson is installed
in a virtual environment. Internet access is needed for the initial downloads.

CMake checks these library requirements, even in Light or Ultralight mode:

| Library | Minimum |
| --- | --- |
| ncursesw and formw | 6.6 |
| libcurl | 7.86, with WS/WSS, TLS and asynchronous DNS |
| Jansson | 2.14 |
| libunibreak | 6.1 |
| md4c, the Markdown parser of message formatting | 0.4.8 |
| GLib, GModule and GIO | 2.66; GIO 2.90 on Windows, which reports notification clicks |
| zlib, to write reduced profile images as PNG | 1.2.11 |
| libsixel | 1.8 |
| Chafa | 1.16 |
| PangoCairo | 1.50 |
| librsvg, for SVG images | 2.52 |
| Fontconfig | 2.13 |
| libmpv | API 2.0 |
| FFmpeg | avformat/avcodec 58, avutil 56, swscale 5 |
| GStreamer, for voice calls | 1.28: core, webrtc, sdp, audio and rtp development packages |
| libsecret, optional on Linux | 0.20 |
| libxcb, optional on Linux, to raise the terminal on X11 after a notification click; installed with the Cairo development packages | 1.6 |
| Noto Color Emoji | System font or verified font resource |

The private ncurses 6.6 build is required for consistent mouse event ordering;
on Windows it also applies the project's Unicode input patch. A system libcurl
can meet the version requirement while lacking WebSocket support. The locked
recipe enables the required features. Do not skip these dependencies based only
on the versions provided by the distribution.

Voice calls need the GStreamer WebRTC stack. Configure with `-DPAPO_VOICE=OFF`
to build without it; the program then reports that voice is unavailable and
omits the call buttons and the **Áudio** settings. The Termux package uses this
option, because the WebRTC stack is not published for Android.

## Linux

Install the host packages for your distribution, then follow
[Build and run on Linux](#build-and-run-on-linux). Packages below provide the
compiler, build tools and system libraries used by the dependency recipes.
The recipes build ncurses, curl, Jansson, libunibreak, libsixel, Chafa, FFmpeg,
libplacebo, libass, libmpv and libsecret in the private prefix.
They also build GStreamer, libnice, Opus, libsrtp, WebRTC Audio Processing and
Abseil for voice, and for screen sharing libvpx, linked statically into
GStreamer's vpx plugin, and OpenH264. The compiler must support C++17 for these
dependencies and NASM is needed on x86-64.
GStreamer runtime plugins must include coreelements, audioconvert, audiomixer,
audioresample, volume, opus, level, rtp, rtpmanager, nice, dtls, srtp, sctp,
webrtc, webrtcdsp, autodetect, app, videoconvertscale, videorate, vpx, openh264
and videoparsersbad, plus ALSA, PulseAudio and ximagesrc on Linux or WASAPI2 and
winscreencap on Windows. Sharing the computer's sound with a screen also uses
libpulse directly, to follow which programs are playing; it is optional at
build time on Linux, and a build without it shares the picture alone. On Linux a package also has `va`, in a `hardware`
directory inside its plugin directory: the program loads it the first time the
graphics card may be used for a screen, since loading it opens the card. A build against the system's GStreamer shares and shows
screens in each format whose plugin is installed: vpx for VP8 and VP9, openh264
and videoparsersbad for H.264. On Linux it uses the graphics card for screens
when the `va` plugin is installed too (`gst-plugin-va` on Arch; part of
`gstreamer1.0-plugins-bad` on Debian and Ubuntu and of
`gstreamer1-plugins-bad-free` on Fedora).
Linux hosts need the X11, Xext, Xfixes and Xdamage development packages for
ximagesrc. Bundled packages install these beside the media helpers. The audio
worker starts lazily when devices or voice are used; Ultralight still supports
voice without enabling images or video.

The media recipes enable VA-API decoding through DRM on Linux and D3D11VA on
Windows. Hardware decoding needs a compatible driver on the runtime host;
libmpv's `auto-copy` mode falls back to CPU decoding when it is unavailable.

A Linux package bundles every library but two besides glibc: `libva.so.2` and
`libva-drm.so.2` are the system's. VA-API's library loads the system's graphics
driver, and a driver works only with the library version it was built for or a
later one, so a copy from the build host opens no driver of a newer system. The
DEB, RPM and Arch packages declare the library, at the build host's version or
later; the build's copies are kept in `lib/papo-tui/fallback`, which nothing
searches unless a launcher puts it on the library path, as the AppImage's
`AppRun` does for a system without the library or with an older one.
`dist/package.py` refuses a stage that has the library beside the bundled ones.
No desktop graphics context is required. Character conversion uses Chafa's
bounded worker pool; no additional rendering library is needed.

### Debian and Ubuntu

The package targets are **Ubuntu 24.04** and **Debian 13**.

```sh
sudo apt update
sudo apt install build-essential cmake ninja-build pkg-config autoconf automake libtool flex bison nasm \
    python3 python3-venv python3-dev curl git ca-certificates libssl-dev zlib1g-dev \
    libncurses-dev ncurses-term libglib2.0-dev libpango1.0-dev libcairo2-dev librsvg2-dev \
    libfontconfig-dev libfreetype-dev libfribidi-dev libharfbuzz-dev libpulse-dev \
    libasound2-dev libgcrypt20-dev libsecret-1-dev libva-dev libdrm-dev hwdata fonts-noto-color-emoji
```

### Fedora

The release RPM is built on **Fedora 44**.

```sh
sudo dnf install gcc gcc-c++ make cmake ninja-build pkgconf-pkg-config autoconf automake \
    libtool flex bison nasm which python3 python3-pip python3-devel curl git ca-certificates \
    openssl-devel zlib-devel ncurses-devel glib2-devel pango-devel cairo-devel librsvg2-devel \
    fontconfig-devel freetype-devel fribidi-devel harfbuzz-devel pulseaudio-libs-devel \
    alsa-lib-devel libgcrypt-devel libsecret-devel libva-devel libdrm-devel hwdata google-noto-color-emoji-fonts
```

### RHEL 10

These source instructions target **RHEL 10**, whose system Pango satisfies the
minimum above. Enable CodeReady Linux Builder for the development packages:

```sh
sudo subscription-manager repos --enable "codeready-builder-for-rhel-10-$(arch)-rpms"
sudo dnf install gcc gcc-c++ make cmake ninja-build pkgconf-pkg-config autoconf automake \
    libtool flex bison nasm which python3 python3-pip python3-devel curl git ca-certificates \
    openssl-devel zlib-ng-compat-devel ncurses-devel glib2-devel pango-devel cairo-devel librsvg2-devel \
    fontconfig-devel freetype-devel fribidi-devel harfbuzz-devel pulseaudio-libs-devel \
    alsa-lib-devel libgcrypt-devel libsecret-devel libva-devel libdrm-devel hwdata
```

Package availability follows the [RHEL 10 package manifest](https://docs.redhat.com/en/documentation/red_hat_enterprise_linux/10/html-single/package_manifest/index).
The project has no native RHEL CI target; this recipe uses its host development
packages and the same private dependencies as the other Linux builds. RHEL 8/9
system libraries do not satisfy all of the minimums, and the bootstrap does not
build Pango/GLib. Use the [Flatpak installation](docs/installation.md#rhel) there.

### Arch Linux and Arch Linux ARM

```sh
sudo pacman -Syu --needed base-devel cmake ninja pkgconf autoconf automake libtool nasm \
    python python-pip curl git ca-certificates openssl zlib ncurses glib2 pango cairo librsvg \
    fontconfig freetype2 fribidi harfbuzz libpulse alsa-lib libgcrypt libsecret libva libdrm hwdata noto-fonts-emoji
```

Arch development headers are included in the library packages. On Arch Linux
ARM, build natively on AArch64 with its repositories; the commands do not set up
a cross compiler.

### Build and run on Linux

After installing the host packages, obtain the source and prepare the private
dependencies. Skip the first two commands if the source is already checked out:

```sh
git clone https://github.com/prodesert22/papo-tui.git
cd papo-tui
python3 -m venv build/build-env
build/build-env/bin/python -m pip install meson==1.12.1
export PATH="$PWD/build/build-env/bin:$PWD/build/release-deps/bin:$PATH"
python dist/bootstrap.py --prefix build/release-deps
python dist/resources.py
export PKG_CONFIG_PATH="$PWD/build/release-deps/lib/pkgconfig:$PWD/build/release-deps/lib64/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
export LD_LIBRARY_PATH="$PWD/build/release-deps/lib:$PWD/build/release-deps/lib64${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
cmake -S . -B build/local -G Ninja -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_PREFIX_PATH="$PWD/build/release-deps" -DBUILD_TESTING=OFF
cmake --build build/local --parallel 2
./build/local/papo-tui
```

The binary is **build/local/papo-tui**. Keep the private dependency prefix and
the accompanying **build/local/papo-backends** directory, which holds the media
helper and modules. In a new shell, restore the library path above before
running this local build. This is a development binary with the `-dev` version
suffix; packaging is covered [below](#packaging-and-releases).

On RHEL, if Noto Color Emoji is not installed, the resource command above
downloads the project's verified font. Install it for your user before running:

```sh
install -Dm644 build/resources/NotoColorEmoji.ttf "$HOME/.local/share/fonts/papo-tui/NotoColorEmoji.ttf"
fc-cache -f
```

## Windows 11

Install [MSYS2](https://www.msys2.org/) and native Windows
[CPython 3.13](https://docs.python.org/3.13/using/windows.html), including the
**py launcher**. The project uses native Windows Python for its build scripts
and tests. Open the MSYS2 environment for your architecture:

| Architecture | Shell | Package prefix |
| --- | --- | --- |
| x86_64 | MSYS2 CLANG64 | `mingw-w64-clang-x86_64` |
| ARM64 | MSYS2 CLANGARM64 | `mingw-w64-clang-aarch64` |

See the MSYS2 [environment table](https://www.msys2.org/docs/environments/) and
[ARM64 setup](https://www.msys2.org/docs/arm64/). Use packages from the selected
environment throughout the build.

Update MSYS2 first. If requested, close the terminal, reopen the same environment
and run the update again:

```sh
pacman -Syu
```

Install the tools and system libraries in that CLANG64/CLANGARM64 shell. The
shell supplies `MINGW_PACKAGE_PREFIX` for the selected architecture:

```sh
pacman -S --needed base-devel git autoconf automake libtool nasm \
    "${MINGW_PACKAGE_PREFIX}-toolchain" "${MINGW_PACKAGE_PREFIX}-cmake" \
    "${MINGW_PACKAGE_PREFIX}-ninja" "${MINGW_PACKAGE_PREFIX}-pkgconf" \
    "${MINGW_PACKAGE_PREFIX}-ncurses" "${MINGW_PACKAGE_PREFIX}-glib2" \
    "${MINGW_PACKAGE_PREFIX}-pango" "${MINGW_PACKAGE_PREFIX}-fontconfig" \
    "${MINGW_PACKAGE_PREFIX}-librsvg" \
    "${MINGW_PACKAGE_PREFIX}-libass" "${MINGW_PACKAGE_PREFIX}-libplacebo" \
    "${MINGW_PACKAGE_PREFIX}-ffmpeg" "${MINGW_PACKAGE_PREFIX}-libgcrypt" \
    "${MINGW_PACKAGE_PREFIX}-vulkan-headers" "${MINGW_PACKAGE_PREFIX}-openssl"
```

Vulkan headers are needed by libplacebo's stubs even with Vulkan disabled.
Clone/extract the project and build from the same shell. This route runs the
same configure, build and tests as the native Windows CI:

```sh
git clone https://github.com/prodesert22/papo-tui.git
cd papo-tui
py -3.13 -m venv build/test-env
build/test-env/Scripts/python.exe -m pip install --require-hashes -r requirements/ci-windows-py313.txt
export PATH="$PWD/build/test-env/Scripts:$PATH"
export PAPO_SYSTEM_BIN="$(cygpath -w "$MINGW_PREFIX/bin")"
python dist/build.py --build build/release --prefix build/release-deps
export PATH="$PWD/build/release-deps/bin:$PATH"
export TERMINFO="$(cygpath -m "$MINGW_PREFIX/share/terminfo")"
./build/release/papo-tui.exe
```

Skip clone and cd if already inside the source folder. The executable is
**build/release/papo-tui.exe**; keep **build/release/papo-backends**, the MSYS2
libraries and the private prefix available when running it locally.

For a folder that includes the required DLLs, font configuration, terminal data
and media helper, install the completed build:

```sh
cmake --install build/release --prefix "$PWD/build/windows-portable"
./build/windows-portable/papo-tui.exe
```

Keep the whole installed folder when copying it to another Windows machine of
the same architecture. MSYS2 and Python are needed to build, not to run that
installed folder. The ZIP/installer recipes use this same installation layout.

## macOS

macOS support covers **Apple Silicon (arm64)**: releases publish a disk image,
`papo-tui-<version>-macos-aarch64.dmg` (see the
[installation guide](docs/installation.md#macos)), and this section builds it
from source. CI builds and tests on macOS 15; older versions are untested, because the Homebrew libraries
come from the runner's own release. The terminal-only parts work as on Linux.
The clipboard uses the macOS pasteboard: copying goes through `pbcopy`, and
**Ctrl+V** reads files copied in Finder, images and text through `osascript`;
over SSH copying uses OSC 52 instead. Attaching (**Ctrl+O**/**📎**) and saving an
attachment open the Finder's dialogs, and the terminal's own picker over SSH.
Desktop notifications go to Notification Center through `PapoTUINotifier.app`,
a small application installed in `libexec/papo-tui` that posts them under the
name Papo TUI and reports clicks (macOS gives clicks only to an application);
the program then raises the terminal named by `__CFBundleIdentifier`. Unless the
terminal shows them itself (kitty), or when the notifier is missing or not
allowed, `osascript` posts them, listed as Script Editor and without clicks. Saved sessions go to the login
keychain, one generic password named **Papo TUI** for each account, beside a
marker in `~/.local/state/papo-tui`. Voice calls use Core Audio through GStreamer's
`osxaudio`, and sharing the screen captures a display with `applemedia`'s
`avfvideosrc`; the terminal application needs the Microphone and Screen Recording
permissions for them. The voice prefix builds GStreamer's OpenGL library with
Cocoa for `applemedia` and enables it in place of VA-API. The private ncurses installs its own terminal
database in the prefix and searches it before `/usr/share/terminfo`, which on
macOS dates from 2008 (X10 mouse reports, no `xterm-direct`); the app carries a
copy and points `TERMINFO_DIRS` at it.

Install the Xcode Command Line Tools (`xcode-select --install`) and
[Homebrew](https://brew.sh/). [dist/Brewfile](dist/Brewfile) lists the host
packages: the compiler uses Apple's clang, and Homebrew provides CMake, Ninja,
pkgconf, the autotools, OpenSSL and the GLib/Pango/Cairo/Fontconfig/librsvg
family. The private prefix builds ncurses, curl, FFmpeg, libmpv and the rest
itself, as on Linux, with VideoToolbox/AudioToolbox for FFmpeg and CoreAudio for
mpv; Homebrew's own ffmpeg and mpv are GPL builds and are not used. Python 3.10
or later is needed (`brew install python@3.13` for the CI version).

```sh
brew bundle --file dist/Brewfile
brew install ffmpeg-full python@3.13
export PATH="$(brew --prefix ffmpeg-full)/bin:$PATH"   # the tests' media need its WebP encoder
git clone https://github.com/prodesert22/papo-tui.git
cd papo-tui
python3.13 -m venv build/test-env
build/test-env/bin/python -m pip install --require-hashes -r requirements/ci-macos-py313.txt
export PATH="$PWD/build/test-env/bin:$PATH"
python dist/build.py --build build --prefix build/release-deps --variants release --build-only
./build/release/papo-tui
```

Skip clone and cd if already inside the source folder. CMake looks for the
`ffmpeg` command while configuring, because the tests use it; only the command
is used, and the private prefix keeps its own libraries ahead of Homebrew's on
`PKG_CONFIG_PATH`. `dist/build.py` also adds the keg-only Homebrew formulae
(`openssl@3`, `zlib`, `libffi`) to `PKG_CONFIG_PATH`; do the same when running
CMake by hand. It configures `PAPO_BUNDLE_RUNTIME=OFF`: the binary runs from the
build tree and needs the private prefix, but no library path variable.

To try a build on a Mac without compiling there, the macOS CI job also makes a
test disk image, `papo-tui-<version>-macos-aarch64-test.dmg`, and attaches it to
the run as the **macos-test-dmg-aarch64** artifact. In a release, once the
suite has passed, the same script with `--release` makes
`papo-tui-<version>-macos-aarch64.dmg`, which the release publishes. Locally, after a build:

```sh
python dist/macos_bundle.py --build build/release --prefix build/release-deps --output build/macos-test
```

It installs the build into `Papo TUI.app` (under `Contents/Resources/papo-tui`,
the same layout as the Linux archive), copies every library that is not part of
macOS, rewrites their references relative to each file, signs everything ad hoc
and adds a link to Applications. It then loads each library and module of the
app in a separate process and stops, naming the file and dyld's error, when
macOS would refuse one of them. It is not notarized by Apple, which needs a
paid developer account, and it has no update channel, and its `READ ME FIRST.txt` explains how to open it
with `xattr -dr com.apple.quarantine` and how to make the `papo-tui` command
available, by linking `Contents/Resources/papo-tui/bin/papo-tui` into
`/usr/local/bin`. Double-clicking the app opens the program in the default
terminal.

Replace `--build-only` with `--test-only` to run the tests after a build, or
omit both to do both. The test suite skips what needs a Linux desktop (D-Bus
notifications, the Secret Service keyring, the file portal) or the GNU toolchain
(the `--wrap` memory probe); the reasons are in
[tests/platforms.json](tests/platforms.json).

## Tests and build options

For Linux tests, install an **ffmpeg command-line executable** in addition to
the private FFmpeg libraries: `sudo apt install ffmpeg` on Debian/Ubuntu,
`sudo dnf install ffmpeg-free` on Fedora, `sudo pacman -S --needed ffmpeg` on
Arch, or `brew install ffmpeg-full` (first on PATH) on macOS. On RHEL, the executable must come from a repository that supplies it for
your RHEL version; the native binary build above does not require it.

Use **CPython 3.13** and the matching committed lock for the same Python
packages as CI. On Linux, from the dependency build shell:

```sh
python3.13 -m venv build/test-env
build/test-env/bin/python -m pip install --require-hashes -r requirements/ci-linux-py313.txt
build/test-env/bin/python dist/build.py --build build/ci --prefix build/release-deps --variants release
```

On Windows, use native CPython 3.13 in the selected MSYS2 shell and install
`requirements/ci-windows-py313.txt` into `build/test-env`. Run the same
`dist/build.py` command with `build/test-env/Scripts/python.exe`. On macOS, install
`requirements/ci-macos-py313.txt` into `build/test-env` the same way. The five
native OS/architecture combinations (Linux and Windows on x86_64 and ARM64, and
macOS on ARM64) run on every PR. Sanitizers and coverage
use separate Linux x86_64 jobs; CI never multiplies build and test concurrency
by starting three variants on one runner.

A native build like this one uses your distribution's compiler and libraries.
CI does not, so a native pass does not predict CI. Before pushing, run the CI
jobs themselves as described below.

### Reproduce CI locally

On GitHub, each Linux job runs inside one container image, and `tools/ci.py`
runs the same jobs in the same image on your machine. The image holds the whole
toolchain: Ubuntu 24.04 packages from a dated archive snapshot, GCC 13, CMake
3.31.6, Ninja 1.13.2, Clang 18's analyzer, CPython 3.13.18 with
`requirements/ci-linux-py313.txt`, actionlint, and every library from
`dist/dependencies.json`, already compiled. A job compiles only Papo TUI.

You need Docker with Buildx and Python 3.10 or newer on the host. Run every
command from the checkout or a worktree:

```sh
python3 tools/ci.py run                      # quality, release, sanitizers and coverage together
python3 tools/ci.py run quality              # formatting, lint, contract and workflow checks
python3 tools/ci.py run linux-release --stage build
python3 tools/ci.py run linux-sanitizers -- --case 'emojis-terminal/EmojiTerminal.test_grouping_survives_prepend_scroll_and_resize'
python3 tools/ci.py shell                    # interactive shell in the same image
```

The jobs are `quality`, `linux-release`, `linux-sanitizers` and
`linux-coverage`. With no job named, they all run in parallel and write their
logs to `build/toolchain/logs`. Builds go to `build/toolchain/<arch>/<variant>`,
apart from native builds; reports go to each build's `ci-logs`. Options after
`--` go to `dist/build.py`'s test stage, as in
[Select or reproduce a test](#select-or-reproduce-a-test). `quality` also
builds a release tree of its own in `build/toolchain/<arch>/analysis` and runs
Clang's static analyzer on it: the same optimized build that the release
packaging analyzes, so a finding that only shows there fails the pull request
first.

On GitHub, a pull request runs `linux-release` and `windows-release` in groups
of feature areas on each architecture, each group on its own runner with the
same 4 CPUs and 4 concurrent tests, so the jobs finish in a few minutes instead
of a quarter of an hour. `tests/ci_groups.json` lists the groups of each
platform and the areas of `tests/areas.json` each one runs, chosen so the jobs
last about as long; a group that takes longer runs in parts, such as Linux's
`media` in two. A test of several areas runs in the first group, in the order of
the file, that lists one of them, so every test runs in exactly one job. Each
job builds the variant and runs its group: its name says which, as in
**Linux (x86_64, conversations)** or **Build (windows, aarch64, messages-media)**.
`linux-sanitizers` runs in two parts, every second scenario in name order.

A local run without `--group` runs every test; to repeat what one job ran, pass
its group, and its part when the group has several:

```sh
python3 tools/ci.py run linux-release --stage test -- --group conversations
python3 tools/ci.py run linux-release --stage test -- --group media --shard 2/2
python3 tools/ci.py run windows-release --stage test -- --group messages-media
```

When the balance of the groups drifts, move areas between them in
`tests/ci_groups.json`; `tests/distribution` checks that each area belongs to
one group of each platform and that the workflow runs every group and part.

The image's name ends in a hash of the files it is built from. They are listed
in `IMAGE_INPUTS` in `tools/ci.py`: the Dockerfile in `dist/ci/`, the system
package list, the dependency locks and recipes, and the Python lock. The first
run downloads the published image for that hash from
`ghcr.io/prodesert22/papo-tui-ci`. When a change to those files has not been
published yet, the first run builds the image from your checkout instead, which
takes about 40 minutes. CI publishes the new image when the change is pushed,
and pulling it then gives you the same bytes.

Once an image was pulled or pushed, its id is recorded in
`build/toolchain/images.json`, and later runs use it without asking the
registry while the local image is still that one. An image that was only built
locally is not recorded, so every run still looks for the published one.
`--refresh` asks the registry anyway.

Each job runs as your user and, as on a GitHub runner, gets 4 CPUs and 16 GB
of memory. `--fast` lifts those limits so iteration uses every CPU; use a run
without it before pushing, because tests that depend on timing are checked
under the runner's limits. `--committed` tests a clean clone of `HEAD`, as
GitHub checks it out, without uncommitted or ignored files. `--fresh` discards
the job's previous build tree. `--full` runs the scheduled variant: every
scenario under sanitizers or coverage, and repeats of the timing-sensitive
scenarios.

To check that a GitHub run used the same tools as yours, compare the
environment each one recorded:

```sh
python3 tools/ci.py compare <run-id> --variant release
```

It lists the compiler, CMake, FFmpeg, fonts, Python packages and toolchain
image of both runs, and exits with an error when any of them differ.

To change the toolchain, edit one of the image's inputs, for example a version
in `dist/dependencies.json` or a package in `dist/linux-deps.sh`, and move
`APT_SNAPSHOT` in `dist/ci/Dockerfile` to a newer date when the system packages
should change. Then run any job: the new image is built locally and published
by CI after the push. An image tag is never overwritten. Linux ARM64 uses the
same Dockerfile on a native GitHub runner; running it locally on x86_64 needs
QEMU emulation and is much slower.

#### Windows

The Windows jobs use a pinned toolchain too. Instead of an image, it is an
archive of `C:\papo-ci`, published beside the Linux image as
`windows-<arch>-<hash>`. It holds MSYS2 with the packages listed in
`dist/windows/toolchain.json`, CPython 3.13.18 with
`requirements/ci-windows-py313.txt`, and the locked libraries, already
compiled. `dist/windows/toolchain.py` builds it, and its hash covers the inputs
listed in `TOOLCHAIN_INPUTS` in `tools/ci_windows.py`. The checkout is always
reached through `C:\papo-ci\src`, so a GitHub runner and your machine compile
the same paths.

MSYS2 has no dated package snapshots, so its packages are fixed when an archive
is built and stay fixed until an input changes. To take newer MSYS2 packages,
change `epoch` in `dist/windows/toolchain.json`. The list of installed packages
is kept in `C:\papo-ci\msys2-packages.txt`.

On Windows, run the job with any Python 3.12 or newer:

```sh
python tools/ci.py run windows-release
python tools/ci.py run windows-release --stage test -- --case windows-terminal
```

On Linux, the same command hands the job to the Windows 11 x86_64 VM described
below and follows its log. Windows ARM64 runs only on GitHub, with its own
pinned archive.

```sh
python3 tools/ci.py run windows-release
python3 tools/ci.py run linux-release windows-release   # Linux and Windows together
```

The VM is a [dockur/windows](https://github.com/dockur/windows) container named
`papo-windows`, using KVM, with 4 CPUs and 16 GB like a GitHub runner
(`CPU_CORES=4`, `RAM_SIZE=16G`): with more CPUs, timing differences seen on
GitHub do not show. Its folders are under `build/windows-vm` of the main
checkout. `storage` holds the disk. `oem` receives `tools/windows_vm/install.bat`
and `tools/windows_vm/loop.bat`, with the Python 3.13 installer and the MSYS2
base installer named in those scripts. `shared` is the VM's
`\\host.lan\Data`. On first logon, the VM installs Python and MSYS2 and
registers the job loop. `tools/ci.py` copies the files a commit would hold to
`shared/ci/<job>/src` and queues `shared/jobs/job.sh`. The VM then unpacks the
published Windows archive, or builds it the first time, and writes the log and
exit code beside the copy. Set `PAPO_WINDOWS_VM` to use a VM folder elsewhere,
and `PAPO_WINDOWS_CONTAINER` for another container name.

### Select or reproduce a test

Every unittest method has a stable CTest name. Graphics scenarios additionally
identify their protocol and, for panel composition, their panel. List configured
cases without downloading dependencies, compiling or executing them:

```sh
build/test-env/bin/python dist/build.py --build build/ci/release --list-tests
build/test-env/bin/python dist/build.py --build build/ci/release --test-only --suite terminal --test-jobs 2
build/test-env/bin/python dist/build.py --build build/ci/release --test-only --case 'emojis-terminal/EmojiTerminal.test_grouping_survives_prepend_scroll_and_resize'
```

Categories are `unit`, `integration`, `terminal`, `media`, `contract` and
`lifecycle`; `all` runs the profile's default selection. Release runs all
applicable cases, sanitizers run unit/integration/lifecycle cases, and coverage
runs unit/integration cases. Add `--full-instrumentation` to execute the entire
suite with sanitizers or coverage; the scheduled CI does this automatically.
`--suite all` with that option also reproduces the full instrumented suite.
`--jobs` limits compilation and `--test-jobs` limits concurrent test processes;
by default half the native CPUs, at least four, so 4-CPU CI runners keep four.
On a 24-CPU host the whole suite took about 4 minutes with 12 processes and
about 12 minutes with four; keep such comparisons under `build/reports/`.
Multiple local `--variants release,sanitizers,coverage` execute sequentially.
For separate compilation and test stages, run the build command with
`--build-only`, then repeat it with `--test-only`. On Windows, CI saves verified
dependencies between these stages, so test failures preserve the compiled
dependency cache; on Linux the dependencies are part of the toolchain image.

### Run only the tests a change affects

Every registration declares the feature areas it covers with `LABELS` in
`papo_add_test`, chosen from `tests/areas.json`; configuring fails for a missing
or unknown area. They become `area:<name>` CTest labels beside the layer labels
above. `--area` runs one or more areas, combined with `--suite` when given:

```sh
build/test-env/bin/python dist/build.py --build build/ci/release --test-only --area voice --area audio
build/test-env/bin/python dist/build.py --build build/ci/release --test-only --changed
build/test-env/bin/python dist/build.py --build build/ci/release --list-tests --changed main
build/test-env/bin/python tools/test_selection.py --build build/ci/release --files src/net/voice/client.c
```

`--changed [BASE]` (default `dev`) compares the working tree, including
uncommitted and untracked files, with the merge base and prints why each file
selects its tests. A test depends on:

- the sources compiled into every executable, library and module its command
  runs, read from the CMake File API code model; headers and `.inc` files reach
  them through `#include`;
- its Python script and the repository modules that script imports;
- other repository files named in its command.

The `paths` rules in `tests/areas.json` refine this, first match wins: a list of
areas keeps only the dependent tests in those areas (or the whole area when no
test uses the file directly), `[]` means no tests (documentation) and `"*"` runs
everything (CMake, locks, fixtures). A file that no test uses and no rule covers
also runs everything. Add a rule when a new self-contained feature appears;
shared screens such as the conversation drawing code have no rule, so they run
every test that starts the application. Feature rules are deliberately narrower
than reachability: a voice change skips terminal tests that start the
application without exercising calls. Use the selection while iterating; run the
complete suite before a merge, and CI always runs it. `tests/distribution` and
`tools/quality.py` are not CTest cases and still run separately.

The first configure only requests the code model; `dist/build.py` creates the
request before configuring, and the selector reconfigures once when an existing
build has none. CTest 3.29 or newer receives the list through
`--tests-from-file`; older versions get an equivalent `-R` expression.

CTest remains available directly:

```sh
ctest --test-dir build/ci/release --output-on-failure --parallel 2 --output-junit results.xml
ctest --test-dir build/ci/release --output-on-failure --repeat until-fail:10 -R 'test_grouping_survives_prepend_scroll_and_resize'
ctest --test-dir build/ci/release --output-on-failure -L '^area:voice$'
python tools/quality.py
```

Terminal tests drive `papo-tui-test`, built with `BUILD_TESTING` and never
installed: the same objects as `papo-tui` plus `src/app/test_sync.c`, which takes
the place of the empty `test_sync_none.c` every other target gets. Started by the
harness with `PAPO_TEST_SYNC=1` on a terminal, it writes private `OSC 7777`
messages made of numbers only (`tests/support/terminal_sync.py`): when the first
screen can be drawn, when each frame begins and ends, how many network requests
and how much local work (worker tasks, media waiting for a download) are still
running, and when the input before a marker was handled. `send()` and `click()`
write the keys followed by a marker, a private character, and return after the
program acknowledged it and settled. `resize()` waits for a frame at the new size.
`read()` returns once every marker was acknowledged, no frame is half written and
the work has finished, except the requests a fixture keeps waiting on purpose
with `MockServer.withhold()` or `hold()`: the test decides when those answer.
A wait that runs out fails with what the program last said, its output and its
screen. Inside a paste, or after an unfinished escape sequence, no marker is sent;
`send_raw()` types without a marker for tests of timing itself. `poll()` returns
when its time is up and is only for measuring output while it flows, as the
playback cadence checks do. Tests of the executable itself, `message-send-product`
and Windows, where ConPTY is not synchronized yet, drive `papo-tui` with
`sync=False`: `read()` then returns only when output has paused, which does not
tell an answer still on its way from one that never comes, so wait for the state
the next step depends on. `dist/package.py` refuses a package that contains
`papo-tui-test` or an executable that knows `PAPO_TEST_SYNC`. Shared terminal
helpers belong in `tests/support`, with explicit waits for visible state or
mock events. Test
modules must be importable without consuming arguments or starting services.
Register probe shutdown with the mock's `client_cleanup` so the client can
finish its HTTP/WS close handshake before the server and handlers stop.
New Python scenarios must appear exactly once in the CTest inventory. Platform
exclusions require a reason in `tests/platforms.json`; missing dependencies in
a required CI profile are failures. `tools/check_test_inventory.py --build`
checks discovery against actual registrations before the shared runner tests.

Static analysis uses **Clang 18** explicitly, independent of the system's default
Clang. Install `clang-tidy-18` and run `python tools/analyze.py --build
build/ci/release`. To use an equivalent executable elsewhere, pass
`--clang-tidy /absolute/path/to/clang-tidy` and record its version. Analyzer
upgrades require their own reviewed validation.

### Reports and timing

Each build's `ci-logs` contains stage timings, environment information, inventory,
JUnit results, a timing summary and all scenarios above **30 seconds**. Failed
Python cases also save safely escaped terminal output, the screen and HTTP
methods/paths under `Testing/Temporary/cases`. Credentials and cookies are
redacted. GitHub uploads these reports even when a job fails.
`preparation.json` measures dependency/resource preparation; `build-stages.json`
and `stages.json` distinguish compilation from test execution in split stages.

Synthetic FFmpeg media is prepared once per tool identity, verified by hashes,
and copied into each case's private directory. Test fonts are downloaded from
verified sources; raster tests use their own Fontconfig configuration. Initial
resource downloads need network access; mock HTTP tests use loopback servers.
Linux CI generates `pt_BR.UTF-8` for the decimal-locale scenario. For an existing
Linux test host, install its locale data and run `sudo localedef -i pt_BR -f UTF-8
pt_BR.UTF-8` if none of `pt_BR.UTF-8`, `de_DE.UTF-8` or `fr_FR.UTF-8` is available.
The FFmpeg CLI needs the `libwebp_anim` encoder to generate animated fixtures;
the application's own libraries perform the decoding checks.
PTY and graphics protocol results do not establish visual correctness in a real
emulator. Keep real-emulator visual evidence separate under `build/`.

To compare completed timing reports, use:

```sh
python tools/test_report.py --compare build/run-1/ci-logs/timings.json build/run-2/ci-logs/timings.json build/run-3/ci-logs/timings.json
```

To record the whole GitHub matrix after an attempt finishes, authenticate `gh`
and run `python tools/ci_timings.py RUN_ID --attempt ATTEMPT`. The report includes
elapsed workflow time, summed job time, each job result and the exact commit;
reports remain under `build/ci-reports`.

The periodic permission-reconciliation scenario deliberately exercises a real
30-second interval. Its reason is recorded in `tests/time_budgets.json`; other
cases over 30 seconds remain visible for investigation and subdivision.

Record cache state, CPU budget and profile alongside comparisons. Report the
whole matrix's elapsed time and runner minutes as well as individual test times;
a shorter job must not conceal omitted scenarios or failed attempts.

For synthetic playback cadence and terminal traffic comparisons, keep a baseline
binary with its matching `papo-backends` directory and run:

```sh
python tools/check_media_frame_rate.py --baseline /path/to/baseline/papo-tui \
    --binary build/local/papo-tui --large --output build/performance/frame-rate.json
```

The report identifies source and viewport sizes, CPU affinity, binary hashes and
keyboard observations. Graphics-protocol frames produce FPS measurements;
sampled TTY cell changes are reported separately and are not exact frame counts.
These are synthetic HTTP/PTY results, not visual inspection in a real emulator.
CI sets `PAPO_TEST_REQUIRED=1`: an ignored case fails unless its exact ID and
reason are declared for that platform in `tests/platforms.json`. Ad hoc local
runs still report capability skips explicitly.

### Measure unstable tests

One green run says little about a test that fails once in a hundred. Two
commands measure that on Linux, in the CI image and with a job's 4 CPUs and
16 GB:

```sh
python3 tools/ci.py stability linux-release --runs 20
python3 tools/ci.py stress 'session-terminal/SessionTerminal.test_refresh_revocation_returns_editable_login' --copies 64 --runs 300
```

`stability` repeats a whole job. `stress` repeats one scenario, `--copies` at a
time, which shows races that need a busy machine; `--copies 1` runs it alone. It
refuses several copies of a scenario that CTest never runs beside others that
share its resources. Each run keeps the scenario's own time limit.

Both test a frozen copy of the checkout, including uncommitted files, so you can
go on editing while they run. Nothing is committed: the copy is identified by
its commit and a hash of its files, and is refused if it changed later. `--ref`
measures a commit instead, even one older than these commands, when its
toolchain image is published or local. Neither command builds an image, and
both stop when less than 20 GiB of disk are free.

Neither command retries anything:

- A series counts an attempt as **clean** only when every case the build
  registers ran exactly once and passed, or skipped itself as it declares. A
  failed, missing, repeated, unexpected or never started case, a process killed
  for lack of memory or unreadable results make it **failed**.
- An attempt that does not finish is **interrupted**. Its cases prove nothing,
  and it ends a streak of clean runs, so stopping a run that is going badly does
  not hide it.
- An attempt that Docker could not start is **not-started**. It is recorded but
  does not count.
- An interrupted or not-started attempt stops the series. The same command
  continues it, up to `--runs` clean or failed attempts in total. A series
  refuses to continue with another source, toolchain, kernel or CPU layout;
  `--name` starts another one.
- `clean_rate_lower_bound_95` appears only when no attempt of the series failed
  or was interrupted. After a failure, fix its cause and start a new series:
  repeating the same revision until enough runs in a row are clean is retrying
  until it passes. The bound also assumes independent runs under the same
  conditions, so keep the machine free of other work. 60 clean runs support
  "at least 95% of full runs are clean" with 95% confidence. They do not prove
  that no rare failure is left, and say nothing about Windows.

Before and after each run, the results and CTest's recorded durations are moved
out of the build tree. With those durations, CTest starts the slowest tests
first. A build tree that is used again, as `tools/ci.py run` does, therefore
runs its tests in another order than the fresh checkout of a GitHub runner.

Results are under `build/stability`. A series in `series/<name>` holds
`attempts.jsonl` (every attempt), `cases.jsonl` (every case of every attempt,
with its source, toolchain, layout and load), `summary.json`, and the logs, JUnit
results and diagnostics of each attempt in `runs`. A stress run in
`stress/<time>-<source>-<case>` holds `results.jsonl`, `summary.json` and each
run's output and reports. The frozen copies and their build trees are in
`sources`. Nothing is deleted automatically.

`silent_timeouts` counts waits of the test harness that ran out without failing
their test: `resize`, when `papo-tui` did not redraw at the new size. The test
then went on with a screen that was not ready, so look there first when it fails
later. Each case's `result.json` lists its own.

### Voice call diagnostics

To diagnose a voice call against a real instance, set `PAPO_VOICE_DIAGNOSTICS`
to a file path, for example
`PAPO_VOICE_DIAGNOSTICS=build/voice-call.log ./build/papo-tui`. On Linux the
file is created with mode 0600. It records the voice signalling events, both SDP
descriptions, the transport and type of each local ICE candidate, the
microphone packet gate and, every 2 seconds, the RTP statistics:

- outbound packets sent;
- the server's receiver reports for your audio;
- inbound packets for each audio slot.

It also names what each screen is decoded and encoded with, the graphics
card's elements or the processor's: `screen decoder for line 0: vah264dec`,
`screen encoder: vah264enc, sized by vapostproc, 4000 kbit/s`, and a line for
each one that failed and gave its place to the next. When the computer's sound
goes with a shared screen it says so, and names each program whose sound it
takes by the sound server's number for its stream: `screen sound: what other
programs play`, `screen sound: program 167`, `screen sound: program 167 left:
…`.

ICE credentials, DTLS fingerprints, candidate addresses and connection
addresses are removed. Keep these files under `build/`.

### Video player diagnostics

To see whether the graphics card decodes a video, set `PAPO_VIDEO_DIAGNOSTICS`
to a file path, for example
`PAPO_VIDEO_DIAGNOSTICS=build/video.log ./build/papo-tui`. On Linux the file is
created with mode 0600. Each video opened adds `open hwdec auto-copy`, or
`open hwdec no` when **Aceleração por hardware** is unchecked, and libmpv's
answer follows as `decoder hwdec-current <name>`: `no` for the processor,
otherwise the interface in use, such as `vaapi-copy` or `d3d11va-copy`. Nothing
about what is played is recorded.

### Notification sounds

The notification and call sounds are synthesized by `tools/sound_assets.py` and
embedded through the generated `src/ui/media/sound_data.inc`; edit the recipes
in the script and run `python -m tools.sound_assets` to regenerate it. The
`sound-assets` test fails while the generated file is out of date. They play
through the `papo_sound_player` module in `papo-backends`, which keeps libmpv
out of the main binary. Set `PAPO_SOUND_LOG` to a file path to record one
`sound=<name>` line per sound; the sounds then play to libmpv's null output.

### Interface translations

The source text is Portuguese and serves as the message ID. Mark interface text
in C with `_("...")`, `C_("context", "...")` when the same Portuguese words need
different English ones, `P_("singular", "plural", count)` for counts, and
`N_()`/`NC_()` in static tables translated where they are used
(`src/model/text/translation.h`). Never mark text that comes from the server.
After marking or changing text, run:

```sh
python tools/translations.py
```

It merges the marked strings into `po/en.po`, keeping existing translations,
adding new ones with an empty `msgstr` and dropping removed ones, and regenerates
`src/model/text/translation_catalog.inc` from the complete entries. Translate
the empty entries in `po/en.po`, keeping the same `printf` conversions in the
same order, and run the command again. The `translations-catalogue` test fails
while any marked string is missing, untranslated, marked `fuzzy`, has different
conversions or the generated catalogue is out of date.

The catalogue is compiled in rather than loaded through gettext's libintl.
The language can then change immediately from Settings whatever the system
locale (gettext ignores `LANGUAGE` under the C locale), and no package format
has to install and locate `.mo` files or add libintl. The system language comes
from GLib's `g_get_language_names()`. `po/en.po` keeps the standard format, so
gettext editors can open it. Tests set `PAPO_LANGUAGE=pt`, so their Portuguese
assertions hold on hosts with any locale.

### Update check

A copy asks for `/releases/latest`, which GitHub answers with the newest final
release, unless **Aceitar versões beta** is on in Atualizações; it then lists the
newest releases of any kind and takes the highest version. The answer is
stored with the choice it was for, so changing the choice asks again.

`PAPO_UPDATE_API_URL` replaces the GitHub endpoint
(`https://api.github.com/repos/prodesert22/papo-tui`) with a stand-in, which
must also be served over HTTPS; a development build, which otherwise checks
only on request, then follows the daily schedule too. `tests/support/update_mock.py`
serves such a stand-in on the loopback with a certificate made by `openssl` and
trusted through `CURL_CA_BUNDLE`. The test terminals start the program with
`PAPO_UPDATE_CHECK=0`, so no suite asks GitHub for releases;
`tests/terminal/test_update_terminal.py` turns the check back on against the
stand-in. `tests/fixtures/update/` keeps real answers of the GitHub API,
reduced to the fields the client reads, for `tests/unit/test_update.c`.

`PAPO_UPDATE_CHANNEL`, honored only together with `PAPO_UPDATE_API_URL`, names
the kind of installation to pretend (a word of the table below), since a build
tree is none. With the stand-in, files are fetched from
`<PAPO_UPDATE_API_URL>/download/v<version>/<name>` and redirects may only stay
on its origin. `tests/terminal/test_update_download.py` covers the download.

#### What installed copies expect from a release

The client reads `tag_name`, `draft` and `prerelease` of each release and, of
the chosen one, the `name`, `size` and `digest` of one asset. Keep these stable:

- Tags stay in the `vMAJOR.MINOR.PATCH[-(alpha|beta|rc).N]` form that
  `dist/release.py` enforces. A release with any other tag is invisible to
  installed copies.
- Asset names stay as below, with `<v>` the version without the `v` and
  `<arch>` either `x86_64` or `aarch64`. A copy looks for exactly the name of
  its own channel and downloads it from
  `https://github.com/prodesert22/papo-tui/releases/download/v<v>/<name>`; under
  any other name it only shows the release page.
- GitHub must list the asset with a `sha256:` digest (it computes one for every
  uploaded file) and it must be at most 256 MiB.
- The release must publish `SHA256SUMS`, made by `dist/checksums.py` after every
  asset is in place, and `SHA256SUMS.asc`, its armored detached signature by the
  release key:

  ```sh
  python3 dist/checksums.py build/release
  gpg --local-user AA09D90E15477426DAFDF09830F85714E3323D6B --armor --detach-sign \
      --output build/release/SHA256SUMS.asc build/release/SHA256SUMS
  ```

  Installed copies fetch both before any package and refuse the release
  without them, when the signature is not that key's, or when `SHA256SUMS` does
  not list the package with the digest GitHub reports. A file uploaded or
  replaced after the manifest was signed is therefore refused: sign last.

| Channel word | Asset |
| --- | --- |
| `deb-ubuntu` | `papo-tui-<v>-ubuntu-<arch>.deb` |
| `deb-debian` | `papo-tui-<v>-debian-<arch>.deb` |
| `rpm-fedora` | `papo-tui-<v>-fedora-<arch>.rpm` |
| `arch` | `papo-tui-<v>-arch-<arch>.pkg.tar.zst` |
| `appimage` | `PapoTUI-<v>-linux-<arch>.AppImage` |
| `tarball` | `papo-tui-<v>-linux-<arch>.tar.gz` |
| `flatpak` | `papo-tui-<v>-flatpak-<arch>.flatpak` |
| `termux` | `papo-tui-<v>-termux-aarch64.deb` |
| `windows-installer` | `papo-tui-<v>-windows-<arch>-setup.exe` |
| `windows-zip` | `papo-tui-<v>-windows-<arch>.zip` |

The public half of the release key is built into the program as
`src/net/update_key.h` (the RSA numbers only, as a DER SubjectPublicKeyInfo);
`src/net/signature.c` reads the signature packet and OpenSSL's libcrypto does
the arithmetic. Only what `gpg --armor --detach-sign` produces with an RSA key
is read: one version 4 signature over a binary document, with SHA-256 or
SHA-512. `tests/unit/test_signature.c` verifies the real `SHA256SUMS` and
`SHA256SUMS.asc` of 1.0.0-beta.2 with that key. Copies already installed trust
only the key they were built with, so a new key has to be introduced by a
release signed with the old one, and a release signed with any other kind of
key (Ed25519, for example) is refused by them. With the stand-in for GitHub,
`PAPO_UPDATE_KEY` names the DER file of the key to trust instead, since nobody
else can sign with the real one.

`dist/package.py` writes the channel word into each package it makes, as
`share/papo-tui/install-channel` under the installation prefix
(`src/platform/install.c` reads it). Packages without the file are recognized by
what they show: `FLATPAK_ID`, `TERMUX_VERSION`, `APPIMAGE` with `APPDIR` holding
the executable, an Inno Setup uninstaller beside the executable, or the
distribution in `/etc/os-release` for a copy under `/usr`. A copy unpacked from
a portable archive without the word is not offered a download.

The portable archive must be made with `--formats tarball`, after the common
packaging build on Ubuntu 24.04:

```sh
python dist/package.py --build build/package --output build/artifacts \
    --formats tarball --arch x86_64 --flavor ubuntu --dependency-prefix build/release-deps
```

It holds the installed tree under one folder, `papo-tui-<v>/`, with the word
`tarball` inside. A copy that updates itself accepts only that shape: the
folder of the expected version, `bin/papo-tui`, the word, and no link or entry
leaving the folder (`src/platform/self_install.c`,
`tests/unit/test_self_install.c`). An archive packed by hand without the word is
downloaded and then refused. `dist/linux-release.sh` makes it on Ubuntu;
`dist/release.py` does not list this format yet.

Before replacing a folder the program checks that every name at its top and
one level down (`bin/…`, `lib/…`, `share/…`) also exists in the new tree, so a
folder shared with other software is never renamed away. A release that drops
one of those names makes copies of the previous version refuse to update
themselves; they then keep the new tree and say where it is.

With the stand-in for GitHub, `PAPO_UPDATE_TARGET` names the AppImage file or
the unpacked folder that `PAPO_UPDATE_CHANNEL=appimage` or `tarball` pretends
to be; `tests/terminal/test_update_install.py` replaces both in temporary
folders.
`tests/unit/test_install.c` checks every name against the files of a real
release, and `tests/distribution/test_distribution.py` checks that the script
and the program know the same words.

### Update test dependencies

`requirements-dev.txt` is the input; the native CI locks include transitive
versions and hashes. Use the maintained uv resolver for Linux/Windows/macOS markers
without depending on the host's default Python encoding or package environment:

```sh
python -m pip install -r requirements/lock-tools.txt
python tools/lock_requirements.py
```

Name one or more locks (`linux`, `windows`, `macos`) to regenerate only those and
leave the others' pins unchanged. Review the generated locks and validate them on
all five native targets. The
lock generator is a development tool; it adds no runtime dependency to Papo TUI.
Keep the C dependency recipes and resource manifests synchronized with their
hashes. A cached compiled dependency is revalidated against its source, recipe,
compiler, architecture and installation prefix before reuse.

| CMake option | Effect |
| --- | --- |
| `BUILD_TESTING=OFF` | Compile the application without test executables |
| `PAPO_RELEASE_BUILD=ON` | Display the version without `-dev` |
| `PAPO_NATIVE_FILE_DIALOGS=OFF` | Always use the terminal file picker |
| `PAPO_DESKTOP_SESSIONS=OFF` | Disable credential-store session recovery |
| `PAPO_DESKTOP_NOTIFICATIONS=OFF` | Disable desktop popups |
| `PAPO_SANITIZERS=ON` | Enable ASan/UBSan on supported Linux compilers |
| `PAPO_COVERAGE=ON` | Enable coverage instrumentation with GCC on Linux |
| `PAPO_BUNDLE_RUNTIME=ON` | Copy runtime libraries during installation; not available on macOS yet, where configuring with it stops with an error |

The `debug`, `release`, `sanitizers` and `coverage` CMake presets are available.
Pass the same `CMAKE_PREFIX_PATH` and `Python3_EXECUTABLE` when configuring one.
The release preset enables `PAPO_RELEASE_BUILD`; sanitizer/coverage presets are
for Linux development. Installed Linux runtime bundles also require **patchelf**
on the build host.

## Packaging and releases

All examples below use the current version **0.5.0** and **x86_64**. For ARM64,
run on an ARM64 build host and replace the architecture argument with
**aarch64**. The `--arch` option checks the built binaries; it does not set up
cross-compilation. Use a separate native build for each OS/architecture.

| Output | Build host | Additional packaging tools |
| --- | --- | --- |
| Linux binary `papo-tui` | Linux | None beyond the source-build requirements |
| [`.deb`](#debian-and-ubuntu-deb) | Ubuntu 24.04 or Debian 13 | CPack, dpkg-dev, patchelf |
| [`.rpm`](#fedora-rpm) | Fedora 44 | CPack, rpm-build, DNF source download plugin, patchelf |
| [`.pkg.tar.zst`](#arch-linux-package) | Ubuntu 24.04 release recipe | makepkg, pacman-package-manager, zstd |
| [`.AppImage`](#appimage) | Ubuntu 24.04 release recipe | patchelf; verified appimagetool downloaded automatically |
| [`.flatpak`](#flatpak-bundle) | Linux | flatpak, flatpak-builder, Freedesktop 26.08 SDK/runtime |
| Windows executable `papo-tui.exe` | Windows 11 | None beyond the MSYS2 source-build requirements |
| [Portable `.zip`](#windows-zip-and-installer) | Windows 11 | Python's standard ZIP support |
| [Installer `-setup.exe`](#windows-zip-and-installer) | Windows 11 | Verified Inno Setup compiler |
| [Termux `.deb`](#termux-android-arm64) | Official Termux package builder | Android NDK and Termux package dependencies |

Native package recipes include runtime libraries, their licenses and source
provenance. Keep the dependency prefix and `build/source-cache` created by the
bootstrap. A binary built with system media libraries or without runtime
bundling is not a valid input for these release recipes.

### Termux (Android ARM64)

Use the official [Termux package build system](https://github.com/termux/termux-packages)
to create an Android/Bionic package. This is separate from the glibc Linux DEB.
From a checkout of that build system, copy this repository's recipe and run:

```sh
mkdir -p packages/papo-tui
cp /path/to/papo-tui/dist/termux/build.sh packages/papo-tui/
./scripts/run-docker.sh ./build-package.sh -I -a aarch64 papo-tui
```

The recipe pins the v1.0.0 source archive and its SHA-256. It targets Android 9
(API 28), uses published Termux dependencies and disables desktop credential
storage, desktop notifications and native desktop file dialogs. The Termux
ncurses package contains a patched 6.5 snapshot; the recipe permits that version
without lowering the desktop requirement. Cross configuration enables the curl
WebSocket probe result because the Termux libcurl package provides that feature.
The post-install step checks `--version` and `--help` using the build system's
Android runtime emulation; it does not replace testing on an Android device.
The resulting DEB is written under the build system's `output/` directory.

Termux does not publish the Unicode segmentation library on every repository,
so the recipe builds `libunibreak` from the source locked in
`dist/dependencies.json` and links it statically. The private build directory
is added to `CMAKE_FIND_ROOT_PATH`, because CMake otherwise selects the shared
library of the build environment. The package therefore declares no
`libunibreak` dependency and its program records no `libunibreak.so`
requirement; the upstream license travels with the package.

### Prepare a Linux packaging build

On Ubuntu 24.04, Debian 13 or Fedora 44, prepare the full packaging environment:

```sh
sh dist/linux-deps.sh
python3 -m venv build/package-env
build/package-env/bin/python -m pip install -r requirements-dev.txt
export PATH="$PWD/build/package-env/bin:$PATH"
python dist/build.py --build build/package --prefix build/release-deps
./build/package/papo-tui --version
```

The setup script installs development/packaging tools and enables Debian source
repositories for source collection. Fedora uses `dnf5-plugins` for source RPM
downloads. The build script prepares locked dependencies and font resources,
enables `PAPO_RELEASE_BUILD` and `PAPO_BUNDLE_RUNTIME`, compiles and runs CTest.
The version command should print **papo-tui 0.5.0**.

Use the same Python environment for the following commands. Run packaging as
your regular user; the Arch recipe's makepkg refuses root. Each command writes
to **build/artifacts** and also creates the application source archive and a
dependency-source archive. `python dist/package.py --help` lists all options.

### Debian and Ubuntu DEB

After the packaging build on **Ubuntu 24.04**:

```sh
python dist/package.py --build build/package --output build/artifacts \
    --formats deb --arch x86_64 --flavor ubuntu --dependency-prefix build/release-deps
sudo apt install ./build/artifacts/papo-tui-0.5.0-ubuntu-x86_64.deb
papo-tui --version
```

On **Debian 13**, build in Debian and use:

```sh
python dist/package.py --build build/package --output build/artifacts \
    --formats deb --arch x86_64 --flavor debian --dependency-prefix build/release-deps
sudo apt install ./build/artifacts/papo-tui-0.5.0-debian-x86_64.deb
papo-tui --version
```

### Fedora RPM

After the packaging build on **Fedora 44**:

```sh
python dist/package.py --build build/package --output build/artifacts \
    --formats rpm --arch x86_64 --flavor fedora --dependency-prefix build/release-deps
sudo dnf install ./build/artifacts/papo-tui-0.5.0-fedora-x86_64.rpm
papo-tui --version
```

The packaged glibc baseline follows the build host. This creates a Fedora RPM,
not an RPM targeted at RHEL. Use Flatpak for the documented RHEL installation.

### Arch Linux package

The repository's Arch release recipe packages the runtime bundle built on
**Ubuntu 24.04**, then verifies installation on Arch. Its source-provenance
collector supports Debian/Fedora packaging hosts and Windows; it does not
collect native Arch library sources. A local binary can still be compiled
directly on Arch using the earlier instructions.

On the Ubuntu packaging host, after the common build:

```sh
sudo apt install makepkg pacman-package-manager zstd
python dist/package.py --build build/package --output build/artifacts \
    --formats arch --arch x86_64 --flavor ubuntu --dependency-prefix build/release-deps
```

Copy **build/artifacts/papo-tui-0.5.0-arch-x86_64.pkg.tar.zst** to the matching
Arch system and install it with:

```sh
sudo pacman -U ./papo-tui-0.5.0-arch-x86_64.pkg.tar.zst
papo-tui --version
```

For Arch Linux ARM, build the Ubuntu AArch64 bundle natively and use
`--arch aarch64`.

### AppImage

After the common packaging build on **Ubuntu 24.04**:

```sh
python dist/package.py --build build/package --output build/artifacts \
    --formats appimage --arch x86_64 --flavor ubuntu --dependency-prefix build/release-deps
chmod +x build/artifacts/PapoTUI-0.5.0-linux-x86_64.AppImage
APPIMAGE_EXTRACT_AND_RUN=1 ./build/artifacts/PapoTUI-0.5.0-linux-x86_64.AppImage --version
```

The tool downloads and verifies the appimagetool pinned in `dist/tools.json`.
The version check above runs without FUSE. This Ubuntu-built AppImage requires
**glibc 2.39+** on its destination system. To generate the Ubuntu DEB, AppImage
and Arch package together, use `--formats deb,appimage,arch` after installing
the Arch packaging tools.

### Flatpak bundle

Install **flatpak**, **flatpak-builder** and a D-Bus session runner on Linux.
For example, on Ubuntu/Debian:

```sh
sudo apt install flatpak flatpak-builder dbus-daemon python3-venv
python3 -m venv build/package-env
build/package-env/bin/python -m pip install -r requirements-dev.txt
export PATH="$PWD/build/package-env/bin:$PATH"
flatpak remote-add --user --if-not-exists flathub https://dl.flathub.org/repo/flathub.flatpakrepo
flatpak install --user flathub org.freedesktop.Platform//26.08 org.freedesktop.Sdk//26.08
export GITHUB_REPOSITORY=prodesert22/papo-tui
export PYTHON="$PWD/build/package-env/bin/python"
dbus-run-session -- sh dist/flatpak/build.sh x86_64 0.5.0
```

On Fedora install the host tools with
`sudo dnf install flatpak flatpak-builder dbus-daemon python3-pip`; on Arch use
`sudo pacman -S --needed flatpak flatpak-builder dbus python python-pip`.
Flatpak builds its own dependencies inside the SDK and does not need the native
packaging build. The recipe installs the generated application for smoke tests
and uninstalls it afterward; use a separate build account if the application
is already installed in your account.

Outputs are **build/artifacts/papo-tui-0.5.0-flatpak-x86_64.flatpak** and the
corresponding **-sources.tar.gz**, plus the application source archive. To use
the resulting bundle after the tests:

```sh
flatpak install --user ./build/artifacts/papo-tui-0.5.0-flatpak-x86_64.flatpak
flatpak run io.github.prodesert22.PapoTUI
```

### Windows ZIP and installer

First complete the **Windows 11** source build above in CLANG64 or CLANGARM64.
It produces **build/release/papo-tui.exe** and a release tree ready for packaging.
In the same MSYS2 shell, create a portable ZIP:

```sh
python dist/package.py --build build/release --output build/artifacts \
    --formats zip --arch x86_64 --flavor windows --dependency-prefix build/release-deps
```

The result is **build/artifacts/papo-tui-0.5.0-windows-x86_64.zip**. It contains
the executable, DLLs, terminal/font data and `papo-backends`; extract the whole
ZIP before running `papo-tui.exe` from PowerShell.

To produce the installer executable as well, download and install the
checksum-verified Inno Setup into `build/inno`, then package:

```sh
export ISCC="$(python dist/windows/tools.py | tail -1)"
python dist/package.py --build build/release --output build/artifacts \
    --formats zip,installer --arch x86_64 --flavor windows --dependency-prefix build/release-deps
python dist/windows/verify.py --artifacts build/artifacts --version 0.5.0 --arch x86_64
```

The installer is **build/artifacts/papo-tui-0.5.0-windows-x86_64-setup.exe**.
The verification command extracts/tests the ZIP and checks installer
installation, upgrade and removal in a temporary directory. Use
`--formats installer` to generate only setup; the verification command requires
both ZIP and installer. For ARM64, use the CLANGARM64 build and `aarch64` in
both commands. The package tool also writes the application and dependency
source archives.

To build every Linux and Windows package of an existing release tag on
GitHub's native x86_64 and ARM64 runners, which also covers Windows on ARM64
that a x86_64 host cannot emulate, run the **Release packages** workflow by
hand:

```sh
gh workflow run release-packages.yml -f tag=v1.0.0
gh run download <run-id> --pattern 'packages-*'
```

`-f systems=linux` or `-f systems=windows` packages only that system.

Linux runs the steps of a release in CI, `dist/ci_linux.py` included, except
that each distribution builds without running the suite again: CI ran it on
the same tree in its toolchain, while some media tests fail in the plain
distribution containers. Each package is then installed and the installed
program tested, as for the 1.0.0 pre-releases. Each Windows architecture builds
and tests in its pinned toolchain, as in CI, then runs
`dist/windows/package-release.sh`, with the runner's WSL launcher removed so
that the native Python finds the toolchain's `bash`. Both check that the tag
names the checked-out version. The tooling that runs on the runner itself,
`dist/release.py`, `dist/assemble.py`, `dist/arch/verify.sh` and
`dist/windows/verify.py`, comes from the
workflow's revision, so its fixes also apply to older tags; the program and its
packages come from the tag alone. The packages come back as the
`packages-<system>-<arch>` artifacts, unsigned; the workflow publishes nothing.

### Complete Linux release matrix and checksums

On a native Ubuntu runner, install **Docker Engine**, enable access to its
daemon for the build user, and install Flatpak/Builder. The pipeline clones the
current **committed HEAD**, so commit the source to be packaged first.

```sh
sudo apt install flatpak flatpak-builder dbus-daemon python3-venv libarchive-tools
python3 -m venv build/package-env
build/package-env/bin/python -m pip install -r requirements-dev.txt
export PATH="$PWD/build/package-env/bin:$PATH"
export GITHUB_REPOSITORY=prodesert22/papo-tui
export SOURCE_DATE_EPOCH="$(git show -s --format=%ct HEAD)"
docker info
python dist/ci_linux.py --prepare
python dist/ci_linux.py --arch x86_64 --version 0.5.0 --jobs 4 --workers 2
```

Install Docker using its [Ubuntu instructions](https://docs.docker.com/engine/install/ubuntu/).
The pipeline uses Ubuntu 24.04, Debian 13 and Fedora 44 containers, plus the
Flatpak SDK. It builds/tests the packages, verifies package installation and
assembles them into **build/artifacts**. Logs are under
**build/release-tasks/logs**. Run separately on AArch64 for the ARM64 artifacts;
the pipeline does not cross-compile them.

After assembling **all** required Linux and Windows artifacts for both
architectures into one directory, validate the complete release and create
**SHA256SUMS**:

```sh
python dist/release.py v0.5.0 --assets build/artifacts
```

This final check requires the complete asset set, including the source archive
`papo-tui-<version>-source.tar.gz`; it rejects missing or extra artifacts, so
the dependency and Flatpak `*sources.tar.gz` archives, which are never
published, must be left out. It does not publish a release. For a
single local package, use its per-format commands above without this final
all-platform check.

To generate checksums manually for any local selection of packages, run:

```sh
python3 dist/checksums.py build/artifacts
python3 dist/checksums.py build/artifacts --check
```

Replace `build/artifacts` with your package directory, for example
`build/manual-0.5.0/assets`. The script requires only Python's standard library.
It writes `SHA256SUMS` in that directory, covering all regular files directly
inside it, sorted by filename. Subdirectories and the manifest itself are
excluded; symbolic links are rejected. Running it again replaces the manifest.
`--check` verifies both the hashes and the file list without rewriting it.
You can also verify with `cd build/artifacts && sha256sum --check SHA256SUMS`.
Generate the manifest after the packages are finalized and distribute it
alongside them. This manual command does not validate release completeness.

Prepare versions on `dev` and open a pull request to `main`. Release-preparation
commit titles use English and start with `Release MAJOR.MINOR.PATCH: ...`.
Update CMakeLists.txt, CHANGELOG.md and the complete versioned release notes,
consolidating Unreleased and leaving it empty in the same commit.

Before merging, rehearse the release on the pull request's branch:

```sh
gh workflow run release.yml --ref release-1.0.2
```

The rehearsal checks the version and its notes as the tag will, then runs the
release's builds, tests and packages on every target, without creating a tag
or a release. Merging into `main` releases nothing by itself. After the merge,
sign an annotated tag on the merge commit and push it:

```sh
git switch main && git pull --ff-only
git tag --sign v1.0.2 --message "Papo TUI 1.0.2"
git push origin v1.0.2
```

The tag runs the Release workflow. It refuses a tag whose signature GitHub does
not verify, a final tag whose commit is not on `main`, and a tag that differs
from the CMake version or has no notes. It builds, tests and packages every
target, then creates a **draft** release with the packages, the source archive
and `SHA256SUMS`. The sources of the dependencies are never release assets: they
stay in the run's `sources-*` artifacts, which expire, so keep a copy of them.
A published release is never replaced.

Build the Termux package from the tag (see [Termux](#termux-android-arm64)),
setting `TERMUX_PKG_VERSION` and `TERMUX_PKG_SHA256` in the copied recipe to the
tag and its archive,
`https://codeload.github.com/prodesert22/papo-tui/tar.gz/refs/tags/v1.0.2`.
Then sign the release on the machine that holds the release key:

```sh
dist/sign-release.sh v1.0.2 /path/to/termux-packages/output/papo-tui_1.0.2_aarch64.deb
```

It needs gh, Docker, Python 3 and gpg with the key's passphrase cached by
gpg-agent. It downloads the draft into `build/sign-v1.0.2`, signs the DEBs with
debsigs, the RPMs with rpmsign, the Flatpak commits, the Arch packages with a
detached `.sig` and every file with an armored `.asc`, and writes `SHA256SUMS`
and its signature. It then checks each signature, that signing changed nothing
but signatures, that the x86_64 packages install and that the files are the
release's set. It publishes nothing: it prints the two commands that replace the
draft's files with the signed ones and publish the draft.

A pre-release such as **0.6.0-beta.1** comes from its own branch instead of
`main`. In CMakeLists.txt, keep the next version in `project(... VERSION 0.6.0)`
and set `PAPO_VERSION_PRERELEASE` to `alpha.N`, `beta.N` or `rc.N`; leave it
empty for the final release. Add `releases/v0.6.0-beta.1.md`, without a
CHANGELOG.md entry and without emptying Unreleased, which the final release
consolidates. Commit, push the branch, then push a signed tag at that commit:

```sh
git tag --sign v0.6.0-beta.1 --message "Papo TUI 0.6.0-beta.1"
git push origin v0.6.0-beta.1
```

The tag runs the same builds, tests and packages as a final release and drafts
a GitHub pre-release, which publishing never makes the latest release.
Package versions keep the label where each format orders it before the final
version: `0.6.0~beta.1` in DEB and RPM, `0.6.0beta1` in the Arch package and
`0.6.0-beta.1` in file names and `papo-tui --version`.
