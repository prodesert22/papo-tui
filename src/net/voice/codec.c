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
#define H264_PAY "rtph264pay name=pay aggregate-mode=zero-latency config-interval=-1 mtu=1200"
/* The card's rows come first within a stage. They are the ones proven on a
 * card: VA-API with H.264 both ways, VP9 decoded, and its sizing. */
static const voice_chain chains[] = {
    /* The parser puts the depayloader's units together as whole pictures,
     * which is what these decoders take. */
    {.codec = VOICE_H264,
     .stage = VOICE_DECODE,
     .hardware = true,
     .name = "vah264dec",
     .needs = "rtph264depay h264parse vah264dec",
     .launch = "rtph264depay name=depay ! h264parse ! vah264dec"},
    /* macOS: VideoToolbox, on the Mac's media engine. */
    {.codec = VOICE_H264,
     .stage = VOICE_DECODE,
     .hardware = true,
     .name = "vtdec_hw",
     .needs = "rtph264depay h264parse vtdec_hw",
     .launch = "rtph264depay name=depay ! h264parse ! vtdec_hw"},
    {.codec = VOICE_VP9,
     .stage = VOICE_DECODE,
     .hardware = true,
     .name = "vavp9dec",
     .needs = "rtpvp9depay vp9parse vavp9dec",
     .launch = "rtpvp9depay name=depay ! vp9parse ! vavp9dec"},
    {.codec = VOICE_VP8,
     .stage = VOICE_DECODE,
     .name = "vp8dec",
     .needs = "rtpvp8depay vp8dec",
     .launch = "rtpvp8depay name=depay ! vp8dec"},
    {.codec = VOICE_VP9,
     .stage = VOICE_DECODE,
     .name = "vp9dec",
     .needs = "rtpvp9depay vp9dec",
     .launch = "rtpvp9depay name=depay ! vp9dec"},
    {.codec = VOICE_H264,
     .stage = VOICE_DECODE,
     .name = "openh264dec",
     .needs = "rtph264depay h264parse openh264dec",
     .launch = "rtph264depay name=depay ! h264parse ! openh264dec"},
    /* The card's H.264 at a variable rate, where the number given is the
     * most it sends and two thirds of it what it aims at: at a constant rate
     * this card starts every keyframe ten decibels down and takes a second
     * to recover, and holds a still page no better. One reference frame, as
     * a decoder that lost a packet asks for a keyframe anyway. It encodes
     * every frame it is given, so the frames are what holds it (unbounded).
     * Constrained baseline is the profile every WebRTC decoder has. */
    {.codec = VOICE_H264,
     .stage = VOICE_ENCODE,
     .hardware = true,
     .name = "vah264enc",
     .needs = "vah264enc rtph264pay",
     .launch = "vah264enc name=encoder rate-control=vbr ref-frames=1 ! "
               "video/x-h264,profile=constrained-baseline ! " H264_PAY,
     .raw = "NV12",
     .bitrate = "bitrate",
     .interval = "key-int-max",
     .unit = 1000,
     .unbounded = true},
    /* macOS: VideoToolbox in real time, without reordered frames, which a viewer would wait
     * for. Its rate is in kbit/s; a refused profile or session falls back to OpenH264. */
    {.codec = VOICE_H264,
     .stage = VOICE_ENCODE,
     .hardware = true,
     .name = "vtenc_h264_hw",
     .needs = "vtenc_h264_hw rtph264pay",
     .launch = "vtenc_h264_hw name=encoder realtime=true allow-frame-reordering=false ! "
               "video/x-h264,profile=constrained-baseline ! " H264_PAY,
     .raw = "NV12",
     .bitrate = "bitrate",
     .interval = "max-keyframe-interval",
     .unit = 1000},
    {.codec = VOICE_VP8,
     .stage = VOICE_ENCODE,
     .name = "vp8enc",
     .needs = "vp8enc rtpvp8pay",
     .launch = "vp8enc " VPX " ! rtpvp8pay name=pay picture-id-mode=15-bit mtu=1200",
     .raw = "I420",
     .bitrate = "target-bitrate",
     .interval = "keyframe-max-dist",
     .threads = "threads",
     .burst = "max-intra-bitrate",
     .unit = 1},
    /* No frames held back: VP9 would keep twenty-five by default (VPX). */
    {.codec = VOICE_VP9,
     .stage = VOICE_ENCODE,
     .name = "vp9enc",
     .needs = "vp9enc rtpvp9pay",
     .launch = "vp9enc " VPX " row-mt=true ! rtpvp9pay name=pay picture-id-mode=15-bit mtu=1200",
     .raw = "I420",
     .bitrate = "target-bitrate",
     .interval = "keyframe-max-dist",
     .threads = "threads",
     .burst = "max-intra-bitrate",
     .unit = 1},
    /* OpenH264 in its screen mode, which follows scrolling and keeps a still
     * page: on a scrolling desktop it gave 32.7 dB where its camera mode gave
     * 26.7 with a third of the frames skipped. That mode holds the quantiser
     * at 26 or above, which stops a still page at 31 dB; from 16 it reaches
     * the 33.3 dB the other codecs do. Frames are skipped to hold the target:
     * without it, noise on the screen was sent at fifty times the target.
     * A slice for each thread, since it encodes one slice on one thread.
     * The parameter sets go with every keyframe, for whoever starts there. */
    {.codec = VOICE_H264,
     .stage = VOICE_ENCODE,
     .name = "openh264enc",
     .needs = "openh264enc rtph264pay",
     .launch = "openh264enc name=encoder usage-type=screen rate-control=bitrate complexity=low "
               "enable-frame-skip=true qp-min=16 slice-mode=n-slices ! "
               "video/x-h264,profile=constrained-baseline ! " H264_PAY,
     .raw = "I420",
     .bitrate = "bitrate",
     .interval = "gop-size",
     .threads = "multi-thread num-slices",
     .unit = 1},
    /* The card halves a 4K screen for a fifth of what the processor spends
     * on it, and as true to the screen; what it does to other ratios was not
     * measured, so the caller gives it whole ratios only. It takes the
     * formats screens are captured in, four bytes a pixel; the converter in
     * front passes those on untouched and turns any other into one it takes. */
    {.stage = VOICE_SCALE,
     .hardware = true,
     .name = "vapostproc",
     .needs = "videoconvert vapostproc",
     .launch = "videoconvert ! vapostproc name=scale add-borders=true"},
    /* Lanczos: a picture that is not sent or shown at its own size keeps its
     * small text, which the two-tap default smears. On several threads: one
     * alone sizes a 4K frame about thirty times a second with nothing else
     * running. */
    {.stage = VOICE_SCALE,
     .name = "videoconvertscale",
     .needs = "videoconvertscale",
     .launch = "videoconvertscale name=scale add-borders=true method=lanczos",
     .threads = "n-threads"},
};
static gint failed[G_N_ELEMENTS(chains)]; /* Atomic. */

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
const voice_chain *voice_chain_select(voice_codec codec, voice_stage stage, bool hardware)
{
    if (hardware)
        voice_hardware_plugins();
    /* A card's elements are not even looked for while it is not to be used:
     * finding them loads its driver into the program. */
    for (size_t i = 0; i < G_N_ELEMENTS(chains); ++i)
        if (chains[i].codec == codec && chains[i].stage == stage &&
            (hardware || !chains[i].hardware) && !g_atomic_int_get(&failed[i]) &&
            installed(chains[i].needs))
            return &chains[i];
    return NULL;
}
void voice_chain_failed(const voice_chain *chain)
{
    /* Only a card's: the processor's chains are the last there are. */
    if (chain >= chains && chain < chains + G_N_ELEMENTS(chains) && chain->hardware)
        g_atomic_int_set(&failed[chain - chains], true);
}
void voice_chains_reset(void)
{
    for (size_t i = 0; i < G_N_ELEMENTS(chains); ++i)
        g_atomic_int_set(&failed[i], false);
}
void voice_chains_setting(bool hardware)
{
    static gint allowed = true; /* Atomic. */
    if (hardware && !g_atomic_int_get(&allowed))
        voice_chains_reset();
    g_atomic_int_set(&allowed, hardware);
}

/* Each encoder names its properties its own way, types them its own way and
 * takes its own range: the value is held to the range and goes as text,
 * converted to whatever the property holds. One past the range would be
 * refused whole and leave the default. */
static void set(GstElement *element, const char *properties, gint64 value)
{
    if (!properties)
        return;
    char **names = g_strsplit(properties, " ", -1);
    for (char **name = names; *name; ++name) {
        GParamSpec *spec = g_object_class_find_property(G_OBJECT_GET_CLASS(element), *name);
        if (!spec)
            continue;
        gint64 held = value;
        if (G_IS_PARAM_SPEC_INT(spec))
            held = CLAMP(held, G_PARAM_SPEC_INT(spec)->minimum, G_PARAM_SPEC_INT(spec)->maximum);
        else if (G_IS_PARAM_SPEC_UINT(spec))
            held = CLAMP(held, (gint64)G_PARAM_SPEC_UINT(spec)->minimum,
                         (gint64)G_PARAM_SPEC_UINT(spec)->maximum);
        char text[24];
        g_snprintf(text, sizeof(text), "%" G_GINT64_FORMAT, held);
        gst_util_set_object_arg(G_OBJECT(element), *name, text);
    }
    g_strfreev(names);
}
void voice_chain_configure(const voice_chain *chain, GstElement *encoder, int bitrate, int interval,
                           int threads, int framerate)
{
    if (!chain || !encoder)
        return;
    set(encoder, chain->bitrate, bitrate / (gint64)MAX(1U, chain->unit));
    set(encoder, chain->interval, interval);
    set(encoder, chain->threads, threads);
    /* Keyframes held to a few frames' worth of bits, in percent of one's. */
    set(encoder, chain->burst, MAX(300, framerate * 30));
}

void voice_budget_init(voice_budget *budget)
{
    g_mutex_init(&budget->lock);
    budget->level = budget->updated = 0;
    budget->bitrate = 0;
}
void voice_budget_clear(voice_budget *budget)
{
    g_mutex_clear(&budget->lock);
}
/* The allowance fills at the bitrate and holds no more than a second of it. */
static void refill(voice_budget *budget, gint64 now)
{
    gint64 second = budget->bitrate / 8;
    if (now > budget->updated)
        budget->level = MIN(second, budget->level + (now - budget->updated) * second / 1000000);
    budget->updated = now;
}
void voice_budget_start(voice_budget *budget, int bitrate, gint64 now)
{
    g_mutex_lock(&budget->lock);
    budget->bitrate = MAX(0, bitrate);
    budget->level = budget->bitrate / 8; /* A keyframe is owed to whoever starts. */
    budget->updated = now;
    g_mutex_unlock(&budget->lock);
}
bool voice_budget_admit(voice_budget *budget, gint64 now)
{
    g_mutex_lock(&budget->lock);
    bool admitted = true;
    if (budget->bitrate) {
        refill(budget, now);
        admitted = budget->level > -(gint64)(budget->bitrate / 16);
    }
    g_mutex_unlock(&budget->lock);
    return admitted;
}
void voice_budget_spent(voice_budget *budget, gsize bytes, gint64 now)
{
    g_mutex_lock(&budget->lock);
    if (budget->bitrate) {
        refill(budget, now);
        budget->level -= (gint64)bytes;
    }
    g_mutex_unlock(&budget->lock);
}
