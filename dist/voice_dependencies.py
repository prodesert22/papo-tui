"""Minimal, shared native/Flatpak voice dependency build options."""


def cmake_options(name):
    if name == "abseil-cpp":
        # Static PIC avoids a public C++ ABI and MinGW component DLL mismatches.
        return [
            "-DBUILD_SHARED_LIBS=OFF",
            "-DCMAKE_POSITION_INDEPENDENT_CODE=ON",
            "-DCMAKE_CXX_STANDARD=17",
            "-DABSL_PROPAGATE_CXX_STD=ON",
            "-DABSL_BUILD_TESTING=OFF",
        ]
    return []


def libvpx_options(prefix=None, *, windows=False, arm64=False):
    """libvpx's own configure: static PIC, linked into the vpx plugin only."""
    options = [] if prefix is None else ["--prefix=" + prefix, "--libdir=" + prefix + "/lib"]
    options += [
        "--enable-pic",
        "--enable-static",
        "--disable-shared",
        "--enable-vp8",
        "--enable-vp9",
        "--enable-runtime-cpu-detect",
        "--disable-examples",
        "--disable-tools",
        "--disable-docs",
        "--disable-install-docs",
        "--disable-install-bins",
        "--disable-install-srcs",
        "--disable-unit-tests",
    ]
    if windows:
        options.append("--target=" + ("arm64-win64-gcc" if arm64 else "x86_64-win64-gcc"))
    return options


def meson_options(name, *, windows=False, macos=False):
    options = {
        "opus": ["-Dtests=disabled", "-Ddocs=disabled", "-Dintrinsics=disabled", "-Dasm=disabled"],
        "libsrtp": [
            "-Dcrypto-library=openssl",
            "-Dcrypto-library-kdf=disabled",
            "-Dtests=disabled",
        ],
        "webrtc-audio-processing": [],
        "gstreamer": ["-Dtools=enabled", "-Dtests=disabled", "-Dintrospection=disabled"],
        "gst-plugins-base": [
            "-Daudioconvert=enabled",
            "-Daudiomixer=enabled",
            "-Daudioresample=enabled",
            "-Daudiotestsrc=enabled",
            "-Dvolume=enabled",
            "-Dopus=enabled",
            # Screen sharing: raw frames in and out, frame pacing and test sources.
            "-Dapp=enabled",
            "-Dvideoconvertscale=enabled",
            "-Dvideorate=enabled",
            "-Dvideotestsrc=enabled",
            "-Dtests=disabled",
            "-Dintrospection=disabled",
        ]
        # macOS: applemedia, which captures the displays, needs the OpenGL integration library.
        + (
            ["-Dgl=enabled", "-Dgl_api=opengl", "-Dgl_platform=cgl", "-Dgl_winsys=cocoa"]
            if macos
            else []
            if windows
            else ["-Dalsa=enabled"]
        ),
        "libnice": [
            "-Dgstreamer=enabled",
            "-Dcrypto-library=openssl",
            "-Dtests=disabled",
            "-Dexamples=disabled",
            "-Dintrospection=disabled",
        ],
        "gst-plugins-good": [
            "-Dautodetect=enabled",
            "-Dlevel=enabled",
            "-Drtp=enabled",
            "-Drtpmanager=enabled",
            "-Dvpx=enabled",
            "-Dtests=disabled",
        ]
        + (
            ["-Dosxaudio=enabled"]
            if macos
            else []
            if windows
            else [
                "-Dpulse=enabled",
                "-Dximagesrc=enabled",
                "-Dximagesrc-xshm=enabled",
                "-Dximagesrc-xfixes=enabled",
                "-Dximagesrc-xdamage=enabled",
            ]
        ),
        "gst-plugins-bad": [
            # H.264 for screen sharing: OpenH264 on the processor, and the
            # parser its packets go through.
            "-Dopenh264=enabled",
            "-Dvideoparsers=enabled",
            "-Dwebrtc=enabled",
            "-Dwebrtcdsp=enabled",
            "-Ddtls=enabled",
            "-Dsrtp=enabled",
            "-Dsctp=enabled",
            "-Dsctp-internal-usrsctp=enabled",
            "-Dtests=disabled",
            "-Dintrospection=disabled",
            "-Dgpl=disabled",
        ]
        # Linux: the graphics card's decoders, encoder and sizing through VA-API. macOS:
        # VideoToolbox's decoders and encoder, and AVFoundation's screen capture.
        + (
            ["-Dwasapi2=enabled", "-Dwinscreencap=enabled"]
            if windows
            else ["-Dapplemedia=enabled", "-Dgl=enabled"]
            if macos
            else ["-Dva=enabled"]
        ),
    }
    return options.get(name, [])
