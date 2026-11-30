#ifndef PAPO_VOICE_CODEC_H
#define PAPO_VOICE_CODEC_H
/* Private to the voice worker: the video codecs a shared screen may come in,
 * and the elements each is decoded, encoded and sized with. The server has
 * one codec for all its screens; which one is known from its answer. Where
 * the graphics card does one of these jobs it comes first, and the processor
 * takes over from a card that fails at it. */
#include <gst/gst.h>
#include <stdbool.h>

typedef enum { VOICE_CODEC_NONE = 0, VOICE_VP8 = 8, VOICE_VP9 = 9, VOICE_H264 = 264 } voice_codec;
/* Sizing is a stage of its own: any encoder goes with either way of sizing. */
typedef enum { VOICE_DECODE, VOICE_ENCODE, VOICE_SCALE } voice_stage;

/* One way to do a stage: a piece of a pipeline description and the elements
 * it is made of. */
typedef struct {
    voice_codec codec; /* VOICE_CODEC_NONE for sizing, which serves them all. */
    voice_stage stage;
    bool hardware;     /* The graphics card does it. */
    const char *name;  /* What diagnostics call it. */
    const char *needs; /* Element factories, separated by spaces. */
    /* Decoding: RTP packets in, raw frames out, the depayloader named depay.
     * Encoding: raw frames in, RTP packets out, the encoder named encoder and
     * the payloader pay. Sizing: raw frames in and out, the element named
     * scale. */
    const char *launch;
    /* Encoders: the raw format they take, and the properties that take a
     * share's numbers. The bitrate property counts in unit bits a second;
     * burst limits a keyframe to a share of a frame's bits. Sizing has
     * threads alone. */
    const char *raw, *bitrate, *interval, *threads, *burst;
    unsigned unit;
    /* Encoders that cannot skip a frame to hold the bitrate: frames are kept
     * from them while they are over it (voice_budget). */
    bool unbounded;
} voice_chain;

voice_codec voice_codec_named(const char *encoding); /* "VP8" or "vp8"; NONE if unknown. */
const char *voice_codec_name(voice_codec codec);     /* The SDP encoding name; "" for NONE. */
int voice_codec_payload(voice_codec codec);          /* The payload type offered for it. */
/* Whether an RTP payload begins a picture that needs no other to be decoded. */
bool voice_codec_keyframe(voice_codec codec, const guint8 *payload, guint size);

/* A package keeps the plugins that work on a graphics card apart from the
 * others, in "hardware" inside its plugin directory, and they are loaded the
 * first time a card may be used for a screen, once: loading them opens the
 * card and brings its driver into the program, which a call without screens,
 * or with the setting off, never needs. Any thread; audio.c. */
void voice_hardware_plugins(void);
/* The first way to do a stage whose elements are all installed and that has
 * not failed: the card's, when hardware allows it and there is one, else the
 * processor's. NULL without any. Any thread. */
const voice_chain *voice_chain_select(voice_codec codec, voice_stage stage, bool hardware);
/* A card's chain that failed is not selected again by this process: a card
 * that cannot do a job now is not asked again in the middle of every call.
 * The processor's chains are never set aside. Any thread. */
void voice_chain_failed(const voice_chain *chain);
void voice_chains_reset(void);
/* Tells the table what the setting is now, before selecting for a new screen:
 * turned on again, the card is given another chance at what it failed. */
void voice_chains_setting(bool hardware);
/* Gives the encoder of a chain a share's numbers: bits a second, the most
 * frames between two keyframes, threads and frames a second. Each is held to
 * what the property takes. */
void voice_chain_configure(const voice_chain *chain, GstElement *encoder, int bitrate, int interval,
                           int threads, int framerate);

/* Holds an encoder that skips no frames to its bitrate, by the frames it is
 * given. What it puts out is counted against an allowance that fills at the
 * bitrate and holds a second of it; while more than half a second is owed no
 * frame goes in. A still screen costs nothing and a busy one loses frames,
 * as it does with the encoders that skip by themselves. */
typedef struct {
    GMutex lock;
    gint64 level, updated; /* Bytes in hand (owed when negative), and when counted. */
    int bitrate;           /* Bits a second; 0 lets everything through. */
} voice_budget;
void voice_budget_init(voice_budget *budget);
void voice_budget_clear(voice_budget *budget);
void voice_budget_start(voice_budget *budget, int bitrate, gint64 now);
bool voice_budget_admit(voice_budget *budget, gint64 now); /* A frame may go in. */
void voice_budget_spent(voice_budget *budget, gsize bytes, gint64 now);
#endif
