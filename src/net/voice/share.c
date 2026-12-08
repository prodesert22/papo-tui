/* Sharing the screen, on the voice worker. A capture pipeline apart from the
 * call scales the source to the frame size and rate and splits it: one copy
 * enters the call through the encoder branch's appsrc, another, at a picture
 * a second, is the preview the application shows on your own tile. A capture
 * failure stops only the capture. The encoder branch is made on the first
 * share and kept with its line and SSRC until the call ends: the server keeps
 * a line's role for the connection's life, and stopping sets it inactive. */
#include "config/hardware_acceleration.h"
#include "net/voice/codec.h"
#include "net/voice/worker.h"
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/video/video.h>
#include <stdio.h>
#include <string.h>

#define PREVIEW_WIDTH 320

static bool available(const char *factory)
{
    GstElementFactory *f = gst_element_factory_find(factory);
    if (f)
        gst_object_unref(f);
    return f != NULL;
}
void voice_share_init(voice_audio *a)
{
    g_mutex_init(&a->preview_lock);
    voice_budget_init(&a->share_budget);
}
void voice_share_clear(voice_audio *a)
{
    voice_frame_free(a->preview);
    a->preview = NULL;
    g_mutex_clear(&a->preview_lock);
    voice_budget_clear(&a->share_budget);
}
#ifdef __linux__
/* The PipeWire source belongs to the system's PipeWire, whose daemon it talks
 * to: a GStreamer bundled with the program takes the system's plugin. One
 * built for a newer GStreamer is refused by the loader, and then the desktop's
 * screens cannot be captured. */
static void system_pipewire(void)
{
    static const char *const directories[] = {"/usr/lib/gstreamer-1.0", "/usr/lib64/gstreamer-1.0",
                                              "/usr/lib/x86_64-linux-gnu/gstreamer-1.0",
                                              "/usr/lib/aarch64-linux-gnu/gstreamer-1.0"};
    for (size_t i = 0; i < G_N_ELEMENTS(directories) && !available("pipewiresrc"); ++i) {
        char *path = g_build_filename(directories[i], "libgstpipewire.so", NULL);
        GstPlugin *plugin =
            g_file_test(path, G_FILE_TEST_IS_REGULAR) ? gst_plugin_load_file(path, NULL) : NULL;
        if (plugin)
            gst_object_unref(plugin);
        g_free(path);
    }
}
#endif
void voice_share_support(voice_audio *a)
{
#ifdef __linux__
    if (!available("pipewiresrc") && !g_getenv("TERMUX_VERSION"))
        system_pipewire();
#endif
    bool common = available("appsrc") && available("appsink") && available("tee") &&
                  available("videoconvertscale") && available("videorate");
    /* What the processor encodes: asking about the card would load its
     * plugins just to list the devices. */
    voice_worker_emit(
        a, json_pack("{s:s,s:b,s:b,s:b,s:b,s:b,s:b,s:b,s:b}", "type", "share_support", "vp8",
                     common && voice_chain_select(VOICE_VP8, VOICE_ENCODE, false), "vp9",
                     common && voice_chain_select(VOICE_VP9, VOICE_ENCODE, false), "h264",
                     common && voice_chain_select(VOICE_H264, VOICE_ENCODE, false), "x11",
                     available("ximagesrc"), "test", available("videotestsrc"), "portal",
                     available("pipewiresrc"), "windows", available("gdiscreencapsrc"), "macos",
                     available("avfvideosrc")));
}
void voice_share_idle(voice_audio *a)
{
    if (a->sound_asked)
        return;
    a->sound_asked = true;
    /* Asked of the sound server, which may take a moment to answer. It waits
     * for the worker's first idle moment, so that what the program asks for as
     * it starts, the list of devices, is not kept behind it. */
    voice_worker_emit(
        a, json_pack("{s:s,s:b}", "type", "share_audio", "available", voice_sound_available()));
}

/* The frame keeps the captured area's shape inside the largest size. */
static void frame_size(const voice_share_request *r, int *width, int *height)
{
    int most_width = MAX(16, MIN(r->max_width, 3840)),
        most_height = MAX(16, MIN(r->max_height, 2160));
    if (r->width > 0 && r->height > 0) {
        double scale =
            MIN(1.0, MIN((double)most_width / r->width, (double)most_height / r->height));
        *width = MAX(16, (int)(r->width * scale)) & ~1;
        *height = MAX(16, (int)(r->height * scale)) & ~1;
    } else {
        *width = most_width & ~1;
        *height = most_height & ~1;
    }
}
/* Only names an X11 display could have reach the pipeline description. */
static bool display_name(const char *name)
{
    for (const char *c = name; *c; ++c)
        if (!g_ascii_isalnum(*c) && !strchr(":._-", *c))
            return false;
    return strlen(name) < 64;
}
static bool source(const voice_share_request *r, int framerate, char *out, size_t size)
{
    if (r->kind == VOICE_SHARE_TEST) {
        snprintf(out, size,
                 /* Four bytes a pixel, as screens are captured. */
                 "videotestsrc is-live=true pattern=ball ! video/x-raw,format=BGRx,width=%d,"
                 "height=%d,framerate=%d/1",
                 r->width > 0 ? r->width : 1280, r->height > 0 ? r->height : 720, framerate);
        return true;
    }
    if (r->kind == VOICE_SHARE_PORTAL) {
        /* The desktop sends a picture only when the screen changes: repeating
         * the last one twice a second lets a new viewer's keyframe be made. */
        if (r->fd < 0)
            return false;
        (void)framerate; /* Desktops send at a varying rate; videorate sets ours. */
        snprintf(out, size, "pipewiresrc fd=%d path=%u do-timestamp=true keepalive-time=500", r->fd,
                 r->node);
        return true;
    }
    if (r->kind == VOICE_SHARE_WINDOWS) {
        /* GDI captures any desktop; the monitor is taken whole. */
        if (r->monitor < 0 || r->monitor > 63)
            return false;
        snprintf(out, size, "gdiscreencapsrc monitor=%d cursor=%s ! video/x-raw,framerate=%d/1",
                 r->monitor, r->cursor ? "true" : "false", framerate);
        return true;
    }
    if (r->kind == VOICE_SHARE_MACOS) {
        /* AVFoundation captures one display whole, with its pixels: a Retina
         * display has two for each point. */
        if (r->monitor < 0 || r->monitor > 63)
            return false;
        snprintf(out, size,
                 "avfvideosrc capture-screen=true capture-screen-cursor=%s device-index=%d ! "
                 "video/x-raw,framerate=%d/1",
                 r->cursor ? "true" : "false", r->monitor, framerate);
        return true;
    }
    if (r->kind != VOICE_SHARE_X11 || !display_name(r->display) || r->x < 0 || r->y < 0)
        return false;
    char display[96] = "", area[160] = "";
    if (*r->display)
        snprintf(display, sizeof(display), " display-name=%s", r->display);
    if (r->width > 0 && r->height > 0)
        snprintf(area, sizeof(area), " startx=%d starty=%d endx=%d endy=%d", r->x, r->y,
                 r->x + r->width - 1, r->y + r->height - 1);
    snprintf(out, size,
             "ximagesrc use-damage=false show-pointer=%s%s%s ! video/x-raw,framerate=%d/1",
             r->cursor ? "true" : "false", display, area, framerate);
    return true;
}

/* Where the capture's frames go: the encoder branch's source, owned here, and
 * the caps it was last told of. Used by the capture's streaming thread alone. */
typedef struct {
    voice_audio *audio;
    GstElement *input;
    GstCaps *caps;
} share_feed;
static void feed_free(gpointer data)
{
    share_feed *feed = data;
    gst_object_unref(feed->input);
    gst_clear_caps(&feed->caps);
    g_free(feed);
}
static GstFlowReturn forward(GstAppSink *sink, gpointer data)
{
    share_feed *feed = data;
    GstSample *sample = gst_app_sink_pull_sample(sink);
    if (!sample)
        return GST_FLOW_OK;
    /* The frames go as they were captured, whatever their size and format:
     * the branch sizes them with what its encoder is made with. */
    GstCaps *caps = gst_sample_get_caps(sample);
    if (caps && (!feed->caps || !gst_caps_is_equal(caps, feed->caps))) {
        gst_caps_replace(&feed->caps, caps);
        gst_app_src_set_caps(GST_APP_SRC(feed->input), caps);
    }
    /* The call's appsrc stamps it on arrival: the capture has its own clock. */
    GstBuffer *buffer = gst_buffer_copy(gst_sample_get_buffer(sample));
    gst_sample_unref(sample);
    if (buffer) {
        GST_BUFFER_PTS(buffer) = GST_BUFFER_DTS(buffer) = GST_CLOCK_TIME_NONE;
        /* The first frame starts the wait for the encoder's first packet. */
        g_atomic_int_compare_and_exchange(&feed->audio->share_fed, 0,
                                          (gint)((guint)(g_get_monotonic_time() / 1000) | 1U));
        gst_app_src_push_buffer(GST_APP_SRC(feed->input), buffer);
    }
    return GST_FLOW_OK;
}
static GstFlowReturn preview(GstAppSink *sink, gpointer data)
{
    voice_audio *a = data;
    GstSample *sample = gst_app_sink_pull_sample(sink);
    if (!sample)
        return GST_FLOW_OK;
    GstVideoInfo info;
    GstVideoFrame frame;
    GstCaps *caps = gst_sample_get_caps(sample);
    GstBuffer *buffer = gst_sample_get_buffer(sample);
    if (caps && buffer && gst_video_info_from_caps(&info, caps) &&
        GST_VIDEO_INFO_FORMAT(&info) == GST_VIDEO_FORMAT_RGB &&
        gst_video_frame_map(&frame, &info, buffer, GST_MAP_READ)) {
        int width = GST_VIDEO_INFO_WIDTH(&info), height = GST_VIDEO_INFO_HEIGHT(&info);
        voice_frame *copy = g_try_new0(voice_frame, 1);
        guchar *rgb = width > 0 && height > 0 ? g_try_malloc((gsize)width * height * 3) : NULL;
        if (copy && rgb) {
            const guint8 *rows = GST_VIDEO_FRAME_PLANE_DATA(&frame, 0);
            gint stride = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0);
            for (int y = 0; y < height; ++y)
                memcpy(rgb + (gsize)y * width * 3, rows + (gsize)y * stride, (gsize)width * 3);
            *copy = (voice_frame){.width = width, .height = height, .rgb = rgb};
            g_mutex_lock(&a->preview_lock);
            voice_frame *old = a->preview;
            a->preview = copy;
            g_mutex_unlock(&a->preview_lock);
            voice_frame_free(old);
            g_atomic_int_inc(&a->preview_revision);
        } else {
            g_free(copy);
            g_free(rgb);
        }
        gst_video_frame_unmap(&frame);
    }
    gst_sample_unref(sample);
    return GST_FLOW_OK;
}

static void stop_capture(voice_audio *a)
{
    if (!a->share_capture)
        return;
    gst_element_set_state(a->share_capture, GST_STATE_NULL);
    gst_object_unref(a->share_capture);
    a->share_capture = NULL;
}
static void failed(voice_audio *a, const char *reason)
{
    voice_audio_diagnostic("screen share failed: %s", reason);
    g_atomic_int_set(&a->share_gate, false);
    g_atomic_int_set(&a->share_keyframe_wanted, false);
    a->share_wanted = false;
    stop_capture(a);
    voice_sound_stop(a);
    voice_worker_offer_also(a, NULL);
    voice_worker_emit(a,
                      json_pack("{s:s,s:I}", "type", "share_error", "epoch", (json_int_t)a->epoch));
}
/* Keyframes are made when asked for: by the server for a viewer who arrives,
 * by a viewer who lost a picture. One on a schedule is a whole picture every
 * few seconds for nobody, after which the screen is blurred until the frames
 * that follow sharpen it again. */
#define KEYFRAME_FRAMES 3000
#define ENCODER_SILENCE_MS 3000U
static GstPadProbeReturn gate(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    (void)info;
    voice_audio *a = data;
    return g_atomic_int_get(&a->share_gate) ? GST_PAD_PROBE_OK : GST_PAD_PROBE_DROP;
}
/* Requests for a keyframe, from the server and through it from every viewer. */
static GstPadProbeReturn asked(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    voice_audio *a = data;
    if (!gst_video_event_is_force_key_unit(GST_PAD_PROBE_INFO_EVENT(info)))
        return GST_PAD_PROBE_OK;
    if (voice_keyframe_due(&a->share_keyframe))
        return GST_PAD_PROBE_OK;
    g_atomic_int_set(&a->share_keyframe_wanted, true);
    return GST_PAD_PROBE_DROP;
}
static void keyframe(voice_audio *a)
{
    GstElement *encoder = gst_bin_get_by_name(GST_BIN(a->share_branch), "encoder");
    if (!encoder)
        return;
    gst_element_send_event(
        encoder, gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 0));
    gst_object_unref(encoder);
}
/* An encoder that skips no frame is held to the bitrate by the frames it gets. */
static GstPadProbeReturn budget_in(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    (void)info;
    voice_audio *a = data;
    return voice_budget_admit(&a->share_budget, g_get_monotonic_time()) ? GST_PAD_PROBE_OK
                                                                        : GST_PAD_PROBE_DROP;
}
static GstPadProbeReturn budget_out(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    voice_audio *a = data;
    voice_budget_spent(&a->share_budget, gst_buffer_get_size(GST_PAD_PROBE_INFO_BUFFER(info)),
                       g_get_monotonic_time());
    return GST_PAD_PROBE_OK;
}
/* Stops a branch away from the worker: a card's driver that hangs while it is
 * closed must not stop the call's signalling with it. */
static void stop_apart(GstElement *branch, gpointer data)
{
    (void)data;
    gst_element_set_state(branch, GST_STATE_NULL);
}
/* Takes the branch out of the call. The line, its SSRC and the numbering of
 * its packets stay: the server follows one stream on the line for as long as
 * the connection lasts, and takes a number from before the last one for a
 * packet it has already had. */
static void remove_branch(voice_audio *a)
{
    GstElement *branch = a->share_branch;
    if (!branch)
        return;
    a->share_branch = NULL;
    a->share_scale = a->share_encode = NULL;
    GstElement *pay = gst_bin_get_by_name(GST_BIN(branch), "pay");
    if (pay) {
        guint last = 0;
        g_object_get(pay, "seqnum", &last, NULL);
        a->share_sequence = (int)((last + 1) & 0xffff);
        gst_object_unref(pay);
    }
    GstPad *output = gst_element_get_static_pad(branch, "src");
    if (output && a->share_sink)
        gst_pad_unlink(output, a->share_sink);
    if (output)
        gst_object_unref(output);
    gst_object_ref(branch);
    gst_bin_remove(GST_BIN(a->pipeline), branch);
    gst_element_call_async(branch, stop_apart, NULL, NULL);
    gst_object_unref(branch);
}
/* The card sizes whole ratios only, a 4K screen sent at 1080p or a screen
 * sent at its own size: what it does to the others was not measured (codec.c). */
static bool whole(int from_width, int from_height, int width, int height)
{
    return from_width >= width && from_height >= height && !(from_width % width) &&
           !(from_height % height) && from_width / width == from_height / height;
}
/* One branch: appsrc ! queue ! sizing ! encoder ! payloader, in the call's
 * pipeline. NULL when it does not start. Its packets are dropped at the end,
 * the caps going on for the offer, until the server has answered the offer
 * that takes the line. */
static GstElement *build_branch(voice_audio *a, const voice_chain *scale, const voice_chain *encode)
{
    int width = a->share_width, height = a->share_height, framerate = a->share_framerate;
    /* About a tenth of a bit per pixel and frame, between 300 kbit/s and 4 Mbit/s. */
    double pixels = (double)width * height * framerate / 10;
    int bitrate = (int)CLAMP(pixels, 300000.0, 4000000.0);
    int payload = voice_codec_payload(encode->codec);
    int threads = CLAMP((int)g_get_num_processors(), 1, 4);
    char description[2048];
    snprintf(description, sizeof(description),
             /* Two frames wait at most: they are as large as the screen. */
             "appsrc name=input is-live=true format=time do-timestamp=true min-latency=0 ! "
             "queue max-size-buffers=2 max-size-bytes=0 max-size-time=0 leaky=downstream ! "
             "%s ! capsfilter name=size ! %s ! "
             "capsfilter caps=application/x-rtp,media=video,encoding-name=%s,payload=%d,"
             "clock-rate=90000",
             scale->launch, encode->launch, voice_codec_name(encode->codec), payload);
    GError *error = NULL;
    GstElement *branch = gst_parse_bin_from_description(description, true, &error);
    if (error) {
        voice_audio_diagnostic("screen encoder %s: %s", encode->name, error->message);
        g_error_free(error);
        if (branch)
            gst_object_unref(branch);
        return NULL;
    }
    GstElement *sizing = gst_bin_get_by_name(GST_BIN(branch), "scale"),
               *size = gst_bin_get_by_name(GST_BIN(branch), "size"),
               *encoder = gst_bin_get_by_name(GST_BIN(branch), "encoder"),
               *pay = gst_bin_get_by_name(GST_BIN(branch), "pay");
    /* A card that sizes and encodes keeps the frame in its own memory between
     * the two; any other pair meets in the program's. */
    char *between = g_strdup_printf(
        "video/x-raw%s,format=%s,width=%d,height=%d,pixel-aspect-ratio=1/1",
        scale->hardware && encode->hardware ? "(ANY)" : "", encode->raw, width, height);
    GstCaps *caps = gst_caps_from_string(between);
    g_free(between);
    bool made = sizing && size && encoder && pay && caps;
    if (made) {
        g_object_set(size, "caps", caps, NULL);
        voice_chain_configure(scale, sizing, 0, 0, threads, framerate);
        voice_chain_configure(encode, encoder, bitrate, KEYFRAME_FRAMES, threads, framerate);
        /* The same timestamps and the next number, whichever branch sends. */
        g_object_set(pay, "pt", (guint)payload, "ssrc", a->share_ssrc, "timestamp-offset",
                     a->share_timestamp, "seqnum-offset", a->share_sequence, NULL);
        voice_budget_start(&a->share_budget, encode->unbounded ? bitrate : 0,
                           g_get_monotonic_time());
        if (encode->unbounded) {
            GstPad *in = gst_element_get_static_pad(sizing, "sink"),
                   *out = gst_element_get_static_pad(pay, "sink");
            gst_pad_add_probe(in, GST_PAD_PROBE_TYPE_BUFFER, budget_in, a, NULL);
            gst_pad_add_probe(out, GST_PAD_PROBE_TYPE_BUFFER, budget_out, a, NULL);
            gst_object_unref(in);
            gst_object_unref(out);
        }
    }
    if (caps)
        gst_caps_unref(caps);
    if (sizing)
        gst_object_unref(sizing);
    if (size)
        gst_object_unref(size);
    if (encoder)
        gst_object_unref(encoder);
    if (pay)
        gst_object_unref(pay);
    if (!made) {
        gst_object_unref(branch);
        return NULL;
    }
    gst_bin_add(GST_BIN(a->pipeline), branch);
    GstPad *output = gst_element_get_static_pad(branch, "src");
    g_atomic_int_set(&a->share_gate, false);
    gst_pad_add_probe(output, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST, gate, a,
                      NULL);
    gst_pad_add_probe(output, GST_PAD_PROBE_TYPE_EVENT_UPSTREAM, asked, a, NULL);
    bool linked = gst_pad_link(output, a->share_sink) == GST_PAD_LINK_OK;
    if (!linked || !gst_element_sync_state_with_parent(branch)) {
        if (linked)
            gst_pad_unlink(output, a->share_sink);
        gst_object_unref(output);
        gst_object_ref(branch);
        gst_bin_remove(GST_BIN(a->pipeline), branch);
        gst_element_call_async(branch, stop_apart, NULL, NULL);
        gst_object_unref(branch);
        return NULL;
    }
    gst_object_unref(output);
    voice_audio_diagnostic("screen encoder: %s, sized by %s, %d kbit/s", encode->name, scale->name,
                           bitrate / 1000);
    return branch;
}
/* Makes the branch for the share now wanted, with the first chains that
 * start: the card's where it may be used and can do the job, else the
 * processor's. One made with the same chains for the same picture is kept. */
static bool make_branch(voice_audio *a)
{
    if (!a->share_sink) {
        a->share_sink = gst_element_request_pad_simple(a->rtc, "sink_%u");
        if (a->share_sink)
            g_object_get(a->share_sink, "transceiver", &a->share_transceiver, NULL);
        a->share_ssrc = g_random_int() | 1U;
        a->share_timestamp = g_random_int();
        a->share_sequence = (int)(g_random_int() & 0x7fff);
    }
    if (!a->share_sink || !a->share_transceiver)
        return false;
    bool hardware = hardware_acceleration_get();
    voice_chains_setting(hardware);
    for (;;) {
        const voice_chain *encode =
            voice_chain_select((voice_codec)a->share_codec, VOICE_ENCODE, hardware);
        const voice_chain *scale =
            voice_chain_select(VOICE_CODEC_NONE, VOICE_SCALE,
                               hardware && whole(a->share_from_width, a->share_from_height,
                                                 a->share_width, a->share_height));
        if (!encode || !scale)
            return false;
        if (a->share_branch && a->share_encode == encode && a->share_scale == scale &&
            a->share_made_width == a->share_width && a->share_made_height == a->share_height &&
            a->share_made_framerate == a->share_framerate)
            return true;
        remove_branch(a);
        a->share_branch = build_branch(a, scale, encode);
        if (a->share_branch) {
            a->share_scale = scale;
            a->share_encode = encode;
            a->share_made_width = a->share_width;
            a->share_made_height = a->share_height;
            a->share_made_framerate = a->share_framerate;
            return true;
        }
        /* What did not start is not tried again: the card's encoder first,
         * then its sizing. With neither left, nothing else is there. */
        if (encode->hardware)
            voice_chain_failed(encode);
        else if (scale->hardware)
            voice_chain_failed(scale);
        else
            return false;
    }
}
/* Points the capture at the branch. */
static void feed_branch(voice_audio *a)
{
    GstElement *out = gst_bin_get_by_name(GST_BIN(a->share_capture), "out");
    share_feed *feed = g_new0(share_feed, 1);
    feed->audio = a;
    feed->input = gst_bin_get_by_name(GST_BIN(a->share_branch), "input");
    GstAppSinkCallbacks forwarding = {.new_sample = forward};
    /* The capture's threads own the reference to the appsrc they feed. */
    gst_app_sink_set_callbacks(GST_APP_SINK(out), &forwarding, feed, feed_free);
    gst_object_unref(out);
    g_atomic_int_set(&a->share_fed, 0);
}
/* Has the offer wait for the branch's first packet, whose caps declare the
 * stream. A branch kept from the share before has them already and its offer
 * is made at once, with the line as it is then: the line says what it does
 * before this is called. */
static void offer_branch(voice_audio *a)
{
    GstElement *pay = gst_bin_get_by_name(GST_BIN(a->share_branch), "pay");
    GstPad *payload = pay ? gst_element_get_static_pad(pay, "src") : NULL;
    if (pay)
        gst_object_unref(pay);
    voice_worker_offer(a, payload);
    if (payload)
        gst_object_unref(payload);
}
static bool start(voice_audio *a, const voice_share_request *r, int codec)
{
    if (!a->pipeline || !a->rtc || a->share_capture)
        return false;
    int framerate = CLAMP(r->framerate, 1, 60), width, height;
    frame_size(r, &width, &height);
    char input[512];
    if (!source(r, framerate, input, sizeof(input)))
        return false;
    int preview_height = MAX(2, PREVIEW_WIDTH * height / width) & ~1;
    char description[2048];
    snprintf(description, sizeof(description),
             /* The rate is cut here, before anything is done to the frames: a
              * desktop may send four times the frames that are sent on. */
             "%s ! queue max-size-buffers=2 max-size-bytes=0 max-size-time=0 leaky=downstream ! "
             "videorate drop-only=true ! video/x-raw,framerate=%d/1 ! tee name=split "
             "split. ! queue max-size-buffers=2 max-size-bytes=0 max-size-time=0 "
             "leaky=downstream ! appsink name=out max-buffers=2 drop=true sync=false "
             "enable-last-sample=false "
             "split. ! queue max-size-buffers=1 max-size-bytes=0 max-size-time=0 "
             "leaky=downstream ! videorate drop-only=true max-rate=1 ! "
             "videoconvertscale add-borders=true ! video/x-raw,format=RGB,width=%d,height=%d ! "
             "appsink name=preview max-buffers=1 drop=true sync=false enable-last-sample=false",
             input, framerate, PREVIEW_WIDTH, preview_height);
    a->share_codec = codec;
    a->share_width = width;
    a->share_height = height;
    a->share_framerate = framerate;
    a->share_from_width = r->width;
    a->share_from_height = r->height;
    if (!make_branch(a))
        return false;
    GError *error = NULL;
    GstElement *capture = gst_parse_launch(description, &error);
    if (error) {
        voice_audio_diagnostic("screen capture: %s", error->message);
        g_error_free(error);
        if (capture)
            gst_object_unref(capture);
        return false;
    }
    GstElement *shown = gst_bin_get_by_name(GST_BIN(capture), "preview");
    GstAppSinkCallbacks previewing = {.new_sample = preview};
    gst_app_sink_set_callbacks(GST_APP_SINK(shown), &previewing, a, NULL);
    gst_object_unref(shown);
    a->share_capture = capture;
    feed_branch(a);
    if (gst_element_set_state(capture, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        stop_capture(a);
        return false;
    }
    a->share_wanted = true;
    g_object_set(a->share_transceiver, "direction", GST_WEBRTC_RTP_TRANSCEIVER_DIRECTION_SENDONLY,
                 NULL);
    /* The computer's sound goes in the same offer, on its own line. Without
     * it, for whatever reason, the screen is shared all the same. */
    if (r->audio && voice_sound_start(a, r->kind == VOICE_SHARE_TEST))
        voice_worker_offer_also(a, voice_sound_payload(a));
    offer_branch(a);
    return true;
}
/* The branch failed. Before its offer is made nothing was told to anyone: the
 * next chain takes its place and the capture goes on. After it, the share
 * ends, and the next one is made with what is left. */
static void branch_failed(voice_audio *a, const voice_chain *culprit, bool silent,
                          const char *reason)
{
    const voice_chain *scale = a->share_scale, *encode = a->share_encode;
    voice_audio_diagnostic("screen encoder %s, sized by %s, failed: %s", encode ? encode->name : "",
                           scale ? scale->name : "", reason);
    bool card = (scale && scale->hardware) || (encode && encode->hardware);
    /* Whoever said it failed is the one. When the branch's source says the
     * frames were refused, the first to take them is tried without first.
     * Silence names nobody and each try costs seconds of a share that shows
     * nothing: the card is left out of it altogether. */
    if (silent) {
        voice_chain_failed(scale);
        voice_chain_failed(encode);
    } else {
        if (!culprit || !culprit->hardware)
            culprit = scale && scale->hardware ? scale : encode;
        if (culprit && culprit->hardware)
            voice_chain_failed(culprit);
    }
    bool before = a->offer_waiting && a->share_capture && a->share_wanted;
    remove_branch(a);
    if (card && before && make_branch(a)) {
        feed_branch(a);
        offer_branch(a);
        return;
    }
    failed(a, "encoder");
}
bool voice_share_error(voice_audio *a, GstMessage *message)
{
    GstObject *source = GST_MESSAGE_SRC(message);
    if (!source || !a->pipeline)
        return false;
    /* Said by a branch on its way out of the call: it is gone already. */
    if (source != GST_OBJECT(a->pipeline) &&
        !gst_object_has_as_ancestor(source, GST_OBJECT(a->pipeline)))
        return true;
    if (voice_sound_error(a, message))
        return true;
    if (!a->share_branch || (source != GST_OBJECT(a->share_branch) &&
                             !gst_object_has_as_ancestor(source, GST_OBJECT(a->share_branch))))
        return false;
    const voice_chain *culprit = NULL;
    static const char *const names[] = {"scale", "encoder"};
    for (size_t i = 0; i < G_N_ELEMENTS(names) && !culprit; ++i) {
        GstElement *element = gst_bin_get_by_name(GST_BIN(a->share_branch), names[i]);
        if (element && (source == GST_OBJECT(element) ||
                        gst_object_has_as_ancestor(source, GST_OBJECT(element))))
            culprit = i ? a->share_encode : a->share_scale;
        if (element)
            gst_object_unref(element);
    }
    GError *error = NULL;
    gst_message_parse_error(message, &error, NULL);
    branch_failed(a, culprit, false, error ? error->message : "error");
    g_clear_error(&error);
    return true;
}
void voice_share_command(voice_audio *a, const audio_command *c)
{
    if (c->kind == SHARE_START) {
        if (!start(a, &c->share, c->codec))
            failed(a, "could not start");
        return;
    }
    /* SHARE_STOP: the line stays, inactive, for the next share. Nothing more
     * is sent on it from here, before the server hears of it. */
    g_atomic_int_set(&a->share_gate, false);
    g_atomic_int_set(&a->share_keyframe_wanted, false);
    a->share_wanted = false;
    stop_capture(a);
    voice_sound_stop(a);
    g_mutex_lock(&a->preview_lock);
    voice_frame *old = a->preview;
    a->preview = NULL;
    g_mutex_unlock(&a->preview_lock);
    voice_frame_free(old);
    if (a->share_transceiver && a->rtc) {
        g_object_set(a->share_transceiver, "direction",
                     GST_WEBRTC_RTP_TRANSCEIVER_DIRECTION_INACTIVE, NULL);
        voice_worker_offer(a, NULL);
    }
}
void voice_share_answered(voice_audio *a)
{
    voice_sound_answered(a);
    if (!a->share_wanted || !a->share_transceiver || !a->share_branch ||
        g_atomic_int_get(&a->share_gate))
        return;
    GstWebRTCRTPTransceiverDirection current = GST_WEBRTC_RTP_TRANSCEIVER_DIRECTION_NONE;
    g_object_get(a->share_transceiver, "current-direction", &current, NULL);
    /* An answer to an offer from before the share leaves the line as it was. */
    if (current != GST_WEBRTC_RTP_TRANSCEIVER_DIRECTION_SENDONLY &&
        current != GST_WEBRTC_RTP_TRANSCEIVER_DIRECTION_SENDRECV)
        return;
    g_atomic_int_set(&a->share_gate, true);
    voice_audio_diagnostic("screen share: sending");
    /* What was encoded meanwhile was dropped: viewers start at a keyframe,
     * which counts as this half second's. */
    g_atomic_int_set(&a->share_keyframe, (gint)((guint)(g_get_monotonic_time() / 1000) | 1U));
    g_atomic_int_set(&a->share_keyframe_wanted, false);
    keyframe(a);
}
void voice_share_poll(voice_audio *a)
{
    voice_sound_poll(a);
    if (!a->share_capture)
        return;
    /* A card's encoder that takes frames and sends nothing has no error to
     * read: its first packet is waited for this long after its first frame. */
    guint fed = (guint)g_atomic_int_get(&a->share_fed);
    /* The mark is its millisecond or the one after, and is set by another
     * thread: it may be ahead of this reading of the clock. Taken unsigned,
     * that millisecond would count as forty-nine days of silence. */
    gint silence = (gint)((guint)(g_get_monotonic_time() / 1000) - fed);
    if (fed && a->offer_waiting && a->share_branch &&
        ((a->share_encode && a->share_encode->hardware) ||
         (a->share_scale && a->share_scale->hardware)) &&
        silence > (gint)ENCODER_SILENCE_MS) {
        branch_failed(a, NULL, true, "no packet");
        if (!a->share_capture)
            return;
    }
    /* The requests put off are answered together when their turn comes. */
    if (a->share_branch && g_atomic_int_get(&a->share_keyframe_wanted) &&
        voice_keyframe_due(&a->share_keyframe)) {
        g_atomic_int_set(&a->share_keyframe_wanted, false);
        keyframe(a);
    }
    GstBus *bus = gst_element_get_bus(a->share_capture);
    GstMessage *message;
    bool broken = false;
    while ((message = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR | GST_MESSAGE_EOS))) {
        if (GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
            GError *error = NULL;
            gst_message_parse_error(message, &error, NULL);
            voice_audio_diagnostic("screen capture error: %s", error ? error->message : "");
            if (error)
                g_error_free(error);
        }
        broken = true;
        gst_message_unref(message);
    }
    gst_object_unref(bus);
    if (broken)
        failed(a, "capture stopped");
}
void voice_share_close(voice_audio *a)
{
    g_atomic_int_set(&a->share_gate, false);
    g_atomic_int_set(&a->share_keyframe_wanted, false);
    a->share_wanted = false;
    stop_capture(a);
    voice_sound_close(a);
    /* The branch belongs to the call's pipeline and ends with it. */
    a->share_branch = NULL;
    a->share_scale = a->share_encode = NULL;
    if (a->share_sink) {
        gst_object_unref(a->share_sink);
        a->share_sink = NULL;
    }
    if (a->share_transceiver) {
        gst_object_unref(a->share_transceiver);
        a->share_transceiver = NULL;
    }
    a->share_ssrc = 0;
    a->share_codec = a->share_width = a->share_height = a->share_framerate = 0;
    a->share_made_width = a->share_made_height = a->share_made_framerate = 0;
    a->share_from_width = a->share_from_height = 0;
    g_mutex_lock(&a->preview_lock);
    voice_frame *old = a->preview;
    a->preview = NULL;
    g_mutex_unlock(&a->preview_lock);
    voice_frame_free(old);
}
