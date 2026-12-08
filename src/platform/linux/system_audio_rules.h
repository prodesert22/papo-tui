#ifndef PAPO_SYSTEM_AUDIO_RULES_H
#define PAPO_SYSTEM_AUDIO_RULES_H
#include "platform/system_audio.h"
/* What decides which playback streams are followed, apart from the sound
 * server: reading the numbers the server writes as text, who started whom,
 * and the table of followed streams. Nothing here talks to the server, so
 * every rule can be tested without one. */

/* A whole number written in decimal digits only, as the server writes its
 * properties: no sign, no spaces, nothing after it. False for anything else,
 * including a number that does not fit. */
bool system_audio_parse_serial(const char *text, uint32_t *serial);
/* The same for a process id, which must also be above zero. */
bool system_audio_parse_pid(const char *text, int32_t *pid);

/* The parent process id from the text of /proc/<pid>/stat, or 0 when the text
 * does not have one. The program's name in that text may hold spaces and
 * brackets, so the fields are counted from its last closing bracket. */
int32_t system_audio_stat_parent(const char *stat);

/* Whether the server's name says PipeWire. Only PipeWire gives a capture of
 * one stream; a plain PulseAudio server ignores the target and would record
 * the microphone. */
bool system_audio_server_is_pipewire(const char *server_name);

/* The parent of a process, 0 when it is not known. */
typedef int32_t (*system_audio_parent_fn)(int32_t pid, void *context);

/* Whether a stream is to be followed, from the properties the server gave it:
 * it needs a usable serial, which is stored in *serial. A stream of this
 * process (self) or of one this process started is left out. A stream with no
 * usable process id is kept: nothing says whose it is. */
bool system_audio_stream_wanted(const char *serial_text, const char *pid_text, int32_t self,
                                system_audio_parent_fn parent_of, void *context, uint32_t *serial);

/* The followed streams: the server's index of each sink input and the serial
 * to capture it by. Never more than SYSTEM_AUDIO_LIMIT. */
typedef struct {
    uint32_t index[SYSTEM_AUDIO_LIMIT];
    uint32_t serial[SYSTEM_AUDIO_LIMIT];
    size_t count;
} system_audio_table;

/* Follows the stream at index with this serial, or updates it when already
 * followed. False when the table is full and the stream is new: it is not
 * followed. */
bool system_audio_table_set(system_audio_table *table, uint32_t index, uint32_t serial);
/* Stops following the stream at index; the others keep their order. */
void system_audio_table_remove(system_audio_table *table, uint32_t index);
/* Copies the serials in the order the streams were added, at most limit. */
size_t system_audio_table_serials(const system_audio_table *table, uint32_t *serials, size_t limit);
#endif
