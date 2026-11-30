/* The VA-API stand-ins of the voice tests: that each replaces the real element of its name, does
 * its work in software, takes the real element's properties and, when told, refuses to start,
 * fails after some buffers or swallows them. */
#include "voice_standins.h"
#include <gst/gst.h>
#include <gst/video/video.h>
#include <stdio.h>
#include <string.h>

#define DEADLINE (20 * GST_SECOND)
#define FRAMES 30

typedef struct {
    gint buffers, keyframes;
} counts;
typedef struct {
    const char *factory, *launch;
} chain;
/* Each stand-in between elements that need it, ending in a sink named out. */
static const chain chains[] = {
    {"vah264dec", "videotestsrc num-buffers=30 ! video/x-raw,width=320,height=240 ! openh264enc ! "
                  "h264parse ! vah264dec ! fakesink name=out sync=false"},
    {"vavp9dec", "videotestsrc num-buffers=30 ! video/x-raw,width=320,height=240 ! "
                 "vp9enc deadline=1 ! vavp9dec ! fakesink name=out sync=false"},
    {"vah264enc", "videotestsrc num-buffers=30 ! video/x-raw,width=320,height=240 ! vah264enc ! "
                  "h264parse ! fakesink name=out sync=false"},
    {"vapostproc", "videotestsrc num-buffers=30 ! video/x-raw,width=320,height=240 ! vapostproc ! "
                   "fakesink name=out sync=false"},
};
static const char live[] = "videotestsrc is-live=true ! video/x-raw,width=320,height=240,"
                           "framerate=30/1 ! vapostproc ! fakesink name=out sync=false";

static GstPadProbeReturn count_probe(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    counts *seen = data;
    g_atomic_int_inc(&seen->buffers);
    if (!GST_BUFFER_FLAG_IS_SET(GST_PAD_PROBE_INFO_BUFFER(info), GST_BUFFER_FLAG_DELTA_UNIT))
        g_atomic_int_inc(&seen->keyframes);
    return GST_PAD_PROBE_OK;
}
/* Counts what passes the pad of the element called name. */
static void watch(GstElement *pipeline, const char *name, const char *pad, counts *seen)
{
    GstElement *element = gst_bin_get_by_name(GST_BIN(pipeline), name);
    g_assert_nonnull(element);
    GstPad *target = gst_element_get_static_pad(element, pad);
    gst_pad_add_probe(target, GST_PAD_PROBE_TYPE_BUFFER, count_probe, seen, NULL);
    gst_object_unref(target);
    gst_object_unref(element);
}
static GstElement *launch(const char *description)
{
    GError *error = NULL;
    GstElement *pipeline = gst_parse_launch(description, &error);
    g_assert_no_error(error);
    g_assert_nonnull(pipeline);
    return pipeline;
}
static void discard(GstElement *pipeline)
{
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(pipeline);
}
static void play(GstElement *pipeline)
{
    g_assert_cmpint(gst_element_set_state(pipeline, GST_STATE_PLAYING), !=,
                    GST_STATE_CHANGE_FAILURE);
}
/* The next message of the types, within the deadline. */
static GstMessage *next(GstElement *pipeline, GstMessageType types)
{
    GstBus *bus = gst_element_get_bus(pipeline);
    GstMessage *message = gst_bus_timed_pop_filtered(bus, DEADLINE, types);
    gst_object_unref(bus);
    g_assert_nonnull(message);
    return message;
}
/* Whether an element of the factory is the message's source or holds it. */
static bool from_standin(GstMessage *message, const char *factory)
{
    GstObject *at = gst_object_ref(GST_MESSAGE_SRC(message));
    while (at) {
        GstElementFactory *made =
            GST_IS_ELEMENT(at) ? gst_element_get_factory(GST_ELEMENT(at)) : NULL;
        if (made && !strcmp(GST_OBJECT_NAME(made), factory)) {
            gst_object_unref(at);
            return true;
        }
        GstObject *parent = gst_object_get_parent(at);
        gst_object_unref(at);
        at = parent;
    }
    return false;
}
static void expect_eos(GstElement *pipeline)
{
    play(pipeline);
    GstMessage *message = next(pipeline, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
        GError *error = NULL;
        gst_message_parse_error(message, &error, NULL);
        g_error("Error instead of the end of the stream: %s", error->message);
    }
    gst_message_unref(message);
}
static void wait_for(const gint *value, gint least)
{
    gint64 end = g_get_monotonic_time() + DEADLINE / GST_USECOND;
    while (g_atomic_int_get(value) < least) {
        g_assert_cmpint(g_get_monotonic_time(), <, end);
        g_usleep(1000);
    }
}
static void wait_standin(const char *factory, unsigned least)
{
    gint64 end = g_get_monotonic_time() + DEADLINE / GST_USECOND;
    while (voice_standin_buffers(factory) < least) {
        g_assert_cmpint(g_get_monotonic_time(), <, end);
        g_usleep(1000);
    }
}
/* How a property of the element inside a stand-in reads. */
static char *core_text(GstElement *standin, const char *property)
{
    GstElement *core = gst_bin_get_by_name(GST_BIN(standin), "core");
    g_assert_nonnull(core);
    GValue value = G_VALUE_INIT;
    GParamSpec *spec = g_object_class_find_property(G_OBJECT_GET_CLASS(core), property);
    g_assert_nonnull(spec);
    g_value_init(&value, spec->value_type);
    g_object_get_property(G_OBJECT(core), property, &value);
    char *text = gst_value_serialize(&value);
    g_value_unset(&value);
    gst_object_unref(core);
    return text;
}
static void assert_text(char *text, const char *expected)
{
    g_assert_cmpstr(text, ==, expected);
    g_free(text);
}

/* A real VA plugin, found by GST_PLUGIN_PATH, has registered these names already and would
 * register them again if it loaded after the stand-ins: va is the plugin as the registry had it
 * before they were registered, NULL where there is none. */
static void factories(GstPlugin *va)
{
    static const char *const names[] = {"vah264dec", "vavp9dec", "vah264enc", "vapostproc"};
    if (va) {
        printf("A VA plugin was in the registry; the stand-ins took its place.\n");
        g_assert_null(gst_registry_find_plugin(gst_registry_get(), "va"));
        g_assert_null(gst_plugin_load_by_name("va"));
        gst_object_unref(va);
    }
    for (size_t i = 0; i < G_N_ELEMENTS(names); ++i) {
        GstElementFactory *factory = gst_element_factory_find(names[i]);
        g_assert_nonnull(factory);
        /* Never chosen by autoplugging. */
        g_assert_cmpuint(gst_plugin_feature_get_rank(GST_PLUGIN_FEATURE(factory)), ==,
                         GST_RANK_NONE);
        gst_object_unref(factory);
        unsigned before = voice_standin_instances(names[i]);
        GstElement *element = gst_element_factory_make(names[i], NULL);
        g_assert_nonnull(element);
        char *type = g_strdup_printf("PapoStandin_%s", names[i]);
        g_assert_cmpstr(G_OBJECT_TYPE_NAME(element), ==, type);
        g_free(type);
        static const char *const pads[] = {"sink", "src"};
        for (size_t k = 0; k < G_N_ELEMENTS(pads); ++k) {
            GstPad *pad = gst_element_get_static_pad(element, pads[k]);
            g_assert_nonnull(pad);
            gst_object_unref(pad);
        }
        g_assert_cmpuint(voice_standin_instances(names[i]), ==, before + 1);
        gst_object_unref(element);
    }
    g_assert_true(voice_standins_register()); /* Again: nothing changes. */
    GstElement *element = gst_element_factory_make("vah264dec", NULL);
    g_assert_cmpstr(G_OBJECT_TYPE_NAME(element), ==, "PapoStandin_vah264dec");
    gst_object_unref(element);
}
/* Whether the registry holds the stand-in under the name: a stand-in belongs to no plugin. */
static bool is_standin(const char *name)
{
    GstPluginFeature *feature = gst_registry_lookup_feature(gst_registry_get(), name);
    GstPlugin *plugin = feature ? gst_plugin_feature_get_plugin(feature) : NULL;
    bool standin = feature && !plugin;
    if (plugin)
        gst_object_unref(plugin);
    if (feature)
        gst_object_unref(feature);
    return standin;
}
/* With an element they wrap missing, registering says so and leaves every name as it was. */
static void missing_element(void)
{
    GstRegistry *registry = gst_registry_get();
    GstPluginFeature *encoder = gst_registry_lookup_feature(registry, "openh264enc");
    g_assert_nonnull(encoder);
    gst_registry_remove_feature(registry, encoder);
    g_assert_false(voice_standins_register());
    g_assert_false(voice_standins_register()); /* And again, still nothing. */
    g_assert_false(is_standin("vah264dec"));
    g_assert_false(is_standin("vapostproc"));
    g_assert_true(gst_registry_add_feature(registry, encoder));
    gst_object_unref(encoder);
}
static void unknown_names(void)
{
    voice_standin_mode_set("vah265dec", STANDIN_SILENT, 0);
    voice_standin_mode_set(NULL, STANDIN_SILENT, 0);
    g_assert_cmpuint(voice_standin_instances("vah265dec"), ==, 0);
    g_assert_cmpuint(voice_standin_instances(NULL), ==, 0);
    g_assert_cmpuint(voice_standin_buffers("vah265dec"), ==, 0);
    g_assert_null(voice_standin_property("vah265dec", "bitrate"));
    g_assert_null(voice_standin_property(NULL, "bitrate"));
    g_assert_null(voice_standin_property("vah264enc", NULL));
}
/* Every stand-in takes frames and sends as many on, to EOS. */
static void work(void)
{
    voice_standins_reset();
    for (size_t i = 0; i < G_N_ELEMENTS(chains); ++i) {
        counts out = {0, 0};
        GstElement *pipeline = launch(chains[i].launch);
        watch(pipeline, "out", "sink", &out);
        expect_eos(pipeline);
        g_assert_cmpuint(voice_standin_instances(chains[i].factory), ==, 1);
        g_assert_cmpuint(voice_standin_buffers(chains[i].factory), ==, FRAMES);
        g_assert_cmpint(g_atomic_int_get(&out.buffers), ==, FRAMES);
        discard(pipeline);
    }
}
static void encode(void)
{
    voice_standins_reset();
    counts frames = {0, 0}, out = {0, 0};
    GstElement *pipeline = launch(
        "videotestsrc is-live=true num-buffers=90 ! video/x-raw,format=BGRx,width=640,height=360,"
        "framerate=30/1 ! vapostproc add-borders=true ! "
        "video/x-raw(ANY),format=NV12,width=320,height=180 ! "
        "vah264enc rate-control=vbr bitrate=1500 key-int-max=1024 ref-frames=1 ! "
        "capsfilter caps=video/x-h264,profile=constrained-baseline name=coded ! h264parse ! "
        "fakesink name=out sync=false");
    watch(pipeline, "coded", "src", &frames);
    watch(pipeline, "out", "sink", &out);
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipeline), "out");
    play(pipeline);
    /* One keyframe opens the stream and the interval is long: the next is the one asked for. */
    wait_for(&frames.buffers, 10);
    g_assert_cmpint(g_atomic_int_get(&frames.keyframes), ==, 1);
    g_assert_true(gst_element_send_event(
        sink, gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 1)));
    wait_for(&frames.keyframes, 2);
    GstMessage *message = next(pipeline, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
    g_assert_cmpint(GST_MESSAGE_TYPE(message), ==, GST_MESSAGE_EOS);
    gst_message_unref(message);
    g_assert_cmpint(g_atomic_int_get(&out.buffers), ==, 90);
    g_assert_cmpuint(voice_standin_buffers("vah264enc"), ==, 90);
    g_assert_cmpuint(voice_standin_instances("vah264enc"), ==, 1);
    g_assert_cmpuint(voice_standin_instances("vapostproc"), ==, 1);
    assert_text(voice_standin_property("vah264enc", "rate-control"), "vbr");
    assert_text(voice_standin_property("vah264enc", "bitrate"), "1500");
    assert_text(voice_standin_property("vah264enc", "key-int-max"), "1024");
    assert_text(voice_standin_property("vah264enc", "ref-frames"), "1");
    assert_text(voice_standin_property("vapostproc", "add-borders"), "true");
    g_assert_null(voice_standin_property("vapostproc", "bitrate"));
    gst_object_unref(sink);
    discard(pipeline);
}
/* The properties the real encoder and post-processor have, what each passes on and what it
 * only records. */
static void properties(void)
{
    voice_standins_reset();
    GstElement *encoder = gst_element_factory_make("vah264enc", NULL);
    guint number = 99;
    gboolean borders = TRUE;
    /* Defaults, as the real element has them; nothing was set, so nothing is recorded. */
    g_object_get(encoder, "bitrate", &number, NULL);
    g_assert_cmpuint(number, ==, 0);
    g_object_get(encoder, "ref-frames", &number, NULL);
    g_assert_cmpuint(number, ==, 3);
    g_assert_null(voice_standin_property("vah264enc", "bitrate"));
    g_object_set(encoder, "bitrate", 1500u, "key-int-max", 60u, "ref-frames", 2u, NULL);
    g_object_get(encoder, "bitrate", &number, NULL);
    g_assert_cmpuint(number, ==, 1500);
    assert_text(core_text(encoder, "bitrate"), "1500000"); /* kbit/s to bit/s. */
    assert_text(core_text(encoder, "gop-size"), "60");
    assert_text(voice_standin_property("vah264enc", "ref-frames"), "2");
    g_object_set(encoder, "bitrate", 2000u, NULL); /* The last value stays. */
    assert_text(voice_standin_property("vah264enc", "bitrate"), "2000");
    assert_text(core_text(encoder, "bitrate"), "2000000");
    /* Only the constant quantizer leaves the software encoder out of its bitrate mode. */
    gst_util_set_object_arg(G_OBJECT(encoder), "rate-control", "cbr");
    assert_text(voice_standin_property("vah264enc", "rate-control"), "cbr");
    assert_text(core_text(encoder, "rate-control"), "bitrate");
    gst_util_set_object_arg(G_OBJECT(encoder), "rate-control", "cqp");
    assert_text(voice_standin_property("vah264enc", "rate-control"), "cqp");
    assert_text(core_text(encoder, "rate-control"), "quality");
    gst_util_set_object_arg(G_OBJECT(encoder), "rate-control", "vbr");
    assert_text(core_text(encoder, "rate-control"), "bitrate");
    g_assert_null(g_object_class_find_property(G_OBJECT_GET_CLASS(encoder), "add-borders"));
    gst_object_unref(encoder);

    GstElement *post = gst_element_factory_make("vapostproc", NULL);
    g_object_get(post, "add-borders", &borders, NULL);
    g_assert_false(borders);
    assert_text(core_text(post, "add-borders"), "false"); /* Not the software default. */
    g_object_set(post, "add-borders", TRUE, NULL);
    g_object_get(post, "add-borders", &borders, NULL);
    g_assert_true(borders);
    assert_text(core_text(post, "add-borders"), "true");
    assert_text(voice_standin_property("vapostproc", "add-borders"), "true");
    g_object_set(post, "add-borders", FALSE, NULL);
    assert_text(voice_standin_property("vapostproc", "add-borders"), "false");
    gst_object_unref(post);

    GstElement *decoder = gst_element_factory_make("vah264dec", NULL);
    g_assert_null(g_object_class_find_property(G_OBJECT_GET_CLASS(decoder), "bitrate"));
    g_assert_cmpuint(voice_standin_instances("vah264dec"), ==, 1);
    gst_object_unref(decoder);
}
/* The state change fails after an error from the stand-in, and goes through once it works. */
static void refuse(void)
{
    voice_standins_reset();
    for (size_t i = 0; i < G_N_ELEMENTS(chains); ++i) {
        voice_standin_mode_set(chains[i].factory, STANDIN_REFUSE_START, 0);
        GstElement *pipeline = launch(chains[i].launch);
        g_assert_cmpint(gst_element_set_state(pipeline, GST_STATE_PLAYING), ==,
                        GST_STATE_CHANGE_FAILURE);
        GstMessage *message = next(pipeline, GST_MESSAGE_ERROR);
        g_assert_true(from_standin(message, chains[i].factory));
        gst_message_unref(message);
        discard(pipeline);
        voice_standin_mode_set(chains[i].factory, STANDIN_WORK, 0);
        pipeline = launch(chains[i].launch);
        expect_eos(pipeline);
        discard(pipeline);
    }
}
static GstFlowReturn push_frames(GstPad *pad, guint at, guint count)
{
    GstBufferList *list = gst_buffer_list_new();
    for (guint i = 0; i < count; ++i) {
        GstBuffer *frame = gst_buffer_new_allocate(NULL, 320 * 240 * 3 / 2, NULL);
        GST_BUFFER_PTS(frame) = (at + i) * GST_SECOND / 30;
        gst_buffer_list_add(list, frame);
    }
    gst_buffer_list_ref(list);
    GstFlowReturn flow = gst_pad_push_list(pad, list);
    g_assert_cmpint(GST_MINI_OBJECT_REFCOUNT_VALUE(list), ==, 1);
    gst_buffer_list_unref(list);
    return flow;
}
static GstFlowReturn push_frame(GstPad *pad, guint at)
{
    GstBuffer *frame = gst_buffer_new_allocate(NULL, 320 * 240 * 3 / 2, NULL);
    GST_BUFFER_PTS(frame) = at * GST_SECOND / 30;
    gst_buffer_ref(frame);
    GstFlowReturn flow = gst_pad_push(pad, frame);
    g_assert_cmpint(GST_MINI_OBJECT_REFCOUNT_VALUE(frame), ==, 1); /* Nobody kept it. */
    gst_buffer_unref(frame);
    return flow;
}
/* How many errors from the stand-in the bus holds, taking them out. */
static unsigned errors_from(GstElement *pipeline, const char *factory)
{
    GstBus *bus = gst_element_get_bus(pipeline);
    unsigned found = 0;
    GstMessage *message;
    while ((message = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR))) {
        found += from_standin(message, factory);
        gst_message_unref(message);
    }
    gst_object_unref(bus);
    return found;
}
/* What the element upstream is handed back for each buffer it pushes. */
static void fail_after(void)
{
    voice_standins_reset();
    GstElement *pipeline = launch(
        "vapostproc name=post ! fakesink name=out sync=false async=false enable-last-sample=false");
    counts out = {0, 0};
    watch(pipeline, "out", "sink", &out);
    GstElement *post = gst_bin_get_by_name(GST_BIN(pipeline), "post");
    GstPad *target = gst_element_get_static_pad(post, "sink");
    GstPad *source = gst_pad_new("src", GST_PAD_SRC);
    g_assert_cmpint(gst_pad_link(source, target), ==, GST_PAD_LINK_OK);
    g_assert_true(gst_pad_set_active(source, TRUE));
    play(pipeline);
    g_assert_true(gst_pad_push_event(source, gst_event_new_stream_start("standins")));
    GstCaps *caps = gst_caps_from_string("video/x-raw,format=I420,width=320,height=240,"
                                         "framerate=30/1");
    g_assert_true(gst_pad_push_event(source, gst_event_new_caps(caps)));
    gst_caps_unref(caps);
    GstSegment segment;
    gst_segment_init(&segment, GST_FORMAT_TIME);
    g_assert_true(gst_pad_push_event(source, gst_event_new_segment(&segment)));

    voice_standin_mode_set("vapostproc", STANDIN_FAIL_AFTER, 3);
    for (guint at = 0; at < 3; ++at)
        g_assert_cmpint(push_frame(source, at), ==, GST_FLOW_OK);
    g_assert_cmpuint(errors_from(pipeline, "vapostproc"), ==, 0);
    g_assert_cmpint(push_frame(source, 3), ==, GST_FLOW_ERROR);
    g_assert_cmpint(push_frame(source, 4), ==, GST_FLOW_ERROR);
    g_assert_cmpuint(errors_from(pipeline, "vapostproc"), ==, 1); /* Once, not for each. */
    g_assert_cmpint(g_atomic_int_get(&out.buffers), ==, 3);
    g_assert_cmpuint(voice_standin_buffers("vapostproc"), ==, 5);

    /* A new mode counts again, on the instance in use, and may report again. */
    voice_standin_mode_set("vapostproc", STANDIN_FAIL_AFTER, 2);
    for (guint at = 5; at < 7; ++at)
        g_assert_cmpint(push_frame(source, at), ==, GST_FLOW_OK);
    g_assert_cmpint(push_frame(source, 7), ==, GST_FLOW_ERROR);
    g_assert_cmpuint(errors_from(pipeline, "vapostproc"), ==, 1);
    /* A list counts as many buffers as it holds and fails whole where it crosses the limit. */
    voice_standin_mode_set("vapostproc", STANDIN_FAIL_AFTER, 3);
    g_assert_cmpint(push_frames(source, 8, 2), ==, GST_FLOW_OK);
    g_assert_cmpint(push_frames(source, 10, 2), ==, GST_FLOW_ERROR);
    g_assert_cmpint(push_frame(source, 12), ==, GST_FLOW_OK); /* The third still fits. */
    g_assert_cmpint(push_frame(source, 13), ==, GST_FLOW_ERROR);
    g_assert_cmpuint(errors_from(pipeline, "vapostproc"), ==, 1);
    g_assert_cmpint(g_atomic_int_get(&out.buffers), ==, 3 + 2 + 3);
    voice_standin_mode_set("vapostproc", STANDIN_WORK, 0);
    g_assert_cmpint(push_frame(source, 14), ==, GST_FLOW_OK);
    g_assert_cmpint(g_atomic_int_get(&out.buffers), ==, 3 + 2 + 3 + 1);
    g_assert_cmpuint(errors_from(pipeline, "vapostproc"), ==, 0);

    g_assert_true(gst_pad_set_active(source, FALSE));
    discard(pipeline);
    gst_object_unref(source);
    gst_object_unref(target);
    gst_object_unref(post);
}
/* In a pipeline of the real chains, the first error is the stand-in's. */
static void fail_after_chains(void)
{
    voice_standins_reset();
    for (size_t i = 0; i < G_N_ELEMENTS(chains); ++i) {
        voice_standin_mode_set(chains[i].factory, STANDIN_FAIL_AFTER, 3);
        GstElement *pipeline = launch(chains[i].launch);
        counts out = {0, 0};
        watch(pipeline, "out", "sink", &out);
        play(pipeline);
        GstMessage *message = next(pipeline, GST_MESSAGE_EOS | GST_MESSAGE_ERROR);
        g_assert_cmpint(GST_MESSAGE_TYPE(message), ==, GST_MESSAGE_ERROR);
        g_assert_true(from_standin(message, chains[i].factory));
        gst_message_unref(message);
        g_assert_cmpint(g_atomic_int_get(&out.buffers), <=, 3);
        discard(pipeline);
    }
}
static void silent(void)
{
    voice_standins_reset();
    for (size_t i = 0; i < G_N_ELEMENTS(chains); ++i) {
        voice_standin_mode_set(chains[i].factory, STANDIN_SILENT, 0);
        counts out = {0, 0};
        GstElement *pipeline = launch(chains[i].launch);
        watch(pipeline, "out", "sink", &out);
        expect_eos(pipeline); /* No error on the way. */
        g_assert_cmpuint(voice_standin_buffers(chains[i].factory), ==, FRAMES);
        g_assert_cmpint(g_atomic_int_get(&out.buffers), ==, 0);
        discard(pipeline);
    }
}
/* The mode of an instance already streaming changes with the next buffer. */
static void live_changes(void)
{
    voice_standins_reset();
    counts out = {0, 0};
    GstElement *pipeline = launch(live);
    watch(pipeline, "out", "sink", &out);
    play(pipeline);
    wait_for(&out.buffers, 3);
    voice_standin_mode_set("vapostproc", STANDIN_SILENT, 0);
    wait_standin("vapostproc", voice_standin_buffers("vapostproc") + 2);
    gint held = g_atomic_int_get(&out.buffers); /* What was inside has come out by now. */
    wait_standin("vapostproc", voice_standin_buffers("vapostproc") + 5);
    g_assert_cmpint(g_atomic_int_get(&out.buffers), ==, held);
    voice_standin_mode_set("vapostproc", STANDIN_WORK, 0);
    wait_for(&out.buffers, held + 3);
    voice_standin_mode_set("vapostproc", STANDIN_FAIL_AFTER, 2);
    GstMessage *message = next(pipeline, GST_MESSAGE_ERROR);
    g_assert_true(from_standin(message, "vapostproc"));
    gst_message_unref(message);
    discard(pipeline);
}
static void reset(void)
{
    voice_standins_reset();
    GstElement *encoder = gst_element_factory_make("vah264enc", NULL);
    g_object_set(encoder, "bitrate", 800u, NULL);
    voice_standin_mode_set("vapostproc", STANDIN_SILENT, 0);
    voice_standin_mode_set("vah264dec", STANDIN_REFUSE_START, 0);
    voice_standin_mode_set("vavp9dec", STANDIN_FAIL_AFTER, 1);
    GstElement *pipeline = launch(chains[3].launch);
    expect_eos(pipeline);
    discard(pipeline);
    g_assert_cmpuint(voice_standin_instances("vah264enc"), ==, 1);
    g_assert_cmpuint(voice_standin_buffers("vapostproc"), ==, FRAMES);
    char *recorded = voice_standin_property("vah264enc", "bitrate");
    g_assert_nonnull(recorded);
    g_free(recorded);

    voice_standins_reset();
    for (size_t i = 0; i < G_N_ELEMENTS(chains); ++i) {
        g_assert_cmpuint(voice_standin_instances(chains[i].factory), ==, 0);
        g_assert_cmpuint(voice_standin_buffers(chains[i].factory), ==, 0);
    }
    g_assert_null(voice_standin_property("vah264enc", "bitrate"));
    gst_object_unref(encoder);
    /* Every mode is WORK again: the three chains go to EOS and their frames come out. */
    for (size_t i = 0; i < G_N_ELEMENTS(chains); ++i) {
        counts out = {0, 0};
        pipeline = launch(chains[i].launch);
        watch(pipeline, "out", "sink", &out);
        expect_eos(pipeline);
        g_assert_cmpint(g_atomic_int_get(&out.buffers), ==, FRAMES);
        discard(pipeline);
    }
}
int main(void)
{
    GError *error = NULL;
    if (!gst_init_check(NULL, NULL, &error)) {
        printf("GStreamer did not start: %s\n", error->message);
        g_clear_error(&error);
        return 77;
    }
    /* Before registering, there is nothing to count or read. */
    unknown_names();
    g_assert_cmpuint(voice_standin_instances("vah264dec"), ==, 0);
    g_assert_null(voice_standin_property("vah264dec", "bitrate"));
    voice_standins_reset();
    missing_element();
    GstPlugin *va = gst_registry_find_plugin(gst_registry_get(), "va");
    if (!voice_standins_register()) {
        puts("The elements the stand-ins wrap are not installed; skipped.");
        return 77;
    }
    factories(va);
    work();
    encode();
    properties();
    refuse();
    fail_after();
    fail_after_chains();
    silent();
    live_changes();
    reset();
    puts("The VA-API stand-ins pass, refuse, fail and fall silent as told.");
    return 0;
}
