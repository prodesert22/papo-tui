#ifndef PAPO_VOICE_CLIENT_H
#define PAPO_VOICE_CLIENT_H
#include "config/audio.h"
#include "net/auth/client.h"
#include "net/voice/frame.h"
#include "net/voice/share.h"
typedef enum {
    VOICE_IDLE,
    VOICE_ICE,
    VOICE_JOINING,
    VOICE_NEGOTIATING,
    VOICE_CONNECTED,
    VOICE_LEAVING,
    VOICE_FAILED
} voice_state;
typedef struct voice_client voice_client;
/* Main-thread controller. Owns directory/worker/JSON; borrows auth, which must
 * outlive it. One global active call; directories remain instance-local. */
bool voice_available(void); /* False when the build has no WebRTC support. */
voice_client *voice_create(auth_client *auth);
void voice_destroy(voice_client *voice);
bool voice_poll(voice_client *voice);
bool voice_event(voice_client *voice, const json_t *event);
void voice_configure(const audio_config *config);
bool voice_join(voice_client *voice, const char *channel);
void voice_leave(voice_client *voice);
bool voice_wants_ice(const voice_client *voice);
void voice_ice_response(voice_client *voice, const json_t *body, long status, uint64_t generation);
voice_state voice_get_state(const voice_client *voice);
const char *voice_channel(const voice_client *voice);
const char *voice_notice(const voice_client *voice);
uint64_t voice_revision(const voice_client *voice);
const json_t *voice_members(const voice_client *voice, const char *channel); /* Borrowed IDs. */
bool voice_speaking(const voice_client *voice, const char *channel, const char *user);
/* 1 muted, 0 unmuted, -1 when the server has not reported this member yet. */
int voice_muted(const voice_client *voice, const char *channel, const char *user);
/* Same convention for screen sharing and for its separate audio track. */
int voice_screen_sharing(const voice_client *voice, const char *channel, const char *user);
int voice_screen_audio(const voice_client *voice, const char *channel, const char *user);
/* True once the instance reported screen_audio, so it routes screen-share audio
 * apart from the microphone. Older instances never report it. */
bool voice_screen_audio_supported(const voice_client *voice);
/* Screens shared in the active call, watched one at a time. */
typedef enum {
    VOICE_WATCH_IDLE,    /* Nothing asked for. */
    VOICE_WATCH_WAITING, /* Subscribing, or waiting for the first frame. */
    VOICE_WATCH_LIVE,    /* Frames of the screen arrive. */
    VOICE_WATCH_FAILED   /* Gave up; voice_watch again retries. */
} voice_watch_state;
/* The active call can show its screens: connected, on a server whose video
 * codec this build decodes. */
bool voice_screens_viewable(const voice_client *voice);
/* The server's video codec ("VP8", "VP9", "H264"), "" before it answers. */
const char *voice_video_codec(const voice_client *voice);
/* Watches publisher's screen, replacing any other. live keeps frames coming;
 * otherwise taking the first frame ends the watch, as a thumbnail. */
bool voice_watch(voice_client *voice, const char *publisher, bool live);
void voice_watch_stop(voice_client *voice);
voice_watch_state voice_watch_status(const voice_client *voice);
const char *voice_watch_publisher(const voice_client *voice); /* "" when idle. */
/* Pixel size of the frames, letterboxed; 0 x 0 for the default 320x180. */
void voice_watch_size(voice_client *voice, int width, int height);
/* The newest frame of the watched screen, owned by the caller, or NULL. */
voice_frame *voice_watch_take(voice_client *voice);
/* Sharing your own screen. STARTING lasts until the server reports you as
 * sharing; STOPPING until the line is negotiated inactive again. */
typedef enum {
    VOICE_SHARE_IDLE,
    VOICE_SHARE_STARTING,
    VOICE_SHARE_LIVE,
    VOICE_SHARE_STOPPING
} voice_share_state;
/* Why this call cannot send a screen now, translated, or NULL when it can. */
const char *voice_share_blocked(const voice_client *voice);
/* Whether the computer's sound can go with a shared screen on this system. */
bool voice_share_audio(const voice_client *voice);
/* Announces the share to the server, then offers its video line. False when
 * blocked or a share is already under way. */
bool voice_share_start(voice_client *voice, const voice_share_request *request);
/* This installation has the capture for kind (reported by the worker). */
bool voice_share_captures(const voice_client *voice, voice_share_kind kind);
void voice_share_stop(voice_client *voice);
voice_share_state voice_share_status(const voice_client *voice);
/* Why the last share ended by itself, translated; "" after a share you stopped. */
const char *voice_share_notice(const voice_client *voice);
/* The newest picture of what you share, owned by the caller, or NULL. */
voice_frame *voice_share_take_preview(voice_client *voice);
/* Plays the audio of publisher's shared screen while it is watched live, on
 * servers that route screen audio; "" or NULL stops it. */
void voice_listen_screen(voice_client *voice, const char *publisher);
const char *voice_listen_publisher(const voice_client *voice); /* Subscribed, or "". */
/* Silences or restores every shared screen's audio; on by default. */
void voice_screen_audio_toggle(void);
bool voice_screen_audio_enabled(void);
voice_client *voice_active(void); /* Borrowed. */
const char *voice_instance(const voice_client *voice);
void voice_microphone_toggle(void);
void voice_output_toggle(void);
bool voice_microphone_enabled(void);
bool voice_output_enabled(void);
void voice_ptt(bool pressed);
bool voice_ptt_pressed(void);
bool voice_test(voice_client *voice, bool enabled);
bool voice_testing(void);
void voice_refresh_devices(voice_client *voice);
const json_t *voice_devices(voice_client *voice); /* Borrowed device descriptors. */
double voice_level(voice_client *voice, bool peak);
#endif
