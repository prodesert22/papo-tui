/* Sharing the screen in H.264 with the graphics card's encoder and post-processor, against an
 * in-process WebRTC peer that plays the server. CI has no card: stand-ins of vah264enc and
 * vapostproc that wrap software elements take its place, and each scenario, named by the first
 * argument, makes them work, refuse to start, break or fall silent in one whole call. The
 * worker's diagnostics file says which chain it built and which failed. */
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
#include <gst/sdp/sdp.h>
#include <gst/webrtc/webrtc.h>
#include <stdio.h>
#include <string.h>

static const test_voice_codec *codec_tested;
static gint decoded;
static char *diagnostics_path;
static const char *string(const json_t *event, const char *key)
{
    const char *s = json_string_value(json_object_get(event, key));
    return s ? s : "";
}
static GstPadProbeReturn count(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    (void)info;
    (void)data;
    g_atomic_int_inc(&decoded);
    return GST_PAD_PROBE_OK;
}
/* The shared screen is decoded; anything else the client sends is drained. */
static void receive(GstElement *rtc, GstPad *pad, gpointer pipeline)
{
    if (GST_PAD_DIRECTION(pad) != GST_PAD_SRC)
        return;
    GstCaps *caps = gst_pad_get_current_caps(pad);
    if (!caps)
        caps = gst_pad_query_caps(pad, NULL);
    const char *media = gst_structure_get_string(gst_caps_get_structure(caps, 0), "media");
    bool video = media && !strcmp(media, "video");
    gst_caps_unref(caps);
    if (!video) {
        voice_peer_drain(rtc, pad, pipeline);
        return;
    }
    GError *error = NULL;
    char *description =
        g_strdup_printf("queue ! %s ! fakesink sync=false async=false", codec_tested->receive);
    GstElement *branch = gst_parse_bin_from_description(description, true, &error);
    g_assert_no_error(error);
    g_free(description);
    gst_bin_add(GST_BIN(pipeline), branch);
    GstElement *decoder = gst_bin_get_by_name(GST_BIN(branch), "decoder");
    GstPad *output = gst_element_get_static_pad(decoder, "src");
    gst_pad_add_probe(output, GST_PAD_PROBE_TYPE_BUFFER, count, NULL, NULL);
    gst_object_unref(output);
    gst_object_unref(decoder);
    GstPad *sink = gst_element_get_static_pad(branch, "sink");
    g_assert_cmpint(gst_pad_link(pad, sink), ==, GST_PAD_LINK_OK);
    gst_object_unref(sink);
    g_assert(gst_element_sync_state_with_parent(branch));
}

/* The screen line: the last one, video, with its direction and SSRC. */
typedef struct {
    char mid[32], direction[16];
    unsigned ssrc;
    bool codec; /* The line is in the codec tested. */
    guint lines;
} screen_line;
static screen_line screen_of(const char *text)
{
    screen_line line = {0};
    char name[32];
    snprintf(name, sizeof(name), "%s/90000", codec_tested->name);
    GstSDPMessage *sdp = NULL;
    g_assert_cmpint(gst_sdp_message_new_from_text(text, &sdp), ==, GST_SDP_OK);
    line.lines = gst_sdp_message_medias_len(sdp);
    const GstSDPMedia *media = gst_sdp_message_get_media(sdp, line.lines - 1);
    g_assert_cmpstr(gst_sdp_media_get_media(media), ==, "video");
    for (guint i = 0; i < gst_sdp_media_attributes_len(media); ++i) {
        const GstSDPAttribute *a = gst_sdp_media_get_attribute(media, i);
        if (!strcmp(a->key, "mid"))
            snprintf(line.mid, sizeof(line.mid), "%s", a->value);
        else if (!strcmp(a->key, "ssrc") && !line.ssrc)
            line.ssrc = (unsigned)g_ascii_strtoull(a->value, NULL, 10);
        else if (!strcmp(a->key, "rtpmap") && g_str_has_prefix(strchr(a->value, ' ') + 1, name))
            line.codec = true;
        else if ((!a->value || !*a->value) &&
                 (!strcmp(a->key, "sendonly") || !strcmp(a->key, "inactive") ||
                  !strcmp(a->key, "recvonly") || !strcmp(a->key, "sendrecv")))
            snprintf(line.direction, sizeof(line.direction), "%s", a->key);
    }
    gst_sdp_message_free(sdp);
    return line;
}
/* Whether an offer carries the screen's line, after the call's audio. */
static bool has_screen(const char *text)
{
    GstSDPMessage *sdp = NULL;
    g_assert_cmpint(gst_sdp_message_new_from_text(text, &sdp), ==, GST_SDP_OK);
    bool screen = gst_sdp_message_medias_len(sdp) > 1;
    gst_sdp_message_free(sdp);
    return screen;
}

typedef struct {
    voice_audio *audio;
    GstElement *peer, *rtc;
    GAsyncQueue *ice;
    json_t *early;
    bool answered_once;
    screen_line screen; /* The screen line of the last offer that had one. */
    guint offers;       /* Offers with the screen line, in any direction. */
    guint sendonly;     /* Those that send. */
    guint errors;       /* "share_error" events. */
} session;
static const char *const msids[] = {"papo-audio papo-audio-0", ""};
/* Pumps events until an offer is answered or an event of type wanted comes;
 * returns that event's copy, or the answered offer's SDP as {"sdp"}. */
static json_t *pump(session *s, const char *wanted, gint64 timeout)
{
    gint64 deadline = g_get_monotonic_time() + timeout;
    json_t *found = NULL;
    while (!found && g_get_monotonic_time() < deadline) {
        json_t *event;
        while (!found && (event = voice_audio_pop(s->audio))) {
            const char *type = string(event, "type");
            g_assert_cmpstr(type, !=, "audio_error");
            if (!strcmp(type, "share_error")) {
                ++s->errors;
                if (wanted && !strcmp(wanted, "share_error"))
                    found = json_incref(event);
            } else if (!strcmp(type, "offer")) {
                const char *sdp = string(event, "sdp");
                if (has_screen(sdp)) {
                    s->screen = screen_of(sdp);
                    ++s->offers;
                    s->sendonly += !strcmp(s->screen.direction, "sendonly");
                }
                voice_peer_answer(s->peer, s->rtc, s->audio, sdp, NULL, 0, msids, 2);
                if (wanted && !strcmp(wanted, "offer"))
                    found = json_pack("{s:s}", "sdp", sdp);
                s->answered_once = true;
            } else if (!strcmp(type, "candidate"))
                json_array_append(s->early, event);
            else if (wanted && !strcmp(type, "connection") && !strcmp(wanted, "connected") &&
                     json_integer_value(json_object_get(event, "state")) ==
                         GST_WEBRTC_PEER_CONNECTION_STATE_CONNECTED)
                found = json_pack("{s:b}", "connected", true);
            else if (wanted && !strcmp(type, wanted))
                found = json_incref(event);
            json_decref(event);
        }
        if (s->answered_once) {
            for (size_t i = 0; i < json_array_size(s->early); ++i) {
                event = json_array_get(s->early, i);
                g_signal_emit_by_name(s->rtc, "add-ice-candidate",
                                      (guint)json_integer_value(json_object_get(event, "line")),
                                      string(event, "candidate"));
            }
            json_array_clear(s->early);
            while ((event = g_async_queue_try_pop(s->ice))) {
                g_assert(voice_audio_candidate(
                    s->audio, (unsigned)json_integer_value(json_object_get(event, "line")),
                    string(event, "candidate")));
                json_decref(event);
            }
        }
        g_usleep(1000);
    }
    return found;
}
static bool decoded_past(gint frames, gint64 timeout)
{
    gint64 deadline = g_get_monotonic_time() + timeout;
    while (g_get_monotonic_time() < deadline && g_atomic_int_get(&decoded) <= frames)
        g_usleep(10000);
    return g_atomic_int_get(&decoded) > frames;
}

/* A test source of the size captured, to be sent at most at max. */
static voice_share_request source_of(int width, int height, int max_width, int max_height)
{
    return (voice_share_request){.kind = VOICE_SHARE_TEST,
                                 .width = width,
                                 .height = height,
                                 .max_width = max_width,
                                 .max_height = max_height,
                                 .framerate = 15};
}
/* Waits for the offer that takes the screen's line, which pump answers, and for the screen to
 * leave; returns the line as offered. */
static screen_line offered(session *s, gint64 timeout)
{
    json_t *event = pump(s, "offer", timeout);
    g_assert_nonnull(event);
    json_decref(event);
    g_assert_cmpuint(s->screen.lines, ==, 2);
    g_assert_cmpstr(s->screen.direction, ==, "sendonly");
    g_assert(s->screen.codec);
    g_assert_cmpuint(s->screen.ssrc, !=, 0);
    gint64 sending = g_get_monotonic_time() + 4000000;
    while (!voice_audio_share_sending(s->audio) && g_get_monotonic_time() < sending)
        json_decref(pump(s, "none", 20000));
    g_assert(voice_audio_share_sending(s->audio));
    return s->screen;
}
static screen_line share(session *s, const voice_share_request *request)
{
    g_assert(voice_audio_share_start(s->audio, request, codec_tested->name));
    return offered(s, 6000000);
}
/* The client's own end of a share, after a "share_error" too: the line is offered inactive. */
static screen_line stop(session *s)
{
    g_assert(voice_audio_share_stop(s->audio));
    json_t *event = pump(s, "offer", 6000000);
    g_assert_nonnull(event);
    json_decref(event);
    g_assert(!voice_audio_share_sending(s->audio));
    g_assert_cmpstr(s->screen.direction, ==, "inactive");
    return s->screen;
}
/* Pumps events for a while, to see what else comes. Negative temporal assertion: nothing in the
 * call can be waited for that is not to happen. */
static void settle(session *s, gint64 time)
{
    json_decref(pump(s, "none", time));
}
/* The frames decoded so far, once those already in flight when a share stopped have arrived. */
static gint drained(session *s)
{
    settle(s, 400000);
    return g_atomic_int_get(&decoded);
}
static void assert_property(const char *factory, const char *property, const char *expected)
{
    char *value = voice_standin_property(factory, property);
    g_assert_cmpstr(value, ==, expected);
    g_free(value);
}
static void assert_connected(session *s)
{
    GstWebRTCPeerConnectionState state = GST_WEBRTC_PEER_CONNECTION_STATE_NEW;
    g_object_get(s->rtc, "connection-state", &state, NULL);
    g_assert_cmpint(state, ==, GST_WEBRTC_PEER_CONNECTION_STATE_CONNECTED);
}
/* What the worker wrote to its diagnostics file so far. */
static char *diagnostics(void)
{
    char *text = NULL;
    g_assert(g_file_get_contents(diagnostics_path, &text, NULL, NULL));
    return text;
}
/* The text of a diagnostics line, in order: each line is searched for after the one before. */
static void assert_lines(const char *first, const char *second, const char *third)
{
    char *text = diagnostics();
    const char *at = text;
    const char *const lines[] = {first, second, third};
    for (size_t i = 0; i < G_N_ELEMENTS(lines) && lines[i]; ++i) {
        at = strstr(at, lines[i]);
        if (!at)
            g_error("Not in the diagnostics, or out of order: %s\n%s", lines[i], text);
        at += strlen(lines[i]);
    }
    g_free(text);
}
static void assert_not_logged(const char *line)
{
    char *text = diagnostics();
    g_assert_null(strstr(text, line));
    g_free(text);
}

/* The card sizes a screen sent whole and encodes it, with the numbers a share is given. */
static void card(session *s)
{
    voice_share_request request = source_of(320, 180, 320, 180);
    share(s, &request);
    g_assert(decoded_past(5, 6000000));
    g_assert_cmpuint(voice_standin_instances("vah264enc"), ==, 1);
    g_assert_cmpuint(voice_standin_instances("vapostproc"), ==, 1);
    assert_property("vah264enc", "bitrate", "300"); /* kbit/s. */
    assert_property("vah264enc", "key-int-max", "1024");
    assert_property("vah264enc", "rate-control", "vbr");
    assert_property("vah264enc", "ref-frames", "1");
    assert_property("vapostproc", "add-borders", "true");
    assert_lines("screen encoder: vah264enc, sized by vapostproc, 300 kbit/s", NULL, NULL);
    assert_not_logged(", failed: ");
    settle(s, 300000);
    g_assert_cmpuint(s->sendonly, ==, 1);
    g_assert_cmpuint(s->errors, ==, 0);
    stop(s);
}

/* The card sizes whole ratios only: any other goes to the processor, the encoder staying the
 * card's, and the line is kept when the next share needs the other. */
static void ratio(session *s)
{
    voice_share_request request = source_of(640, 360, 480, 270); /* 4:3, not a whole ratio. */
    screen_line first = share(s, &request);
    g_assert(decoded_past(5, 6000000));
    g_assert_cmpuint(voice_standin_instances("vapostproc"), ==, 0);
    g_assert_cmpuint(voice_standin_instances("vah264enc"), ==, 1);
    assert_lines("screen encoder: vah264enc, sized by videoconvertscale", NULL, NULL);
    stop(s);
    gint frames = drained(s);

    request = source_of(640, 360, 320, 180); /* 2:1. */
    screen_line again = share(s, &request);
    g_assert_cmpstr(again.mid, ==, first.mid);
    g_assert_cmpuint(again.ssrc, ==, first.ssrc);
    g_assert(decoded_past(frames + 5, 6000000));
    g_assert_cmpuint(voice_standin_instances("vapostproc"), ==, 1);
    assert_lines("sized by videoconvertscale", "screen encoder: vah264enc, sized by vapostproc",
                 NULL);
    g_assert_cmpuint(s->errors, ==, 0);
    stop(s);
}

/* With the option off no card element is made. */
static void off(session *s)
{
    voice_share_request request = source_of(320, 180, 320, 180);
    share(s, &request);
    g_assert(decoded_past(5, 6000000));
    g_assert_cmpuint(voice_standin_instances("vah264enc"), ==, 0);
    g_assert_cmpuint(voice_standin_instances("vapostproc"), ==, 0);
    assert_lines("screen encoder: openh264enc, sized by videoconvertscale", NULL, NULL);
    g_assert_cmpuint(s->errors, ==, 0);
    stop(s);
}

/* A card encoder that does not open is replaced before the offer, which is made once. */
static void refuses(session *s)
{
    voice_standin_mode_set("vah264enc", STANDIN_REFUSE_START, 0);
    voice_share_request request = source_of(320, 180, 320, 180);
    share(s, &request);
    g_assert(decoded_past(5, 6000000));
    /* The card still sizes: only its encoder was refused. */
    assert_lines("screen encoder: openh264enc, sized by vapostproc", NULL, NULL);
    settle(s, 500000);
    g_assert_cmpuint(s->offers, ==, 1);
    g_assert_cmpuint(s->sendonly, ==, 1);
    g_assert_cmpuint(s->errors, ==, 0);
    stop(s);
}

/* A card encoder that takes frames and gives none: the offer waits for its first packet, and
 * when that does not come the card is left out altogether. */
static void silent(session *s)
{
    voice_standin_mode_set("vah264enc", STANDIN_SILENT, 0);
    voice_share_request request = source_of(320, 180, 320, 180);
    g_assert(voice_audio_share_start(s->audio, &request, codec_tested->name));
    /* Negative temporal assertion: the worker waits three seconds from the first frame for the
     * encoder's first packet before it gives up on the card, and offers only once the payloader
     * has caps, so no offer can come sooner. Less than that is waited for here. */
    json_t *event = pump(s, "offer", 2500000);
    g_assert_null(event);
    g_assert_cmpuint(s->offers, ==, 0);
    offered(s, 6000000);
    g_assert(decoded_past(5, 6000000));
    assert_lines("screen encoder: vah264enc, sized by vapostproc",
                 "screen encoder vah264enc, sized by vapostproc, failed: no packet",
                 "screen encoder: openh264enc, sized by videoconvertscale");
    settle(s, 500000);
    g_assert_cmpuint(s->offers, ==, 1);
    g_assert_cmpuint(s->errors, ==, 0);
    stop(s);
}

/* A card encoder that breaks after the offer ends the share and not the call; the next share
 * is encoded by the processor on the same line. */
static void breaks(session *s)
{
    voice_share_request request = source_of(320, 180, 320, 180);
    screen_line first = share(s, &request);
    g_assert(decoded_past(5, 6000000));
    voice_standin_mode_set("vah264enc", STANDIN_FAIL_AFTER, 0);
    json_t *event = pump(s, "share_error", 6000000);
    g_assert_nonnull(event);
    json_decref(event);
    g_assert(!voice_audio_share_sending(s->audio));
    assert_connected(s);
    assert_lines("screen encoder: vah264enc, sized by vapostproc", ", failed: ", NULL);

    /* What the client does with a "share_error". */
    stop(s);
    gint frames = drained(s);
    unsigned instances = voice_standin_instances("vah264enc");
    screen_line again = share(s, &request);
    g_assert_cmpstr(again.mid, ==, first.mid);
    g_assert_cmpuint(again.ssrc, ==, first.ssrc);
    g_assert(decoded_past(frames + 5, 6000000));
    g_assert_cmpuint(voice_standin_instances("vah264enc"), ==, instances);
    assert_lines("failed: ", "screen encoder: openh264enc, sized by vapostproc", NULL);
    g_assert_cmpuint(s->errors, ==, 1);
    assert_connected(s);
    stop(s);
}

/* A card post-processor that breaks before the offer is replaced by the processor's, the
 * card going on with the encoding, and the offer is made once. */
static void sizing(session *s)
{
    voice_standin_mode_set("vapostproc", STANDIN_FAIL_AFTER, 0);
    voice_share_request request = source_of(320, 180, 320, 180);
    share(s, &request);
    g_assert(decoded_past(5, 6000000));
    assert_lines("screen encoder: vah264enc, sized by vapostproc",
                 "screen encoder vah264enc, sized by vapostproc, failed: ",
                 "screen encoder: vah264enc, sized by videoconvertscale");
    settle(s, 500000);
    g_assert_cmpuint(s->offers, ==, 1);
    g_assert_cmpuint(s->sendonly, ==, 1);
    g_assert_cmpuint(s->errors, ==, 0);
    stop(s);
}

static const struct {
    const char *name;
    void (*run)(session *);
    bool hardware; /* The option that lets the card be used. */
} scenarios[] = {
    {"card", card, true},       {"ratio", ratio, true},   {"off", off, false},
    {"refuses", refuses, true}, {"silent", silent, true}, {"breaks", breaks, true},
    {"sizing", sizing, true},
};

int main(int argc, char **argv)
{
    size_t chosen = G_N_ELEMENTS(scenarios);
    for (size_t i = 0; argc == 2 && i < G_N_ELEMENTS(scenarios); ++i)
        if (!strcmp(argv[1], scenarios[i].name))
            chosen = i;
    if (chosen == G_N_ELEMENTS(scenarios)) {
        fprintf(stderr, "Usage: %s card|ratio|off|refuses|silent|breaks|sizing\n", argv[0]);
        return 1;
    }
    codec_tested = &test_voice_codecs[1];
    g_assert_cmpstr(codec_tested->name, ==, "H264");

    /* Read when the first call of the process starts. */
    GError *error = NULL;
    int fd = g_file_open_tmp("papo-hardware-share-XXXXXX", &diagnostics_path, &error);
    g_assert_no_error(error);
    g_assert(g_close(fd, NULL));
    g_assert(g_setenv("PAPO_VOICE_DIAGNOSTICS", diagnostics_path, TRUE));

    test_voice_devices_register();
    if (!voice_standins_register()) {
        puts("The elements the card's stand-ins wrap are not installed: skipped.");
        return 77;
    }
    static const char *const software[] = {"openh264enc", "openh264dec", "h264parse", "rtph264pay",
                                           "rtph264depay"};
    for (size_t i = 0; i < G_N_ELEMENTS(software); ++i) {
        GstElementFactory *factory = gst_element_factory_find(software[i]);
        if (!factory) {
            printf("%s is not installed in this GStreamer: skipped.\n", software[i]);
            return 77;
        }
        gst_object_unref(factory);
    }
    voice_standins_reset();
    hardware_acceleration_set(scenarios[chosen].hardware);

    voice_audio *audio = voice_audio_create();
    g_assert_nonnull(audio);
    audio_config config;
    audio_config_default(&config);
    g_assert(voice_audio_devices(audio));
    bool devices = false, test_source = false, reported = false;
    gint64 deadline = g_get_monotonic_time() + 8000000;
    while ((!devices || !reported) && g_get_monotonic_time() < deadline) {
        json_t *event = voice_audio_pop(audio);
        if (!event) {
            g_usleep(1000);
            continue;
        }
        if (!strcmp(string(event, "type"), "share_support")) {
            test_source = json_is_true(json_object_get(event, "test"));
            reported = true;
        } else if (!strcmp(string(event, "type"), "devices")) {
            test_voice_devices_select(&config, json_object_get(event, "devices"));
            devices = true;
        }
        json_decref(event);
    }
    g_assert(devices && reported);
    if (!test_source) {
        puts("The test source is unavailable in this GStreamer: skipped.");
        voice_audio_destroy(audio);
        return 77;
    }

    session s = {.audio = audio, .ice = g_async_queue_new(), .early = json_array()};
    /* The peer only receives: a pipeline holding one webrtcbin. */
    s.peer = gst_pipeline_new("peer");
    s.rtc = gst_element_factory_make("webrtcbin", "rtc");
    g_assert_nonnull(s.rtc);
    /* As the server, the peer keeps receiving on a line that comes back from
     * inactive: by default webrtcbin ends its receiving pad there for good. */
    g_object_set(s.rtc, "bundle-policy", GST_WEBRTC_BUNDLE_POLICY_MAX_BUNDLE, "reuse-source-pads",
                 TRUE, NULL);
    g_assert(gst_bin_add(GST_BIN(s.peer), gst_object_ref(s.rtc)));
    g_signal_connect(s.rtc, "on-ice-candidate", G_CALLBACK(voice_peer_ice), s.ice);
    g_signal_connect(s.rtc, "pad-added", G_CALLBACK(receive), s.peer);
    g_assert_cmpint(gst_element_set_state(s.peer, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
    json_t *empty = json_array();
    voice_offer_layout layout = {.microphones = 1, .screen_audio = 0, .video = 0};
    g_assert(voice_audio_start(audio, 2, &config, &layout, empty, false));
    json_decref(empty);
    voice_audio_transmit(audio, false);
    json_t *event = pump(&s, "connected", 12000000);
    g_assert_nonnull(event);
    json_decref(event);

    scenarios[chosen].run(&s);
    printf("Hardware share scenario %s verified.\n", scenarios[chosen].name);

    voice_audio_stop(audio);
    gst_element_set_state(s.peer, GST_STATE_NULL);
    g_signal_handlers_disconnect_by_data(s.rtc, s.ice);
    gst_object_unref(s.rtc);
    gst_object_unref(s.peer);
    json_decref(s.early);
    while ((event = g_async_queue_try_pop(s.ice)))
        json_decref(event);
    g_async_queue_unref(s.ice);
    voice_audio_destroy(audio);
    g_remove(diagnostics_path);
    g_free(diagnostics_path);
    return 0;
}
