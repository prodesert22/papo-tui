#ifndef PAPO_VOICE_WORKER_H
#define PAPO_VOICE_WORKER_H
/* Private to the voice worker (audio.c and video.c): the worker's state and
 * its command queue. Nothing here is visible to the application thread except
 * through audio.h. */
#define GST_USE_UNSTABLE_API
#include "net/voice/audio.h"
#include <gst/gst.h>
#include <gst/sdp/sdp.h>
#include <gst/webrtc/webrtc.h>
#include <stdbool.h>

typedef enum {
    DEVICES,
    START,
    STOP,
    CONFIGURE,
    OUTPUT,
    DESCRIPTION,
    CANDIDATE,
    PAD,
    DESCRIBED,
    WATCH,
    FRAME_SIZE,
    SCREEN_MUTE,
    SHARE_START,
    SHARE_STOP,
    QUIT
} command_kind;
typedef struct {
    command_kind kind;
    uint64_t epoch;
    audio_config config;
    voice_offer_layout layout;
    unsigned slots, line;
    int first_seq, width, height;
    bool flag;
    char *text, *type;
    json_t *ice;
    GstPad *pad;
    gulong probe;
    voice_share_request share;
    int codec; /* SHARE_START: 8 for VP8, 9 for VP9. */
} audio_command;

/* Role of an m-line, from the stream ID the server's description gives it. */
typedef enum { LINE_UNKNOWN, LINE_MICROPHONE, LINE_SCREEN_AUDIO, LINE_VIDEO } line_role;
typedef struct {
    line_role role;
    unsigned slot; /* The track's number: papo-video-1 is slot 1. */
    char codec[16];
} sdp_line;
#define SDP_LINE_LIMIT 64
/* The most screen-audio lines an offer may carry (voice_audio_start). */
#define SCREEN_AUDIO_LIMIT 8

/* One receive-only video line. The worker owns the branch; the streaming
 * threads use the gate under gate_lock; frame and frame_revision are shared
 * with the application thread. */
typedef struct {
    GstElement *branch, *size; /* size borrows the branch's capsfilter. */
    GstPad *pad;               /* webrtcbin's source pad for the line. */
    unsigned index;
    GMutex gate_lock;
    bool boundary, keyframe_wait, have_timestamp;
    guint32 last_timestamp;
    int first_seq, codec; /* codec: 8 for VP8, 9 for VP9, 0 otherwise. */
    uint64_t pending_generation;
    gint generation; /* Atomic: the generation of frames now produced. */
    int width, height;
    GMutex frame_lock;
    voice_frame *frame;
    gint frame_revision; /* Atomic. */
} video_slot;

struct voice_audio {
    gatomicrefcount references;
    GThread *thread;
    GAsyncQueue *commands, *events;
    gint transmit, overflow;
    /* Candidates gathered before the description is sent travel inside it. */
    gint trickle, gathered;
    /* Everything below is worker-owned, except the video frames. */
    uint64_t epoch;
    GstElement *pipeline, *rtc, *source, *sink, *capture, *echo, *mix;
    GstElement *mic_volume, *out_volume, *monitor;
    GstDeviceMonitor *devices;
    GPtrArray *catalog;
    audio_config config;
    bool monitoring, test_only, output;
    /* Microphone streaming thread only; reset before each pipeline starts. */
    GstClockTime voice_until;
    /* A local description waits for ICE gathering before it is sent. */
    bool describing, describe_offer, offer_waiting;
    GstPad *payload; /* Payloader source; the offer waits for its caps. */
    gint64 describe_deadline, describe_quiet;
    gint describe_seen;
    voice_offer_layout layout;
    sdp_line lines[SDP_LINE_LIMIT];
    unsigned line_count;
    video_slot video[VOICE_VIDEO_SLOTS];
    /* Volumes ending the screen-audio branches, owned by the pipeline. */
    GstElement *screen_volumes[SCREEN_AUDIO_LIMIT];
    unsigned screen_volume_count;
    bool screen_muted;
    /* Sharing the screen (share.c). The capture pipeline is apart from the
     * call; its frames enter the call's encoder branch through an appsrc. The
     * branch, its line and SSRC last as long as the call, so stopping and
     * sharing again keeps one stream on one line. */
    GstElement *share_capture, *share_branch;
    GstPad *share_sink; /* webrtcbin's sink pad for the line. */
    GstWebRTCRTPTransceiver *share_transceiver;
    guint32 share_ssrc;
    int share_codec, share_width, share_height, share_framerate;
    GMutex preview_lock;
    voice_frame *preview;
    gint preview_revision; /* Atomic. */
};

/* audio.c */
void voice_worker_emit(voice_audio *audio, json_t *event);

/* video.c: called on the worker thread unless noted. */
void voice_video_init(voice_audio *audio);  /* Any thread, before the worker. */
void voice_video_clear(voice_audio *audio); /* Last reference. */
void voice_video_support(voice_audio *audio);
bool voice_video_transceivers(voice_audio *audio);
void voice_video_describe(voice_audio *audio, const GstSDPMessage *remote);
bool voice_video_pad(voice_audio *audio, GstPad *pad);
bool voice_video_error(voice_audio *audio, GstMessage *message);
void voice_video_command(voice_audio *audio, const audio_command *command);
void voice_video_close(voice_audio *audio);

/* share.c: called on the worker thread unless noted. */
void voice_share_init(voice_audio *audio);  /* Any thread, before the worker. */
void voice_share_clear(voice_audio *audio); /* Last reference. */
void voice_share_support(voice_audio *audio);
void voice_share_command(voice_audio *audio, const audio_command *command);
void voice_share_poll(voice_audio *audio);
void voice_share_close(voice_audio *audio); /* Before the call's pipeline stops. */
/* audio.c: the next offer waits for pad's caps, so it declares the SSRC. */
void voice_worker_offer(voice_audio *audio, GstPad *pad);
#endif
