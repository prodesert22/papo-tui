#include "net/voice/worker.h"
#include <gst/app/gstappsink.h>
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
 * waits for a keyframe of the new one (papo-backend#48 reports first_seq for
 * an exact boundary). */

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
/* H.264 is never decoded here, but an H.264 instance must find a common codec
 * or its answer, and the voice call with it, fails. */
#define VIDEO_CAPS(feedback)                                                                       \
    "application/x-rtp,media=video,encoding-name=VP8,payload=96,clock-rate=90000" feedback ";"     \
    "application/x-rtp,media=video,encoding-name=VP9,payload=98,clock-rate=90000" feedback ";"     \
    "application/x-rtp,media=video,encoding-name=H264,payload=102,clock-rate=90000,"               \
    "packetization-mode=(string)1,profile-level-id=(string)42e01f"
static const char *const opus_caps =
    "application/x-rtp,media=audio,payload=(int)111,encoding-name=OPUS,clock-rate=48000,"
    "encoding-params=(string)2";

void voice_video_init(voice_audio *a)
{
    for (unsigned i = 0; i < VOICE_VIDEO_SLOTS; ++i) {
        video_slot *s = &a->video[i];
        g_mutex_init(&s->gate_lock);
        g_mutex_init(&s->frame_lock);
        s->first_seq = -1;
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
    bool vp8 = common && available("rtpvp8depay") && available("vp8dec");
    bool vp9 = common && available("rtpvp9depay") && available("vp9dec");
    voice_worker_emit(a,
                      json_pack("{s:s,s:b,s:b}", "type", "video_support", "vp8", vp8, "vp9", vp9));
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

/* Keyframe starts, read from the RTP payload descriptors (RFC 7741, VP9 draft). */
static bool vp8_keyframe(const guint8 *p, guint size)
{
    if (size < 1)
        return false;
    guint at = 1;
    bool start = p[0] & 0x10;
    guint partition = p[0] & 0x07;
    if (p[0] & 0x80) {
        if (size < 2)
            return false;
        guint8 extension = p[1];
        at = 2;
        if (extension & 0x80) {
            if (size <= at)
                return false;
            at += p[at] & 0x80 ? 2 : 1;
        }
        if (extension & 0x40)
            ++at;
        if (extension & 0x30)
            ++at;
    }
    /* RFC 6386: the frame tag's lowest bit is 0 on a keyframe. */
    return start && !partition && size > at && !(p[at] & 0x01);
}
static bool vp9_keyframe(const guint8 *p, guint size)
{
    /* Beginning of a frame (B) that does not predict from another (P). */
    return size >= 1 && (p[0] & 0x08) && !(p[0] & 0x40);
}
/* Whether one RTP packet of the slot goes on to the decoder. */
static bool admit(video_slot *s, GstBuffer *buffer)
{
    GstRTPBuffer rtp = GST_RTP_BUFFER_INIT;
    if (!buffer || !gst_rtp_buffer_map(buffer, GST_MAP_READ, &rtp))
        return true;
    guint32 timestamp = gst_rtp_buffer_get_timestamp(&rtp);
    guint16 sequence = gst_rtp_buffer_get_seq(&rtp);
    const guint8 *payload = gst_rtp_buffer_get_payload(&rtp);
    guint size = gst_rtp_buffer_get_payload_len(&rtp);
    g_mutex_lock(&s->gate_lock);
    bool key = s->codec == 8   ? vp8_keyframe(payload, size)
               : s->codec == 9 ? vp9_keyframe(payload, size)
                               : false;
    bool pass = true;
    if (s->boundary) {
        gint32 delta = (gint32)(timestamp - s->last_timestamp);
        bool previous = s->first_seq >= 0 ? (gint16)(sequence - (guint16)s->first_seq) < 0
                                          : s->have_timestamp && delta > -SAME_STREAM_BEFORE &&
                                                delta < SAME_STREAM_AFTER;
        if (previous)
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
        } else
            pass = false;
    }
    g_mutex_unlock(&s->gate_lock);
    gst_rtp_buffer_unmap(&rtp);
    return pass;
}
static gboolean admit_listed(GstBuffer **buffer, guint index, gpointer data)
{
    (void)index;
    if (!admit(data, *buffer)) {
        gst_buffer_unref(*buffer);
        *buffer = NULL; /* Removes it from the list. */
    }
    return TRUE;
}
static GstPadProbeReturn gate(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    if (info->type & GST_PAD_PROBE_TYPE_BUFFER_LIST) {
        GstBufferList *list = gst_buffer_list_make_writable(GST_PAD_PROBE_INFO_BUFFER_LIST(info));
        GST_PAD_PROBE_INFO_DATA(info) = list;
        gst_buffer_list_foreach(list, admit_listed, data);
        return gst_buffer_list_length(list) ? GST_PAD_PROBE_OK : GST_PAD_PROBE_DROP;
    }
    return admit(data, GST_PAD_PROBE_INFO_BUFFER(info)) ? GST_PAD_PROBE_OK : GST_PAD_PROBE_DROP;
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
    if (caps && buffer && gst_video_info_from_caps(&info, caps) &&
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
bool voice_video_pad(voice_audio *a, GstPad *pad)
{
    GstCaps *caps = gst_pad_get_current_caps(pad);
    if (!caps)
        caps = gst_pad_query_caps(pad, NULL);
    const GstStructure *structure =
        caps && gst_caps_get_size(caps) ? gst_caps_get_structure(caps, 0) : NULL;
    const char *media = structure ? gst_structure_get_string(structure, "media") : NULL;
    const char *encoding = structure ? gst_structure_get_string(structure, "encoding-name") : NULL;
    int codec = encoding && !g_ascii_strcasecmp(encoding, "VP8")   ? 8
                : encoding && !g_ascii_strcasecmp(encoding, "VP9") ? 9
                                                                   : 0;
    bool video = media && !strcmp(media, "video");
    if (caps)
        gst_caps_unref(caps);
    if (!video)
        return false;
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
        if (!a->video[i].branch)
            slot = i;
    if (slot >= VOICE_VIDEO_SLOTS || a->video[slot].branch || !codec) {
        if (!codec)
            voice_worker_emit(a, json_pack("{s:s}", "type", "video_unsupported"));
        if (!drain(a, pad))
            voice_worker_emit(a, json_pack("{s:s}", "type", "audio_error"));
        return true;
    }
    video_slot *s = &a->video[slot];
    char description[512];
    snprintf(description, sizeof(description),
             /* Packets wait for the decoder here and none is thrown away: a
              * queue that leaks by time takes the pause before a stream comes
              * back for delay, and drops the first packets of the keyframe it
              * comes back with. What may be dropped is whole decoded frames,
              * at the end. */
             "queue max-size-buffers=2048 max-size-bytes=0 max-size-time=0 ! "
             "rtpvp%ddepay name=depay ! vp%ddec ! videoconvertscale "
             /* Lanczos: the two-tap default smears a screen's small text when
              * the picture is not shown at the size it was sent. */
             "add-borders=true method=lanczos n-threads=%d ! capsfilter name=size ! "
             "appsink name=frames",
             codec, codec, CLAMP((int)g_get_num_processors(), 1, 4));
    GError *error = NULL;
    GstElement *branch = gst_parse_bin_from_description(description, true, &error);
    if (error) {
        g_error_free(error);
        if (branch)
            gst_object_unref(branch);
        drain(a, pad);
        return true;
    }
    GstElement *depay = gst_bin_get_by_name(GST_BIN(branch), "depay"),
               *size = gst_bin_get_by_name(GST_BIN(branch), "size"),
               *frames = gst_bin_get_by_name(GST_BIN(branch), "frames");
    /* Ask the publisher for a keyframe as soon as the decoder misses one. */
    GObjectClass *depay_class = depay ? G_OBJECT_GET_CLASS(depay) : NULL;
    if (depay_class && g_object_class_find_property(depay_class, "request-keyframe"))
        g_object_set(depay, "request-keyframe", TRUE, NULL);
    if (depay_class && g_object_class_find_property(depay_class, "wait-for-keyframe"))
        g_object_set(depay, "wait-for-keyframe", TRUE, NULL);
    if (frames) {
        g_object_set(frames, "max-buffers", 1, "drop", TRUE, "sync", FALSE, "emit-signals", FALSE,
                     NULL);
        GstAppSinkCallbacks callbacks = {.new_sample = new_sample};
        gst_app_sink_set_callbacks(GST_APP_SINK(frames), &callbacks, s, NULL);
    }
    gst_bin_add(GST_BIN(a->pipeline), branch);
    s->branch = branch;
    s->size = size;
    s->index = slot;
    g_mutex_lock(&s->gate_lock);
    s->codec = codec;
    g_mutex_unlock(&s->gate_lock);
    apply_size(s);
    GstPad *input = gst_element_get_static_pad(branch, "sink");
    bool linked = input && gst_pad_link(pad, input) == GST_PAD_LINK_OK;
    if (input)
        gst_object_unref(input);
    if (linked) {
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST, gate, s,
                          NULL);
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_UPSTREAM, ask, s, NULL);
    }
    if (s->pad)
        gst_object_unref(s->pad);
    s->pad = gst_object_ref(pad);
    if (depay)
        gst_object_unref(depay);
    if (size)
        gst_object_unref(size); /* The bin keeps it; s->size borrows. */
    if (frames)
        gst_object_unref(frames);
    if (!linked || !gst_element_sync_state_with_parent(branch))
        voice_worker_emit(a, json_pack("{s:s,s:i}", "type", "video_error", "slot", (int)slot));
    return true;
}
bool voice_video_error(voice_audio *a, GstMessage *message)
{
    GstObject *source = GST_MESSAGE_SRC(message);
    for (unsigned i = 0; i < VOICE_VIDEO_SLOTS; ++i) {
        video_slot *s = &a->video[i];
        if (!s->branch || !source ||
            (source != GST_OBJECT(s->branch) &&
             !gst_object_has_as_ancestor(source, GST_OBJECT(s->branch))))
            continue;
        /* Take the decoder away and drain its line: the call goes on. */
        GstElement *branch = s->branch;
        s->branch = s->size = NULL;
        if (s->pad) {
            GstPad *peer = gst_pad_get_peer(s->pad);
            if (peer) {
                gst_pad_unlink(s->pad, peer);
                gst_object_unref(peer);
            }
        }
        gst_element_set_state(branch, GST_STATE_NULL);
        gst_bin_remove(GST_BIN(a->pipeline), branch);
        if (s->pad)
            drain(a, s->pad);
        voice_worker_emit(a, json_pack("{s:s,s:i}", "type", "video_error", "slot", (int)i));
        return true;
    }
    return false;
}
void voice_video_command(voice_audio *a, const audio_command *c)
{
    if (c->kind == WATCH) {
        for (unsigned i = 0; i < VOICE_VIDEO_SLOTS; ++i) {
            video_slot *s = &a->video[i];
            g_mutex_lock(&s->gate_lock);
            /* The line's own occupant again continues its timestamps: taking
             * them for an earlier occupant's would cut its stream for good. */
            bool same = c->publisher && c->publisher == s->occupant;
            s->boundary = !same;
            s->keyframe_wait = same;
            s->pending_occupant = c->publisher;
            s->first_seq = c->first_seq;
            s->pending_generation = c->epoch;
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
        s->branch = s->size = NULL; /* Released with the pipeline. */
        if (s->pad)
            gst_object_unref(s->pad);
        s->pad = NULL;
        g_mutex_lock(&s->gate_lock);
        s->boundary = s->keyframe_wait = s->have_timestamp = false;
        s->occupant = s->pending_occupant = 0;
        s->first_seq = -1;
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
