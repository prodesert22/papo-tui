#ifndef PAPO_SYSTEM_AUDIO_H
#define PAPO_SYSTEM_AUDIO_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
/* The sound other programs are playing, for sharing the computer's sound in a
 * call. It is taken program by program and never from the whole output, where
 * this program's own sound is mixed in: the people in the call would hear
 * themselves come back. A sound server that cannot give one program's sound
 * apart has no system audio here (Linux: PipeWire with its PulseAudio
 * service; plain PulseAudio and Windows have none yet). */
typedef struct system_audio system_audio;
#define SYSTEM_AUDIO_LIMIT 16
/* Connects to the sound server and starts following what plays. NULL when
 * there is no such server or it cannot do this. Does not block for long: the
 * list fills as the server answers. */
system_audio *system_audio_open(void);
/* The playback streams of other programs as they are now, by the serial
 * number the server gives each (PipeWire's object.serial), at most limit of
 * them. Never this process's streams nor those of the processes it started.
 * Any thread. */
size_t system_audio_streams(system_audio *audio, uint32_t *serials, size_t limit);
/* macOS gives the whole output without this process as one stream, and its samples come from
 * the system instead of from a capture of the sound server: 48 kHz stereo, interleaved floats.
 * The sink runs on the system's thread; samples NULL tells that the capture failed. Elsewhere
 * there is no such stream and system_audio_capture returns false. */
typedef void (*system_audio_sink)(void *context, const float *samples, size_t frames);
bool system_audio_capture(system_audio *audio, uint32_t serial, system_audio_sink sink,
                          void *context);
/* Stops that capture; the sink is not called any more once this returns. */
void system_audio_capture_stop(system_audio *audio, uint32_t serial);
void system_audio_close(system_audio *audio);
#endif
