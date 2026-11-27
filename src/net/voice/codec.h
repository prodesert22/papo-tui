#ifndef PAPO_VOICE_CODEC_H
#define PAPO_VOICE_CODEC_H
/* Private to the voice worker: the video codecs a shared screen may come in,
 * and the elements each is decoded and encoded with. The server has one codec
 * for all its screens; which one is known from its answer. */
#include <gst/gst.h>
#include <stdbool.h>

typedef enum { VOICE_CODEC_NONE = 0, VOICE_VP8 = 8, VOICE_VP9 = 9, VOICE_H264 = 264 } voice_codec;

/* One way to decode or to encode a codec: a piece of a pipeline description
 * and the elements it is made of. */
typedef struct {
    voice_codec codec;
    bool encode;
    const char *name;  /* What diagnostics call it. */
    const char *needs; /* Element factories, separated by spaces. */
    /* Decoding: RTP packets in, raw frames out, the depayloader named depay.
     * Encoding: raw I420 frames in, RTP packets out, the encoder named encoder
     * and the payloader pay. */
    const char *launch;
    /* Encoders: the properties that take a share's numbers. The bitrate is in
     * bits a second; burst limits a keyframe to a share of a frame's bits. */
    const char *bitrate, *interval, *threads, *burst;
} voice_chain;

voice_codec voice_codec_named(const char *encoding); /* "VP8" or "vp8"; NONE if unknown. */
const char *voice_codec_name(voice_codec codec);     /* The SDP encoding name; "" for NONE. */
int voice_codec_payload(voice_codec codec);          /* The payload type offered for it. */
/* Whether an RTP payload begins a picture that needs no other to be decoded. */
bool voice_codec_keyframe(voice_codec codec, const guint8 *payload, guint size);
/* The first chain whose elements are all installed; NULL without one. */
const voice_chain *voice_chain_select(voice_codec codec, bool encode);
/* Gives the encoder of a chain a share's numbers: bits a second, the most
 * frames between two keyframes, threads and frames a second. */
void voice_chain_configure(const voice_chain *chain, GstElement *encoder, int bitrate, int interval,
                           int threads, int framerate);
#endif
