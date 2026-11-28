# Third-party components

The MIT license at the repository root covers original code. Each library
retains its own license. The Unicode/CLDR catalog retains the license in
data/emoji/LICENSE. The emoji names and aliases are the ones Discord uses,
taken from the emoji map published by Emzi0767; see data/emoji/README.md.

| Component | Purpose | Upstream license |
| --- | --- | --- |
| ncursesw/formw | Terminal and forms | MIT/X11 |
| libcurl | HTTP, TLS and WebSocket | curl |
| OpenSSL (libcrypto) | TLS for libcurl on Linux and Termux; signature check of releases | Apache-2.0 |
| Jansson | JSON | MIT |
| libunibreak | Unicode segmentation | zlib |
| md4c | Markdown parsing of message formatting | MIT |
| GLib/GIO/GModule | Data structures, tasks, integration and modules | LGPL-2.1-or-later |
| libsixel | Sixel encoding | MIT |
| Chafa | Terminal graphics and character rendering | LGPL-3.0-or-later |
| Pango/Cairo | Text and emojis in images | LGPL-2.1-or-later / LGPL-2.1-or-later OR MPL-1.1 |
| Fontconfig | Font discovery | MIT |
| FFmpeg | Image decoding and video pixel conversion | LGPL-2.1-or-later in distributed configurations |
| libmpv | Video and audio playback | LGPL-2.1-or-later in distributed configurations |
| libplacebo / libass | libmpv dependencies | LGPL-2.1-or-later / ISC |
| libva / libdrm / libdisplay-info | Linux hardware video decoding; libva is the system's, with a copy kept in the Linux packages as a fallback | MIT/X11 / MIT |
| Noto Emoji | Emoji font | OFL-1.1 |
| GStreamer core and base/good/bad plugins | WebRTC, audio devices, meters and DSP | LGPL-2.1-or-later in distributed configurations |
| libpulse (PulseAudio client library) | Linux: sound devices through GStreamer, and following which programs play to share the computer's sound | LGPL-2.1-or-later |
| libnice | ICE/STUN/TURN | MPL-1.1 OR LGPL-2.1-only |
| Opus | Voice encoding and decoding | BSD-3-Clause |
| libsrtp | Secure RTP | BSD-3-Clause |
| libvpx | VP8/VP9 video for screen sharing | BSD-3-Clause, with the WebM patent grant |
| OpenH264 | H.264 video for screen sharing | BSD-2-Clause; see the note on H.264 patents below |
| libX11 / libXext / libXfixes / libXdamage | X11 screen capture on Linux | MIT/X11 |
| WebRTC Audio Processing | Echo cancellation and noise suppression | BSD-3-Clause, with upstream notices |
| Abseil | WebRTC Audio Processing dependency | Apache-2.0 |
| usrsctp (inside GStreamer) | WebRTC transport dependency | BSD-3-Clause |

Packages that bundle libraries must include their exact licenses and publish
the corresponding sources, patches and build options alongside the binaries.
Official recipes disable GPL/nonfree components in FFmpeg and libmpv; this
selection also applies to transitive dependencies. System libraries remain
under the distributor's configuration and license.

OpenH264 is built from Cisco's source and bundled. Its copyright license is
BSD-2-Clause, but H.264 is covered by patents: Cisco pays the patent royalties
only for the OpenH264 binaries it distributes itself, and that cover does not
extend to a build from source such as the one in these packages. Whoever
distributes or uses a package with it is responsible for any license H.264
requires where they are. A build without the `openh264` GStreamer plugin has no
H.264 and still shares and shows screens in VP8 and VP9.
