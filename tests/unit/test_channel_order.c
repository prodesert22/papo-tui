#include "model/conversation/channel_order.h"

#include <stdio.h>
#include <string.h>

#define CHECK(value)                                                                               \
    do {                                                                                           \
        if (!(value)) {                                                                            \
            fprintf(stderr, "check failed at line %d\n", __LINE__);                                \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

#define COUNT 8

/* name, type, position, parent's name ("" for none); a name stands for the ID. */
static json_t *channel(const char *name, const char *type, int position, const char *parent)
{
    json_t *c = json_pack("{s:s,s:s,s:i}", "id", name, "type", type, "position", position);
    if (c && json_object_set_new(c, "parent_id", *parent ? json_string(parent) : json_null())) {
        json_decref(c);
        return NULL;
    }
    return c;
}
/* The IDs in order, separated by spaces. */
static const char *names(const json_t *const *channels, size_t count)
{
    static char text[256];
    text[0] = 0;
    for (size_t i = 0; i < count; ++i) {
        strncat(text, i ? " " : "", sizeof(text) - strlen(text) - 1);
        strncat(text, json_string_value(json_object_get(channels[i], "id")),
                sizeof(text) - strlen(text) - 1);
    }
    return text;
}
static int owned(json_t **all, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        if (!all[i])
            return 1;
    return 0;
}
static void release(json_t **all, size_t count)
{
    for (size_t i = 0; i < count; ++i)
        json_decref(all[i]);
}

int main(void)
{
    /* By position alone: top, A, a1, a2, B, b1, b2, last. A channel that names
     * a category leaves the place its position gives it; the others stay with
     * the category before them, as every channel did before the field. */
    json_t *all[COUNT] = {
        channel("b2", "text", 7, ""),    channel("top", "text", 1, ""),
        channel("B", "category", 5, ""), channel("a2", "voice", 4, "B"),
        channel("A", "category", 2, ""), channel("b1", "text", 6, "A"),
        channel("a1", "text", 3, ""),    channel("last", "text", 8, "gone"),
    };
    CHECK(!owned(all, COUNT));
    const json_t *list[COUNT];
    for (size_t i = 0; i < COUNT; ++i)
        list[i] = all[i];
    channel_order(list, COUNT);
    /* a2 names B and b1 names A; last names a category that is not there. */
    CHECK(!strcmp(names(list, COUNT), "top A a1 b1 B a2 b2 last"));
    CHECK(!channel_order_category(list, COUNT, 0));
    CHECK(!channel_order_category(list, COUNT, 1));
    CHECK(channel_order_category(list, COUNT, 2) == list[1]);
    CHECK(channel_order_category(list, COUNT, 3) == list[1]);
    CHECK(channel_order_category(list, COUNT, 5) == list[4]);
    CHECK(channel_order_category(list, COUNT, 7) == list[4]);
    CHECK(!channel_order_category(list, COUNT, COUNT));
    CHECK(channel_order_parent(list, COUNT, list[3]) == list[1]);
    CHECK(!channel_order_parent(list, COUNT, list[2]));
    CHECK(!channel_order_parent(list, COUNT, list[7]));
    /* A category is never inside another, whatever it claims. */
    CHECK(!json_object_set_new(all[2], "parent_id", json_string("A")));
    CHECK(!channel_order_parent(list, COUNT, all[2]));
    channel_order(list, COUNT);
    CHECK(!strcmp(names(list, COUNT), "top A a1 b1 B a2 b2 last"));
    /* A channel naming a text channel is not in it. */
    CHECK(!json_object_set_new(all[0], "parent_id", json_string("top")));
    channel_order(list, COUNT);
    CHECK(!strcmp(names(list, COUNT), "top A a1 b1 B a2 b2 last"));
    /* Equal positions fall back to the ID, so the order never depends on input. */
    CHECK(!json_object_set_new(all[6], "position", json_integer(6)));
    CHECK(!json_object_set_new(all[5], "parent_id", json_null()));
    channel_order(list, COUNT);
    CHECK(!strcmp(names(list, COUNT), "top A B a2 a1 b1 b2 last"));
    channel_order(list, 0);
    release(all, COUNT);
    return 0;
}
