/* Receiving shared screens through the voice worker, against an in-process
 * WebRTC peer that plays the server: it answers the client's offer with the
 * stream names the Papo server uses and forwards video only while a valve is
 * open, as the server forwards a slot only while it is subscribed. Changing a
 * slot's occupant keeps the SSRC and the sequence numbers and moves the RTP
 * timestamps, as the server's slot reuse does. A server that reports its
 * routes (papo-backend#57) also stamps each packet with its slot's route as
 * the only CSRC; the last part plays one. The first argument names the
 * server's codec: VP8 without one. */
#define GST_USE_UNSTABLE_API
#include "net/voice/audio.h"
#include "net/voice/worker.h"
#include "voice_codecs.h"
#include "voice_devices.h"
#include "voice_peer.h"
#include <gst/gst.h>
#include <gst/rtp/gstrtpbuffer.h>
#include <gst/video/video.h>
#include <gst/webrtc/webrtc.h>
#include <stdio.h>
#include <string.h>

static const test_voice_codec *codec_tested;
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
/* What the server does to the red sender's packets on their way to a slot:
 * while nobody is subscribed none goes; a new subscription starts at a
 * keyframe; and the slot's sequence numbers run on across the silence. */
enum { RED_FORWARDING, RED_UNSUBSCRIBED, RED_AWAITS_KEYFRAME };
static gint red_state, red_keyframes;
static guint16 red_sequence;
static gint64 red_keyframe = -1; /* The RTP timestamp of the last one counted. */
static bool red_started;
static gint red_route; /* The CSRC the red sender's packets carry; 0 for none. */
/* buffer again with route as its only CSRC, as the server forwards a slot's
 * packets once it reports routes. Takes buffer. */
static GstBuffer *stamped(GstBuffer *buffer, guint32 route)
{
    GstRTPBuffer from = GST_RTP_BUFFER_INIT, to = GST_RTP_BUFFER_INIT;
    if (!gst_rtp_buffer_map(buffer, GST_MAP_READ, &from))
        return buffer;
    guint size = gst_rtp_buffer_get_payload_len(&from);
    GstBuffer *copy = gst_rtp_buffer_new_allocate(size, 0, 1);
    g_assert(gst_rtp_buffer_map(copy, GST_MAP_WRITE, &to));
    gst_rtp_buffer_set_marker(&to, gst_rtp_buffer_get_marker(&from));
    gst_rtp_buffer_set_payload_type(&to, gst_rtp_buffer_get_payload_type(&from));
    gst_rtp_buffer_set_seq(&to, gst_rtp_buffer_get_seq(&from));
    gst_rtp_buffer_set_timestamp(&to, gst_rtp_buffer_get_timestamp(&from));
    gst_rtp_buffer_set_ssrc(&to, gst_rtp_buffer_get_ssrc(&from));
    gst_rtp_buffer_set_csrc(&to, 0, route);
    memcpy(gst_rtp_buffer_get_payload(&to), gst_rtp_buffer_get_payload(&from), size);
    gst_rtp_buffer_unmap(&to);
    gst_rtp_buffer_unmap(&from);
    gst_buffer_copy_into(copy, buffer, GST_BUFFER_COPY_FLAGS | GST_BUFFER_COPY_TIMESTAMPS, 0, -1);
    gst_buffer_unref(buffer);
    return copy;
}
static gboolean relay_one(GstBuffer **buffer, guint index, gpointer data)
{
    (void)index;
    (void)data;
    *buffer = gst_buffer_make_writable(*buffer);
    GstRTPBuffer rtp = GST_RTP_BUFFER_INIT;
    if (!gst_rtp_buffer_map(*buffer, GST_MAP_READWRITE, &rtp))
        return TRUE;
    const guint8 *p = gst_rtp_buffer_get_payload(&rtp);
    guint size = gst_rtp_buffer_get_payload_len(&rtp);
    bool key = test_voice_keyframe_start(codec_tested, p, size);
    gint state = g_atomic_int_get(&red_state);
    if (state == RED_AWAITS_KEYFRAME && key)
        g_atomic_int_set(&red_state, state = RED_FORWARDING);
    bool forwarded = state == RED_FORWARDING;
    if (forwarded) {
        if (!red_started)
            red_sequence = gst_rtp_buffer_get_seq(&rtp);
        red_started = true;
        gst_rtp_buffer_set_seq(&rtp, red_sequence++);
        if (test_voice_keyframe_new(codec_tested, p, size, gst_rtp_buffer_get_timestamp(&rtp),
                                    &red_keyframe))
            g_atomic_int_inc(&red_keyframes);
    }
    gst_rtp_buffer_unmap(&rtp);
    guint32 route = (guint32)g_atomic_int_get(&red_route);
    if (!forwarded) {
        gst_buffer_unref(*buffer);
        *buffer = NULL; /* Removes it from the list. */
    } else if (route)
        *buffer = stamped(*buffer, route);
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
        return gst_buffer_list_length(list) ? GST_PAD_PROBE_OK : GST_PAD_PROBE_DROP;
    }
    GstBuffer *buffer = gst_buffer_ref(GST_PAD_PROBE_INFO_BUFFER(info));
    relay_one(&buffer, 0, NULL);
    if (!buffer)
        return GST_PAD_PROBE_DROP;
    gst_buffer_unref(GST_PAD_PROBE_INFO_BUFFER(info));
    GST_PAD_PROBE_INFO_DATA(info) = buffer;
    return GST_PAD_PROBE_OK;
}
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
/* The next frame of slot newer than seen, or NULL after the timeout. */
static voice_frame *next_frame(voice_audio *audio, unsigned slot, uint64_t *seen, gint64 timeout)
{
    gint64 deadline = g_get_monotonic_time() + timeout;
    while (g_get_monotonic_time() < deadline) {
        uint64_t revision = voice_audio_frame_revision(audio, slot);
        if (revision != *seen) {
            voice_frame *frame = voice_audio_take_frame(audio, slot);
            if (frame) {
                *seen = revision;
                return frame;
            }
        }
        g_usleep(2000);
    }
    return NULL;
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
    bool decodes = false, reported = false, devices = false;
    gint64 deadline = g_get_monotonic_time() + 8000000;
    while ((!devices || !reported) && g_get_monotonic_time() < deadline) {
        json_t *event = voice_audio_pop(audio);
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
    /* The server's side of the test needs the codec's encoder as well. */
    if (!decodes || error) {
        g_clear_error(&error);
        printf("%s is not decoded or not encoded by this GStreamer: skipped.\n",
               codec_tested->name);
        if (sender)
            gst_object_unref(sender);
        g_free(red);
        g_free(blue);
        voice_audio_destroy(audio);
        return 77;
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
    GstElement *peer = gst_parse_launch(description, &error);
    g_assert_no_error(error);
    g_free(description);
    g_free(red);
    g_free(blue);
    GstElement *rtc = gst_bin_get_by_name(GST_BIN(peer), "rtc");
    GstElement *pay = gst_bin_get_by_name(GST_BIN(peer), "red-pay");
    GstPad *pay_src = gst_element_get_static_pad(pay, "src");
    gst_pad_add_probe(pay_src, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST, retime,
                      NULL, NULL);
    gst_object_unref(pay_src);
    gst_object_unref(pay);
    GstElement *red_valve = gst_bin_get_by_name(GST_BIN(peer), "red-valve");
    GstPad *red_sent = gst_element_get_static_pad(red_valve, "src");
    gst_pad_add_probe(red_sent, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST, relay,
                      NULL, NULL);
    gst_object_unref(red_sent);
    gst_object_unref(red_valve);
    GAsyncQueue *ice = g_async_queue_new();
    g_signal_connect(rtc, "on-ice-candidate", G_CALLBACK(voice_peer_ice), ice);
    g_signal_connect(rtc, "pad-added", G_CALLBACK(voice_peer_drain), peer);
    g_assert_cmpint(gst_element_set_state(peer, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);

    json_t *empty = json_array();
    voice_offer_layout layout = {.microphones = 1, .screen_audio = 0, .video = 2};
    g_assert(voice_audio_start(audio, 2, &config, &layout, empty, false));
    json_decref(empty);
    bool connected = false, offered = false;
    const char *codec = NULL;
    char answered[16] = "";
    json_int_t slots = -1;
    json_t *early = json_array();
    deadline = g_get_monotonic_time() + 12000000;
    while (g_get_monotonic_time() < deadline && (!connected || slots < 0)) {
        json_t *event;
        while ((event = voice_audio_pop(audio))) {
            const char *type = string(event, "type");
            g_assert_cmpstr(type, !=, "audio_error");
            g_assert_cmpstr(type, !=, "video_error");
            if (json_integer_value(json_object_get(event, "epoch")) != 2)
                ;
            else if (!strcmp(type, "offer")) {
                const char *sdp = string(event, "sdp");
                /* Two receive-only video lines that offer every codec. */
                g_assert_nonnull(strstr(sdp, "VP8/90000"));
                g_assert_nonnull(strstr(sdp, "VP9/90000"));
                g_assert_nonnull(strstr(sdp, "H264/90000"));
                /* The server estimates a viewer's bandwidth from its reports
                 * on transport-wide numbers, which need the extension. */
                g_assert_nonnull(strstr(sdp, "transport-wide-cc-extensions-01"));
                /* Video lines 1 and 2 follow the microphone. */
                static const voice_peer_sender senders[] = {{"red-out", 1, 1001},
                                                            {"blue-out", 2, 2002}};
                voice_peer_answer(peer, rtc, audio, sdp, senders, 2, NULL, 0);
                offered = true;
            } else if (!strcmp(type, "candidate"))
                json_array_append(early, event);
            else if (!strcmp(type, "layout")) {
                codec = string(event, "video_codec");
                snprintf(answered, sizeof(answered), "%s", codec);
                slots = json_integer_value(json_object_get(event, "video_slots"));
            } else if (!strcmp(type, "connection") &&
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
    g_assert_cmpstr(answered, ==, codec_tested->name);
    g_assert_cmpint(slots, ==, 2);

    /* Watching: the slot's frames come at the default thumbnail size. */
    uint64_t seen[2] = {0, 0};
    g_assert(voice_audio_watch(audio, 1, "red"));
    g_usleep(50000);
    forward(peer, "red-valve", true);
    keyframe(peer, "red-enc");
    voice_frame *frame = next_frame(audio, 0, &seen[0], 6000000);
    g_assert_nonnull(frame);
    g_assert_cmpint(frame->width, ==, 320);
    g_assert_cmpint(frame->height, ==, 180);
    g_assert_cmpuint(frame->generation, ==, 1);
    g_assert_cmpint(colour(frame), ==, 'r');
    voice_frame_free(frame);
    g_assert_cmpuint(voice_audio_frame_revision(audio, 1), ==, 0);

    /* The application chooses the size frames are scaled to. */
    g_assert(voice_audio_frame_size(audio, 0, 160, 90));
    frame = NULL;
    deadline = g_get_monotonic_time() + 4000000;
    while (g_get_monotonic_time() < deadline && (!frame || frame->width != 160)) {
        voice_frame_free(frame);
        frame = next_frame(audio, 0, &seen[0], 1000000);
    }
    g_assert_nonnull(frame);
    g_assert_cmpint(frame->width, ==, 160);
    g_assert_cmpint(frame->height, ==, 90);
    voice_frame_free(frame);

    /* The same publisher subscribed again, as a thumbnail followed by the
     * live screen: its stream goes on from its own timestamps and, as the
     * server sends it, from the slot's next sequence number, starting at a
     * keyframe. That keyframe is shown: its first packet is not taken for one
     * given up as lost while nothing came. */
    g_atomic_int_set(&red_state, RED_UNSUBSCRIBED);
    g_usleep(1500000); /* Longer than a jitter buffer waits for a packet. */
    g_assert(voice_audio_watch(audio, 2, "red"));
    g_usleep(50000);
    gint keyframes_sent = g_atomic_int_get(&red_keyframes);
    g_atomic_int_set(&red_state, RED_AWAITS_KEYFRAME);
    keyframe(peer, "red-enc");
    frame = NULL;
    deadline = g_get_monotonic_time() + 6000000;
    while (g_get_monotonic_time() < deadline && (!frame || frame->generation != 2)) {
        voice_frame_free(frame);
        frame = next_frame(audio, 0, &seen[0], 1000000);
    }
    g_assert_nonnull(frame);
    g_assert_cmpuint(frame->generation, ==, 2);
    g_assert_cmpint(colour(frame), ==, 'r');
    voice_frame_free(frame);
    g_assert_cmpint(g_atomic_int_get(&red_keyframes) - keyframes_sent, ==, 1);

    /* A subscription to someone else that the server refuses brings nothing:
     * the line keeps its occupant, who is shown again when asked for. */
    forward(peer, "red-valve", false);
    g_usleep(300000);
    g_assert(voice_audio_watch(audio, 3, "refused"));
    g_usleep(100000);
    g_assert(voice_audio_watch(audio, 4, "red"));
    g_usleep(50000);
    forward(peer, "red-valve", true);
    keyframe(peer, "red-enc");
    frame = NULL;
    deadline = g_get_monotonic_time() + 6000000;
    while (g_get_monotonic_time() < deadline && (!frame || frame->generation != 4)) {
        voice_frame_free(frame);
        frame = next_frame(audio, 0, &seen[0], 1000000);
    }
    g_assert_nonnull(frame);
    g_assert_cmpuint(frame->generation, ==, 4);
    g_assert_cmpint(colour(frame), ==, 'r');
    voice_frame_free(frame);

    /* A new occupant is expected: the previous one's packets, which continue
     * its timestamps, never reach the frames. */
    g_assert(voice_audio_watch(audio, 5, "other"));
    g_usleep(100000);
    voice_frame_free(voice_audio_take_frame(audio, 0));
    seen[0] = voice_audio_frame_revision(audio, 0);
    g_usleep(700000); /* Negative temporal assertion: about ten frames of the old occupant. */
    g_assert_cmpuint(voice_audio_frame_revision(audio, 0), ==, seen[0]);
    /* Another publisher takes the slot: same SSRC and sequence, other clock.
     * Its packets are all new: the old picture has left the encoder first. */
    pattern(peer, "red", 6 /* blue */);
    g_usleep(400000);
    g_atomic_int_set(&occupant_offset, 0x40000000);
    keyframe(peer, "red-enc");
    frame = next_frame(audio, 0, &seen[0], 6000000);
    g_assert_nonnull(frame);
    g_assert_cmpuint(frame->generation, ==, 5);
    g_assert_cmpint(colour(frame), ==, 'b');
    voice_frame_free(frame);

    /* The second line is the server's second slot. It was silent since the
     * call began: as in a call a few seconds old, its source has timed out
     * before its first picture, which is what the RTP session reports here. */
    GstElement *session = gst_bin_get_by_name(GST_BIN(audio->rtc), "rtpbin");
    g_assert_nonnull(session);
    g_signal_emit_by_name(session, "on-sender-timeout", 0U, 2002U);
    g_signal_emit_by_name(session, "on-timeout", 0U, 2002U);
    gst_object_unref(session);
    forward(peer, "red-valve", false);
    forward(peer, "blue-valve", true);
    keyframe(peer, "blue-enc");
    frame = next_frame(audio, 1, &seen[1], 6000000);
    g_assert_nonnull(frame);
    g_assert_cmpuint(frame->slot, ==, 1);
    g_assert_cmpint(colour(frame), ==, 'b');
    voice_frame_free(frame);

    /* The server reports its routes from here on (papo-backend#57): each slot
     * lets through only its route's packets, and a slot without one nothing,
     * not even the second line's unstamped packets. */
    g_atomic_int_set(&red_route, 0x1001);
    pattern(peer, "red", 4 /* red */);
    g_assert(voice_audio_watch(audio, 6, "red"));
    const uint32_t first[VOICE_VIDEO_SLOTS] = {0x1001, 0};
    g_assert(voice_audio_routes(audio, first));
    g_usleep(400000); /* What the second line had on its way is decoded. */
    voice_frame_free(voice_audio_take_frame(audio, 1));
    seen[1] = voice_audio_frame_revision(audio, 1);
    forward(peer, "red-valve", true);
    keyframe(peer, "red-enc");
    frame = NULL;
    deadline = g_get_monotonic_time() + 6000000;
    while (g_get_monotonic_time() < deadline && (!frame || frame->generation != 6)) {
        voice_frame_free(frame);
        frame = next_frame(audio, 0, &seen[0], 1000000);
    }
    g_assert_nonnull(frame);
    g_assert_cmpuint(frame->generation, ==, 6);
    g_assert_cmpint(colour(frame), ==, 'r');
    voice_frame_free(frame);
    g_assert_cmpuint(voice_audio_frame_revision(audio, 1), ==, seen[1]);

    /* The next assignment's packets, its first keyframe among them, come
     * before its route is reported: none reaches the frames, and once the
     * route is known the slot asks for the keyframe it missed. */
    pattern(peer, "red", 6 /* blue */);
    g_atomic_int_set(&red_route, 0x2002);
    keyframe(peer, "red-enc");
    g_usleep(400000); /* The last packets of 0x1001 are decoded. */
    voice_frame_free(voice_audio_take_frame(audio, 0));
    seen[0] = voice_audio_frame_revision(audio, 0);
    g_usleep(700000); /* Negative temporal assertion: about ten frames of 0x2002. */
    g_assert_cmpuint(voice_audio_frame_revision(audio, 0), ==, seen[0]);
    gint keyframes_before = g_atomic_int_get(&red_keyframes);
    g_assert(voice_audio_watch(audio, 7, "other"));
    const uint32_t second[VOICE_VIDEO_SLOTS] = {0x2002, 0};
    g_assert(voice_audio_routes(audio, second));
    frame = next_frame(audio, 0, &seen[0], 6000000); /* The test asks for no keyframe. */
    g_assert_nonnull(frame);
    g_assert_cmpuint(frame->generation, ==, 7);
    g_assert_cmpint(colour(frame), ==, 'b');
    voice_frame_free(frame);
    g_assert_cmpint(g_atomic_int_get(&red_keyframes), >, keyframes_before);

    /* Late packets of the previous assignment go on from the same SSRC,
     * sequence numbers and timestamps, which timestamps alone would admit:
     * their route keeps them out. The current route then goes on. */
    pattern(peer, "red", 4 /* red */);
    g_atomic_int_set(&red_route, 0x1001);
    g_usleep(400000);
    voice_frame_free(voice_audio_take_frame(audio, 0));
    seen[0] = voice_audio_frame_revision(audio, 0);
    g_usleep(700000); /* Negative temporal assertion: about ten frames of 0x1001. */
    g_assert_cmpuint(voice_audio_frame_revision(audio, 0), ==, seen[0]);
    pattern(peer, "red", 6 /* blue */);
    g_atomic_int_set(&red_route, 0x2002);
    frame = NULL;
    deadline = g_get_monotonic_time() + 6000000;
    while (g_get_monotonic_time() < deadline && (!frame || colour(frame) != 'b')) {
        voice_frame_free(frame);
        frame = next_frame(audio, 0, &seen[0], 1000000);
    }
    g_assert_nonnull(frame);
    g_assert_cmpuint(frame->generation, ==, 7);
    g_assert_cmpint(colour(frame), ==, 'b');
    voice_frame_free(frame);

    /* The server gives the same assignment another route (as when a new
     * SSRC of the session would collide with it): the screen goes on in the
     * same generation from a keyframe of the new route. */
    const uint32_t rotated[VOICE_VIDEO_SLOTS] = {0x3003, 0};
    g_assert(voice_audio_routes(audio, rotated));
    g_atomic_int_set(&red_route, 0x3003);
    g_usleep(200000);
    voice_frame_free(voice_audio_take_frame(audio, 0));
    seen[0] = voice_audio_frame_revision(audio, 0);
    frame = next_frame(audio, 0, &seen[0], 6000000);
    g_assert_nonnull(frame);
    g_assert_cmpuint(frame->generation, ==, 7);
    g_assert_cmpint(colour(frame), ==, 'b');
    voice_frame_free(frame);

    /* An empty snapshot leaves no route: the slot lets nothing through. */
    const uint32_t none[VOICE_VIDEO_SLOTS] = {0, 0};
    g_assert(voice_audio_routes(audio, none));
    g_usleep(400000);
    voice_frame_free(voice_audio_take_frame(audio, 0));
    seen[0] = voice_audio_frame_revision(audio, 0);
    g_usleep(700000); /* Negative temporal assertion: about ten frames of 0x3003. */
    g_assert_cmpuint(voice_audio_frame_revision(audio, 0), ==, seen[0]);

    /* That stream is still on its own line: the next offer, which describes
     * every line from what it carries, is made. On the microphone's line the
     * picture would make it fail, and with it sharing after watching. */
    voice_share_request request = {.kind = VOICE_SHARE_TEST,
                                   .width = 320,
                                   .height = 180,
                                   .max_width = 320,
                                   .max_height = 180,
                                   .framerate = 15,
                                   .fd = -1};
    g_assert(voice_audio_share_start(audio, &request, codec_tested->name));
    bool offered_again = false;
    deadline = g_get_monotonic_time() + 6000000;
    while (!offered_again && g_get_monotonic_time() < deadline) {
        json_t *event;
        while ((event = voice_audio_pop(audio))) {
            g_assert_cmpstr(string(event, "type"), !=, "audio_error");
            g_assert_cmpstr(string(event, "type"), !=, "share_error");
            if (!strcmp(string(event, "type"), "offer"))
                offered_again = strstr(string(event, "sdp"), "a=sendonly") != NULL;
            json_decref(event);
        }
        g_usleep(1000);
    }
    g_assert(offered_again);

    /* Stopping the call drops the frames it left. */
    voice_audio_stop(audio);
    g_usleep(200000);
    g_assert_null(voice_audio_take_frame(audio, 0));
    g_assert_null(voice_audio_take_frame(audio, 1));
    printf("%s: screen frames, sizes, slot occupant boundary, second slot and routes verified.\n",
           codec_tested->name);

    gst_element_set_state(peer, GST_STATE_NULL);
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
