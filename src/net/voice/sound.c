/* The computer's sound, sent with a shared screen on an audio line of its own.
 *
 * What other programs play is taken program by program, each by the number
 * the sound server gives its stream, and mixed here: the whole output would
 * bring this program's own sound with it, and the people in the call would
 * hear themselves come back. A capture names its program and may be linked to
 * nothing else: when the program ends, the capture ends with an error instead
 * of being moved to the microphone.
 *
 * The captures and the mixer are a pipeline apart from the call, as the
 * screen's capture is, so that nothing of theirs can end the call. Their sound
 * enters the call through an appsrc, in a branch that encodes it and lasts as
 * long as the call: stopping and sharing again keeps one stream on one line. */
#include "net/voice/worker.h"
#include "platform/system_audio.h"
#include <gst/app/gstappsink.h>
#include <gst/app/gstappsrc.h>
#include <string.h>

#define SOUND_FORMAT "audio/x-raw,format=S16LE,layout=interleaved,rate=48000,channels=2"
#ifdef __APPLE__
/* macOS hands the whole output without this process to the program, which feeds it to the mixer
 * through an appsrc (platform/macos/system_audio.m). */
#define SOUND_SOURCE "appsrc"
#define SOUND_CAPTURE                                                                              \
    "appsrc name=program is-live=true format=time do-timestamp=true max-bytes=1920000 "            \
    "caps=audio/x-raw,format=F32LE,layout=interleaved,rate=48000,channels=2 ! "
#else
/* Linux captures each program's stream from the sound server. */
#define SOUND_SOURCE "pulsesrc"
#define SOUND_CAPTURE "pulsesrc name=program buffer-time=40000 latency-time=10000 ! "
#endif
#define SOUND_CHECK_US 300000
/* A capture that starts while the mixer runs brings its own delay; the mixer
 * waits this long for everyone from the start instead of dropping it. */
#define SOUND_LATENCY_NS 100000000
G_STATIC_ASSERT(G_N_ELEMENTS(((voice_audio *)0)->sound_sources) == SYSTEM_AUDIO_LIMIT);

static bool present(const char *factory)
{
    GstElementFactory *found = gst_element_factory_find(factory);
    if (found)
        gst_object_unref(found);
    return found != NULL;
}
static bool elements(void)
{
    return present("appsrc") && present("appsink") && present("audiomixer") &&
           present("audioconvert") && present("audioresample") && present("opusenc") &&
           present("rtpopuspay");
}
bool voice_sound_available(void)
{
    if (!elements() || !present(SOUND_SOURCE))
        return false;
    /* Asked once, when the worker starts: the server is there and can give
     * each program's sound apart. */
    system_audio *server = system_audio_open();
    system_audio_close(server);
    return server != NULL;
}

static GstPadProbeReturn gate(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    (void)info;
    voice_audio *a = data;
    return g_atomic_int_get(&a->sound_gate) ? GST_PAD_PROBE_OK : GST_PAD_PROBE_DROP;
}
/* The branch in the call: made with the first share that brings sound, kept
 * for the others. False when it cannot be made; the screen is shared without. */
static bool make_line(voice_audio *a)
{
    if (a->sound_branch)
        return true;
    GError *error = NULL;
    GstElement *branch = gst_parse_bin_from_description(
        /* A second of sound waits at most; older sound is of no use late. */
        "appsrc name=soundin is-live=true format=time do-timestamp=true min-latency=0 "
        "max-bytes=192000 leaky-type=downstream caps=" SOUND_FORMAT " ! "
        "queue max-size-time=200000000 max-size-buffers=0 max-size-bytes=0 leaky=downstream ! "
        "audioconvert ! audioresample ! opusenc audio-type=generic bitrate=128000 frame-size=20 ! "
        "rtpopuspay name=soundpay pt=111 ! "
        "capsfilter caps=application/x-rtp,media=audio,payload=(int)111,encoding-name=OPUS,"
        "clock-rate=48000,encoding-params=(string)2",
        true, &error);
    if (error) {
        voice_audio_diagnostic("screen sound: %s", error->message);
        g_error_free(error);
        if (branch)
            gst_object_unref(branch);
        return false;
    }
    GstPad *sink = gst_element_request_pad_simple(a->rtc, "sink_%u");
    GstPad *output = gst_element_get_static_pad(branch, "src");
    GstElement *pay = gst_bin_get_by_name(GST_BIN(branch), "soundpay");
    g_atomic_int_set(&a->sound_gate, false);
    gst_bin_add(GST_BIN(a->pipeline), branch);
    bool linked = sink && output && pay && gst_pad_link(output, sink) == GST_PAD_LINK_OK;
    if (linked) {
        gst_pad_add_probe(output, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST, gate,
                          a, NULL);
        g_object_get(sink, "transceiver", &a->sound_transceiver, NULL);
    }
    if (!linked || !a->sound_transceiver || !gst_element_sync_state_with_parent(branch)) {
        if (linked)
            gst_pad_unlink(output, sink);
        g_clear_object(&a->sound_transceiver);
        gst_element_set_state(branch, GST_STATE_NULL);
        gst_bin_remove(GST_BIN(a->pipeline), branch);
        if (sink) {
            gst_element_release_request_pad(a->rtc, sink);
            gst_object_unref(sink);
        }
        g_clear_object(&output);
        g_clear_object(&pay);
        voice_audio_diagnostic("screen sound: its line could not be made");
        return false;
    }
    /* Inactive until a share wants it: start sets it to send. */
    g_object_set(a->sound_transceiver, "direction", GST_WEBRTC_RTP_TRANSCEIVER_DIRECTION_INACTIVE,
                 NULL);
    a->sound_branch = branch;
    a->sound_sink = sink;
    a->sound_payload = gst_element_get_static_pad(pay, "src");
    gst_object_unref(output);
    gst_object_unref(pay);
    return true;
}

/* The mixed sound goes to the call's appsrc as it comes, stamped there on
 * arrival: the captures have their own clock. */
static void feed_free(gpointer data)
{
    gst_object_unref(data);
}
static GstFlowReturn forward(GstAppSink *sink, gpointer data)
{
    GstSample *sample = gst_app_sink_pull_sample(sink);
    if (!sample)
        return GST_FLOW_OK;
    GstBuffer *buffer = gst_buffer_copy(gst_sample_get_buffer(sample));
    gst_sample_unref(sample);
    if (buffer) {
        GST_BUFFER_PTS(buffer) = GST_BUFFER_DTS(buffer) = GST_CLOCK_TIME_NONE;
        gst_app_src_push_buffer(GST_APP_SRC(data), buffer);
    }
    return GST_FLOW_OK;
}
/* Ends an element away from the worker: a sound server that does not answer
 * must not stop the call's signalling with it. */
static void stop_apart(GstElement *element, gpointer data)
{
    (void)data;
    gst_element_set_state(element, GST_STATE_NULL);
}
/* macOS: the system stops calling the sink, then the reference it held goes. */
static void release_feed(voice_audio *a, size_t index)
{
#ifdef __APPLE__
    if (!a->sound_server || !a->sound_serials[index])
        return;
    system_audio_capture_stop(a->sound_server, a->sound_serials[index]);
    GstElement *program = gst_bin_get_by_name(GST_BIN(a->sound_sources[index]), "program");
    if (program) {
        gst_object_unref(program); /* The one taken here. */
        gst_object_unref(program); /* The capture's. */
    }
#else
    (void)a;
    (void)index;
#endif
}
static void remove_source(voice_audio *a, size_t index)
{
    release_feed(a, index);
    GstElement *source = a->sound_sources[index];
    GstElement *mix = gst_bin_get_by_name(GST_BIN(a->sound_capture), "mix");
    GstPad *output = gst_element_get_static_pad(source, "src");
    GstPad *input = output ? gst_pad_get_peer(output) : NULL;
    if (input) {
        gst_pad_unlink(output, input);
        if (mix)
            gst_element_release_request_pad(mix, input);
        gst_object_unref(input);
    }
    g_clear_object(&output);
    g_clear_object(&mix);
    gst_object_ref(source);
    gst_bin_remove(GST_BIN(a->sound_capture), source);
    gst_element_call_async(source, stop_apart, NULL, NULL);
    gst_object_unref(source);
    a->sound_sources[index] = a->sound_sources[--a->sound_count];
    a->sound_serials[index] = a->sound_serials[a->sound_count];
}
#ifdef __APPLE__
/* The system's samples, on its thread: into the appsrc, or an error when it could not capture. */
static void sound_push(void *context, const float *samples, size_t frames)
{
    GstElement *program = context;
    if (!samples) {
        GST_ELEMENT_ERROR(program, RESOURCE, OPEN_READ,
                          ("The system gave no sound to share; allow Screen Recording"), (NULL));
        return;
    }
    GstBuffer *buffer = gst_buffer_new_memdup(samples, frames * 2 * sizeof(float));
    if (buffer)
        gst_app_src_push_buffer(GST_APP_SRC(program), buffer);
}
#endif
/* One more sound into the mixer: a program's, or the tone of a test. */
static bool add_source(voice_audio *a, guint32 serial, bool test)
{
    if (a->sound_count == SYSTEM_AUDIO_LIMIT)
        return false;
    GError *error = NULL;
    GstElement *source = gst_parse_bin_from_description(
        test ? "audiotestsrc is-live=true freq=440 volume=0.4 ! capsfilter caps=" SOUND_FORMAT
             : SOUND_CAPTURE
            "audioconvert ! audioresample ! " SOUND_FORMAT " ! "
            "queue max-size-time=200000000 max-size-buffers=0 max-size-bytes=0 leaky=downstream",
        true, &error);
    if (error) {
        voice_audio_diagnostic("screen sound: %s", error->message);
        g_error_free(error);
        if (source)
            gst_object_unref(source);
        return false;
    }
#ifndef __APPLE__
    if (!test) {
        char target[16];
        snprintf(target, sizeof(target), "%u", serial);
        GstElement *program = gst_bin_get_by_name(GST_BIN(source), "program");
        /* The program's stream and nothing else: without the two refusals
         * the server links a capture whose program is gone to the default
         * source, which is the microphone. */
        GstStructure *properties = gst_structure_new(
            "props", "target.object", G_TYPE_STRING, target, "node.dont-reconnect", G_TYPE_STRING,
            "true", "node.dont-fallback", G_TYPE_STRING, "true", NULL);
        g_object_set(program, "stream-properties", properties, "client-name", "Papo TUI", NULL);
        gst_structure_free(properties);
        gst_object_unref(program);
    }
#endif
    GstElement *mix = gst_bin_get_by_name(GST_BIN(a->sound_capture), "mix");
    GstPad *input = mix ? gst_element_request_pad_simple(mix, "sink_%u") : NULL;
    GstPad *output = gst_element_get_static_pad(source, "src");
    gst_bin_add(GST_BIN(a->sound_capture), source);
    bool linked = input && output && gst_pad_link(output, input) == GST_PAD_LINK_OK;
    if (linked) {
        a->sound_sources[a->sound_count] = source;
        a->sound_serials[a->sound_count++] = serial;
        /* A capture that does not start says so on the bus: voice_sound_poll. */
        gst_element_sync_state_with_parent(source);
#ifdef __APPLE__
        /* The system's capture holds a reference to the appsrc it feeds until it stops. */
        GstElement *program = test ? NULL : gst_bin_get_by_name(GST_BIN(source), "program");
        if (program && !system_audio_capture(a->sound_server, serial, sound_push, program)) {
            GST_ELEMENT_ERROR(program, RESOURCE, OPEN_READ, ("No sound to share"), (NULL));
            gst_object_unref(program);
        }
#endif
    } else {
        if (input)
            gst_element_release_request_pad(mix, input);
        gst_bin_remove(GST_BIN(a->sound_capture), source);
    }
    g_clear_object(&input);
    g_clear_object(&output);
    g_clear_object(&mix);
    return linked;
}
static void stop_capture(voice_audio *a)
{
    for (size_t i = 0; i < a->sound_count; ++i)
        release_feed(a, i);
    if (a->sound_capture) {
        gst_element_set_state(a->sound_capture, GST_STATE_NULL);
        gst_object_unref(a->sound_capture);
        a->sound_capture = NULL;
    }
    a->sound_count = a->sound_refused_count = 0;
    system_audio_close(a->sound_server);
    a->sound_server = NULL;
}
bool voice_sound_start(voice_audio *a, bool test)
{
    if (!a->pipeline || !a->rtc || a->sound_capture || !elements() ||
        (test && !present("audiotestsrc")) || !make_line(a))
        return false;
    if (!test && !(a->sound_server = system_audio_open())) {
        voice_audio_diagnostic("screen sound: the sound server gives no program's sound apart");
        return false;
    }
    GError *error = NULL;
    a->sound_capture = gst_parse_launch(
        /* The mixer runs by itself, giving silence while no program plays, and does not
         * wait for a program that is paused. */
        "audiomixer name=mix force-live=true ignore-inactive-pads=true "
        "min-upstream-latency=" G_STRINGIFY(
            SOUND_LATENCY_NS) " ! " SOUND_FORMAT " ! appsink name=out max-buffers=20 drop=true "
                              "sync=false enable-last-sample=false",
        &error);
    if (error) {
        voice_audio_diagnostic("screen sound: %s", error->message);
        g_error_free(error);
        stop_capture(a);
        return false;
    }
    GstElement *out = gst_bin_get_by_name(GST_BIN(a->sound_capture), "out");
    GstAppSinkCallbacks forwarding = {.new_sample = forward};
    /* The capture's threads own the reference to the appsrc they feed. */
    gst_app_sink_set_callbacks(GST_APP_SINK(out), &forwarding,
                               gst_bin_get_by_name(GST_BIN(a->sound_branch), "soundin"), feed_free);
    gst_object_unref(out);
    if (test)
        add_source(a, 0, true);
    if (gst_element_set_state(a->sound_capture, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        stop_capture(a);
        return false;
    }
    a->sound_checked = 0;
    g_object_set(a->sound_transceiver, "direction", GST_WEBRTC_RTP_TRANSCEIVER_DIRECTION_SENDONLY,
                 NULL);
    voice_audio_diagnostic("screen sound: %s", test ? "a test tone" : "what other programs play");
    return true;
}
GstPad *voice_sound_payload(voice_audio *a)
{
    return a->sound_capture ? a->sound_payload : NULL;
}
void voice_sound_stop(voice_audio *a)
{
    g_atomic_int_set(&a->sound_gate, false);
    bool sent = a->sound_capture != NULL;
    stop_capture(a);
    /* The line stays, inactive, for the next share. */
    if (sent && a->sound_transceiver)
        g_object_set(a->sound_transceiver, "direction",
                     GST_WEBRTC_RTP_TRANSCEIVER_DIRECTION_INACTIVE, NULL);
}
void voice_sound_answered(voice_audio *a)
{
    if (!a->sound_capture || !a->sound_transceiver || g_atomic_int_get(&a->sound_gate))
        return;
    GstWebRTCRTPTransceiverDirection current = GST_WEBRTC_RTP_TRANSCEIVER_DIRECTION_NONE;
    g_object_get(a->sound_transceiver, "current-direction", &current, NULL);
    /* An answer to an offer from before the share leaves the line as it was. */
    if (current != GST_WEBRTC_RTP_TRANSCEIVER_DIRECTION_SENDONLY &&
        current != GST_WEBRTC_RTP_TRANSCEIVER_DIRECTION_SENDRECV)
        return;
    g_atomic_int_set(&a->sound_gate, true);
    voice_audio_diagnostic("screen sound: sending");
}
static bool refused(const voice_audio *a, guint32 serial)
{
    for (size_t i = 0; i < a->sound_refused_count; ++i)
        if (a->sound_refused[i] == serial)
            return true;
    return false;
}
static bool listed(const guint32 *serials, size_t count, guint32 serial)
{
    for (size_t i = 0; i < count; ++i)
        if (serials[i] == serial)
            return true;
    return false;
}
/* A capture that failed: its program ended, or the server refused it. It is
 * taken out, and not tried again for as long as the server still lists it. */
static void source_failed(voice_audio *a, GstObject *from, const char *reason)
{
    for (size_t i = 0; i < a->sound_count; ++i) {
        if (from != GST_OBJECT(a->sound_sources[i]) &&
            !gst_object_has_as_ancestor(from, GST_OBJECT(a->sound_sources[i])))
            continue;
        voice_audio_diagnostic("screen sound: program %u left: %s", a->sound_serials[i], reason);
        if (a->sound_refused_count < SYSTEM_AUDIO_LIMIT)
            a->sound_refused[a->sound_refused_count++] = a->sound_serials[i];
        remove_source(a, i);
        return;
    }
}
void voice_sound_poll(voice_audio *a)
{
    if (!a->sound_capture)
        return;
    GstBus *bus = gst_element_get_bus(a->sound_capture);
    GstMessage *message;
    while ((message = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR))) {
        GError *error = NULL;
        gst_message_parse_error(message, &error, NULL);
        source_failed(a, GST_MESSAGE_SRC(message), error ? error->message : "error");
        g_clear_error(&error);
        gst_message_unref(message);
    }
    gst_object_unref(bus);
    gint64 now = g_get_monotonic_time();
    if (!a->sound_server || now < a->sound_checked + SOUND_CHECK_US)
        return;
    a->sound_checked = now;
    guint32 playing[SYSTEM_AUDIO_LIMIT];
    size_t count = system_audio_streams(a->sound_server, playing, SYSTEM_AUDIO_LIMIT);
    /* Programs that stopped playing take their capture along. */
    for (size_t i = a->sound_count; i > 0; --i)
        if (!listed(playing, count, a->sound_serials[i - 1])) {
            voice_audio_diagnostic("screen sound: program %u stopped", a->sound_serials[i - 1]);
            remove_source(a, i - 1);
        }
    for (size_t i = a->sound_refused_count; i > 0; --i)
        if (!listed(playing, count, a->sound_refused[i - 1]))
            a->sound_refused[i - 1] = a->sound_refused[--a->sound_refused_count];
    for (size_t i = 0; i < count; ++i)
        if (!listed(a->sound_serials, a->sound_count, playing[i]) && !refused(a, playing[i]) &&
            add_source(a, playing[i], false))
            voice_audio_diagnostic("screen sound: program %u", playing[i]);
}
bool voice_sound_error(voice_audio *a, GstMessage *message)
{
    GstObject *source = GST_MESSAGE_SRC(message);
    if (!a->sound_branch || !source ||
        (source != GST_OBJECT(a->sound_branch) &&
         !gst_object_has_as_ancestor(source, GST_OBJECT(a->sound_branch))))
        return false;
    /* The encoder's own failure: the sound ends and the screen goes on. */
    GError *error = NULL;
    gst_message_parse_error(message, &error, NULL);
    voice_audio_diagnostic("screen sound failed: %s", error ? error->message : "error");
    g_clear_error(&error);
    g_atomic_int_set(&a->sound_gate, false);
    stop_capture(a);
    return true;
}
void voice_sound_close(voice_audio *a)
{
    g_atomic_int_set(&a->sound_gate, false);
    stop_capture(a);
    /* The branch belongs to the call's pipeline and ends with it. */
    a->sound_branch = NULL;
    g_clear_object(&a->sound_payload);
    g_clear_object(&a->sound_sink);
    g_clear_object(&a->sound_transceiver);
}
