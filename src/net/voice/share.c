/* Sharing the screen, on the voice worker. A capture pipeline apart from the
 * call scales the source to the frame size and rate and splits it: one copy
 * enters the call through the encoder branch's appsrc, another, at a picture
 * a second, is the preview the application shows on your own tile. A capture
 * failure stops only the capture. The encoder branch is made on the first
 * share and kept with its line and SSRC until the call ends: the server keeps
 * a line's role for the connection's life, and stopping sets it inactive. */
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
}
void voice_share_clear(voice_audio *a)
{
    voice_frame_free(a->preview);
    a->preview = NULL;
    g_mutex_clear(&a->preview_lock);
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
    bool vp8 = common && available("vp8enc") && available("rtpvp8pay");
    bool vp9 = common && available("vp9enc") && available("rtpvp9pay");
    voice_worker_emit(a, json_pack("{s:s,s:b,s:b,s:b,s:b,s:b,s:b}", "type", "share_support", "vp8",
                                   vp8, "vp9", vp9, "x11", available("ximagesrc"), "test",
                                   available("videotestsrc"), "portal", available("pipewiresrc"),
                                   "windows", available("gdiscreencapsrc")));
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
                 "videotestsrc is-live=true pattern=ball ! video/x-raw,width=%d,height=%d,"
                 "framerate=%d/1",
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

static GstFlowReturn forward(GstAppSink *sink, gpointer data)
{
    GstSample *sample = gst_app_sink_pull_sample(sink);
    if (!sample)
        return GST_FLOW_OK;
    /* The call's appsrc stamps it on arrival: the capture has its own clock. */
    GstBuffer *buffer = gst_buffer_copy(gst_sample_get_buffer(sample));
    gst_sample_unref(sample);
    if (buffer) {
        GST_BUFFER_PTS(buffer) = GST_BUFFER_DTS(buffer) = GST_CLOCK_TIME_NONE;
        gst_app_src_push_buffer(GST_APP_SRC(data), buffer);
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
    voice_worker_emit(a,
                      json_pack("{s:s,s:I}", "type", "share_error", "epoch", (json_int_t)a->epoch));
}
/* Keyframes are made when asked for: by the server for a viewer who arrives,
 * by a viewer who lost a picture. One on a schedule is a whole picture every
 * few seconds for nobody, after which the screen is blurred until the frames
 * that follow sharpen it again. */
#define KEYFRAME_FRAMES 3000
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
/* The encoder branch, once per call: appsrc ! queue ! encoder ! payloader.
 * Its packets are dropped at the end, the caps going on for the offer, until
 * the server has answered the offer that takes the line. */
static bool make_branch(voice_audio *a, int codec, int width, int height, int framerate)
{
    if (a->share_branch)
        return a->share_codec == codec;
    if (!a->share_ssrc)
        a->share_ssrc = g_random_int() | 1U;
    /* About a tenth of a bit per pixel and frame, between 300 kbit/s and 4 Mbit/s. */
    double pixels = (double)width * height * framerate / 10;
    int bitrate = (int)CLAMP(pixels, 300000.0, 4000000.0);
    int threads = CLAMP((int)g_get_num_processors(), 1, 4);
    char description[1024];
    snprintf(description, sizeof(description),
             "appsrc name=input is-live=true format=time do-timestamp=true min-latency=0 "
             "caps=video/x-raw,format=I420,width=%d,height=%d,pixel-aspect-ratio=1/1,"
             "framerate=%d/1 ! queue max-size-buffers=4 max-size-bytes=0 max-size-time=0 "
             "leaky=downstream ! "
             /* No frames held back: VP9 would keep twenty-five by default. */
             "%s name=encoder deadline=1 cpu-used=8 lag-in-frames=0 end-usage=cbr "
             /* A second of buffer, not the six of a file, and keyframes held to
              * a few frames' worth: what goes over the target arrives in a
              * burst, and a burst is what loses packets on the way. A screen
              * too busy for the target loses frames instead of going over it. */
             "buffer-size=1000 buffer-initial-size=500 buffer-optimal-size=600 "
             "max-intra-bitrate=%d dropframe-threshold=30 "
             "target-bitrate=%d keyframe-max-dist=%d threads=%d%s ! %s pt=%d ssrc=%u "
             "picture-id-mode=15-bit mtu=1200 name=pay ! "
             "capsfilter caps=application/x-rtp,media=video,encoding-name=%s,payload=%d,"
             "clock-rate=90000",
             width, height, framerate, codec == 8 ? "vp8enc" : "vp9enc", MAX(300, framerate * 30),
             bitrate, KEYFRAME_FRAMES, threads, codec == 9 ? " row-mt=true" : "",
             codec == 8 ? "rtpvp8pay" : "rtpvp9pay", codec == 8 ? 96 : 98, a->share_ssrc,
             codec == 8 ? "VP8" : "VP9", codec == 8 ? 96 : 98);
    GError *error = NULL;
    GstElement *branch = gst_parse_bin_from_description(description, true, &error);
    if (error) {
        voice_audio_diagnostic("screen encoder: %s", error->message);
        g_error_free(error);
        if (branch)
            gst_object_unref(branch);
        return false;
    }
    gst_bin_add(GST_BIN(a->pipeline), branch);
    if (!a->share_sink) {
        a->share_sink = gst_element_request_pad_simple(a->rtc, "sink_%u");
        if (a->share_sink)
            g_object_get(a->share_sink, "transceiver", &a->share_transceiver, NULL);
    }
    GstPad *output = gst_element_get_static_pad(branch, "src");
    g_atomic_int_set(&a->share_gate, false);
    if (output) {
        gst_pad_add_probe(output, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST, gate,
                          a, NULL);
        gst_pad_add_probe(output, GST_PAD_PROBE_TYPE_EVENT_UPSTREAM, asked, a, NULL);
    }
    bool linked = a->share_sink && a->share_transceiver && output &&
                  gst_pad_link(output, a->share_sink) == GST_PAD_LINK_OK;
    if (output)
        gst_object_unref(output);
    if (!linked || !gst_element_sync_state_with_parent(branch)) {
        gst_element_set_state(branch, GST_STATE_NULL);
        gst_bin_remove(GST_BIN(a->pipeline), branch);
        return false;
    }
    a->share_branch = branch;
    a->share_codec = codec;
    return true;
}
static bool start(voice_audio *a, const voice_share_request *r, int codec)
{
    if (!a->pipeline || !a->rtc || a->share_capture || (codec != 8 && codec != 9))
        return false;
    int framerate = CLAMP(r->framerate, 1, 60), width, height;
    frame_size(r, &width, &height);
    char input[512];
    if (!source(r, framerate, input, sizeof(input)))
        return false;
    int preview_height = MAX(2, PREVIEW_WIDTH * height / width) & ~1;
    char description[2048];
    snprintf(description, sizeof(description),
             /* The rate is cut before the conversion: a desktop may send four
              * times the frames that are sent on. */
             "%s ! queue max-size-buffers=2 max-size-bytes=0 max-size-time=0 leaky=downstream ! "
             "videorate drop-only=true ! video/x-raw,framerate=%d/1 ! "
             /* Lanczos: a monitor larger than what is sent keeps its text. On
              * several threads: one alone converts a 4K frame about thirty
              * times a second with nothing else running, and fewer beside
              * the encoder. */
             "videoconvertscale add-borders=true method=lanczos n-threads=%d ! "
             "video/x-raw,format=I420,width=%d,height=%d,pixel-aspect-ratio=1/1 ! "
             "tee name=split "
             "split. ! queue max-size-buffers=2 max-size-bytes=0 max-size-time=0 "
             "leaky=downstream ! appsink name=out max-buffers=2 drop=true sync=false "
             "enable-last-sample=false "
             "split. ! queue max-size-buffers=1 max-size-bytes=0 max-size-time=0 "
             "leaky=downstream ! videorate drop-only=true max-rate=1 ! "
             "videoconvertscale add-borders=true ! video/x-raw,format=RGB,width=%d,height=%d ! "
             "appsink name=preview max-buffers=1 drop=true sync=false enable-last-sample=false",
             input, framerate, CLAMP((int)g_get_num_processors(), 1, 4), width, height,
             PREVIEW_WIDTH, preview_height);
    if (!make_branch(a, codec, width, height, framerate))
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
    GstElement *input_element = gst_bin_get_by_name(GST_BIN(a->share_branch), "input");
    if (width != a->share_width || height != a->share_height || framerate != a->share_framerate) {
        GstCaps *caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "I420", "width",
                                            G_TYPE_INT, width, "height", G_TYPE_INT, height,
                                            "pixel-aspect-ratio", GST_TYPE_FRACTION, 1, 1,
                                            "framerate", GST_TYPE_FRACTION, framerate, 1, NULL);
        g_object_set(input_element, "caps", caps, NULL);
        gst_caps_unref(caps);
    }
    GstElement *out = gst_bin_get_by_name(GST_BIN(capture), "out"),
               *shown = gst_bin_get_by_name(GST_BIN(capture), "preview");
    GstAppSinkCallbacks forwarding = {.new_sample = forward};
    GstAppSinkCallbacks previewing = {.new_sample = preview};
    /* The capture's threads own a reference to the appsrc they feed. */
    gst_app_sink_set_callbacks(GST_APP_SINK(out), &forwarding, input_element, gst_object_unref);
    gst_app_sink_set_callbacks(GST_APP_SINK(shown), &previewing, a, NULL);
    gst_object_unref(out);
    gst_object_unref(shown);
    a->share_capture = capture;
    if (gst_element_set_state(capture, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        stop_capture(a);
        return false;
    }
    a->share_width = width;
    a->share_height = height;
    a->share_framerate = framerate;
    a->share_wanted = true;
    g_object_set(a->share_transceiver, "direction", GST_WEBRTC_RTP_TRANSCEIVER_DIRECTION_SENDONLY,
                 NULL);
    GstElement *pay = gst_bin_get_by_name(GST_BIN(a->share_branch), "pay");
    GstPad *payload = pay ? gst_element_get_static_pad(pay, "src") : NULL;
    if (pay)
        gst_object_unref(pay);
    voice_worker_offer(a, payload);
    if (payload)
        gst_object_unref(payload);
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
    if (!a->share_capture)
        return;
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
    /* The branch belongs to the call's pipeline and ends with it. */
    a->share_branch = NULL;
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
    g_mutex_lock(&a->preview_lock);
    voice_frame *old = a->preview;
    a->preview = NULL;
    g_mutex_unlock(&a->preview_lock);
    voice_frame_free(old);
}
