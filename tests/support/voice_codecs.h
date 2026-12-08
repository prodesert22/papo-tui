#ifndef PAPO_TEST_VOICE_CODECS_H
#define PAPO_TEST_VOICE_CODECS_H
/* What a test's in-process server knows of each video codec, written apart
 * from the client's own table: the elements it sends and receives with, and
 * where a keyframe starts in what goes by. */
#include <gst/gst.h>
#include <stdbool.h>
#include <string.h>

typedef struct {
    const char *name;    /* The SDP encoding name, and what the client is told to share in. */
    const char *support; /* Its key in "video_support" and "share_support". */
    int payload;
    /* printf formats. Sending: a name for the encoder, the SSRC, a name for
     * the payloader. Receiving has none: the decoder is named decoder. */
    const char *send, *receive;
} test_voice_codec;

static const test_voice_codec test_voice_codecs[] = {
    {"VP8", "vp8", 96,
     "vp8enc deadline=1 keyframe-max-dist=1000 name=%s ! rtpvp8pay pt=96 ssrc=%u name=%s",
     "rtpvp8depay ! vp8dec name=decoder"},
    {"H264", "h264", 102,
     "openh264enc gop-size=1000 name=%s ! video/x-h264,profile=constrained-baseline ! "
     "rtph264pay pt=102 ssrc=%u config-interval=-1 aggregate-mode=zero-latency name=%s",
     "rtph264depay ! h264parse ! openh264dec name=decoder"},
};
/* The codec a test was started for: its first argument, VP8 without one. */
static inline const test_voice_codec *test_voice_codec_of(int argc, char **argv)
{
    for (size_t i = 0; argc > 1 && i < G_N_ELEMENTS(test_voice_codecs); ++i)
        if (!g_ascii_strcasecmp(argv[1], test_voice_codecs[i].name))
            return &test_voice_codecs[i];
    g_assert_cmpint(argc, <, 2);
    return &test_voice_codecs[0];
}
/* Whether an RTP payload is where the server starts a stream it forwards.
 * VP8 (RFC 7741): the start of the first partition of a frame whose tag has
 * its lowest bit clear. H.264 (RFC 6184): a parameter set or an IDR slice,
 * alone, opening a fragmented unit, or inside an aggregate. */
static inline bool test_voice_keyframe_start(const test_voice_codec *codec, const guint8 *p,
                                             guint size)
{
    if (!strcmp(codec->name, "VP8")) {
        guint at = 1;
        if (size < 2 || !(p[0] & 0x10) || (p[0] & 0x07))
            return false;
        if (p[0] & 0x80) {
            guint8 extension = p[at++];
            if (extension & 0x80)
                at += at < size && (p[at] & 0x80) ? 2 : 1;
            if (extension & 0x40)
                ++at;
            if (extension & 0x30)
                ++at;
        }
        return at < size && !(p[at] & 0x01);
    }
    if (size < 2)
        return false;
    guint8 type = p[0] & 0x1f;
    if (type == 28)
        return (p[1] & 0x80) && (p[1] & 0x1f) == 5;
    if (type != 24)
        return type == 5 || type == 7 || type == 8;
    for (guint at = 1; at + 3 <= size;) {
        guint length = ((guint)p[at] << 8) | p[at + 1];
        guint8 inner = p[at + 2] & 0x1f;
        if (inner == 5 || inner == 7 || inner == 8)
            return true;
        if (!length)
            return false;
        at += 2 + length;
    }
    return false;
}
/* A keyframe is several such packets in H.264, all with its timestamp: counts
 * one for each timestamp that has any. last keeps the latest counted. */
static inline bool test_voice_keyframe_new(const test_voice_codec *codec, const guint8 *payload,
                                           guint size, guint32 timestamp, gint64 *last)
{
    if (!test_voice_keyframe_start(codec, payload, size) || *last == (gint64)timestamp)
        return false;
    *last = timestamp;
    return true;
}
#endif
