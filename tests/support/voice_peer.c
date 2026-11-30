#include "voice_peer.h"
#include <gst/sdp/sdp.h>
#include <stdio.h>
#include <string.h>

void voice_peer_ice(GstElement *rtc, guint line, gchar *candidate, gpointer queue)
{
    (void)rtc;
    if (candidate && *candidate)
        g_async_queue_push(queue, json_pack("{s:i,s:s}", "line", line, "candidate", candidate));
}
void voice_peer_drain(GstElement *rtc, GstPad *pad, gpointer pipeline)
{
    (void)rtc;
    if (GST_PAD_DIRECTION(pad) != GST_PAD_SRC)
        return;
    GstElement *sink = gst_element_factory_make("fakesink", NULL);
    g_object_set(sink, "sync", FALSE, "async", FALSE, NULL);
    gst_bin_add(GST_BIN(pipeline), sink);
    GstPad *target = gst_element_get_static_pad(sink, "sink");
    g_assert_cmpint(gst_pad_link(pad, target), ==, GST_PAD_LINK_OK);
    gst_object_unref(target);
    g_assert(gst_element_sync_state_with_parent(sink));
}
static void name_lines(GstSDPMessage *sdp, const char *const *msids, size_t count)
{
    unsigned video = 0;
    for (guint i = 0; i < gst_sdp_message_medias_len(sdp); ++i) {
        GstSDPMedia *media = (GstSDPMedia *)gst_sdp_message_get_media(sdp, i);
        for (guint k = gst_sdp_media_attributes_len(media); k > 0; --k)
            if (!strcmp(gst_sdp_media_get_attribute(media, k - 1)->key, "msid"))
                gst_sdp_media_remove_attribute(media, k - 1);
        char msid[64];
        if (i < count && msids[i] && !*msids[i])
            continue; /* A line the peer only receives on carries no stream. */
        if (i < count && msids[i])
            snprintf(msid, sizeof(msid), "%s", msids[i]);
        else if (!strcmp(gst_sdp_media_get_media(media), "video"))
            snprintf(msid, sizeof(msid), "papo-video papo-video-%u", video++);
        else
            snprintf(msid, sizeof(msid), "papo-audio papo-audio-0");
        gst_sdp_media_add_attribute(media, "msid", msid);
    }
}
/* The offer made the line receive-only here; webrtcbin only gives a sending
 * pad to a line that may send. */
static void bind_sender(GstElement *pipeline, GstElement *rtc, const voice_peer_sender *sender)
{
    GstWebRTCRTPTransceiver *transceiver = NULL;
    g_signal_emit_by_name(rtc, "get-transceiver", (gint)sender->line, &transceiver);
    g_assert_nonnull(transceiver);
    g_object_set(transceiver, "direction", GST_WEBRTC_RTP_TRANSCEIVER_DIRECTION_SENDONLY, NULL);
    gst_object_unref(transceiver);
    char name[16];
    snprintf(name, sizeof(name), "sink_%u", sender->line);
    GstPad *sink = gst_element_request_pad_simple(rtc, name);
    g_assert_nonnull(sink);
    GstElement *element = gst_bin_get_by_name(GST_BIN(pipeline), sender->output);
    g_assert_nonnull(element);
    GstPad *source = gst_element_get_static_pad(element, "src");
    g_assert_cmpint(gst_pad_link(source, sink), ==, GST_PAD_LINK_OK);
    gst_object_unref(source);
    gst_object_unref(element);
    gst_object_unref(sink);
}
void voice_peer_answer(GstElement *pipeline, GstElement *rtc, voice_audio *audio, const char *offer,
                       const voice_peer_sender *senders, size_t sender_count,
                       const char *const *msids, size_t msid_count)
{
    GstSDPMessage *sdp = NULL;
    g_assert_cmpint(gst_sdp_message_new_from_text(offer, &sdp), ==, GST_SDP_OK);
    GstWebRTCSessionDescription *remote =
        gst_webrtc_session_description_new(GST_WEBRTC_SDP_TYPE_OFFER, sdp);
    GstPromise *promise = gst_promise_new();
    g_signal_emit_by_name(rtc, "set-remote-description", remote, promise);
    g_assert_cmpint(gst_promise_wait(promise), ==, GST_PROMISE_RESULT_REPLIED);
    gst_promise_unref(promise);
    gst_webrtc_session_description_free(remote);
    for (size_t i = 0; i < sender_count; ++i)
        bind_sender(pipeline, rtc, &senders[i]);
    promise = gst_promise_new();
    g_signal_emit_by_name(rtc, "create-answer", NULL, promise);
    g_assert_cmpint(gst_promise_wait(promise), ==, GST_PROMISE_RESULT_REPLIED);
    GstWebRTCSessionDescription *answer = NULL;
    g_assert(gst_structure_get(gst_promise_get_reply(promise), "answer",
                               GST_TYPE_WEBRTC_SESSION_DESCRIPTION, &answer, NULL));
    gst_promise_unref(promise);
    promise = gst_promise_new();
    g_signal_emit_by_name(rtc, "set-local-description", answer, promise);
    gst_promise_interrupt(promise);
    gst_promise_unref(promise);
    GstSDPMessage *named = NULL;
    gst_sdp_message_copy(answer->sdp, &named);
    name_lines(named, msids, msid_count);
    for (size_t i = 0; i < sender_count; ++i) {
        if (!senders[i].ssrc || senders[i].line >= gst_sdp_message_medias_len(named))
            continue;
        GstSDPMedia *media = (GstSDPMedia *)gst_sdp_message_get_media(named, senders[i].line);
        for (guint k = gst_sdp_media_attributes_len(media); k > 0; --k)
            if (!strcmp(gst_sdp_media_get_attribute(media, k - 1)->key, "ssrc"))
                gst_sdp_media_remove_attribute(media, k - 1);
        char value[128];
        snprintf(value, sizeof(value), "%u cname:papo-peer", senders[i].ssrc);
        gst_sdp_media_add_attribute(media, "ssrc", value);
        const char *msid = gst_sdp_media_get_attribute_val(media, "msid");
        snprintf(value, sizeof(value), "%u msid:%s", senders[i].ssrc, msid ? msid : "");
        gst_sdp_media_add_attribute(media, "ssrc", value);
    }
    char *serialized = gst_sdp_message_as_text(named);
    g_assert(voice_audio_description(audio, "answer", serialized));
    g_free(serialized);
    gst_sdp_message_free(named);
    gst_webrtc_session_description_free(answer);
}
