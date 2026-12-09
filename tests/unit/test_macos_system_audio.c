/* The computer's sound on macOS: one stream, the whole output without this process. Capturing it
 * either brings samples or, without the Screen Recording permission (as on a CI runner), says it
 * failed; stopping ends the calls to the sink either way. */
#include "platform/system_audio.h"
#include <assert.h>
#include <glib.h>
#include <stdio.h>

static gint samples, failures;

static void sink(void *context, const float *data, size_t frames)
{
    assert(context == &samples);
    if (data && frames)
        g_atomic_int_inc(&samples);
    else
        g_atomic_int_inc(&failures);
}

int main(void)
{
    system_audio *audio = system_audio_open();
    assert(audio);
    uint32_t serials[SYSTEM_AUDIO_LIMIT];
    assert(system_audio_streams(audio, serials, SYSTEM_AUDIO_LIMIT) == 1 && serials[0] == 1);
    /* Only that stream, and one capture at a time. */
    assert(!system_audio_capture(audio, 2, sink, &samples));
    assert(system_audio_capture(audio, 1, sink, &samples));
    assert(!system_audio_capture(audio, 1, sink, &samples));
    gint64 deadline = g_get_monotonic_time() + 10000000;
    while (!g_atomic_int_get(&samples) && !g_atomic_int_get(&failures) &&
           g_get_monotonic_time() < deadline)
        g_usleep(10000);
    system_audio_capture_stop(audio, 1);
    gint after = g_atomic_int_get(&samples) + g_atomic_int_get(&failures);
    g_usleep(300000);
    assert(g_atomic_int_get(&samples) + g_atomic_int_get(&failures) == after);
    system_audio_close(audio);
    printf("system sound: %s\n", g_atomic_int_get(&samples)    ? "samples arrived"
                                 : g_atomic_int_get(&failures) ? "refused without permission"
                                                               : "nothing within 10 s");
    return 0;
}
