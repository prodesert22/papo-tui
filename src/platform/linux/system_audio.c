#include "platform/system_audio.h"
#include "platform/linux/system_audio_rules.h"
#include <glib.h>
#include <pulse/pulseaudio.h>
#include <stdio.h>
#include <unistd.h>

/* How long system_audio_open waits for the server to connect and name itself. */
#define SERVER_WAIT_MICROSECONDS G_USEC_PER_SEC

typedef enum { SERVER_PENDING, SERVER_ACCEPTED, SERVER_REFUSED } server_decision;

/* Owner of everything below: the handle returned by system_audio_open, freed
 * by system_audio_close. The sound server's callbacks run on the mainloop
 * thread; lock guards the decision and the table, which other threads read. */
struct system_audio {
    pa_threaded_mainloop *loop;
    pa_context *context;
    int32_t self;
    GMutex lock;
    GCond decided;
    server_decision decision;
    system_audio_table table;
};

static int32_t process_parent(int32_t pid, void *context)
{
    (void)context;
    char path[32], text[1024];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    FILE *file = fopen(path, "r");
    if (!file)
        return 0;
    size_t length = fread(text, 1, sizeof(text) - 1, file);
    fclose(file);
    text[length] = '\0';
    return system_audio_stat_parent(text);
}

static void decide(system_audio *audio, server_decision decision)
{
    g_mutex_lock(&audio->lock);
    audio->decision = decision;
    if (decision == SERVER_REFUSED)
        audio->table.count = 0;
    g_cond_broadcast(&audio->decided);
    g_mutex_unlock(&audio->lock);
}

static void sink_input_info(pa_context *context, const pa_sink_input_info *info, int eol,
                            void *userdata)
{
    (void)context;
    system_audio *audio = userdata;
    if (eol || !info)
        return;
    uint32_t serial;
    bool wanted =
        system_audio_stream_wanted(pa_proplist_gets(info->proplist, "object.serial"),
                                   pa_proplist_gets(info->proplist, PA_PROP_APPLICATION_PROCESS_ID),
                                   audio->self, process_parent, NULL, &serial);
    g_mutex_lock(&audio->lock);
    if (wanted)
        system_audio_table_set(&audio->table, info->index, serial);
    else
        system_audio_table_remove(&audio->table, info->index);
    g_mutex_unlock(&audio->lock);
}

static void sink_input_event(pa_context *context, pa_subscription_event_type_t type, uint32_t index,
                             void *userdata)
{
    system_audio *audio = userdata;
    if ((type & PA_SUBSCRIPTION_EVENT_FACILITY_MASK) != PA_SUBSCRIPTION_EVENT_SINK_INPUT)
        return;
    if ((type & PA_SUBSCRIPTION_EVENT_TYPE_MASK) == PA_SUBSCRIPTION_EVENT_REMOVE) {
        g_mutex_lock(&audio->lock);
        system_audio_table_remove(&audio->table, index);
        g_mutex_unlock(&audio->lock);
        return;
    }
    pa_operation *operation =
        pa_context_get_sink_input_info(context, index, sink_input_info, audio);
    if (operation)
        pa_operation_unref(operation);
}

static void server_info(pa_context *context, const pa_server_info *info, void *userdata)
{
    system_audio *audio = userdata;
    if (!info || !system_audio_server_is_pipewire(info->server_name)) {
        decide(audio, SERVER_REFUSED);
        return;
    }
    decide(audio, SERVER_ACCEPTED);
    /* Subscribe before listing, so a stream that starts in between is not missed;
     * both answers update the same table by the stream's index. */
    pa_context_set_subscribe_callback(context, sink_input_event, audio);
    pa_operation *operation =
        pa_context_subscribe(context, PA_SUBSCRIPTION_MASK_SINK_INPUT, NULL, NULL);
    if (operation)
        pa_operation_unref(operation);
    operation = pa_context_get_sink_input_info_list(context, sink_input_info, audio);
    if (operation)
        pa_operation_unref(operation);
}

static void context_state(pa_context *context, void *userdata)
{
    system_audio *audio = userdata;
    switch (pa_context_get_state(context)) {
    case PA_CONTEXT_READY: {
        pa_operation *operation = pa_context_get_server_info(context, server_info, audio);
        if (operation)
            pa_operation_unref(operation);
        else
            decide(audio, SERVER_REFUSED);
        break;
    }
    case PA_CONTEXT_FAILED:
    case PA_CONTEXT_TERMINATED:
        /* The server went away or never answered: what was followed is stale. */
        decide(audio, SERVER_REFUSED);
        break;
    case PA_CONTEXT_UNCONNECTED:
    case PA_CONTEXT_CONNECTING:
    case PA_CONTEXT_AUTHORIZING:
    case PA_CONTEXT_SETTING_NAME:
        break;
    }
}

void system_audio_close(system_audio *audio)
{
    if (!audio)
        return;
    if (audio->context) {
        pa_threaded_mainloop_lock(audio->loop);
        pa_context_set_state_callback(audio->context, NULL, NULL);
        pa_context_set_subscribe_callback(audio->context, NULL, NULL);
        pa_context_disconnect(audio->context);
        pa_context_unref(audio->context);
        pa_threaded_mainloop_unlock(audio->loop);
    }
    /* Stopped without its lock: the thread may be waiting for it. */
    pa_threaded_mainloop_stop(audio->loop);
    pa_threaded_mainloop_free(audio->loop);
    g_cond_clear(&audio->decided);
    g_mutex_clear(&audio->lock);
    g_free(audio);
}

system_audio *system_audio_open(void)
{
    system_audio *audio = g_new0(system_audio, 1);
    audio->self = (int32_t)getpid();
    g_mutex_init(&audio->lock);
    g_cond_init(&audio->decided);
    audio->loop = pa_threaded_mainloop_new();
    if (!audio->loop) {
        g_cond_clear(&audio->decided);
        g_mutex_clear(&audio->lock);
        g_free(audio);
        return NULL;
    }
    audio->context = pa_context_new(pa_threaded_mainloop_get_api(audio->loop), "Papo TUI");
    if (!audio->context || pa_threaded_mainloop_start(audio->loop) < 0) {
        if (audio->context) {
            pa_context_unref(audio->context);
            audio->context = NULL;
        }
        system_audio_close(audio);
        return NULL;
    }
    /* No autospawn: the program must not start a sound server of its own. */
    pa_threaded_mainloop_lock(audio->loop);
    pa_context_set_state_callback(audio->context, context_state, audio);
    int connected = pa_context_connect(audio->context, NULL, PA_CONTEXT_NOAUTOSPAWN, NULL);
    pa_threaded_mainloop_unlock(audio->loop);
    if (connected < 0) {
        system_audio_close(audio);
        return NULL;
    }

    gint64 deadline = g_get_monotonic_time() + SERVER_WAIT_MICROSECONDS;
    g_mutex_lock(&audio->lock);
    while (audio->decision == SERVER_PENDING &&
           g_cond_wait_until(&audio->decided, &audio->lock, deadline))
        ;
    bool accepted = audio->decision == SERVER_ACCEPTED;
    g_mutex_unlock(&audio->lock);
    if (!accepted) {
        system_audio_close(audio);
        return NULL;
    }
    return audio;
}

size_t system_audio_streams(system_audio *audio, uint32_t *serials, size_t limit)
{
    if (!audio || !serials)
        return 0;
    g_mutex_lock(&audio->lock);
    size_t count = system_audio_table_serials(&audio->table, serials, limit);
    g_mutex_unlock(&audio->lock);
    return count;
}

bool system_audio_capture(system_audio *audio, uint32_t serial, system_audio_sink sink,
                          void *context)
{
    (void)audio;
    (void)serial;
    (void)sink;
    (void)context;
    return false;
}

void system_audio_capture_stop(system_audio *audio, uint32_t serial)
{
    (void)audio;
    (void)serial;
}
