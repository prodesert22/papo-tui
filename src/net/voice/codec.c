#include "net/voice/codec.h"
#include <string.h>

/* The payload types are the ones the offer carries (video.c): the server
 * answers with one of them and sends and expects that number. */
static const struct {
    voice_codec codec;
    const char *name;
    int payload;
} codecs[] = {{VOICE_VP8, "VP8", 96}, {VOICE_VP9, "VP9", 98}, {VOICE_H264, "H264", 102}};

voice_codec voice_codec_named(const char *encoding)
{
    for (size_t i = 0; encoding && i < G_N_ELEMENTS(codecs); ++i)
        if (!g_ascii_strcasecmp(encoding, codecs[i].name))
            return codecs[i].codec;
    return VOICE_CODEC_NONE;
}
const char *voice_codec_name(voice_codec codec)
{
    for (size_t i = 0; i < G_N_ELEMENTS(codecs); ++i)
        if (codecs[i].codec == codec)
            return codecs[i].name;
    return "";
}
int voice_codec_payload(voice_codec codec)
{
    for (size_t i = 0; i < G_N_ELEMENTS(codecs); ++i)
        if (codecs[i].codec == codec)
            return codecs[i].payload;
    return 0;
}

/* Keyframe starts, read from the RTP payload (RFC 7741, RFC 9628, RFC 6184). */
static bool vp8_keyframe(const guint8 *p, guint size)
{
    if (size < 1)
        return false;
    guint at = 1;
    bool start = p[0] & 0x10;
    guint partition = p[0] & 0x07;
    if (p[0] & 0x80) {
        if (size < 2)
            return false;
        guint8 extension = p[1];
        at = 2;
        if (extension & 0x80) {
            if (size <= at)
                return false;
            at += p[at] & 0x80 ? 2 : 1;
        }
        if (extension & 0x40)
            ++at;
        if (extension & 0x30)
            ++at;
    }
    /* RFC 6386: the frame tag's lowest bit is 0 on a keyframe. */
    return start && !partition && size > at && !(p[at] & 0x01);
}
static bool vp9_keyframe(const guint8 *p, guint size)
{
    /* Beginning of a frame (B) that does not predict from another (P). */
    return size >= 1 && (p[0] & 0x08) && !(p[0] & 0x40);
}
/* What the server takes for the start of a stream it forwards (its
 * isH264RandomAccessPacket): a parameter set or an IDR slice, alone, at the
 * start of a fragmented unit, or inside an aggregate. A keyframe is sent with
 * its parameter sets in front, so the gate opens at the first of them. */
static bool h264_random_access(guint8 type)
{
    return type == 5 || type == 7 || type == 8;
}
static bool h264_keyframe(const guint8 *p, guint size)
{
    if (size < 1)
        return false;
    guint8 type = p[0] & 0x1f;
    if (h264_random_access(type))
        return true;
    if (type == 28) /* FU-A: the unit's own type follows, with a start bit. */
        return size >= 2 && (p[1] & 0x80) && (p[1] & 0x1f) == 5;
    if (type != 24) /* STAP-A: units one after another, each after its length. */
        return false;
    for (guint at = 1; at + 2 <= size;) {
        guint length = ((guint)p[at] << 8) | p[at + 1];
        at += 2;
        if (!length || at + length > size)
            return false;
        if (h264_random_access(p[at] & 0x1f))
            return true;
        at += length;
    }
    return false;
}
bool voice_codec_keyframe(voice_codec codec, const guint8 *payload, guint size)
{
    return payload && (codec == VOICE_VP8    ? vp8_keyframe(payload, size)
                       : codec == VOICE_VP9  ? vp9_keyframe(payload, size)
                       : codec == VOICE_H264 ? h264_keyframe(payload, size)
                                             : false);
}

/* A screen at one target, whatever the encoder: a second of buffer, not the
 * six of a file, and frames dropped when the screen is too busy for the
 * target. What goes over it arrives in a burst, and a burst is what loses
 * packets on the way. */
#define VPX                                                                                        \
    "name=encoder deadline=1 cpu-used=8 lag-in-frames=0 end-usage=cbr buffer-size=1000 "           \
    "buffer-initial-size=500 buffer-optimal-size=600 dropframe-threshold=30"
static const voice_chain chains[] = {
    {VOICE_VP8, false, "vp8dec", "rtpvp8depay vp8dec", "rtpvp8depay name=depay ! vp8dec", NULL,
     NULL, NULL, NULL},
    {VOICE_VP9, false, "vp9dec", "rtpvp9depay vp9dec", "rtpvp9depay name=depay ! vp9dec", NULL,
     NULL, NULL, NULL},
    /* The parser puts the depayloader's units together as whole pictures,
     * which is what the decoder takes. */
    {VOICE_H264, false, "openh264dec", "rtph264depay h264parse openh264dec",
     "rtph264depay name=depay ! h264parse ! openh264dec", NULL, NULL, NULL, NULL},
    {VOICE_VP8, true, "vp8enc", "vp8enc rtpvp8pay",
     "vp8enc " VPX " ! rtpvp8pay name=pay picture-id-mode=15-bit mtu=1200", "target-bitrate",
     "keyframe-max-dist", "threads", "max-intra-bitrate"},
    /* No frames held back: VP9 would keep twenty-five by default (VPX). */
    {VOICE_VP9, true, "vp9enc", "vp9enc rtpvp9pay",
     "vp9enc " VPX " row-mt=true ! rtpvp9pay name=pay picture-id-mode=15-bit mtu=1200",
     "target-bitrate", "keyframe-max-dist", "threads", "max-intra-bitrate"},
    /* OpenH264 in its screen mode, which follows scrolling and keeps a still
     * page: on a scrolling desktop it gave 32.7 dB where its camera mode gave
     * 26.7 with a third of the frames skipped. That mode holds the quantiser
     * at 26 or above, which stops a still page at 31 dB; from 16 it reaches
     * the 33.3 dB the other codecs do. Frames are skipped to hold the target:
     * without it, noise on the screen was sent at fifty times the target.
     * A slice for each thread, since it encodes one slice on one thread.
     * Constrained baseline is the profile every WebRTC decoder has, and the
     * parameter sets go with every keyframe, for whoever starts there. */
    {VOICE_H264, true, "openh264enc", "openh264enc rtph264pay",
     "openh264enc name=encoder usage-type=screen rate-control=bitrate complexity=low "
     "enable-frame-skip=true qp-min=16 slice-mode=n-slices ! "
     "video/x-h264,profile=constrained-baseline ! "
     "rtph264pay name=pay aggregate-mode=zero-latency config-interval=-1 mtu=1200",
     "bitrate", "gop-size", "multi-thread num-slices", NULL},
};

static bool installed(const char *needs)
{
    char **names = g_strsplit(needs, " ", -1);
    bool all = true;
    for (char **name = names; all && *name; ++name) {
        GstElementFactory *factory = gst_element_factory_find(*name);
        all = factory != NULL;
        if (factory)
            gst_object_unref(factory);
    }
    g_strfreev(names);
    return all;
}
const voice_chain *voice_chain_select(voice_codec codec, bool encode)
{
    for (size_t i = 0; i < G_N_ELEMENTS(chains); ++i)
        if (chains[i].codec == codec && chains[i].encode == encode && installed(chains[i].needs))
            return &chains[i];
    return NULL;
}

/* Each encoder names its properties its own way, and types them its own way:
 * the value goes as text, converted to whatever the property holds. */
static void set(GstElement *element, const char *properties, int value)
{
    if (!properties)
        return;
    char text[16];
    g_snprintf(text, sizeof(text), "%d", value);
    char **names = g_strsplit(properties, " ", -1);
    for (char **name = names; *name; ++name)
        if (g_object_class_find_property(G_OBJECT_GET_CLASS(element), *name))
            gst_util_set_object_arg(G_OBJECT(element), *name, text);
    g_strfreev(names);
}
void voice_chain_configure(const voice_chain *chain, GstElement *encoder, int bitrate, int interval,
                           int threads, int framerate)
{
    if (!chain || !encoder)
        return;
    set(encoder, chain->bitrate, bitrate);
    set(encoder, chain->interval, interval);
    set(encoder, chain->threads, threads);
    /* Keyframes held to a few frames' worth of bits, in percent of one's. */
    set(encoder, chain->burst, MAX(300, framerate * 30));
}
