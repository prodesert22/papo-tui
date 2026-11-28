/* Opens the tracker of other programs' playback streams, follows it for the
 * given seconds (default 2) and prints the serials once a second, one line per
 * stream, each block ended by "--". Exits 1 when the server cannot be
 * followed. Needs a running sound server. */
#include "platform/system_audio.h"
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
    int seconds = argc > 1 ? atoi(argv[1]) : 2;
    if (seconds < 1)
        seconds = 1;
    system_audio *audio = system_audio_open();
    if (!audio) {
        puts("no system audio");
        return 1;
    }
    for (int second = 0; second < seconds; ++second) {
        g_usleep(G_USEC_PER_SEC);
        uint32_t serials[SYSTEM_AUDIO_LIMIT];
        size_t count = system_audio_streams(audio, serials, SYSTEM_AUDIO_LIMIT);
        for (size_t i = 0; i < count; ++i)
            printf("%u\n", serials[i]);
        puts("--");
        fflush(stdout);
    }
    system_audio_close(audio);
    return 0;
}
