#include "platform/system_audio.h"

/* Where the sound server cannot give one program's sound apart, or the build
 * has no way to ask it (Windows, a build without libpulse, Termux). */
system_audio *system_audio_open(void)
{
    return NULL;
}

size_t system_audio_streams(system_audio *audio, uint32_t *serials, size_t limit)
{
    (void)audio;
    (void)serials;
    (void)limit;
    return 0;
}

void system_audio_close(system_audio *audio)
{
    (void)audio;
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
