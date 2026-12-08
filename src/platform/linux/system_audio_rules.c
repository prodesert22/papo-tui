#include "platform/linux/system_audio_rules.h"
#include <string.h>

static bool parse_number(const char *text, size_t length, uint64_t max, uint64_t *value)
{
    if (length == 0)
        return false;
    uint64_t number = 0;
    for (size_t i = 0; i < length; ++i) {
        if (text[i] < '0' || text[i] > '9')
            return false;
        unsigned digit = (unsigned)(text[i] - '0');
        if (number > (max - digit) / 10)
            return false;
        number = number * 10 + digit;
    }
    *value = number;
    return true;
}

bool system_audio_parse_serial(const char *text, uint32_t *serial)
{
    uint64_t number;
    if (!text || !parse_number(text, strlen(text), UINT32_MAX, &number))
        return false;
    *serial = (uint32_t)number;
    return true;
}

bool system_audio_parse_pid(const char *text, int32_t *pid)
{
    uint64_t number;
    if (!text || !parse_number(text, strlen(text), INT32_MAX, &number) || number == 0)
        return false;
    *pid = (int32_t)number;
    return true;
}

int32_t system_audio_stat_parent(const char *stat)
{
    /* "<pid> (<name>) <state> <parent> ...": the name is the only field that
     * can hold spaces or brackets, so the rest is found after the last one. */
    const char *name_end = stat ? strrchr(stat, ')') : NULL;
    if (!name_end || name_end[1] != ' ' || name_end[2] == '\0' || name_end[3] != ' ')
        return 0;
    const char *field = name_end + 4;
    size_t length = strcspn(field, " \n");
    uint64_t parent;
    return parse_number(field, length, INT32_MAX, &parent) ? (int32_t)parent : 0;
}

bool system_audio_server_is_pipewire(const char *server_name)
{
    return server_name && strstr(server_name, "PipeWire");
}

bool system_audio_stream_wanted(const char *serial_text, const char *pid_text, int32_t self,
                                system_audio_parent_fn parent_of, void *context, uint32_t *serial)
{
    uint32_t found;
    if (!system_audio_parse_serial(serial_text, &found))
        return false;
    int32_t pid;
    if (system_audio_parse_pid(pid_text, &pid)) {
        if (pid == self || parent_of(pid, context) == self)
            return false;
    }
    *serial = found;
    return true;
}

bool system_audio_table_set(system_audio_table *table, uint32_t index, uint32_t serial)
{
    for (size_t i = 0; i < table->count; ++i) {
        if (table->index[i] == index) {
            table->serial[i] = serial;
            return true;
        }
    }
    if (table->count == SYSTEM_AUDIO_LIMIT)
        return false;
    table->index[table->count] = index;
    table->serial[table->count++] = serial;
    return true;
}

void system_audio_table_remove(system_audio_table *table, uint32_t index)
{
    for (size_t i = 0; i < table->count; ++i) {
        if (table->index[i] != index)
            continue;
        size_t after = table->count - i - 1;
        memmove(&table->index[i], &table->index[i + 1], after * sizeof(table->index[0]));
        memmove(&table->serial[i], &table->serial[i + 1], after * sizeof(table->serial[0]));
        --table->count;
        return;
    }
}

size_t system_audio_table_serials(const system_audio_table *table, uint32_t *serials, size_t limit)
{
    size_t count = table->count < limit ? table->count : limit;
    if (count > 0)
        memcpy(serials, table->serial, count * sizeof(serials[0]));
    return count;
}
