/* The voice worker's table of video codecs: names and payload types, where a
 * keyframe starts in each codec's RTP payload, and that each chain it selects
 * builds and takes a share's numbers. */
#include "net/voice/codec.h"
#include "net/voice/worker.h"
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
/* The most a numeric property takes, to see a number held to it. */
static gint64 most(GstElement *element, const char *property)
{
    GParamSpec *spec = g_object_class_find_property(G_OBJECT_GET_CLASS(element), property);
    g_assert_nonnull(spec);
    return G_IS_PARAM_SPEC_UINT(spec)  ? (gint64)G_PARAM_SPEC_UINT(spec)->maximum
           : G_IS_PARAM_SPEC_INT(spec) ? (gint64)G_PARAM_SPEC_INT(spec)->maximum
                                       : G_MAXINT64;
}
/* Each chain installed parses into elements with the names the worker looks
 * for, and its encoder takes the numbers under whatever names, units and
 * ranges it has. The card's chains are checked where this machine has them. */
static unsigned chains(void)
{
    static const voice_codec all[] = {VOICE_VP8, VOICE_VP9, VOICE_H264, VOICE_CODEC_NONE};
    static const voice_stage stages[] = {VOICE_DECODE, VOICE_ENCODE, VOICE_SCALE};
    static const char *const named[] = {"depay", "encoder", "scale"};
    unsigned found = 0;
    for (size_t i = 0; i < G_N_ELEMENTS(all); ++i)
        for (size_t k = 0; k < G_N_ELEMENTS(stages); ++k)
            for (int hardware = 0; hardware < 2; ++hardware) {
                const voice_chain *chain = voice_chain_select(all[i], stages[k], hardware);
                /* Sizing serves every codec and belongs to none. */
                if ((all[i] == VOICE_CODEC_NONE) != (stages[k] == VOICE_SCALE)) {
                    g_assert_null(chain);
                    continue;
                }
                if (!chain) {
                    printf("%s stage %d: not in this GStreamer, skipped.\n",
                           voice_codec_name(all[i]), (int)stages[k]);
                    continue;
                }
                /* Without the card allowed, only the processor's. */
                g_assert(hardware || !chain->hardware);
                if (hardware && !chain->hardware)
                    continue; /* Seen already as the processor's. */
                ++found;
                g_assert_cmpint(chain->codec, ==, all[i]);
                g_assert_cmpint(chain->stage, ==, stages[k]);
                g_assert_nonnull(chain->name);
                GError *error = NULL;
                GstElement *bin = gst_parse_bin_from_description(chain->launch, true, &error);
                g_assert_no_error(error);
                g_assert_nonnull(bin);
                gst_object_ref_sink(bin);
                GstElement *element = gst_bin_get_by_name(GST_BIN(bin), named[k]);
                g_assert_nonnull(element);
                if (stages[k] == VOICE_DECODE) {
                    g_assert_null(chain->bitrate);
                    g_assert_null(chain->raw);
                } else if (stages[k] == VOICE_SCALE) {
                    voice_chain_configure(chain, element, 0, 0, 3, 30);
                    if (chain->threads)
                        g_assert_cmpint(number(element, chain->threads), ==, 3);
                } else {
                    GstElement *pay = gst_bin_get_by_name(GST_BIN(bin), "pay");
                    g_assert_nonnull(pay);
                    gst_object_unref(pay);
                    g_assert_nonnull(chain->raw);
                    g_assert_cmpuint(chain->unit, >, 0);
                    /* A keyframe interval past what the encoder takes is held
                     * to it instead of being refused. */
                    voice_chain_configure(chain, element, 1500000, 3000, 3, 30);
                    g_assert_cmpint(number(element, chain->bitrate), ==, 1500000 / chain->unit);
                    g_assert_cmpint(number(element, chain->interval), ==,
                                    MIN(3000, most(element, chain->interval)));
                    char **threads = g_strsplit(chain->threads ? chain->threads : "", " ", -1);
                    for (char **name = threads; *name; ++name)
                        g_assert_cmpint(number(element, *name), ==, 3);
                    g_strfreev(threads);
                    /* Keyframes held to thirty frames' worth of bits, in percent. */
                    if (chain->burst)
                        g_assert_cmpint(number(element, chain->burst), ==, 900);
                }
                gst_object_unref(element);
                gst_object_unref(bin);
            }
    voice_chain_configure(NULL, NULL, 1, 1, 1, 1);
    return found;
}
/* A chain that failed is passed over until the failures are forgotten, which
 * turning the setting on again does. */
static void failures(void)
{
    /* The processor's chains are the last there are: none is set aside. */
    const voice_chain *software = voice_chain_select(VOICE_VP8, VOICE_ENCODE, false);
    if (software) {
        voice_chain_failed(software);
        g_assert(voice_chain_select(VOICE_VP8, VOICE_ENCODE, false) == software);
    }
    voice_chain_failed(NULL);
    static const voice_chain stranger = {
        .codec = VOICE_VP8, .stage = VOICE_DECODE, .hardware = true};
    voice_chain_failed(&stranger);
    const voice_chain *card = voice_chain_select(VOICE_H264, VOICE_ENCODE, true);
    if (!card || !card->hardware) {
        puts("No card encodes H.264 here: a card's failures are tested with the stand-ins.");
        return;
    }
    const voice_chain *sizing = voice_chain_select(VOICE_CODEC_NONE, VOICE_SCALE, true);
    voice_chain_failed(card);
    const voice_chain *next = voice_chain_select(VOICE_H264, VOICE_ENCODE, true);
    g_assert(next != card);
    g_assert(!next || !next->hardware);
    /* Another stage's chains are untouched. */
    g_assert(voice_chain_select(VOICE_CODEC_NONE, VOICE_SCALE, true) == sizing);
    /* The setting staying on, or going off, forgets nothing. */
    voice_chains_setting(true);
    g_assert(voice_chain_select(VOICE_H264, VOICE_ENCODE, true) == next);
    voice_chains_setting(false);
    g_assert(voice_chain_select(VOICE_H264, VOICE_ENCODE, true) == next);
    /* Turned on again, the card gets another chance. */
    voice_chains_setting(true);
    g_assert(voice_chain_select(VOICE_H264, VOICE_ENCODE, true) == card);
    voice_chain_failed(card);
    voice_chains_reset();
    g_assert(voice_chain_select(VOICE_H264, VOICE_ENCODE, true) == card);
}
/* The allowance of an encoder that skips no frames, at 800 kbit/s: 100 000
 * bytes a second, a second's worth at most in hand, frames kept out while
 * more than half a second is owed. Time is given, in microseconds. */
static void budget(void)
{
    voice_budget b;
    voice_budget_init(&b);
    /* Not started, or started for an encoder that holds its own rate. */
    g_assert(voice_budget_admit(&b, 0));
    voice_budget_spent(&b, 10000000, 0);
    g_assert(voice_budget_admit(&b, 0));
    voice_budget_start(&b, 0, 0);
    voice_budget_spent(&b, 10000000, 0);
    g_assert(voice_budget_admit(&b, 1));
    voice_budget_start(&b, -5, 0);
    g_assert(voice_budget_admit(&b, 1));

    voice_budget_start(&b, 800000, 1000000);
    /* A second's worth is in hand for the first keyframe. */
    voice_budget_spent(&b, 100000, 1000000);
    g_assert(voice_budget_admit(&b, 1000000));
    /* Half a second owed is the limit: one byte more keeps frames out. */
    voice_budget_spent(&b, 49999, 1000000);
    g_assert(voice_budget_admit(&b, 1000000));
    voice_budget_spent(&b, 1, 1000000);
    g_assert(!voice_budget_admit(&b, 1000000));
    /* Ten milliseconds bring a thousand bytes back. */
    g_assert(voice_budget_admit(&b, 1010000));
    /* A clock that steps back fills nothing and is taken as now. */
    voice_budget_spent(&b, 2000, 900000);
    g_assert(!voice_budget_admit(&b, 900000));
    g_assert(voice_budget_admit(&b, 920000));
    /* However long nothing is sent, no more than a second's worth is kept. */
    const gint64 later = 920000 + 3600 * (gint64)G_USEC_PER_SEC;
    g_assert(voice_budget_admit(&b, later));
    voice_budget_spent(&b, 149999, later);
    g_assert(voice_budget_admit(&b, later));
    voice_budget_spent(&b, 1, later);
    g_assert(!voice_budget_admit(&b, later));
    voice_budget_clear(&b);
}
static bool registered(const char *factory)
{
    GstElementFactory *found = gst_element_factory_find(factory);
    if (found)
        gst_object_unref(found);
    return found != NULL;
}
/* A directory's plugins are loaded when asked, and not the ones of a directory
 * inside it: that is how a package's plugins for a graphics card, kept in
 * "hardware" inside its plugin directory, stay out until a card may be used. */
static void plugins(const char *directory)
{
    char *inside = g_build_filename(directory, "hardware", NULL),
         *absent = g_build_filename(directory, "absent", NULL);
    g_assert(!registered("papotestelement"));
    g_assert_cmpuint(voice_plugins_load(NULL), ==, 0);
    g_assert_cmpuint(voice_plugins_load(absent), ==, 0);
    g_assert_cmpuint(voice_plugins_load(directory), ==, 0);
    g_assert(!registered("papotestelement"));
    g_assert_cmpuint(voice_plugins_load(inside), ==, 1);
    g_assert(registered("papotestelement"));
    /* A program run from where no package is has no such directory. */
    voice_hardware_plugins();
    voice_hardware_plugins();
    g_free(inside);
    g_free(absent);
}
int main(int argc, char **argv)
{
    names();
    vp8();
    vp9();
    h264();
    budget();
    GError *error = NULL;
    if (!gst_init_check(NULL, NULL, &error)) {
        g_clear_error(&error);
        puts("Codec names and keyframe starts verified; GStreamer did not start, chains skipped.");
        return 0;
    }
    if (argc > 1)
        plugins(argv[1]);
    unsigned verified = chains();
    failures();
    printf("Codec names, keyframe starts, %u chains, failures and the budget verified.\n",
           verified);
    return 0;
}
