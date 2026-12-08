/* Sharing the screen through the voice worker, against an in-process WebRTC
 * peer that plays the server. After the call connects, sharing the test source
 * offers again with one more video line, send-only, whose SSRC is declared; the
 * peer decodes what arrives. Stopping offers the same line inactive, and
 * sharing again reuses that line and SSRC, as the server keeps a line's role
 * for the connection's life. A capture that cannot open its source fails the
 * share alone. The first argument names the server's codec: VP8 without one. */
#define GST_USE_UNSTABLE_API
#include "net/voice/audio.h"
#include "net/voice/worker.h"
#include "voice_codecs.h"
#include "voice_devices.h"
#include "voice_peer.h"
#include <gst/gst.h>
#include <gst/rtp/gstrtpbuffer.h>
#include <gst/sdp/sdp.h>
#include <gst/video/video.h>
#include <gst/webrtc/webrtc.h>
#include <stdio.h>
#include <string.h>

static const test_voice_codec *codec_tested;
static gint decoded;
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
static gint keyframes;
static gint64 keyframe_last = -1; /* The RTP timestamp of the last one counted. */
/* Counts the keyframes that arrive. */
static GstPadProbeReturn keyframe_starts(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    (void)data;
    GstRTPBuffer rtp = GST_RTP_BUFFER_INIT;
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buffer || !gst_rtp_buffer_map(buffer, GST_MAP_READ, &rtp))
        return GST_PAD_PROBE_OK;
    if (test_voice_keyframe_new(codec_tested, gst_rtp_buffer_get_payload(&rtp),
                                gst_rtp_buffer_get_payload_len(&rtp),
                                gst_rtp_buffer_get_timestamp(&rtp), &keyframe_last))
        g_atomic_int_inc(&keyframes);
    gst_rtp_buffer_unmap(&rtp);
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
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, keyframe_starts, NULL, NULL);
    GstPad *sink = gst_element_get_static_pad(branch, "sink");
    g_assert_cmpint(gst_pad_link(pad, sink), ==, GST_PAD_LINK_OK);
    gst_object_unref(sink);
    g_assert(gst_element_sync_state_with_parent(branch));
}
typedef struct {
    voice_audio *audio;
    GstElement *peer, *rtc;
    GAsyncQueue *ice;
    json_t *early;
    bool connected, answered_once;
    bool hold; /* The next offer is returned without its answer. */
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
            if (!strcmp(type, "share_error") && wanted && !strcmp(wanted, "share_error"))
                found = json_incref(event);
            else if (!strcmp(type, "offer")) {
                if (s->hold)
                    s->hold = false;
                else
                    voice_peer_answer(s->peer, s->rtc, s->audio, string(event, "sdp"), NULL, 0,
                                      msids, 2);
                if (wanted && !strcmp(wanted, "offer"))
                    found = json_pack("{s:s}", "sdp", string(event, "sdp"));
                s->answered_once = true;
            } else if (!strcmp(type, "candidate"))
                json_array_append(s->early, event);
            else if (!strcmp(type, "connection") &&
                     json_integer_value(json_object_get(event, "state")) ==
                         GST_WEBRTC_PEER_CONNECTION_STATE_CONNECTED) {
                s->connected = true;
                if (wanted && !strcmp(wanted, "connected"))
                    found = json_pack("{s:b}", "connected", true);
            } else if (wanted && !strcmp(type, wanted))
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
static bool decoded_past(gint frames, gint64 timeout)
{
    gint64 deadline = g_get_monotonic_time() + timeout;
    while (g_get_monotonic_time() < deadline && g_atomic_int_get(&decoded) <= frames)
        g_usleep(10000);
    return g_atomic_int_get(&decoded) > frames;
}
int main(int argc, char **argv)
{
    codec_tested = test_voice_codec_of(argc, argv);
    test_voice_devices_register();
    voice_audio *audio = voice_audio_create();
    g_assert_nonnull(audio);
    audio_config config;
    audio_config_default(&config);
    g_assert(voice_audio_devices(audio));
    bool devices = false, encodes = false, test_source = false, x11 = false, gdi = false,
         avf = false, reported = false;
    gint64 deadline = g_get_monotonic_time() + 8000000;
    while ((!devices || !reported) && g_get_monotonic_time() < deadline) {
        json_t *event = voice_audio_pop(audio);
        if (!event) {
            g_usleep(1000);
            continue;
        }
        if (!strcmp(string(event, "type"), "share_support")) {
            encodes = json_is_true(json_object_get(event, codec_tested->support));
            test_source = json_is_true(json_object_get(event, "test"));
            x11 = json_is_true(json_object_get(event, "x11"));
            gdi = json_is_true(json_object_get(event, "windows"));
            avf = json_is_true(json_object_get(event, "macos"));
            reported = true;
        } else if (!strcmp(string(event, "type"), "devices")) {
            test_voice_devices_select(&config, json_object_get(event, "devices"));
            devices = true;
        }
        json_decref(event);
    }
    g_assert(devices && reported);
    if (!encodes || !test_source) {
        printf("%s encoding or the test source is unavailable in this GStreamer: skipped.\n",
               codec_tested->name);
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

    /* Sharing offers one more line: video, send-only, in the server's codec,
     * its SSRC declared. */
    voice_share_request request = {.kind = VOICE_SHARE_TEST,
                                   .width = 320,
                                   .height = 180,
                                   .max_width = 320,
                                   .max_height = 180,
                                   .framerate = 15};
    g_assert(!voice_audio_share_sending(audio));
    s.hold = true;
    g_assert(voice_audio_share_start(audio, &request, codec_tested->name));
    event = pump(&s, "offer", 6000000);
    g_assert_nonnull(event);
    screen_line first = screen_of(string(event, "sdp"));
    g_assert_cmpuint(first.lines, ==, 2);
    g_assert_cmpstr(first.direction, ==, "sendonly");
    g_assert(first.codec);
    g_assert_cmpuint(first.ssrc, !=, 0);
    /* Until the server answers that offer nothing of the screen is sent: a
     * stream the server has not been told of would be bound to no share.
     * Negative temporal assertion: the capture runs, as its preview shows. */
    voice_frame *early = NULL;
    gint64 deadline_early = g_get_monotonic_time() + 4000000;
    while (!early && g_get_monotonic_time() < deadline_early) {
        g_usleep(20000);
        early = voice_audio_take_preview(audio);
    }
    g_assert_nonnull(early);
    voice_frame_free(early);
    g_assert(!voice_audio_share_sending(audio));
    voice_peer_answer(s.peer, s.rtc, s.audio, string(event, "sdp"), NULL, 0, msids, 2);
    s.answered_once = true;
    json_decref(event);
    gint64 sending = g_get_monotonic_time() + 4000000;
    while (!voice_audio_share_sending(audio) && g_get_monotonic_time() < sending)
        json_decref(pump(&s, "none", 20000));
    g_assert(voice_audio_share_sending(audio));
    g_assert(decoded_past(5, 6000000));
    /* Viewers and the server ask for keyframes freely, and each is a whole
     * picture. Requests reach the encoder's branch as they do from the RTP
     * session: up from the connection's pad for the line. Two a tenth of a
     * second apart bring one keyframe at once and one when half a second has
     * passed: the second is put off, not lost, for a server asks again when
     * the first keyframe came too early for the viewer it was for. */
    g_usleep(600000);
    gint before = g_atomic_int_get(&keyframes);
    gst_pad_push_event(audio->share_sink,
                       gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 1));
    g_usleep(100000);
    gst_pad_push_event(audio->share_sink,
                       gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 2));
    g_usleep(250000);
    g_assert_cmpint(g_atomic_int_get(&keyframes) - before, ==, 1);
    g_usleep(650000);
    g_assert_cmpint(g_atomic_int_get(&keyframes) - before, ==, 2);
    /* Forty in two seconds, a flood, bring one each half second: answered one
     * by one they would crowd everything else out. */
    before = g_atomic_int_get(&keyframes);
    gint64 flood = g_get_monotonic_time();
    for (guint i = 0; i < 40; ++i) {
        gst_pad_push_event(audio->share_sink, gst_video_event_new_upstream_force_key_unit(
                                                  GST_CLOCK_TIME_NONE, TRUE, 3 + i));
        g_usleep(50000);
    }
    g_usleep(700000);
    gint answered = g_atomic_int_get(&keyframes) - before;
    /* One for each half second the flood took here, which is 2.7 s where a
     * sleep lasts what it is asked to and more on a busy machine, and the one
     * that was due as it began. */
    gint64 lasted = g_get_monotonic_time() - flood;
    g_assert_cmpint(answered, >=, 4);
    g_assert_cmpint(answered, <=, (gint)(lasted / 500000) + 1);
    /* A preview a second, at the preview's width and the frames' shape. */
    voice_frame *shown = NULL;
    deadline = g_get_monotonic_time() + 4000000;
    while (!shown && g_get_monotonic_time() < deadline) {
        g_usleep(20000);
        shown = voice_audio_take_preview(audio);
    }
    g_assert_nonnull(shown);
    g_assert_cmpint(shown->width, ==, 320);
    g_assert_cmpint(shown->height, ==, 180);
    voice_frame_free(shown);

    /* Stopping offers the same line inactive; nothing more arrives. */
    g_assert(voice_audio_share_stop(audio));
    event = pump(&s, "offer", 6000000);
    g_assert_nonnull(event);
    g_assert(!voice_audio_share_sending(audio));
    screen_line stopped = screen_of(string(event, "sdp"));
    json_decref(event);
    g_assert_cmpuint(stopped.lines, ==, 2);
    g_assert_cmpstr(stopped.mid, ==, first.mid);
    g_assert_cmpstr(stopped.direction, ==, "inactive");
    g_usleep(400000); /* Negative temporal assertion: in-flight frames drain. */
    gint frames = g_atomic_int_get(&decoded);
    g_usleep(500000);
    g_assert_cmpint(g_atomic_int_get(&decoded), ==, frames);
    g_assert_null(voice_audio_take_preview(audio));

    /* Sharing again reuses the line and its SSRC, at another size. */
    request.width = 640;
    request.height = 360;
    request.max_width = 640;
    request.max_height = 360;
    g_assert(voice_audio_share_start(audio, &request, codec_tested->name));
    event = pump(&s, "offer", 6000000);
    g_assert_nonnull(event);
    screen_line again = screen_of(string(event, "sdp"));
    json_decref(event);
    g_assert_cmpuint(again.lines, ==, 2);
    g_assert_cmpstr(again.mid, ==, first.mid);
    g_assert_cmpstr(again.direction, ==, "sendonly");
    g_assert_cmpuint(again.ssrc, ==, first.ssrc);
    g_assert(decoded_past(frames + 5, 6000000));
    g_assert(voice_audio_share_stop(audio));
    event = pump(&s, "offer", 6000000);
    g_assert_nonnull(event);
    json_decref(event);

    /* The same screen at the same size keeps its encoder, whose stream is
     * declared already: its offer is made at once and still says it sends. */
    frames = g_atomic_int_get(&decoded);
    g_assert(voice_audio_share_start(audio, &request, codec_tested->name));
    event = pump(&s, "offer", 6000000);
    g_assert_nonnull(event);
    screen_line kept = screen_of(string(event, "sdp"));
    json_decref(event);
    g_assert_cmpuint(kept.lines, ==, 2);
    g_assert_cmpstr(kept.mid, ==, first.mid);
    g_assert_cmpstr(kept.direction, ==, "sendonly");
    g_assert_cmpuint(kept.ssrc, ==, first.ssrc);
    g_assert(decoded_past(frames + 5, 6000000));
    g_assert(voice_audio_share_stop(audio));
    event = pump(&s, "offer", 6000000);
    g_assert_nonnull(event);
    json_decref(event);

    /* A display that cannot open fails the share; the call goes on. */
    if (x11) {
        voice_share_request broken = {
            .kind = VOICE_SHARE_X11, .max_width = 640, .max_height = 360, .framerate = 5};
        snprintf(broken.display, sizeof(broken.display), ":%d", 87);
        g_assert(voice_audio_share_start(audio, &broken, codec_tested->name));
        event = pump(&s, "share_error", 6000000);
        g_assert_nonnull(event);
        json_decref(event);
        GstWebRTCPeerConnectionState state = GST_WEBRTC_PEER_CONNECTION_STATE_NEW;
        g_object_get(s.rtc, "connection-state", &state, NULL);
        g_assert_cmpint(state, ==, GST_WEBRTC_PEER_CONNECTION_STATE_CONNECTED);
    }
    /* Windows and macOS: the first monitor is captured where the session has a
     * desktop and may record it; a session without one fails the share alone. */
    if (gdi || avf) {
        voice_share_request desktop = {.kind = gdi ? VOICE_SHARE_WINDOWS : VOICE_SHARE_MACOS,
                                       .cursor = true,
                                       .max_width = 640,
                                       .max_height = 360,
                                       .framerate = 5};
        g_assert(voice_audio_share_start(audio, &desktop, codec_tested->name));
        voice_frame *captured = NULL;
        bool refused = false;
        deadline = g_get_monotonic_time() + 10000000;
        while (!captured && !refused && g_get_monotonic_time() < deadline) {
            event = pump(&s, "share_error", 200000);
            refused = event != NULL;
            if (event)
                json_decref(event);
            captured = voice_audio_take_preview(audio);
        }
        g_assert(captured || refused);
        if (captured) {
            g_assert_cmpint(captured->width, ==, 320);
            g_assert_cmpint(captured->height, >, 0);
            voice_frame_free(captured);
            g_assert(voice_audio_share_stop(audio));
            event = pump(&s, "offer", 6000000);
            g_assert_nonnull(event);
            json_decref(event);
        }
        puts(captured ? "The desktop's first monitor was captured."
                      : "This session has no desktop to capture: the share failed alone.");
    }
    puts(x11 ? "Screen line offer, sending, preview, inactive stop, same line and SSRC again "
               "and capture failure verified."
             : "Screen line offer, sending, preview, inactive stop and same line and SSRC again "
               "verified; X11 capture failure skipped.");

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
    return 0;
}
