#include "config/hardware_acceleration.h"
#include "net/voice/codec.h"
#include "net/voice/worker.h"
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <gst/rtp/gstrtpbuffer.h>
#include <gst/video/video.h>
#include <stdlib.h>
#include <string.h>

/* Receiving shared screens. The first offer adds receive-only lines after the
 * microphones'; the server binds its forwarding slots to them and names each
 * in its answer (papo-video-N, papo-screen-audio-N). A video line decodes into
 * RGB frames of the size the application asks for. The server reuses a slot
 * for another publisher without renegotiating, so a gate in front of the
 * decoder drops what the slot still carries of its previous occupant and
 * waits for a keyframe of the new one. Servers that report their routes
 * (papo-backend#57) stamp every packet of an assignment with its route as the
 * only CSRC, which tells late and early packets apart exactly; with older
 * ones, a new occupant is recognised by its RTP timestamps.
 *
 * Each line's decoder is a pipeline of its own, fed by the gate, and the line
 * itself ends in a sink that takes everything. A decoder that fails returns
 * its failure to whoever hands it packets, and inside the call that is the
 * connection: the call would end for a picture. The processor's decoders
 * ask for a keyframe and carry on; a graphics card's do not. Apart, the
 * failure is read from the decoder's own bus, and the processor's decoder
 * takes its place while the call goes on. */

/* A card's decoder that was given a keyframe and showed nothing in this time
 * is taken for one that will not. */
#define DECODER_SILENCE_US (2 * G_USEC_PER_SEC)

#define DEFAULT_WIDTH 320
#define DEFAULT_HEIGHT 180
/* RTP video clock: 90 kHz. A packet within this window of the previous one is
 * the same stream; a new publisher's timestamps start elsewhere. */
#define SAME_STREAM_BEFORE (2 * 90000)
#define SAME_STREAM_AFTER (5 * 90000)

/* The server paces what it forwards by an estimate of each viewer's
 * bandwidth, made from the viewer's reports on the packets' transport-wide
 * numbers. Without the extension it gets no reports, and a screen with much
 * movement comes with gaps: the picture breaks up and keyframes are asked for
 * without end. FEEDBACK is the extension's place in the lines' caps. */
#define FEEDBACK                                                                                   \
    ",extmap-3=(string)http://www.ietf.org/id/draft-holmer-rmcat-transport-wide-cc-extensions-01"
/* All the server's codecs are offered: it answers with the one it uses, and
 * an instance that found none of its own would fail the answer, and the voice
 * call with it. */
#define VIDEO_CAPS(feedback)                                                                       \
    "application/x-rtp,media=video,encoding-name=VP8,payload=96,clock-rate=90000" feedback ";"     \
    "application/x-rtp,media=video,encoding-name=VP9,payload=98,clock-rate=90000" feedback ";"     \
    "application/x-rtp,media=video,encoding-name=H264,payload=102,clock-rate=90000,"               \
    "packetization-mode=(string)1,profile-level-id=(string)42e01f"
static const char *const opus_caps =
    "application/x-rtp,media=audio,payload=(int)111,encoding-name=OPUS,clock-rate=48000,"
    "encoding-params=(string)2";

static void drop_decoder(video_slot *s, bool apart);
void voice_video_init(voice_audio *a)
{
    for (unsigned i = 0; i < VOICE_VIDEO_SLOTS; ++i) {
        video_slot *s = &a->video[i];
        g_mutex_init(&s->gate_lock);
        g_mutex_init(&s->frame_lock);
        s->generation_from = GST_CLOCK_TIME_NONE;
    }
}
void voice_frame_free(voice_frame *frame)
{
    if (!frame)
        return;
    g_free(frame->rgb);
    g_free(frame);
}
void voice_video_clear(voice_audio *a)
{
    for (unsigned i = 0; i < VOICE_VIDEO_SLOTS; ++i) {
        video_slot *s = &a->video[i];
        voice_frame_free(s->frame);
        s->frame = NULL;
        drop_decoder(s, false);
        gst_clear_caps(&s->caps);
        if (s->pad)
            gst_object_unref(s->pad);
        s->pad = NULL;
        g_mutex_clear(&s->gate_lock);
        g_mutex_clear(&s->frame_lock);
    }
}
static bool available(const char *factory)
{
    GstElementFactory *f = gst_element_factory_find(factory);
    if (f)
        gst_object_unref(f);
    return f != NULL;
}
void voice_video_support(voice_audio *a)
{
    bool common = available("videoconvertscale") && available("appsink");
    voice_worker_emit(
        a, json_pack("{s:s,s:b,s:b,s:b}", "type", "video_support", "vp8",
                     common && voice_chain_select(VOICE_VP8, VOICE_DECODE, false), "vp9",
                     common && voice_chain_select(VOICE_VP9, VOICE_DECODE, false), "h264",
                     common && voice_chain_select(VOICE_H264, VOICE_DECODE, false)));
}
static bool add_lines(GstElement *rtc, const char *description, unsigned count, bool nack)
{
    if (!count)
        return true;
    GstCaps *caps = gst_caps_from_string(description);
    if (!caps)
        return false;
    for (unsigned i = 0; i < count; ++i) {
        GstWebRTCRTPTransceiver *transceiver = NULL;
        g_signal_emit_by_name(rtc, "add-transceiver", GST_WEBRTC_RTP_TRANSCEIVER_DIRECTION_RECVONLY,
                              caps, &transceiver);
        if (!transceiver) {
            gst_caps_unref(caps);
            return false;
        }
        if (nack)
            g_object_set(transceiver, "do-nack", TRUE, NULL);
        gst_object_unref(transceiver);
    }
    gst_caps_unref(caps);
    return true;
}
bool voice_video_transceivers(voice_audio *a)
{
    return add_lines(a->rtc, opus_caps, a->layout.screen_audio, false) &&
           add_lines(a->rtc, available("rtphdrexttwcc") ? VIDEO_CAPS(FEEDBACK) : VIDEO_CAPS(""),
                     a->layout.video, true);
}

/* "papo-video papo-video-1": the stream names the role, the track's number
 * the slot. */
static void parse_msid(const char *msid, sdp_line *line)
{
    char stream[64] = "", track[64] = "";
    if (sscanf(msid, "%63s %63s", stream, track) < 1)
        return;
    line->role = !strcmp(stream, "papo-video")          ? LINE_VIDEO
                 : !strcmp(stream, "papo-screen-audio") ? LINE_SCREEN_AUDIO
                 : !strcmp(stream, "papo-audio")        ? LINE_MICROPHONE
                                                        : LINE_UNKNOWN;
    const char *number = strrchr(track, '-');
    char *end = NULL;
    long slot = number ? strtol(number + 1, &end, 10) : -1;
    line->slot = number && end && !*end && slot >= 0 && slot < 1024 ? (unsigned)slot : 0;
}
void voice_video_describe(voice_audio *a, const GstSDPMessage *sdp)
{
    unsigned count = gst_sdp_message_medias_len(sdp), video = 0, screen_audio = 0;
    char codec[16] = "";
    a->line_count = MIN(count, SDP_LINE_LIMIT);
    for (unsigned i = 0; i < a->line_count; ++i) {
        const GstSDPMedia *media = gst_sdp_message_get_media(sdp, i);
        sdp_line *line = &a->lines[i];
        *line = (sdp_line){0};
        const char *msid = gst_sdp_media_get_attribute_val(media, "msid");
        if (msid)
            parse_msid(msid, line);
        /* "96 VP8/90000": the first codec the server answered for the line. */
        const char *rtpmap = gst_sdp_media_get_attribute_val(media, "rtpmap");
        const char *name = rtpmap ? strchr(rtpmap, ' ') : NULL;
        for (size_t k = 0; name && name[k + 1] && name[k + 1] != '/' && k + 1 < sizeof(line->codec);
             ++k)
            line->codec[k] = g_ascii_toupper(name[k + 1]);
        if (line->role == LINE_VIDEO) {
            ++video;
            if (!*codec)
                snprintf(codec, sizeof(codec), "%s", line->codec);
        } else if (line->role == LINE_SCREEN_AUDIO)
            ++screen_audio;
    }
    voice_worker_emit(a, json_pack("{s:s,s:s,s:i,s:i}", "type", "layout", "video_codec", codec,
                                   "video_slots", (int)video, "screen_audio_slots",
                                   (int)screen_audio));
}

/* Whether one RTP packet of the slot goes on to the decoder. */
static bool admit(video_slot *s, GstBuffer *buffer)
{
    GstRTPBuffer rtp = GST_RTP_BUFFER_INIT;
    if (!buffer || !gst_rtp_buffer_map(buffer, GST_MAP_READ, &rtp))
        return true;
    guint32 timestamp = gst_rtp_buffer_get_timestamp(&rtp);
    const guint8 *payload = gst_rtp_buffer_get_payload(&rtp);
    guint size = gst_rtp_buffer_get_payload_len(&rtp);
    guint32 route = gst_rtp_buffer_get_csrc_count(&rtp) ? gst_rtp_buffer_get_csrc(&rtp, 0) : 0;
    g_mutex_lock(&s->gate_lock);
    bool key = voice_codec_keyframe((voice_codec)s->codec, payload, size);
    bool pass = true;
    if (s->routed) {
        /* Late packets of the slot's previous assignment and early ones of
         * the next carry another route; none passes while there is none. */
        if (!s->route || route != s->route)
            pass = false;
        else if (route != s->admitted) {
            s->admitted = route;
            s->keyframe_wait = true;
        }
    } else if (s->boundary) {
        gint32 delta = (gint32)(timestamp - s->last_timestamp);
        if (s->have_timestamp && delta > -SAME_STREAM_BEFORE && delta < SAME_STREAM_AFTER)
            pass = false;
        else {
            s->boundary = false;
            s->keyframe_wait = true;
            s->occupant = s->pending_occupant;
        }
    }
    s->last_timestamp = timestamp;
    s->have_timestamp = true;
    if (pass && s->keyframe_wait) {
        if (key) {
            s->keyframe_wait = false;
            g_atomic_int_set(&s->generation, (gint)s->pending_generation);
            s->generation_from = GST_BUFFER_PTS(buffer);
        } else {
            pass = false;
            /* The server asked the publisher for one when the route began,
             * but it may have come before the route was known here. */
            if (s->routed)
                g_atomic_int_set(&s->keyframe_wanted, 1);
        }
    }
    g_mutex_unlock(&s->gate_lock);
    gst_rtp_buffer_unmap(&rtp);
    return pass;
}
/* Hands one packet to the line's decoder, when the gate lets it through. What
 * the decoder makes of it is read from its bus, not from here. */
static void pass(video_slot *s, GstBuffer *buffer)
{
    if (!admit(s, buffer))
        return;
    g_mutex_lock(&s->gate_lock);
    GstElement *feed = s->feed ? gst_object_ref(s->feed) : NULL;
    if (feed && !s->fed)
        s->fed = g_get_monotonic_time(); /* Its first packet: the first picture is due. */
    g_mutex_unlock(&s->gate_lock);
    if (!feed)
        return;
    gst_app_src_push_buffer(GST_APP_SRC(feed), gst_buffer_ref(buffer));
    gst_object_unref(feed);
}
static gboolean pass_listed(GstBuffer **buffer, guint index, gpointer data)
{
    (void)index;
    pass(data, *buffer);
    return TRUE;
}
static GstPadProbeReturn gate(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    if (info->type & GST_PAD_PROBE_TYPE_BUFFER_LIST)
        gst_buffer_list_foreach(GST_PAD_PROBE_INFO_BUFFER_LIST(info), pass_listed, data);
    else
        pass(data, GST_PAD_PROBE_INFO_BUFFER(info));
    return GST_PAD_PROBE_OK;
}
/* The depayloader asks for a keyframe at every gap it sees. */
static GstPadProbeReturn ask(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    video_slot *s = data;
    if (!gst_video_event_is_force_key_unit(GST_PAD_PROBE_INFO_EVENT(info)))
        return GST_PAD_PROBE_OK;
    return voice_keyframe_due(&s->keyframe_asked) ? GST_PAD_PROBE_OK : GST_PAD_PROBE_DROP;
}
/* What the decoder's pipeline asks of its source goes to the line's pad, on
 * its way to the publisher (ask lets the due ones through). */
static GstPadProbeReturn wanted(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    video_slot *s = data;
    GstEvent *event = GST_PAD_PROBE_INFO_EVENT(info);
    if (!gst_video_event_is_force_key_unit(event))
        return GST_PAD_PROBE_OK;
    g_mutex_lock(&s->gate_lock);
    GstPad *line = s->pad ? gst_object_ref(s->pad) : NULL;
    g_mutex_unlock(&s->gate_lock);
    if (line) {
        gst_pad_send_event(line, gst_event_ref(event));
        gst_object_unref(line);
    }
    return GST_PAD_PROBE_OK;
}
static GstFlowReturn new_sample(GstAppSink *sink, gpointer data)
{
    video_slot *s = data;
    GstSample *sample = gst_app_sink_pull_sample(sink);
    if (!sample)
        return GST_FLOW_OK;
    GstVideoInfo info;
    GstVideoFrame frame;
    GstCaps *caps = gst_sample_get_caps(sample);
    GstBuffer *buffer = gst_sample_get_buffer(sample);
    /* A picture the decoder held from before the generation began belongs to
     * the screen shown before. */
    GstClockTime time = buffer ? GST_BUFFER_PTS(buffer) : GST_CLOCK_TIME_NONE;
    g_mutex_lock(&s->gate_lock);
    bool earlier = GST_CLOCK_TIME_IS_VALID(time) && GST_CLOCK_TIME_IS_VALID(s->generation_from) &&
                   time < s->generation_from;
    g_mutex_unlock(&s->gate_lock);
    if (!earlier && caps && buffer && gst_video_info_from_caps(&info, caps) &&
        GST_VIDEO_INFO_FORMAT(&info) == GST_VIDEO_FORMAT_RGB &&
        gst_video_frame_map(&frame, &info, buffer, GST_MAP_READ)) {
        int width = GST_VIDEO_INFO_WIDTH(&info), height = GST_VIDEO_INFO_HEIGHT(&info);
        voice_frame *copy = g_try_new0(voice_frame, 1);
        guchar *rgb = width > 0 && height > 0 ? g_try_malloc((gsize)width * height * 3) : NULL;
        if (copy && rgb) {
            /* Rows are padded to 4 bytes; the frame keeps them packed. */
            const guint8 *rows = GST_VIDEO_FRAME_PLANE_DATA(&frame, 0);
            gint stride = GST_VIDEO_FRAME_PLANE_STRIDE(&frame, 0);
            for (int y = 0; y < height; ++y)
                memcpy(rgb + (gsize)y * width * 3, rows + (gsize)y * stride, (gsize)width * 3);
            *copy = (voice_frame){.width = width,
                                  .height = height,
                                  .slot = s->index,
                                  .generation = (guint)g_atomic_int_get(&s->generation),
                                  .rgb = rgb};
            g_mutex_lock(&s->frame_lock);
            voice_frame *old = s->frame;
            s->frame = copy;
            g_mutex_unlock(&s->frame_lock);
            voice_frame_free(old);
            g_atomic_int_inc(&s->frame_revision);
        } else {
            g_free(copy);
            g_free(rgb);
        }
        gst_video_frame_unmap(&frame);
    }
    gst_sample_unref(sample);
    return GST_FLOW_OK;
}
static void apply_size(video_slot *s)
{
    if (!s->size)
        return;
    /* Even sizes: converters and encoders downstream round odd ones. */
    int width = s->width > 0 ? MAX(16, s->width & ~1) : DEFAULT_WIDTH,
        height = s->height > 0 ? MAX(16, s->height & ~1) : DEFAULT_HEIGHT;
    GstCaps *caps = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "RGB", "width",
                                        G_TYPE_INT, width, "height", G_TYPE_INT, height,
                                        "pixel-aspect-ratio", GST_TYPE_FRACTION, 1, 1, NULL);
    g_object_set(s->size, "caps", caps, NULL);
    gst_caps_unref(caps);
}
/* Consumes a pad's packets without decoding them. */
static bool drain(voice_audio *a, GstPad *pad)
{
    GstElement *sink = gst_element_factory_make("fakesink", NULL);
    if (!sink)
        return false;
    g_object_set(sink, "sync", FALSE, "async", FALSE, NULL);
    gst_bin_add(GST_BIN(a->pipeline), sink);
    GstPad *input = gst_element_get_static_pad(sink, "sink");
    bool linked = gst_pad_link(pad, input) == GST_PAD_LINK_OK;
    gst_object_unref(input);
    return linked && gst_element_sync_state_with_parent(sink);
}
/* Stops a decoder away from the worker: a card's driver that hangs while it
 * is closed must not stop the call's signalling with it. */
static void stop_apart(GstElement *decoder, gpointer data)
{
    (void)data;
    gst_element_set_state(decoder, GST_STATE_NULL);
}
/* Takes the line's decoder away; the gate then waits for a keyframe, which is
 * what the next decoder starts from. */
static void drop_decoder(video_slot *s, bool apart)
{
    g_mutex_lock(&s->gate_lock);
    GstElement *decoder = s->decoder;
    s->decoder = s->size = s->feed = NULL;
    s->chain = NULL;
    s->fed = 0;
    s->keyframe_wait = true;
    g_mutex_unlock(&s->gate_lock);
    if (!decoder)
        return;
    /* What it still holds is not shown as the next decoder's. */
    GstElement *frames = gst_bin_get_by_name(GST_BIN(decoder), "frames");
    if (frames) {
        GstAppSinkCallbacks none = {0};
        gst_app_sink_set_callbacks(GST_APP_SINK(frames), &none, NULL, NULL);
        gst_object_unref(frames);
    }
    if (apart)
        gst_element_call_async(decoder, stop_apart, NULL, NULL);
    else
        gst_element_set_state(decoder, GST_STATE_NULL);
    gst_object_unref(decoder);
}
/* Makes the line's decoder with the first chain that starts: the card's when
 * it may be used and has one for the codec, else the processor's. */
static bool make_decoder(video_slot *s)
{
    const voice_chain *chain;
    while ((chain = voice_chain_select((voice_codec)s->codec, VOICE_DECODE,
                                       hardware_acceleration_get()))) {
        char description[640];
        snprintf(description, sizeof(description),
                 /* Packets wait for the decoder in the source and none is
                  * thrown away: what may be dropped is whole decoded frames,
                  * at the end. */
                 "appsrc name=feed is-live=true format=time ! %s ! videoconvertscale "
                 /* Lanczos: the two-tap default smears a screen's small text
                  * when the picture is not shown at the size it was sent. */
                 "add-borders=true method=lanczos n-threads=%d ! capsfilter name=size ! "
                 "appsink name=frames",
                 chain->launch, CLAMP((int)g_get_num_processors(), 1, 4));
        GError *error = NULL;
        GstElement *decoder = gst_parse_launch(description, &error);
        GstElement *feed = decoder ? gst_bin_get_by_name(GST_BIN(decoder), "feed") : NULL,
                   *depay = decoder ? gst_bin_get_by_name(GST_BIN(decoder), "depay") : NULL,
                   *size = decoder ? gst_bin_get_by_name(GST_BIN(decoder), "size") : NULL,
                   *frames = decoder ? gst_bin_get_by_name(GST_BIN(decoder), "frames") : NULL;
        bool made = !error && feed && depay && size && frames;
        if (made) {
            gst_app_src_set_caps(GST_APP_SRC(feed), s->caps);
            /* Ask the publisher for a keyframe as soon as the decoder misses one. */
            GObjectClass *depay_class = G_OBJECT_GET_CLASS(depay);
            if (g_object_class_find_property(depay_class, "request-keyframe"))
                g_object_set(depay, "request-keyframe", TRUE, NULL);
            if (g_object_class_find_property(depay_class, "wait-for-keyframe"))
                g_object_set(depay, "wait-for-keyframe", TRUE, NULL);
            g_object_set(frames, "max-buffers", 1, "drop", TRUE, "sync", FALSE, "emit-signals",
                         FALSE, NULL);
            GstAppSinkCallbacks callbacks = {.new_sample = new_sample};
            gst_app_sink_set_callbacks(GST_APP_SINK(frames), &callbacks, s, NULL);
            GstPad *output = gst_element_get_static_pad(feed, "src");
            gst_pad_add_probe(output, GST_PAD_PROBE_TYPE_EVENT_UPSTREAM, wanted, s, NULL);
            gst_object_unref(output);
            s->size = size; /* The pipeline keeps it; the slot borrows. */
            apply_size(s);
            made = gst_element_set_state(decoder, GST_STATE_PLAYING) != GST_STATE_CHANGE_FAILURE;
        }
        voice_audio_diagnostic("screen decoder for line %u: %s%s%s", s->index, chain->name,
                               made ? "" : " did not start: ",
                               made    ? ""
                               : error ? error->message
                                       : "");
        g_clear_error(&error);
        if (made) {
            g_mutex_lock(&s->gate_lock);
            s->decoder = decoder;
            s->feed = feed; /* Borrowed too; the gate takes its own reference. */
            s->chain = chain;
            s->fed = 0;
            s->shown = g_atomic_int_get(&s->frame_revision);
            g_mutex_unlock(&s->gate_lock);
        } else
            s->size = NULL;
        if (feed)
            gst_object_unref(feed);
        if (depay)
            gst_object_unref(depay);
        if (size)
            gst_object_unref(size);
        if (frames)
            gst_object_unref(frames);
        if (made)
            return true;
        if (decoder) {
            gst_element_set_state(decoder, GST_STATE_NULL);
            gst_object_unref(decoder);
        }
        /* The processor's decoder is the last there is. */
        if (!chain->hardware)
            return false;
        voice_chain_failed(chain);
    }
    return false;
}
bool voice_video_pad(voice_audio *a, GstPad *pad)
{
    GstCaps *caps = gst_pad_get_current_caps(pad);
    if (!caps)
        caps = gst_pad_query_caps(pad, NULL);
    const GstStructure *structure =
        caps && gst_caps_get_size(caps) ? gst_caps_get_structure(caps, 0) : NULL;
    const char *media = structure ? gst_structure_get_string(structure, "media") : NULL;
    const char *encoding = structure ? gst_structure_get_string(structure, "encoding-name") : NULL;
    voice_codec codec = voice_codec_named(encoding);
    bool video = media && !strcmp(media, "video");
    if (!video) {
        if (caps)
            gst_caps_unref(caps);
        return false;
    }
    /* The slot is the answer's track number; without one, the first free. */
    GstWebRTCRTPTransceiver *transceiver = NULL;
    guint line = G_MAXUINT;
    g_object_get(pad, "transceiver", &transceiver, NULL);
    if (transceiver) {
        g_object_get(transceiver, "mlineindex", &line, NULL);
        gst_object_unref(transceiver);
    }
    unsigned slot = VOICE_VIDEO_SLOTS;
    if (line < a->line_count && a->lines[line].role == LINE_VIDEO)
        slot = a->lines[line].slot;
    for (unsigned i = 0; slot == VOICE_VIDEO_SLOTS && i < VOICE_VIDEO_SLOTS; ++i)
        if (!a->video[i].pad)
            slot = i;
    /* Every line ends in a sink of its own, decoded or not. */
    if (!drain(a, pad))
        voice_worker_emit(a, json_pack("{s:s}", "type", "audio_error"));
    bool known = voice_chain_select(codec, VOICE_DECODE, hardware_acceleration_get()) != NULL;
    if (slot >= VOICE_VIDEO_SLOTS || a->video[slot].pad || !known) {
        if (!known)
            voice_worker_emit(a, json_pack("{s:s}", "type", "video_unsupported"));
        gst_caps_unref(caps);
        return true;
    }
    video_slot *s = &a->video[slot];
    s->index = slot;
    g_mutex_lock(&s->gate_lock);
    s->codec = (int)codec;
    s->pad = gst_object_ref(pad);
    g_mutex_unlock(&s->gate_lock);
    s->caps = caps;
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST, gate, s,
                      NULL);
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_UPSTREAM, ask, s, NULL);
    if (!make_decoder(s))
        voice_worker_emit(a, json_pack("{s:s,s:i}", "type", "video_error", "slot", (int)slot));
    return true;
}
/* A decoder failed: a card's gives its place to the next chain, which starts
 * at a keyframe asked for now; the processor's leaves the line undecoded. */
static void demote(voice_audio *a, video_slot *s, const char *reason)
{
    const voice_chain *chain = s->chain;
    voice_audio_diagnostic("screen decoder %s failed on line %u: %s", chain ? chain->name : "",
                           s->index, reason);
    bool card = chain && chain->hardware;
    if (card)
        voice_chain_failed(chain);
    drop_decoder(s, true);
    if (card && make_decoder(s)) {
        g_atomic_int_set(&s->keyframe_asked, 0);
        gst_pad_send_event(
            s->pad, gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 0));
        return;
    }
    voice_worker_emit(a, json_pack("{s:s,s:i}", "type", "video_error", "slot", (int)s->index));
}
/* Asks the line's publisher for a keyframe, on its way through ask. */
static void ask_keyframe(video_slot *s)
{
    if (s->pad)
        gst_pad_send_event(
            s->pad, gst_video_event_new_upstream_force_key_unit(GST_CLOCK_TIME_NONE, TRUE, 0));
}
void voice_video_poll(voice_audio *a)
{
    gint64 now = g_get_monotonic_time();
    for (unsigned i = 0; i < VOICE_VIDEO_SLOTS; ++i) {
        video_slot *s = &a->video[i];
        if (g_atomic_int_compare_and_exchange(&s->keyframe_wanted, 1, 0))
            ask_keyframe(s);
        if (!s->decoder)
            continue;
        GstBus *bus = gst_element_get_bus(s->decoder);
        GstMessage *message = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
        gst_object_unref(bus);
        if (message) {
            GError *error = NULL;
            gst_message_parse_error(message, &error, NULL);
            demote(a, s, error ? error->message : "error");
            g_clear_error(&error);
            gst_message_unref(message);
            continue;
        }
        /* A card's decoder that takes packets and shows nothing has no error
         * to read. Only its first picture is waited for: later, a screen
         * nobody watches brings none either. */
        g_mutex_lock(&s->gate_lock);
        gint64 fed = s->fed;
        if (fed > 0 && g_atomic_int_get(&s->frame_revision) != s->shown)
            s->fed = fed = -1; /* It showed one: nothing more is waited for. */
        g_mutex_unlock(&s->gate_lock);
        if (s->chain->hardware && fed > 0 && now - fed > DECODER_SILENCE_US)
            demote(a, s, "no picture");
    }
}
void voice_video_command(voice_audio *a, const audio_command *c)
{
    if (c->kind == WATCH) {
        voice_chains_setting(hardware_acceleration_get());
        for (unsigned i = 0; i < VOICE_VIDEO_SLOTS; ++i) {
            video_slot *s = &a->video[i];
            g_mutex_lock(&s->gate_lock);
            /* The line's own occupant again continues its timestamps: taking
             * them for an earlier occupant's would cut its stream for good. */
            bool same = c->publisher && c->publisher == s->occupant;
            /* With routes, the subscription brings a route of its own, and
             * its first keyframe begins the generation. */
            s->boundary = !same && !s->routed;
            s->keyframe_wait = same || s->routed;
            s->pending_occupant = c->publisher;
            s->pending_generation = c->epoch;
            g_mutex_unlock(&s->gate_lock);
            /* The setting may have changed since the decoder was made, or
             * its chain failed on another line: the next screen is decoded
             * by what would be chosen now. */
            if (s->pad && s->codec &&
                voice_chain_select((voice_codec)s->codec, VOICE_DECODE,
                                   hardware_acceleration_get()) != s->chain) {
                drop_decoder(s, true);
                if (!make_decoder(s))
                    voice_worker_emit(
                        a, json_pack("{s:s,s:i}", "type", "video_error", "slot", (int)i));
            }
        }
    } else if (c->kind == ROUTES) {
        for (unsigned i = 0; i < VOICE_VIDEO_SLOTS; ++i) {
            video_slot *s = &a->video[i];
            g_mutex_lock(&s->gate_lock);
            s->routed = true;
            s->route = c->routes[i];
            g_mutex_unlock(&s->gate_lock);
        }
    } else if (c->kind == FRAME_SIZE && c->slots < VOICE_VIDEO_SLOTS) {
        video_slot *s = &a->video[c->slots];
        s->width = c->width;
        s->height = c->height;
        apply_size(s);
    }
}
void voice_video_close(voice_audio *a)
{
    a->line_count = 0;
    for (unsigned i = 0; i < VOICE_VIDEO_SLOTS; ++i) {
        video_slot *s = &a->video[i];
        drop_decoder(s, false);
        g_mutex_lock(&s->gate_lock);
        GstPad *pad = s->pad;
        s->pad = NULL;
        g_mutex_unlock(&s->gate_lock);
        if (pad)
            gst_object_unref(pad);
        gst_clear_caps(&s->caps);
        g_mutex_lock(&s->gate_lock);
        s->boundary = s->keyframe_wait = s->have_timestamp = false;
        s->occupant = s->pending_occupant = 0;
        s->routed = false;
        s->route = s->admitted = 0;
        g_atomic_int_set(&s->keyframe_wanted, 0);
        s->generation_from = GST_CLOCK_TIME_NONE;
        s->codec = 0;
        g_mutex_unlock(&s->gate_lock);
        g_mutex_lock(&s->frame_lock);
        voice_frame *old = s->frame;
        s->frame = NULL;
        g_mutex_unlock(&s->frame_lock);
        voice_frame_free(old);
    }
}
uint64_t voice_audio_frame_revision(voice_audio *a, unsigned slot)
{
    return a && slot < VOICE_VIDEO_SLOTS ? (guint)g_atomic_int_get(&a->video[slot].frame_revision)
                                         : 0;
}
voice_frame *voice_audio_take_frame(voice_audio *a, unsigned slot)
{
    if (!a || slot >= VOICE_VIDEO_SLOTS)
        return NULL;
    video_slot *s = &a->video[slot];
    g_mutex_lock(&s->frame_lock);
    voice_frame *frame = s->frame;
    s->frame = NULL;
    g_mutex_unlock(&s->frame_lock);
    return frame;
}
