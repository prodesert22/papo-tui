find_package(PkgConfig REQUIRED)
pkg_check_modules(CURL REQUIRED IMPORTED_TARGET libcurl>=7.86)
pkg_check_modules(JANSSON REQUIRED IMPORTED_TARGET jansson>=2.14)
# libcurl's own TLS library on Linux and Termux; it checks the signature of releases.
pkg_check_modules(CRYPTO REQUIRED IMPORTED_TARGET libcrypto>=1.1.1)
pkg_check_modules(NCURSES REQUIRED IMPORTED_TARGET ncursesw>=6.6)
pkg_check_modules(FORM REQUIRED IMPORTED_TARGET formw>=6.6)
pkg_check_modules(UNIBREAK REQUIRED IMPORTED_TARGET libunibreak>=6.1)
pkg_check_modules(MD4C REQUIRED IMPORTED_TARGET md4c>=0.4.8)
pkg_check_modules(SIXEL REQUIRED IMPORTED_TARGET libsixel>=1.8)
pkg_check_modules(GLIB REQUIRED IMPORTED_TARGET glib-2.0>=2.66)
pkg_check_modules(ZLIB REQUIRED IMPORTED_TARGET zlib>=1.2.11)
pkg_check_modules(GMODULE REQUIRED IMPORTED_TARGET gmodule-no-export-2.0>=2.66)
pkg_check_modules(CHAFA REQUIRED IMPORTED_TARGET chafa>=1.16)
pkg_check_modules(MPV REQUIRED IMPORTED_TARGET mpv>=2.0)
pkg_check_modules(AVFORMAT REQUIRED IMPORTED_TARGET libavformat>=58)
pkg_check_modules(AVCODEC REQUIRED IMPORTED_TARGET libavcodec>=58)
pkg_check_modules(AVUTIL REQUIRED IMPORTED_TARGET libavutil>=56)
pkg_check_modules(SWSCALE REQUIRED IMPORTED_TARGET libswscale>=5)
pkg_check_modules(PANGO REQUIRED IMPORTED_TARGET pangocairo>=1.50)
pkg_check_modules(FONTCONFIG REQUIRED IMPORTED_TARGET fontconfig>=2.13)
pkg_check_modules(RSVG REQUIRED IMPORTED_TARGET librsvg-2.0>=2.52)
find_package(Threads REQUIRED)
option(PAPO_VOICE "Enable voice calls through the GStreamer WebRTC stack" ON)
if(PAPO_VOICE)
    pkg_check_modules(
        GSTREAMER
        REQUIRED
        IMPORTED_TARGET
        gstreamer-1.0>=1.28
        gstreamer-webrtc-1.0>=1.28
        gstreamer-sdp-1.0>=1.28
        gstreamer-audio-1.0>=1.28
        gstreamer-rtp-1.0>=1.28
        gstreamer-video-1.0>=1.28
        gstreamer-app-1.0>=1.28)
    if(NOT WIN32)
        # Optional: follows the playback streams of other programs on PipeWire, to share their sound
        # program by program. Without it, sharing the computer's sound is unavailable.
        pkg_check_modules(PULSE QUIET IMPORTED_TARGET libpulse)
    endif()
endif()
option(PAPO_DESKTOP_SESSIONS "Enable optional desktop credential managers" ON)
option(PAPO_DESKTOP_NOTIFICATIONS "Enable optional asynchronous desktop notifications" ON)
if(WIN32)
    # 2.90 reports clicks on Windows notifications.
    pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0>=2.90)
else()
    pkg_check_modules(GIO REQUIRED IMPORTED_TARGET gio-2.0>=2.66)
endif()
if(NOT WIN32 AND NOT APPLE)
    # File descriptors over D-Bus: the desktop's screen chooser hands one over.
    pkg_check_modules(GIO_UNIX IMPORTED_TARGET gio-unix-2.0)
endif()
# macOS has neither the Secret Service nor X11: its desktop integration is separate.
if(PAPO_DESKTOP_SESSIONS
   AND NOT WIN32
   AND NOT APPLE)
    pkg_check_modules(SECRET QUIET IMPORTED_TARGET libsecret-1>=0.20)
endif()
if(PAPO_DESKTOP_NOTIFICATIONS
   AND NOT WIN32
   AND NOT APPLE)
    # Optional: activates the terminal window on X11 after a notification click.
    pkg_check_modules(XCB QUIET IMPORTED_TARGET xcb>=1.6)
endif()

include(CheckCSourceRuns)
set(CMAKE_REQUIRED_LIBRARIES PkgConfig::CURL)
check_c_source_runs(
    "#include <curl/curl.h>
#include <string.h>
int main(void) {
  const curl_version_info_data *v = curl_version_info(CURLVERSION_NOW);
  int ws = 0, wss = 0;
  if (!v || !v->protocols || !(v->features & CURL_VERSION_ASYNCHDNS) || !(v->features & CURL_VERSION_SSL)) return 1;
  for (const char *const *p = v->protocols; *p; ++p) {
    ws |= strcmp(*p, \"ws\") == 0; wss |= strcmp(*p, \"wss\") == 0;
  }
  return !(ws && wss);
}"
    PAPO_CURL_WS_SUPPORTED)
unset(CMAKE_REQUIRED_LIBRARIES)
if(NOT PAPO_CURL_WS_SUPPORTED)
    message(FATAL_ERROR "libcurl must provide WS/WSS, TLS and asynchronous DNS")
endif()
