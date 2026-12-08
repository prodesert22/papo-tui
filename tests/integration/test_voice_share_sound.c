/* The computer's sound with a shared screen, through the voice worker, against
 * an in-process WebRTC peer that plays the server. A share that asks for sound
 * offers two more lines: the screen's and, after it, an audio line, send-only,
 * whose SSRC is declared; the peer hears the test's tone on it. Stopping offers
 * both inactive and the tone stops; sharing again uses the same audio line and
 * SSRC; a share that asks for no sound leaves the audio line inactive. The
 * first argument names the server's codec: VP8 without one. */
#define GST_USE_UNSTABLE_API
#include "net/voice/audio.h"
#include "net/voice/worker.h"
#include "voice_codecs.h"
#include "voice_devices.h"
#include "voice_peer.h"
#include <gst/gst.h>
#include <gst/sdp/sdp.h>
#include <stdio.h>
#include <string.h>

static const test_voice_codec *codec_tested;
static const char *string(const json_t *event, const char *key)
{
    const char *s = json_string_value(json_object_get(event, key));
    return s ? s : "";
}
/* Decoded audio buffers that are not silence: only the tone makes them, for
 * the microphone of a test is silent and its gate is closed. */
static gint loud;
static GstPadProbeReturn hear(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    (void)data;
    GstMapInfo map;
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!buffer || !gst_buffer_map(buffer, &map, GST_MAP_READ))
        return GST_PAD_PROBE_OK;
    const gint16 *samples = (const gint16 *)map.data;
    gint peak = 0;
    for (gsize i = 0; i < map.size / sizeof(gint16); ++i)
        peak = MAX(peak, ABS((gint)samples[i]));
    gst_buffer_unmap(buffer, &map);
    /* The tone is sent at four tenths of full scale. */
    if (peak > 3000)
        g_atomic_int_inc(&loud);
    return GST_PAD_PROBE_OK;
}
/* Audio the client sends is decoded and listened to; the screen is drained. */
static void receive(GstElement *rtc, GstPad *pad, gpointer pipeline)
{
    if (GST_PAD_DIRECTION(pad) != GST_PAD_SRC)
        return;
    GstCaps *caps = gst_pad_get_current_caps(pad);
    if (!caps)
        caps = gst_pad_query_caps(pad, NULL);
    const char *media = gst_structure_get_string(gst_caps_get_structure(caps, 0), "media");
    bool audio = media && !strcmp(media, "audio");
    gst_caps_unref(caps);
    if (!audio) {
        voice_peer_drain(rtc, pad, pipeline);
        return;
    }
    GError *error = NULL;
    GstElement *branch = gst_parse_bin_from_description(
        "queue ! rtpopusdepay ! opusdec ! audioconvert ! "
        "audio/x-raw,format=S16LE,layout=interleaved ! fakesink name=heard sync=false async=false",
        true, &error);
    g_assert_no_error(error);
    gst_bin_add(GST_BIN(pipeline), branch);
    GstElement *heard = gst_bin_get_by_name(GST_BIN(branch), "heard");
    GstPad *input = gst_element_get_static_pad(heard, "sink");
    gst_pad_add_probe(input, GST_PAD_PROBE_TYPE_BUFFER, hear, NULL, NULL);
    gst_object_unref(input);
    gst_object_unref(heard);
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
static const char *const msids[] = {"papo-audio papo-audio-0", "", ""};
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
                                      msids, 3);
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
/* The two lines a share adds: the screen's, and the sound's after it. */
typedef struct {
    char mid[32], direction[16], media[8];
    unsigned ssrc;
} offered_line;
static guint lines_of(const char *text, offered_line *screen, offered_line *sound)
{
    GstSDPMessage *sdp = NULL;
    g_assert_cmpint(gst_sdp_message_new_from_text(text, &sdp), ==, GST_SDP_OK);
    guint count = gst_sdp_message_medias_len(sdp);
    for (guint n = 1; n < count && n < 3; ++n) {
        offered_line *line = n == 1 ? screen : sound;
        *line = (offered_line){0};
        const GstSDPMedia *media = gst_sdp_message_get_media(sdp, n);
        snprintf(line->media, sizeof(line->media), "%s", gst_sdp_media_get_media(media));
        for (guint i = 0; i < gst_sdp_media_attributes_len(media); ++i) {
            const GstSDPAttribute *a = gst_sdp_media_get_attribute(media, i);
            if (!strcmp(a->key, "mid"))
                snprintf(line->mid, sizeof(line->mid), "%s", a->value);
            else if (!strcmp(a->key, "ssrc") && !line->ssrc)
                line->ssrc = (unsigned)g_ascii_strtoull(a->value, NULL, 10);
            else if ((!a->value || !*a->value) &&
                     (!strcmp(a->key, "sendonly") || !strcmp(a->key, "inactive") ||
                      !strcmp(a->key, "recvonly") || !strcmp(a->key, "sendrecv")))
                snprintf(line->direction, sizeof(line->direction), "%s", a->key);
        }
    }
    gst_sdp_message_free(sdp);
    return count;
}
static bool loud_past(gint buffers, gint64 timeout)
{
    gint64 deadline = g_get_monotonic_time() + timeout;
    while (g_get_monotonic_time() < deadline && g_atomic_int_get(&loud) <= buffers)
        g_usleep(10000);
    return g_atomic_int_get(&loud) > buffers;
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
    bool devices = false, encodes = false, test_source = false, reported = false;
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

    /* Sharing with sound offers the screen's line and, after it, the sound's:
     * audio, send-only, its SSRC declared. */
    voice_share_request request = {.kind = VOICE_SHARE_TEST,
                                   .width = 320,
                                   .height = 180,
                                   .max_width = 320,
                                   .max_height = 180,
                                   .framerate = 15,
                                   .audio = true};
    offered_line screen, sound, again;
    g_assert(voice_audio_share_start(audio, &request, codec_tested->name));
    event = pump(&s, "offer", 6000000);
    g_assert_nonnull(event);
    g_assert_cmpuint(lines_of(string(event, "sdp"), &screen, &sound), ==, 3);
    json_decref(event);
    g_assert_cmpstr(screen.media, ==, "video");
    g_assert_cmpstr(screen.direction, ==, "sendonly");
    g_assert_cmpstr(sound.media, ==, "audio");
    g_assert_cmpstr(sound.direction, ==, "sendonly");
    g_assert_cmpuint(sound.ssrc, !=, 0);
    g_assert_cmpuint(sound.ssrc, !=, screen.ssrc);
    /* The tone is heard once the offer is answered. */
    g_assert(loud_past(20, 8000000));

    /* Stopping offers both lines inactive, and the tone stops. */
    g_assert(voice_audio_share_stop(audio));
    event = pump(&s, "offer", 6000000);
    g_assert_nonnull(event);
    g_assert_cmpuint(lines_of(string(event, "sdp"), &screen, &again), ==, 3);
    json_decref(event);
    g_assert_cmpstr(screen.direction, ==, "inactive");
    g_assert_cmpstr(again.direction, ==, "inactive");
    g_assert_cmpstr(again.mid, ==, sound.mid);
    g_usleep(400000); /* Negative temporal assertion: sound in flight drains. */
    gint heard = g_atomic_int_get(&loud);
    g_usleep(500000);
    g_assert_cmpint(g_atomic_int_get(&loud), ==, heard);

    /* Sharing again sends on the same audio line, with the same SSRC. */
    g_assert(voice_audio_share_start(audio, &request, codec_tested->name));
    event = pump(&s, "offer", 6000000);
    g_assert_nonnull(event);
    g_assert_cmpuint(lines_of(string(event, "sdp"), &screen, &again), ==, 3);
    json_decref(event);
    g_assert_cmpstr(again.direction, ==, "sendonly");
    g_assert_cmpstr(again.mid, ==, sound.mid);
    g_assert_cmpuint(again.ssrc, ==, sound.ssrc);
    g_assert(loud_past(heard + 20, 8000000));
    g_assert(voice_audio_share_stop(audio));
    event = pump(&s, "offer", 6000000);
    g_assert_nonnull(event);
    json_decref(event);

    /* A share that asks for no sound sends the screen alone: the audio line
     * stays as the stop left it, and nothing is heard. */
    g_usleep(400000);
    heard = g_atomic_int_get(&loud);
    request.audio = false;
    g_assert(voice_audio_share_start(audio, &request, codec_tested->name));
    event = pump(&s, "offer", 6000000);
    g_assert_nonnull(event);
    g_assert_cmpuint(lines_of(string(event, "sdp"), &screen, &again), ==, 3);
    json_decref(event);
    g_assert_cmpstr(screen.direction, ==, "sendonly");
    g_assert_cmpstr(again.direction, ==, "inactive");
    gint64 sending = g_get_monotonic_time() + 6000000;
    while (!voice_audio_share_sending(audio) && g_get_monotonic_time() < sending) {
        event = pump(&s, NULL, 20000);
        if (event)
            json_decref(event);
    }
    g_assert(voice_audio_share_sending(audio));
    g_usleep(700000);
    g_assert_cmpint(g_atomic_int_get(&loud), ==, heard);
    g_assert(voice_audio_share_stop(audio));
    event = pump(&s, "offer", 6000000);
    g_assert_nonnull(event);
    json_decref(event);
    puts("Sound line offer, tone heard, inactive stop, same line and SSRC again, and a share "
         "without sound verified.");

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
