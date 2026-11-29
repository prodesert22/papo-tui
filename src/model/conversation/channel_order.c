#include "model/conversation/channel_order.h"
#include "model/conversation/history.h"
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

static const char *text(const json_t *object, const char *key)
{
    const char *value = json_string_value(json_object_get(object, key));
    return value ? value : "";
}
static bool category(const json_t *channel)
{
    return !strcmp(text(channel, "type"), "category");
}
static int by_position(const void *a, const void *b)
{
    const json_t *x = *(const json_t *const *)a, *y = *(const json_t *const *)b;
    json_int_t p = json_integer_value(json_object_get(x, "position")),
               q = json_integer_value(json_object_get(y, "position"));
    return p < q ? -1 : p > q ? 1 : strcmp(text(x, "id"), text(y, "id"));
}
const json_t *channel_order_parent(const json_t *const *channels, size_t count,
                                   const json_t *channel)
{
    const char *parent = text(channel, "parent_id");
    if (!*parent || category(channel))
        return NULL;
    for (size_t i = 0; i < count; ++i)
        if (category(channels[i]) && !strcmp(text(channels[i], "id"), parent))
            return channels[i];
    return NULL;
}
void channel_order(const json_t **channels, size_t count)
{
    qsort(channels, count, sizeof(*channels), by_position);
    if (count > HISTORY_CHANNEL_LIMIT)
        return;
    const json_t *owner[HISTORY_CHANNEL_LIMIT], *ordered[HISTORY_CHANNEL_LIMIT];
    const json_t *before = NULL;
    for (size_t i = 0; i < count; ++i) {
        owner[i] = NULL;
        if (category(channels[i])) {
            before = channels[i];
            continue;
        }
        owner[i] = channel_order_parent(channels, count, channels[i]);
        if (!owner[i])
            owner[i] = before;
    }
    size_t next = 0;
    for (size_t i = 0; i < count; ++i)
        if (!category(channels[i]) && !owner[i])
            ordered[next++] = channels[i];
    for (size_t i = 0; i < count; ++i) {
        if (!category(channels[i]))
            continue;
        ordered[next++] = channels[i];
        for (size_t j = 0; j < count; ++j)
            if (!category(channels[j]) && owner[j] == channels[i])
                ordered[next++] = channels[j];
    }
    memcpy(channels, ordered, count * sizeof(*channels));
}
const json_t *channel_order_category(const json_t *const *channels, size_t count, size_t index)
{
    if (index >= count || category(channels[index]))
        return NULL;
    while (index--)
        if (category(channels[index]))
            return channels[index];
    return NULL;
}
