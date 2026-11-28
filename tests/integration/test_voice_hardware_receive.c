/* Receiving shared screens when the graphics card decodes them, against an in-process WebRTC peer
 * that plays the server (as test_voice_video.c does) and the stand-ins of the VA-API decoder that
 * CI has no card for. The first argument names the scenario, each one a whole call in a process of
 * its own, since a card that failed is set aside for the process:
 *   card     the card decodes, and a slot's new occupant is not shown with the old one's pictures
 *            the decoder held back;
 *   off      the setting is off: the card's decoder is never made;
 *   breaks   the card's decoder errors in mid-call: the processor takes over, the call stays up
 *            and the client asks the server for a keyframe by itself;
 *   silent   the card's decoder swallows what it is given: after two seconds it is replaced;
 *   refuses  the card's decoder does not open: the processor's is used from the start. */
#define GST_USE_UNSTABLE_API
#include "config/hardware_acceleration.h"
#include "net/voice/audio.h"
#include "net/voice/worker.h"
#include "voice_codecs.h"
#include "voice_devices.h"
#include "voice_peer.h"
#include "voice_standins.h"
#include <glib/gstdio.h>
#include <gst/gst.h>
#include <gst/rtp/gstrtpbuffer.h>
#include <gst/video/video.h>
#include <gst/webrtc/webrtc.h>
#include <stdio.h>
#include <string.h>

#define SECOND G_USEC_PER_SEC

static const test_voice_codec *const codec_tested = &test_voice_codecs[1]; /* H.264. */
static const char *string(const json_t *event, const char *key)
{
    const char *s = json_string_value(json_object_get(event, key));
    return s ? s : "";
}
/* A new occupant on the red sender: timestamps jump, as from another publisher. */
static gint occupant_offset;
static gboolean retime_one(GstBuffer **buffer, guint index, gpointer data)
{
    (void)index;
    *buffer = gst_buffer_make_writable(*buffer);
    GstRTPBuffer rtp = GST_RTP_BUFFER_INIT;
    if (gst_rtp_buffer_map(*buffer, GST_MAP_READWRITE, &rtp)) {
        gst_rtp_buffer_set_timestamp(&rtp, gst_rtp_buffer_get_timestamp(&rtp) +
                                               (guint32)GPOINTER_TO_UINT(data));
        gst_rtp_buffer_unmap(&rtp);
    }
    return TRUE;
}
static GstPadProbeReturn retime(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    (void)data;
    guint32 offset = (guint32)g_atomic_int_get(&occupant_offset);
    if (!offset)
        return GST_PAD_PROBE_OK;
    /* Payloaders push lists of packets as often as single ones. */
    if (info->type & GST_PAD_PROBE_TYPE_BUFFER_LIST) {
        GstBufferList *list = gst_buffer_list_make_writable(GST_PAD_PROBE_INFO_BUFFER_LIST(info));
        GST_PAD_PROBE_INFO_DATA(info) = list;
        gst_buffer_list_foreach(list, retime_one, GUINT_TO_POINTER(offset));
    } else {
        GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
        retime_one(&buffer, 0, GUINT_TO_POINTER(offset));
        GST_PAD_PROBE_INFO_DATA(info) = buffer;
    }
    return GST_PAD_PROBE_OK;
}
/* What the server does to the red sender's packets on their way to a slot: the slot's sequence
 * numbers run on from the first packet, and each keyframe that goes is counted. */
static gint red_keyframes;
static guint16 red_sequence;
static gint64 red_keyframe = -1; /* The RTP timestamp of the last one counted. */
static bool red_started;
static gboolean relay_one(GstBuffer **buffer, guint index, gpointer data)
{
    (void)index;
    (void)data;
    *buffer = gst_buffer_make_writable(*buffer);
    GstRTPBuffer rtp = GST_RTP_BUFFER_INIT;
    if (!gst_rtp_buffer_map(*buffer, GST_MAP_READWRITE, &rtp))
        return TRUE;
    if (!red_started)
        red_sequence = gst_rtp_buffer_get_seq(&rtp);
    red_started = true;
    gst_rtp_buffer_set_seq(&rtp, red_sequence++);
    if (test_voice_keyframe_new(codec_tested, gst_rtp_buffer_get_payload(&rtp),
                                gst_rtp_buffer_get_payload_len(&rtp),
                                gst_rtp_buffer_get_timestamp(&rtp), &red_keyframe))
        g_atomic_int_inc(&red_keyframes);
    gst_rtp_buffer_unmap(&rtp);
    return TRUE;
}
static GstPadProbeReturn relay(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    (void)data;
    if (info->type & GST_PAD_PROBE_TYPE_BUFFER_LIST) {
        GstBufferList *list = gst_buffer_list_make_writable(GST_PAD_PROBE_INFO_BUFFER_LIST(info));
        GST_PAD_PROBE_INFO_DATA(info) = list;
        gst_buffer_list_foreach(list, relay_one, NULL);
        return GST_PAD_PROBE_OK;
    }
    GstBuffer *buffer = gst_buffer_ref(GST_PAD_PROBE_INFO_BUFFER(info));
    relay_one(&buffer, 0, NULL);
    gst_buffer_unref(GST_PAD_PROBE_INFO_BUFFER(info));
    GST_PAD_PROBE_INFO_DATA(info) = buffer;
    return GST_PAD_PROBE_OK;
}
/* The keyframe requests that reach the client's line, as webrtcbin would turn them into a PLI. */
static gint line_requests;
static GstPadProbeReturn count_request(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    (void)data;
    if (gst_video_event_is_force_key_unit(GST_PAD_PROBE_INFO_EVENT(info)))
        g_atomic_int_inc(&line_requests);
    return GST_PAD_PROBE_OK;
}
/* What the server does on a new subscription. */
static void keyframe(GstElement *pipeline, const char *encoder)
{
    GstElement *element = gst_bin_get_by_name(GST_BIN(pipeline), encoder);
    GstPad *pad = gst_element_get_static_pad(element, "src");
    gst_pad_send_event(pad,
                       gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 0));
    gst_object_unref(pad);
    gst_object_unref(element);
}
static void forward(GstElement *pipeline, const char *valve, bool open)
{
    GstElement *element = gst_bin_get_by_name(GST_BIN(pipeline), valve);
    g_object_set(element, "drop", !open, NULL);
    gst_object_unref(element);
}
static void pattern(GstElement *pipeline, const char *source, int value)
{
    GstElement *element = gst_bin_get_by_name(GST_BIN(pipeline), source);
    g_object_set(element, "pattern", value, NULL);
    gst_object_unref(element);
}
/* The centre pixel's dominant channel: 'r', 'b' or '?'. */
static char colour(const voice_frame *frame)
{
    const unsigned char *p =
        frame->rgb + ((size_t)(frame->height / 2) * frame->width + frame->width / 2) * 3;
    return p[0] > 150 && p[1] < 90 && p[2] < 90   ? 'r'
           : p[2] > 150 && p[0] < 90 && p[1] < 90 ? 'b'
                                                  : '?';
}

typedef struct {
    voice_audio *audio;
    GstElement *peer, *rtc;
    GAsyncQueue *ice;
    uint64_t seen; /* The revision of line 0's last frame taken. */
} call;

/* The worker's events: neither the call nor a decoder may fail in any scenario. */
static void pump(voice_audio *audio)
{
    json_t *event;
    while ((event = voice_audio_pop(audio))) {
        g_assert_cmpstr(string(event, "type"), !=, "audio_error");
        g_assert_cmpstr(string(event, "type"), !=, "video_error");
        json_decref(event);
    }
}
/* The next frame of line 0 newer than the last taken, or NULL after the timeout. */
static voice_frame *next_frame(call *c, gint64 timeout)
{
    gint64 deadline = g_get_monotonic_time() + timeout;
    while (g_get_monotonic_time() < deadline) {
        pump(c->audio);
        uint64_t revision = voice_audio_frame_revision(c->audio, 0);
        if (revision != c->seen) {
            voice_frame *frame = voice_audio_take_frame(c->audio, 0);
            if (frame) {
                c->seen = revision;
                return frame;
            }
        }
        g_usleep(2000);
    }
    return NULL;
}
static void expect_colour(call *c, char wanted, gint64 timeout)
{
    voice_frame *frame = next_frame(c, timeout);
    g_assert_nonnull(frame);
    g_assert_cmpint(colour(frame), ==, wanted);
    voice_frame_free(frame);
}

static char *diagnostics_path;
/* Without the carriage returns Windows ends the lines of a text file with:
 * what is looked for ends at a line's end. */
static char *diagnostics(void)
{
    char *text = NULL;
    g_assert(g_file_get_contents(diagnostics_path, &text, NULL, NULL));
    char *to = text;
    for (const char *from = text; *from; ++from)
        if (*from != '\r')
            *to++ = *from;
    *to = '\0';
    return text;
}
static bool wait_diagnostic(call *c, const char *needle, gint64 timeout)
{
    gint64 deadline = g_get_monotonic_time() + timeout;
    do {
        pump(c->audio);
        char *text = diagnostics();
        bool found = strstr(text, needle) != NULL;
        g_free(text);
        if (found)
            return true;
        g_usleep(5000);
    } while (g_get_monotonic_time() < deadline);
    return false;
}
/* The whole diagnostics go with a failure: what the worker did is what is wanted to know. */
static void expect_in_order(const char *first, const char *second)
{
    char *text = diagnostics();
    const char *at = strstr(text, first);
    if (!at || (second && !strstr(at + strlen(first), second))) {
        fprintf(stderr, "wanted \"%s\" then \"%s\" in:\n%s", first, second ? second : "", text);
        g_assert_not_reached();
    }
    g_free(text);
}
static void expect_absent(const char *needle)
{
    char *text = diagnostics();
    if (strstr(text, needle)) {
        fprintf(stderr, "did not want \"%s\" in:\n%s", needle, text);
        g_assert_not_reached();
    }
    g_free(text);
}

/* The decoder the worker made for line 0, and the first one the card was given a chance at. */
#define CARD "screen decoder for line 0: vah264dec"
#define SOFTWARE "screen decoder for line 0: openh264dec"

/* The call from the offer to the connection, as test_voice_video.c makes it. Returns false when
 * this GStreamer cannot decode or encode H.264 in software. */
static bool start(call *c)
{
    c->audio = voice_audio_create();
    g_assert_nonnull(c->audio);
    audio_config config;
    audio_config_default(&config);
    g_assert(voice_audio_devices(c->audio));
    bool decodes = false, reported = false, devices = false;
    gint64 deadline = g_get_monotonic_time() + 8 * SECOND;
    while ((!devices || !reported) && g_get_monotonic_time() < deadline) {
        json_t *event = voice_audio_pop(c->audio);
        if (!event) {
            g_usleep(1000);
            continue;
        }
        if (!strcmp(string(event, "type"), "video_support")) {
            decodes = json_is_true(json_object_get(event, codec_tested->support));
            reported = true;
        } else if (!strcmp(string(event, "type"), "devices")) {
            test_voice_devices_select(&config, json_object_get(event, "devices"));
            devices = true;
        }
        json_decref(event);
    }
    g_assert(devices);
    char *red = g_strdup_printf(codec_tested->send, "red-enc", 1001U, "red-pay"),
         *blue = g_strdup_printf(codec_tested->send, "blue-enc", 2002U, "blue-pay");
    GError *error = NULL;
    GstElement *sender = gst_parse_bin_from_description(red, false, &error);
    /* The server's side of the test needs the encoder as well. */
    if (!decodes || error) {
        g_clear_error(&error);
        if (sender)
            gst_object_unref(sender);
        g_free(red);
        g_free(blue);
        voice_audio_destroy(c->audio);
        return false;
    }
    gst_object_unref(sender);
    char *description = g_strdup_printf(
        "webrtcbin name=rtc bundle-policy=max-bundle "
        "videotestsrc is-live=true pattern=red name=red ! video/x-raw,width=320,height=240,"
        "framerate=15/1 ! videoconvert ! %s ! valve drop=true name=red-valve ! "
        "capsfilter name=red-out "
        "caps=application/x-rtp,media=video,encoding-name=%s,payload=%d,clock-rate=90000 "
        "videotestsrc is-live=true pattern=blue ! video/x-raw,width=320,height=240,"
        "framerate=15/1 ! videoconvert ! %s ! valve drop=true name=blue-valve ! "
        "capsfilter name=blue-out "
        "caps=application/x-rtp,media=video,encoding-name=%s,payload=%d,clock-rate=90000",
        red, codec_tested->name, codec_tested->payload, blue, codec_tested->name,
        codec_tested->payload);
    c->peer = gst_parse_launch(description, &error);
    g_assert_no_error(error);
    g_free(description);
    g_free(red);
    g_free(blue);
    c->rtc = gst_bin_get_by_name(GST_BIN(c->peer), "rtc");
    GstElement *pay = gst_bin_get_by_name(GST_BIN(c->peer), "red-pay");
    GstPad *pay_src = gst_element_get_static_pad(pay, "src");
    gst_pad_add_probe(pay_src, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST, retime,
                      NULL, NULL);
    gst_object_unref(pay_src);
    gst_object_unref(pay);
    GstElement *red_valve = gst_bin_get_by_name(GST_BIN(c->peer), "red-valve");
    GstPad *red_sent = gst_element_get_static_pad(red_valve, "src");
    gst_pad_add_probe(red_sent, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST, relay,
                      NULL, NULL);
    gst_object_unref(red_sent);
    gst_object_unref(red_valve);
    c->ice = g_async_queue_new();
    g_signal_connect(c->rtc, "on-ice-candidate", G_CALLBACK(voice_peer_ice), c->ice);
    g_signal_connect(c->rtc, "pad-added", G_CALLBACK(voice_peer_drain), c->peer);
    g_assert_cmpint(gst_element_set_state(c->peer, GST_STATE_PLAYING), !=,
                    GST_STATE_CHANGE_FAILURE);

    json_t *empty = json_array();
    voice_offer_layout layout = {.microphones = 1, .screen_audio = 0, .video = 2};
    g_assert(voice_audio_start(c->audio, 2, &config, &layout, empty, false));
    json_decref(empty);
    bool connected = false, offered = false;
    json_int_t slots = -1;
    json_t *early = json_array();
    deadline = g_get_monotonic_time() + 12 * SECOND;
    while (g_get_monotonic_time() < deadline && (!connected || slots < 0)) {
        json_t *event;
        while ((event = voice_audio_pop(c->audio))) {
            const char *type = string(event, "type");
            g_assert_cmpstr(type, !=, "audio_error");
            g_assert_cmpstr(type, !=, "video_error");
            if (json_integer_value(json_object_get(event, "epoch")) != 2)
                ;
            else if (!strcmp(type, "offer")) {
                /* Video lines 1 and 2 follow the microphone. */
                static const voice_peer_sender senders[] = {{"red-out", 1, 1001},
                                                            {"blue-out", 2, 2002}};
                voice_peer_answer(c->peer, c->rtc, c->audio, string(event, "sdp"), senders, 2, NULL,
                                  0);
                offered = true;
            } else if (!strcmp(type, "candidate"))
                json_array_append(early, event);
            else if (!strcmp(type, "layout"))
                slots = json_integer_value(json_object_get(event, "video_slots"));
            else if (!strcmp(type, "connection") &&
                     json_integer_value(json_object_get(event, "state")) ==
                         GST_WEBRTC_PEER_CONNECTION_STATE_CONNECTED)
                connected = true;
            json_decref(event);
        }
        if (offered) {
            for (size_t i = 0; i < json_array_size(early); ++i) {
                json_t *candidate = json_array_get(early, i);
                g_signal_emit_by_name(c->rtc, "add-ice-candidate",
                                      (guint)json_integer_value(json_object_get(candidate, "line")),
                                      string(candidate, "candidate"));
            }
            json_array_clear(early);
            while ((event = g_async_queue_try_pop(c->ice))) {
                g_assert(voice_audio_candidate(
                    c->audio, (unsigned)json_integer_value(json_object_get(event, "line")),
                    string(event, "candidate")));
                json_decref(event);
            }
        }
        g_usleep(1000);
    }
    json_decref(early);
    g_assert(connected);
    g_assert_cmpint(slots, ==, 2);
    return true;
}
static void finish(call *c)
{
    voice_audio_stop(c->audio);
    gst_element_set_state(c->peer, GST_STATE_NULL);
    g_signal_handlers_disconnect_by_data(c->rtc, c->ice);
    gst_object_unref(c->rtc);
    gst_object_unref(c->peer);
    json_t *event;
    while ((event = g_async_queue_try_pop(c->ice)))
        json_decref(event);
    g_async_queue_unref(c->ice);
    voice_audio_destroy(c->audio);
}

/* The server's part of watching someone: forwarding from a keyframe once subscribed. */
static void watch_red(call *c, int epoch)
{
    g_assert(voice_audio_watch(c->audio, epoch, -1, "red"));
    g_usleep(50000); /* No observable end: the worker takes the command before the packets. */
    forward(c->peer, "red-valve", true);
    keyframe(c->peer, "red-enc");
}
/* Counts the keyframe requests that reach the line, until the call is over. */
static void count_requests(call *c)
{
    g_assert_nonnull(c->audio->video[0].pad);
    gst_pad_add_probe(c->audio->video[0].pad, GST_PAD_PROBE_TYPE_EVENT_UPSTREAM, count_request,
                      NULL, NULL);
}

static void card(call *c)
{
    watch_red(c, 1);
    voice_frame *frame = next_frame(c, 8 * SECOND);
    g_assert_nonnull(frame);
    g_assert_cmpuint(frame->generation, ==, 1);
    g_assert_cmpint(colour(frame), ==, 'r');
    voice_frame_free(frame);
    g_assert_cmpuint(voice_standin_instances("vah264dec"), >=, 1);
    g_assert_cmpuint(voice_standin_buffers("vah264dec"), >, 0);
    expect_in_order(CARD "\n", NULL);
    expect_absent("failed on line");

    /* A new occupant is expected: the previous one's packets, which continue its timestamps, never
     * reach the frames. The card's decoder still holds two pictures of that occupant; they would
     * come out behind the next keyframe, and are not the new screen's. */
    g_assert(voice_audio_watch(c->audio, 5, -1, "other"));
    g_usleep(100000);
    voice_frame_free(voice_audio_take_frame(c->audio, 0));
    c->seen = voice_audio_frame_revision(c->audio, 0);
    g_usleep(700000); /* Negative temporal assertion: about ten frames of the old occupant. */
    g_assert_cmpuint(voice_audio_frame_revision(c->audio, 0), ==, c->seen);
    /* Another publisher takes the slot: same SSRC and sequence, other clock. Its packets are all
     * new: the old picture has left the encoder first. */
    pattern(c->peer, "red", 6 /* blue */);
    g_usleep(400000);
    g_atomic_int_set(&occupant_offset, 0x40000000);
    keyframe(c->peer, "red-enc");
    frame = next_frame(c, 8 * SECOND);
    g_assert_nonnull(frame);
    g_assert_cmpuint(frame->generation, ==, 5);
    g_assert_cmpint(colour(frame), ==, 'b');
    voice_frame_free(frame);
    expect_absent("failed on line");
}
static void off(call *c)
{
    watch_red(c, 1);
    expect_colour(c, 'r', 8 * SECOND);
    g_assert_cmpuint(voice_standin_instances("vah264dec"), ==, 0);
    g_assert_cmpuint(voice_standin_buffers("vah264dec"), ==, 0);
    expect_in_order(SOFTWARE, NULL);
    expect_absent("vah264dec");
}
static void breaks(call *c)
{
    watch_red(c, 1);
    expect_colour(c, 'r', 8 * SECOND);
    g_assert_cmpuint(voice_standin_buffers("vah264dec"), >, 0);
    expect_in_order(CARD "\n", NULL);
    count_requests(c);
    gint requests = g_atomic_int_get(&line_requests);
    gint keyframes = g_atomic_int_get(&red_keyframes);
    unsigned instances = voice_standin_instances("vah264dec");
    g_assert_cmpint(keyframes, >=, 1);

    /* The card's decoder errors on the next packet. Nothing below calls keyframe(): the new
     * decoder starts at the keyframe the client asked for, which travels as a PLI to the
     * server's encoder. */
    voice_standin_mode_set("vah264dec", STANDIN_FAIL_AFTER, 0);
    g_assert_true(wait_diagnostic(c, "screen decoder vah264dec failed on line 0", 8 * SECOND));
    g_assert_true(wait_diagnostic(c, SOFTWARE, 8 * SECOND));
    expect_in_order("screen decoder vah264dec failed on line 0", SOFTWARE);
    c->seen = voice_audio_frame_revision(c->audio, 0);
    voice_frame_free(voice_audio_take_frame(c->audio, 0));
    expect_colour(c, 'r', 8 * SECOND);
    expect_colour(c, 'r', 8 * SECOND); /* And it goes on. */
    g_assert_cmpint(g_atomic_int_get(&line_requests), >, requests);
    g_assert_cmpint(g_atomic_int_get(&red_keyframes), >, keyframes);
    /* The card's decoder is not made again. */
    g_assert_cmpuint(voice_standin_instances("vah264dec"), ==, instances);
}
static void silent(call *c)
{
    watch_red(c, 1);
    /* Negative temporal assertion: the card's decoder takes the packets and shows nothing, and is
     * only given up after two seconds without a picture, so a second is a safe wait for none. */
    voice_frame *frame = next_frame(c, 1 * SECOND);
    g_assert_null(frame);
    expect_absent("failed on line");
    g_assert_true(
        wait_diagnostic(c, "screen decoder vah264dec failed on line 0: no picture", 8 * SECOND));
    expect_colour(c, 'r', 8 * SECOND);
    g_assert_cmpuint(voice_standin_buffers("vah264dec"), >, 0);
    expect_in_order(CARD "\n", "failed on line 0: no picture");
    expect_in_order("failed on line 0: no picture", SOFTWARE);
}
static void refuses(call *c)
{
    /* A line's decoder is made when its stream's first packets appear: before any, there is none.
     */
    watch_red(c, 1);
    expect_colour(c, 'r', 8 * SECOND);
    expect_in_order("screen decoder for line 0: vah264dec did not start", SOFTWARE);
    g_assert_cmpuint(voice_standin_buffers("vah264dec"), ==, 0);
    expect_absent("failed on line");
}

static void silence_card(void)
{
    voice_standin_mode_set("vah264dec", STANDIN_SILENT, 0);
}
static void refuse_card(void)
{
    voice_standin_mode_set("vah264dec", STANDIN_REFUSE_START, 0);
}
static void turn_off(void)
{
    hardware_acceleration_set(false);
}

static const struct {
    const char *name;
    void (*prepare)(void); /* Before the call. */
    void (*run)(call *);
} scenarios[] = {
    {"card", NULL, card},
    {"off", turn_off, off},
    {"breaks", NULL, breaks},
    {"silent", silence_card, silent},
    {"refuses", refuse_card, refuses},
};

int main(int argc, char **argv)
{
    size_t chosen = G_N_ELEMENTS(scenarios);
    for (size_t i = 0; argc == 2 && i < G_N_ELEMENTS(scenarios); ++i)
        if (!strcmp(argv[1], scenarios[i].name))
            chosen = i;
    if (chosen == G_N_ELEMENTS(scenarios)) {
        fprintf(stderr, "usage: %s card|off|breaks|silent|refuses\n", argv[0]);
        return 1;
    }
    test_voice_devices_register();
    if (!voice_standins_register()) {
        printf("The elements the card's stand-ins wrap are not installed: skipped.\n");
        return 77;
    }
    /* Read once, at the first call of the process: set before it. */
    int fd = g_file_open_tmp("papo-hardware-receive-XXXXXX.log", &diagnostics_path, NULL);
    g_assert_cmpint(fd, >=, 0);
    g_close(fd, NULL);
    g_setenv("PAPO_VOICE_DIAGNOSTICS", diagnostics_path, TRUE);
    if (scenarios[chosen].prepare)
        scenarios[chosen].prepare();

    call c = {0};
    if (!start(&c)) {
        printf("H.264 is not decoded or not encoded in software by this GStreamer: skipped.\n");
        g_unlink(diagnostics_path);
        g_free(diagnostics_path);
        return 77;
    }
    scenarios[chosen].run(&c);
    pump(c.audio);
    finish(&c);
    printf("%s: screens received and decoders chosen as intended.\n", scenarios[chosen].name);
    g_unlink(diagnostics_path);
    g_free(diagnostics_path);
    return 0;
}
