#ifndef PAPO_VOICE_WORKER_H
#define PAPO_VOICE_WORKER_H
/* Private to the voice worker (audio.c and video.c): the worker's state and
 * its command queue. Nothing here is visible to the application thread except
 * through audio.h. */
#define GST_USE_UNSTABLE_API
#include "net/voice/audio.h"
#include "net/voice/codec.h"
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
    ROUTES,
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
    int width, height;
    unsigned publisher;                /* WATCH: stands for who is subscribed; 0 for unknown. */
    guint32 routes[VOICE_VIDEO_SLOTS]; /* ROUTES: what each slot lets through; 0 for nothing. */
    bool flag;
    char *text, *type;
    json_t *ice;
    GstPad *pad;
    gulong probe;
    voice_share_request share;
    int codec; /* SHARE_START: a voice_codec. */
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

/* One receive-only video line. The worker owns the decoder, a pipeline apart
 * from the call's; the streaming threads use the gate, feed, fed and pad
 * under gate_lock; frame and frame_revision are shared with the application
 * thread. */
typedef struct {
    GstElement *decoder, *size, *feed; /* size and feed borrow from the decoder. */
    const voice_chain *chain;          /* What the decoder was made with. */
    GstCaps *caps;                     /* The line's packets, for a decoder made again. */
    GstPad *pad;                       /* webrtcbin's source pad for the line. */
    unsigned index;
    gint64 fed; /* When the decoder first took a packet without having shown a picture; else 0. */
    gint shown; /* frame_revision when it was made or last seen to show one. */
    GMutex gate_lock;
    bool boundary, keyframe_wait, have_timestamp;
    guint32 last_timestamp;
    int codec; /* A voice_codec, 0 without a decoder. */
    uint64_t pending_generation;
    /* Whose stream the line carries, and whose is awaited: the gate learns of
     * a new occupant when its packets come, not when it is asked for, since a
     * subscription may be refused or land on the other line. */
    unsigned occupant, pending_occupant;
    /* Servers that report their routes (papo-backend#57) stamp each packet
     * with its route as the only CSRC. Once routed, the line lets through
     * only route's packets (none while it is 0); admitted is the route the
     * decoder was last given, so the first packet of another waits for a
     * keyframe. Under gate_lock. */
    bool routed;
    guint32 route, admitted;
    gint keyframe_wanted; /* Atomic: route's packets come and no keyframe yet. */
    gint keyframe_asked;  /* Atomic: voice_keyframe_due. */
    gint generation;      /* Atomic: the generation of frames now produced. */
    /* The time of the packet the generation began with. A decoder holds
     * pictures back, a card's several: one from before is not the new
     * screen's, whenever it comes out. Under gate_lock. */
    GstClockTime generation_from;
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
    GstPad *payload;      /* Payloader source; the offer waits for its caps. */
    GstPad *payload_also; /* A second one the same offer waits for, or NULL. */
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
    /* What the branch sizes and encodes with, and for which picture: another
     * share that needs another branch has it made again on the same line. */
    const voice_chain *share_scale, *share_encode;
    int share_made_width, share_made_height, share_made_framerate;
    GstPad *share_sink; /* webrtcbin's sink pad for the line. */
    GstWebRTCRTPTransceiver *share_transceiver;
    /* One stream for the call, whichever branch sends it: its SSRC, where
     * its timestamps start and the number of its next packet. */
    guint32 share_ssrc, share_timestamp;
    int share_sequence;
    voice_budget share_budget;
    /* Atomic: when the branch got its first frame, in voice_keyframe_due's clock. */
    gint share_fed;
    /* Whether the encoded screen leaves for the server. It does only between
     * the answer that takes the line and the next stop: a server that sees
     * the stream before its offer, or after the line is given up, binds it
     * to no share and announces none when the offer comes. */
    gint share_gate;
    bool share_wanted;
    gint share_keyframe;        /* Atomic: voice_keyframe_due. */
    gint share_keyframe_wanted; /* Atomic: a request is waiting for its turn. */
    int share_codec, share_width, share_height, share_framerate;
    int share_from_width, share_from_height; /* The captured size; 0 when not known. */
    GMutex preview_lock;
    voice_frame *preview;
    gint preview_revision; /* Atomic. */
    /* The computer's sound, sent with the screen (sound.c). The captures and
     * their mixer are a pipeline apart; the branch that encodes, its line and
     * its SSRC last as long as the call. */
    struct system_audio *sound_server; /* What plays now; NULL in a test. */
    GstElement *sound_capture, *sound_branch;
    GstPad *sound_sink, *sound_payload;
    GstWebRTCRTPTransceiver *sound_transceiver;
    /* One capture for each program, by the server's number for its stream;
     * those whose capture failed wait until the server lists them no more. */
    GstElement *sound_sources[16];
    guint32 sound_serials[16], sound_refused[16];
    size_t sound_count, sound_refused_count;
    gint64 sound_checked;
    gint sound_gate;  /* As share_gate: the sound leaves between the answer and the stop. */
    bool sound_asked; /* Whether the system's sound can be shared has been asked and told. */
};

/* audio.c */
void voice_worker_emit(voice_audio *audio, json_t *event);
/* Loads every GStreamer plugin file of a directory, not of those inside it;
 * returns how many loaded. A directory that is not there loads none. */
unsigned voice_plugins_load(const char *directory);

/* video.c: called on the worker thread unless noted. */
void voice_video_init(voice_audio *audio);  /* Any thread, before the worker. */
void voice_video_clear(voice_audio *audio); /* Last reference. */
void voice_video_support(voice_audio *audio);
bool voice_video_transceivers(voice_audio *audio);
void voice_video_describe(voice_audio *audio, const GstSDPMessage *remote);
bool voice_video_pad(voice_audio *audio, GstPad *pad);
void voice_video_poll(voice_audio *audio); /* Reads the decoders' own buses. */
void voice_video_command(voice_audio *audio, const audio_command *command);
void voice_video_close(voice_audio *audio);

/* share.c: called on the worker thread unless noted. */
/* A keyframe is a whole picture, many times a frame's size. A viewer asks for
 * one whenever its decoder misses something and the server whenever a viewer
 * arrives; answered each time, a busy screen becomes keyframes back to back,
 * which lose more packets and bring more requests. Both ends let one through
 * each half second: the viewer drops the rest, since its decoder asks again,
 * and the sharer answers them with one keyframe when the half second ends,
 * since the server may have asked again because the first came too early for
 * the viewer it was for. last holds when the last one passed. */
#define VOICE_KEYFRAME_MS 500
static inline bool voice_keyframe_due(gint *last)
{
    guint now = (guint)(g_get_monotonic_time() / 1000) | 1U;
    guint before = (guint)g_atomic_int_get(last);
    if (before && now - before < VOICE_KEYFRAME_MS)
        return false;
    g_atomic_int_set(last, (gint)now);
    return true;
}
void voice_share_init(voice_audio *audio);  /* Any thread, before the worker. */
void voice_share_clear(voice_audio *audio); /* Last reference. */
void voice_share_support(voice_audio *audio);
void voice_share_idle(voice_audio *audio); /* No command waits: time for what may take a moment. */
void voice_share_command(voice_audio *audio, const audio_command *command);
void voice_share_poll(voice_audio *audio);
/* True for an error of the encoder branch, which ends at most the share. */
bool voice_share_error(voice_audio *audio, GstMessage *message);
void voice_share_answered(voice_audio *audio); /* A remote answer was applied. */
void voice_share_close(voice_audio *audio);    /* Before the call's pipeline stops. */
/* audio.c: the next offer waits for pad's caps, so it declares the SSRC. */
void voice_worker_offer(voice_audio *audio, GstPad *pad);
/* A second pad the next offer waits for as well; NULL for none. Told before
 * voice_worker_offer, and forgotten once that offer is made. */
void voice_worker_offer_also(voice_audio *audio, GstPad *pad);

/* sound.c: the computer's sound with a shared screen; the worker thread. */
bool voice_sound_available(void); /* The system's sound can be shared here. */
/* Starts capturing and sets the line to send; test sends a tone instead of
 * what plays. False when the screen is to be shared without sound. */
bool voice_sound_start(voice_audio *audio, bool test);
GstPad *voice_sound_payload(voice_audio *audio); /* Borrowed; NULL when no sound is sent. */
void voice_sound_stop(voice_audio *audio);       /* The line goes inactive; the caller offers. */
void voice_sound_poll(voice_audio *audio);       /* Follows the programs that play. */
/* True for an error of the sound's branch, which ends the sound alone. */
bool voice_sound_error(voice_audio *audio, GstMessage *message);
void voice_sound_answered(voice_audio *audio);
void voice_sound_close(voice_audio *audio);
#endif
