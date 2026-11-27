/* The voice worker's table of video codecs: names and payload types, where a
 * keyframe starts in each codec's RTP payload, and that each chain it selects
 * builds and takes a share's numbers. */
#include "net/voice/codec.h"
#include <stdio.h>
#include <string.h>

#define KEY(codec, ...)                                                                            \
    voice_codec_keyframe(codec, (const guint8[]){__VA_ARGS__},                                     \
                         sizeof((const guint8[]){__VA_ARGS__}))

static void names(void)
{
    g_assert_cmpint(voice_codec_named("VP8"), ==, VOICE_VP8);
    g_assert_cmpint(voice_codec_named("vp9"), ==, VOICE_VP9);
    g_assert_cmpint(voice_codec_named("H264"), ==, VOICE_H264);
    g_assert_cmpint(voice_codec_named("AV1"), ==, VOICE_CODEC_NONE);
    g_assert_cmpint(voice_codec_named(""), ==, VOICE_CODEC_NONE);
    g_assert_cmpint(voice_codec_named(NULL), ==, VOICE_CODEC_NONE);
    g_assert_cmpstr(voice_codec_name(VOICE_VP8), ==, "VP8");
    g_assert_cmpstr(voice_codec_name(VOICE_H264), ==, "H264");
    g_assert_cmpstr(voice_codec_name(VOICE_CODEC_NONE), ==, "");
    /* The payload types of the offer's video lines. */
    g_assert_cmpint(voice_codec_payload(VOICE_VP8), ==, 96);
    g_assert_cmpint(voice_codec_payload(VOICE_VP9), ==, 98);
    g_assert_cmpint(voice_codec_payload(VOICE_H264), ==, 102);
    g_assert_cmpint(voice_codec_payload(VOICE_CODEC_NONE), ==, 0);
}
static void vp8(void)
{
    /* Start of the first partition, and the frame tag's lowest bit clear. */
    g_assert(KEY(VOICE_VP8, 0x10, 0x00));
    g_assert(!KEY(VOICE_VP8, 0x10, 0x01)); /* A frame predicted from another. */
    g_assert(!KEY(VOICE_VP8, 0x00, 0x00)); /* Not a start. */
    g_assert(!KEY(VOICE_VP8, 0x11, 0x00)); /* Another partition. */
    /* The descriptor's extension: a 15-bit picture number, then the tag. */
    g_assert(KEY(VOICE_VP8, 0x90, 0x80, 0x81, 0x02, 0x00));
    g_assert(!KEY(VOICE_VP8, 0x90, 0x80, 0x81, 0x02, 0x01));
    /* A 7-bit picture number, a layer index and a key index. */
    g_assert(KEY(VOICE_VP8, 0x90, 0xf0, 0x05, 0x00, 0x00, 0x00));
    g_assert(!KEY(VOICE_VP8, 0x90, 0x80, 0x81)); /* Cut before the tag. */
    g_assert(!KEY(VOICE_VP8, 0x90));
    g_assert(!voice_codec_keyframe(VOICE_VP8, (const guint8[]){0}, 0));
}
static void vp9(void)
{
    /* The beginning of a frame that predicts from no other. */
    g_assert(KEY(VOICE_VP9, 0x08));
    g_assert(KEY(VOICE_VP9, 0x8c, 0x12));
    g_assert(!KEY(VOICE_VP9, 0x48)); /* Predicted. */
    g_assert(!KEY(VOICE_VP9, 0x04)); /* The end of a frame, not its beginning. */
    g_assert(!voice_codec_keyframe(VOICE_VP9, (const guint8[]){0}, 0));
}
static void h264(void)
{
    /* One unit in the packet: a parameter set or an IDR slice opens a stream. */
    g_assert(KEY(VOICE_H264, 0x67, 0x42, 0xc0, 0x1f)); /* Sequence parameters. */
    g_assert(KEY(VOICE_H264, 0x68, 0xce));             /* Picture parameters. */
    g_assert(KEY(VOICE_H264, 0x65, 0x88));             /* An IDR slice. */
    g_assert(!KEY(VOICE_H264, 0x41, 0x9a));            /* A predicted slice. */
    g_assert(!KEY(VOICE_H264, 0x06, 0x05));            /* Supplemental information. */
    /* A fragmented unit: only the first piece of an IDR slice. */
    g_assert(KEY(VOICE_H264, 0x7c, 0x85, 0x88));
    g_assert(!KEY(VOICE_H264, 0x7c, 0x05, 0x88)); /* A later piece of it. */
    g_assert(!KEY(VOICE_H264, 0x7c, 0x45, 0x88)); /* Its last piece. */
    g_assert(!KEY(VOICE_H264, 0x7c, 0x81, 0x9a)); /* The first piece of a predicted slice. */
    g_assert(!KEY(VOICE_H264, 0x7c));             /* Cut before the unit's own header. */
    /* An aggregate: any unit inside it. */
    g_assert(KEY(VOICE_H264, 0x78, 0x00, 0x02, 0x67, 0x42, 0x00, 0x02, 0x68, 0xce));
    g_assert(KEY(VOICE_H264, 0x78, 0x00, 0x02, 0x06, 0x05, 0x00, 0x02, 0x65, 0x88));
    g_assert(!KEY(VOICE_H264, 0x78, 0x00, 0x02, 0x06, 0x05, 0x00, 0x02, 0x41, 0x9a));
    /* A length past the packet's end, and an empty unit, end the search. */
    g_assert(!KEY(VOICE_H264, 0x78, 0x00, 0x09, 0x06, 0x05, 0x00, 0x02, 0x65, 0x88));
    g_assert(!KEY(VOICE_H264, 0x78, 0x00, 0x00, 0x65, 0x88));
    g_assert(!KEY(VOICE_H264, 0x78, 0x00));
    g_assert(!voice_codec_keyframe(VOICE_H264, (const guint8[]){0}, 0));
    g_assert(!voice_codec_keyframe(VOICE_H264, NULL, 4));
    g_assert(!KEY(VOICE_CODEC_NONE, 0x65, 0x88));
}

static gint64 number(GstElement *element, const char *property)
{
    GParamSpec *spec = g_object_class_find_property(G_OBJECT_GET_CLASS(element), property);
    g_assert_nonnull(spec);
    GValue value = G_VALUE_INIT, wide = G_VALUE_INIT;
    g_value_init(&value, spec->value_type);
    g_value_init(&wide, G_TYPE_INT64);
    g_object_get_property(G_OBJECT(element), property, &value);
    g_assert(g_value_transform(&value, &wide));
    gint64 result = g_value_get_int64(&wide);
    g_value_unset(&value);
    g_value_unset(&wide);
    return result;
}
/* Each installed chain parses into elements with the names the worker looks
 * for, and its encoder takes the numbers under whatever names it has. */
static unsigned chains(void)
{
    static const voice_codec all[] = {VOICE_VP8, VOICE_VP9, VOICE_H264};
    unsigned found = 0;
    for (size_t i = 0; i < G_N_ELEMENTS(all); ++i)
        for (int encode = 0; encode < 2; ++encode) {
            const voice_chain *chain = voice_chain_select(all[i], encode);
            if (!chain) {
                printf("%s %s: not in this GStreamer, skipped.\n", voice_codec_name(all[i]),
                       encode ? "encoding" : "decoding");
                continue;
            }
            ++found;
            g_assert_cmpint(chain->codec, ==, all[i]);
            g_assert_cmpint(chain->encode, ==, encode);
            g_assert_nonnull(chain->name);
            GError *error = NULL;
            GstElement *bin = gst_parse_bin_from_description(chain->launch, true, &error);
            g_assert_no_error(error);
            g_assert_nonnull(bin);
            gst_object_ref_sink(bin);
            if (!encode) {
                GstElement *depay = gst_bin_get_by_name(GST_BIN(bin), "depay");
                g_assert_nonnull(depay);
                gst_object_unref(depay);
                g_assert_null(chain->bitrate);
            } else {
                GstElement *encoder = gst_bin_get_by_name(GST_BIN(bin), "encoder"),
                           *pay = gst_bin_get_by_name(GST_BIN(bin), "pay");
                g_assert_nonnull(encoder);
                g_assert_nonnull(pay);
                voice_chain_configure(chain, encoder, 1500000, 3000, 3, 30);
                g_assert_cmpint(number(encoder, chain->bitrate), ==, 1500000);
                g_assert_cmpint(number(encoder, chain->interval), ==, 3000);
                char **threads = g_strsplit(chain->threads, " ", -1);
                for (char **name = threads; *name; ++name)
                    g_assert_cmpint(number(encoder, *name), ==, 3);
                g_strfreev(threads);
                /* Keyframes held to thirty frames' worth of bits, in percent. */
                if (chain->burst)
                    g_assert_cmpint(number(encoder, chain->burst), ==, 900);
                gst_object_unref(encoder);
                gst_object_unref(pay);
            }
            gst_object_unref(bin);
        }
    voice_chain_configure(NULL, NULL, 1, 1, 1, 1);
    g_assert_null(voice_chain_select(VOICE_CODEC_NONE, false));
    g_assert_null(voice_chain_select(VOICE_CODEC_NONE, true));
    return found;
}
int main(void)
{
    names();
    vp8();
    vp9();
    h264();
    GError *error = NULL;
    if (!gst_init_check(NULL, NULL, &error)) {
        g_clear_error(&error);
        puts("Codec names and keyframe starts verified; GStreamer did not start, chains skipped.");
        return 0;
    }
    printf("Codec names, keyframe starts and %u chains verified.\n", chains());
    return 0;
}
