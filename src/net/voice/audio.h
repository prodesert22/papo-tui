#ifndef PAPO_VOICE_AUDIO_H
#define PAPO_VOICE_AUDIO_H
#include "config/audio.h"
#include "net/voice/frame.h"
#include "net/voice/share.h"
#include <glib.h>
#include <stdint.h>
typedef struct voice_audio voice_audio;
/* Owns a lazy worker, command/event queues, devices and pipelines. All public
 * calls are on the application thread; the worker never calls auth or curses.
 * Commands copy their arguments, events transfer an owned JSON reference.
 * Epoch tags let the application reject callbacks after cancellation. */
/* Receive-only video m-lines of the first offer. The call view watches one
 * screen at a time; the second line reveals a subscription the server kept. */
#define VOICE_VIDEO_SLOTS 2
/* Receive-only audio m-lines for screen-share audio, after the microphones'. */
#define VOICE_SCREEN_AUDIO_SLOTS 2
typedef struct {
    unsigned microphones;  /* Audio slots; the first one also sends. */
    unsigned screen_audio; /* Receive-only screen-share audio lines. */
    unsigned video;        /* Receive-only video lines. */
} voice_offer_layout;
voice_audio *voice_audio_create(void);
void voice_audio_destroy(voice_audio *audio);
bool voice_audio_devices(voice_audio *audio);
bool voice_audio_start(voice_audio *audio, uint64_t epoch, const audio_config *config,
                       const voice_offer_layout *layout, const json_t *ice, bool test_only);
/* Starts sending the screen on a send-only video line in codec ("VP8", "VP9"
 * or "H264"): the capture runs apart from the call, so its failure ends only the
 * share ("share_error"). The worker then offers once the encoder has caps. */
bool voice_audio_share_start(voice_audio *audio, const voice_share_request *request,
                             const char *codec);
/* Stops capturing, sets the line inactive and offers again. */
bool voice_audio_share_stop(voice_audio *audio);
/* The newest picture of the shared screen, about once a second, owned by the
 * caller, or NULL; the revision changes with each one. */
voice_frame *voice_audio_take_preview(voice_audio *audio);
unsigned voice_audio_preview_revision(voice_audio *audio);
/* Whether the shared screen is leaving for the server: from the answer to the
 * offer that takes its line until the share stops. */
bool voice_audio_share_sending(voice_audio *audio);
/* Silences or restores every received screen-share audio stream; the call's
 * own output switch still applies on top. */
bool voice_audio_screen_mute(voice_audio *audio, bool muted);
/* A subscription to publisher is about to fill a video slot: frames carry
 * generation once its first keyframe arrives. Until the server reports its
 * routes, what the slot still delivers of an earlier occupant is told apart by
 * its RTP timestamps, which a new publisher does not continue; a slot that
 * already carries publisher's stream goes on with its timeline, and only the
 * wait for a keyframe applies. */
bool voice_audio_watch(voice_audio *audio, uint64_t generation, const char *publisher);
/* The server's routes (papo-backend#57): routes[slot] is the route ID whose
 * packets the slot decodes, carried as their only CSRC, or 0 for none. From
 * the first call on, each slot lets through only its route's packets, starting
 * at a keyframe of each new route, which it asks for while it waits. */
bool voice_audio_routes(voice_audio *audio, const uint32_t routes[VOICE_VIDEO_SLOTS]);
/* Pixel size frames of slot are scaled to, letterboxed; 0 x 0 keeps 320x180. */
bool voice_audio_frame_size(voice_audio *audio, unsigned slot, int width, int height);
/* Counts frames decoded in slot; any thread may read it. */
uint64_t voice_audio_frame_revision(voice_audio *audio, unsigned slot);
/* The newest frame of slot, owned by the caller, or NULL when none arrived
 * since the last take. Free it with voice_frame_free. */
voice_frame *voice_audio_take_frame(voice_audio *audio, unsigned slot);
void voice_audio_stop(voice_audio *audio);
bool voice_audio_configure(voice_audio *audio, const audio_config *config, bool monitoring);
/* Atomic packet gate: closes before this function returns, including packets
 * already queued by the encoder. Opening still requires a connected call. */
void voice_audio_transmit(voice_audio *audio, bool enabled);
bool voice_audio_output(voice_audio *audio, bool enabled);
bool voice_audio_description(voice_audio *audio, const char *type, const char *sdp);
bool voice_audio_candidate(voice_audio *audio, unsigned line, const char *candidate);
json_t *voice_audio_pop(voice_audio *audio);
/* Appends a line to the private file named by PAPO_VOICE_DIAGNOSTICS, if any.
 * Callers must never pass SDP, ICE candidates, credentials or cookies. */
void voice_audio_diagnostic(const char *format, ...) G_GNUC_PRINTF(1, 2);
#endif
