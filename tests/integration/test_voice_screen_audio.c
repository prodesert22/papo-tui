/* A shared screen's audio through the voice worker, against an in-process
 * WebRTC peer that plays the server: the client's offer carries a
 * receive-only screen-audio line, the peer names it papo-screen-audio as the
 * server does and sends a tone on it only while a valve is open, as the server
 * forwards it only while subscribed. The tone reaches the call output, and the
 * screen-audio mute silences it without touching the call's own audio. */
#define GST_USE_UNSTABLE_API
#include "net/voice/audio.h"
#include "voice_devices.h"
#include "voice_peer.h"
#include <gst/gst.h>
#include <gst/webrtc/webrtc.h>
#include <stdio.h>
#include <string.h>

static const char *string(const json_t *event, const char *key)
{
    const char *s = json_string_value(json_object_get(event, key));
    return s ? s : "";
}
/* Waits until the call output has played more than count audible buffers. */
static bool audible_past(gint count, gint64 timeout)
{
    gint64 deadline = g_get_monotonic_time() + timeout;
    while (g_get_monotonic_time() < deadline && test_voice_audible_buffers() <= count)
        g_usleep(10000);
    return test_voice_audible_buffers() > count;
}
int main(void)
{
    test_voice_devices_register();
    voice_audio *audio = voice_audio_create();
    g_assert_nonnull(audio);
    audio_config config;
    audio_config_default(&config);
    g_assert(voice_audio_devices(audio));
    bool devices = false;
    gint64 deadline = g_get_monotonic_time() + 8000000;
    while (!devices && g_get_monotonic_time() < deadline) {
        json_t *event = voice_audio_pop(audio);
        if (!event) {
            g_usleep(1000);
            continue;
        }
        if (!strcmp(string(event, "type"), "devices")) {
            test_voice_devices_select(&config, json_object_get(event, "devices"));
            devices = true;
        }
        json_decref(event);
    }
    g_assert(devices);

    GError *error = NULL;
    GstElement *peer = gst_parse_launch(
        "webrtcbin name=rtc bundle-policy=max-bundle "
        "audiotestsrc is-live=true freq=700 volume=0.3 ! audioconvert ! audioresample ! "
        "audio/x-raw,rate=48000,channels=1 ! opusenc ! rtpopuspay pt=111 ssrc=3003 ! "
        "valve drop=true name=tone-valve ! capsfilter name=tone-out "
        "caps=application/x-rtp,media=audio,encoding-name=OPUS,payload=111,clock-rate=48000,"
        "encoding-params=(string)2",
        &error);
    g_assert_no_error(error);
    GstElement *rtc = gst_bin_get_by_name(GST_BIN(peer), "rtc");
    GAsyncQueue *ice = g_async_queue_new();
    g_signal_connect(rtc, "on-ice-candidate", G_CALLBACK(voice_peer_ice), ice);
    g_signal_connect(rtc, "pad-added", G_CALLBACK(voice_peer_drain), peer);
    g_assert_cmpint(gst_element_set_state(peer, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);

    json_t *empty = json_array();
    voice_offer_layout layout = {.microphones = 1, .screen_audio = 1, .video = 0};
    g_assert(voice_audio_start(audio, 2, &config, &layout, empty, false));
    json_decref(empty);
    /* The call's own audio stays on; only the shared screen's is muted below. */
    g_assert(voice_audio_output(audio, true));
    voice_audio_transmit(audio, false);
    bool connected = false, offered = false;
    json_int_t slots = -1;
    json_t *early = json_array();
    deadline = g_get_monotonic_time() + 12000000;
    while (g_get_monotonic_time() < deadline && (!connected || slots < 0)) {
        json_t *event;
        while ((event = voice_audio_pop(audio))) {
            const char *type = string(event, "type");
            g_assert_cmpstr(type, !=, "audio_error");
            if (json_integer_value(json_object_get(event, "epoch")) != 2)
                ;
            else if (!strcmp(type, "offer")) {
                /* Line 0 is the microphone; line 1, receive-only, the screen's audio. */
                const char *sdp = string(event, "sdp");
                g_assert_nonnull(strstr(sdp, "a=recvonly"));
                static const voice_peer_sender senders[] = {{"tone-out", 1, 3003}};
                static const char *const msids[] = {"papo-audio papo-audio-0",
                                                    "papo-screen-audio papo-screen-audio-0"};
                voice_peer_answer(peer, rtc, audio, sdp, senders, 1, msids, 2);
                offered = true;
            } else if (!strcmp(type, "candidate"))
                json_array_append(early, event);
            else if (!strcmp(type, "layout"))
                slots = json_integer_value(json_object_get(event, "screen_audio_slots"));
            else if (!strcmp(type, "connection") &&
                     json_integer_value(json_object_get(event, "state")) ==
                         GST_WEBRTC_PEER_CONNECTION_STATE_CONNECTED)
                connected = true;
            json_decref(event);
        }
        if (offered) {
            for (size_t i = 0; i < json_array_size(early); ++i) {
                event = json_array_get(early, i);
                g_signal_emit_by_name(rtc, "add-ice-candidate",
                                      (guint)json_integer_value(json_object_get(event, "line")),
                                      string(event, "candidate"));
            }
            json_array_clear(early);
            while ((event = g_async_queue_try_pop(ice))) {
                g_assert(voice_audio_candidate(
                    audio, (unsigned)json_integer_value(json_object_get(event, "line")),
                    string(event, "candidate")));
                json_decref(event);
            }
        }
        g_usleep(1000);
    }
    g_assert(connected);
    g_assert_cmpint(slots, ==, 1);

    /* Nothing is forwarded yet: the output stays silent. */
    g_usleep(300000); /* Negative temporal assertion: no tone before the valve opens. */
    gint before = test_voice_audible_buffers();
    g_usleep(300000);
    g_assert_cmpint(test_voice_audible_buffers(), ==, before);

    /* Subscribed: the screen's tone plays in the call output. */
    GstElement *valve = gst_bin_get_by_name(GST_BIN(peer), "tone-valve");
    g_object_set(valve, "drop", FALSE, NULL);
    g_assert(audible_past(before + 10, 6000000));

    /* The screen-audio mute silences it. */
    g_assert(voice_audio_screen_mute(audio, true));
    g_usleep(300000); /* Negative temporal assertion: in-flight buffers drain. */
    gint muted = test_voice_audible_buffers();
    g_usleep(400000);
    g_assert_cmpint(test_voice_audible_buffers(), ==, muted);

    /* Unmuted, it plays again. */
    g_assert(voice_audio_screen_mute(audio, false));
    g_assert(audible_past(muted + 10, 4000000));
    /* The call output switch silences it too. */
    g_assert(voice_audio_output(audio, false));
    g_usleep(300000);
    gint silent = test_voice_audible_buffers();
    g_usleep(400000);
    g_assert_cmpint(test_voice_audible_buffers(), ==, silent);
    puts("Screen audio line, forwarding, screen-audio mute and call output mute verified.");

    voice_audio_stop(audio);
    gst_element_set_state(peer, GST_STATE_NULL);
    gst_object_unref(valve);
    g_signal_handlers_disconnect_by_data(rtc, ice);
    gst_object_unref(rtc);
    gst_object_unref(peer);
    json_decref(early);
    json_t *event;
    while ((event = g_async_queue_try_pop(ice)))
        json_decref(event);
    g_async_queue_unref(ice);
    voice_audio_destroy(audio);
    return 0;
}
