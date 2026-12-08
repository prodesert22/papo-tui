#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "ui/components/emoji_picker.h"
#include "model/text/emoji_catalog.h"
#include "model/text/emoji_usage.h"
#include "model/text/translation.h"
#include "net/clock.h"
#include "net/gif_search.h"
#include "ui/components/theme.h"
#include "ui/input/shortcuts.h"
#include <glib.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct {
    uint32_t id;
    uint64_t uses;
    size_t order;
    int quality;
} emoji_match;
struct emoji_picker {
    chat_assets *assets;
    icon_view *icons;
    WINDOW *window;
    text_buffer search;
    emoji_match *matches;
    emoji_usage *usage;
    char **unicode_search, **unicode_names;
    size_t count, selected, first;
    uint64_t revision, generation;
    bool open, server, gif, suggesting, dismissed, reaction;
    auth_client *gif_auth; /* Borrowed; the search itself is created on first use. */
    gif_search *gifs;
    gif_state gif_seen;
    size_t gif_seen_count;
    json_t *reaction_choice;
    size_t start, end;
    int focus, columns, rows, left, top, width, height, tile_width, tile_height, image_rows;
    char channel[37], selected_key[160], error[160];
};
static char *fold(const char *text)
{
    char *lower = g_utf8_casefold(text, -1);
    char *normal = lower ? g_utf8_normalize(lower, -1, G_NORMALIZE_ALL) : NULL;
    g_free(lower);
    if (!normal)
        return NULL;
    char *result = g_malloc(strlen(normal) + 1), *out = result;
    for (const char *p = normal; *p; p = g_utf8_next_char(p)) {
        gunichar c = g_utf8_get_char(p);
        if (g_unichar_combining_class(c))
            continue;
        out += g_unichar_to_utf8(c == '_' || c == '-' ? ' ' : c, out);
    }
    *out = 0;
    g_free(normal);
    return result;
}
static const char *item_name(emoji_picker *p, uint32_t id)
{
    if (id & ICON_CUSTOM) {
        const server_emoji *e = chat_assets_emoji(p->assets, (id & ~ICON_CUSTOM) - 1);
        return e ? e->name : "";
    }
    const unicode_emoji *e = emoji_catalog_get(id - 1);
    return e ? e->name : "";
}
static const char *item_key(emoji_picker *p, uint32_t id)
{
    if (id & ICON_CUSTOM) {
        const server_emoji *e = chat_assets_emoji(p->assets, (id & ~ICON_CUSTOM) - 1);
        return e ? e->id : "";
    }
    const unicode_emoji *e = emoji_catalog_get(id - 1);
    return e ? e->text : "";
}
/* An emoji's other names as they are typed, each after a space:
 * " :+1: :thumbup:". Names that do not fit are left out whole. */
static void alias_list(const unicode_emoji *e, char *out, size_t size)
{
    size_t used = 0;
    *out = 0;
    for (const char *alias = e ? e->aliases : ""; *alias;) {
        size_t length = strcspn(alias, " ");
        int written = snprintf(out + used, size - used, " :%.*s:", (int)length, alias);
        if (written < 0 || (size_t)written >= size - used) {
            out[used] = 0;
            return;
        }
        used += (size_t)written;
        alias += length + strspn(alias + length, " ");
    }
}
/* Every name that types the item: ":thumbsup: :+1: :thumbup: :thumbs_up:".
 * The aliases fill what the name leaves of out, so one that does not fit is
 * left out whole instead of being cut. */
static void item_names(emoji_picker *p, uint32_t id, char *out, size_t size)
{
    int written = snprintf(out, size, ":%s:", item_name(p, id));
    if (written < 0 || (size_t)written >= size)
        return;
    alias_list(id & ICON_CUSTOM ? NULL : emoji_catalog_get(id - 1), out + written,
               size - (size_t)written);
}
static void remember(emoji_picker *p)
{
    if (p->gif)
        return;
    snprintf(p->selected_key, sizeof(p->selected_key), "%s",
             p->selected < p->count ? item_key(p, p->matches[p->selected].id) : "");
}
static void usage_key(emoji_picker *p, uint32_t id, char key[164])
{
    snprintf(key, 164, "%c:%s", id & ICON_CUSTOM ? 'c' : 'u', item_key(p, id));
}
static int compare_matches(const void *a, const void *b)
{
    const emoji_match *x = a, *y = b;
    /* A complete name is a shortcut: it leads whatever is used more often. */
    if (!x->quality != !y->quality)
        return x->quality ? 1 : -1;
    if (x->uses != y->uses)
        return x->uses > y->uses ? -1 : 1;
    if (x->quality != y->quality)
        return x->quality < y->quality ? -1 : 1;
    return x->order < y->order ? -1 : x->order != y->order;
}
/* Whether query begins name once the spaces of name are skipped, so that
 * "pointup" meets "point up"; whole tells that it also ends it. */
static bool joined_prefix(const char *name, size_t length, const char *query, bool *whole)
{
    size_t at = 0;
    for (; *query; ++query) {
        while (at < length && name[at] == ' ')
            ++at;
        if (at == length || name[at++] != *query)
            return false;
    }
    while (at < length && name[at] == ' ')
        ++at;
    *whole = at == length;
    return true;
}
/* How a folded query meets one folded name: 0 is the whole name, 1 its
 * beginning, 2 another part of it and 3 none of it. joined is the query
 * without its spaces: it may run over the words of the name from the start
 * of any of them. */
static int name_quality(const char *name, size_t length, const char *query, const char *joined)
{
    size_t size = strlen(query);
    int best = 3;
    if (size <= length && !memcmp(name, query, size))
        best = size == length ? 0 : 1;
    else if (g_strstr_len(name, (gssize)length, query))
        best = 2;
    for (size_t at = 0; *joined && best && at < length; ++at) {
        bool whole;
        if (name[at] == ' ' || (at && name[at - 1] != ' ') ||
            !joined_prefix(name + at, length - at, joined, &whole))
            continue;
        int quality = at ? 2 : whole ? 0 : 1;
        if (quality < best)
            best = quality;
    }
    return best;
}
/* The best match among folded names, one per line; what else the search
 * covers, such as keywords, counts as 3. */
static int names_quality(const char *names, const char *query, const char *joined)
{
    int best = *query ? 3 : 0;
    for (const char *name = names; *name && best;) {
        size_t length = strcspn(name, "\n");
        int quality = name_quality(name, length, query, joined);
        if (quality < best)
            best = quality;
        name += length + (name[length] == '\n');
    }
    return best;
}
static void free_index(char **index, size_t count)
{
    for (size_t i = 0; index && i < count; ++i)
        g_free(index[i]);
    free(index);
}
/* Adds the folded form of one name and its line end; false when it cannot. */
static bool add_folded(GString *names, const char *name, size_t length)
{
    char *copy = g_strndup(name, length), *folded = fold(copy);
    g_free(copy);
    if (!folded)
        return false;
    g_string_append_printf(names, "%s\n", folded);
    g_free(folded);
    return true;
}
/* The folded names an emoji answers to, one per line: its Discord name, the
 * aliases and the CLDR names. Caller g_free(). */
static char *folded_names(const unicode_emoji *e)
{
    GString *names = g_string_new(NULL);
    bool ok = add_folded(names, e->name, strlen(e->name)) &&
              add_folded(names, e->portuguese, strlen(e->portuguese)) &&
              add_folded(names, e->english, strlen(e->english));
    for (const char *alias = e->aliases; ok && *alias;) {
        size_t length = strcspn(alias, " ");
        ok = add_folded(names, alias, length);
        alias += length + strspn(alias + length, " ");
    }
    return g_string_free(names, !ok);
}
static bool prepare_search(emoji_picker *p)
{
    if (p->unicode_search)
        return true;
    size_t count = emoji_catalog_count();
    char **index = calloc(count, sizeof(*index)), **names = calloc(count, sizeof(*names));
    bool ok = index && names;
    for (size_t i = 0; ok && i < count; ++i) {
        const unicode_emoji *e = emoji_catalog_get(i);
        char *words = g_strdup_printf("%s %s %s %s %s %s", e->name, e->aliases, e->portuguese,
                                      e->english, e->keywords, e->text);
        index[i] = words ? fold(words) : NULL;
        g_free(words);
        names[i] = folded_names(e);
        ok = index[i] && names[i];
    }
    if (!ok) {
        free_index(index, count);
        free_index(names, count);
        return false;
    }
    p->unicode_search = index;
    p->unicode_names = names;
    return true;
}
static void update_matches(emoji_picker *p)
{
    if ((p->suggesting || !p->server) && !prepare_search(p)) {
        p->count = 0;
        snprintf(p->error, sizeof(p->error), _("Não foi possível carregar a busca de emojis."));
        return;
    }
    char query[TEXT_UTF8_BYTES];
    text_encode(&p->search, query);
    /* A name may be searched as it is written in a message, as in :+1:. */
    char *end = query + strlen(query);
    while (end > query && end[-1] == ':')
        *--end = 0;
    char *normalized = fold(query + strspn(query, ":"));
    /* The underscores of a name may be left out: pointup finds point_up. */
    char *joined = g_strdup(normalized ? normalized : ""), *tail = joined;
    for (const char *c = joined; *c; ++c)
        if (*c != ' ')
            *tail++ = *c;
    *tail = 0;
    p->count = 0;
    size_t unicode_count = emoji_catalog_count(), custom_count = chat_assets_emoji_count(p->assets);
    size_t count = p->suggesting ? unicode_count + custom_count
                   : p->server   ? custom_count
                                 : unicode_count;
    for (size_t i = 0; i < count; ++i) {
        bool custom = p->suggesting ? i >= unicode_count : p->server;
        size_t index = custom ? (p->suggesting ? i - unicode_count : i) : emoji_catalog_order(i);
        uint32_t id = (uint32_t)(index + 1) | (custom ? ICON_CUSTOM : 0);
        const unicode_emoji *e = !custom ? emoji_catalog_get(index) : NULL;
        char *candidate = e ? p->unicode_search[index] : fold(item_name(p, id));
        int quality =
            candidate && normalized
                ? names_quality(e ? p->unicode_names[index] : candidate, normalized, joined)
                : 3;
        if (candidate && normalized && (quality < 3 || strstr(candidate, normalized))) {
            char key[164];
            usage_key(p, id, key);
            p->matches[p->count++] =
                (emoji_match){id, emoji_usage_count(p->usage, key), i, quality};
        }
        if (!e)
            g_free(candidate);
    }
    g_free(normalized);
    g_free(joined);
    qsort(p->matches, p->count, sizeof(*p->matches), compare_matches);
    p->selected = 0;
    for (size_t i = 0; i < p->count; ++i)
        if (!strcmp(item_key(p, p->matches[i].id), p->selected_key)) {
            p->selected = i;
            break;
        }
    if (p->first > p->selected)
        p->first = p->selected;
    p->revision = chat_assets_emoji_revision(p->assets);
    remember(p);
}
emoji_picker *emoji_picker_create(chat_assets *assets, icon_view *icons, const char *instance,
                                  const char *user)
{
    emoji_picker *p = calloc(1, sizeof(*p));
    if (!p)
        return NULL;
    p->matches = calloc(emoji_catalog_count() + 500, sizeof(*p->matches));
    if (!p->matches) {
        free(p);
        return NULL;
    }
    p->assets = assets;
    p->icons = icons;
    p->usage = emoji_usage_create(instance, user);
    p->start = SIZE_MAX;
    return p;
}
void emoji_picker_destroy(emoji_picker *p)
{
    if (p) {
        if (p->window)
            delwin(p->window);
        free_index(p->unicode_search, emoji_catalog_count());
        free_index(p->unicode_names, emoji_catalog_count());
        free(p->matches);
        gif_search_destroy(p->gifs);
        json_decref(p->reaction_choice);
        emoji_usage_destroy(p->usage);
        free(p);
    }
}
void emoji_picker_gifs(emoji_picker *p, auth_client *auth)
{
    if (p)
        p->gif_auth = auth;
}
static uint64_t now_ms(void)
{
    uint64_t now = 0;
    net_now_ms(&now);
    return now;
}
/* The GIF source shows what the search returned; typing asks for a new search. */
static void gif_query(emoji_picker *p)
{
    char query[TEXT_UTF8_BYTES];
    text_encode(&p->search, query);
    p->count = p->selected = p->first = 0;
    p->error[0] = 0;
    gif_search_request(p->gifs, query, now_ms());
    p->gif_seen = gif_search_state(p->gifs);
    p->gif_seen_count = 0;
}
static void select_source(emoji_picker *p, int source)
{
    /* The transfer directory is only created once someone asks for GIFs. */
    if (source == 2 && !p->gifs && p->gif_auth && !p->reaction)
        p->gifs = gif_search_create(p->gif_auth);
    if (source == 2 && (!p->gifs || p->reaction))
        source = 1;
    p->server = source == 1;
    p->gif = source == 2;
    p->selected_key[0] = 0;
    p->first = 0;
    if (p->gif)
        gif_query(p);
    else
        update_matches(p);
}
bool emoji_picker_open(const emoji_picker *p)
{
    return p && p->open;
}
void emoji_picker_close(emoji_picker *p)
{
    if (!p)
        return;
    /* The GIF source belongs to the open picker: left on, completing a :name:
     * would insert the GIF last selected instead of the emoji. */
    p->open = p->suggesting = p->reaction = p->gif = false;
    if (p->window) {
        delwin(p->window);
        p->window = NULL;
    }
}
void emoji_picker_show(emoji_picker *p, const char *channel, uint64_t generation)
{
    if (!p)
        return;
    emoji_picker_close(p);
    p->open = true;
    p->reaction = false;
    json_decref(p->reaction_choice);
    p->reaction_choice = NULL;
    p->focus = 0;
    text_clear(&p->search);
    p->selected_key[0] = 0;
    p->selected = p->first = 0;
    p->error[0] = 0;
    snprintf(p->channel, sizeof(p->channel), "%s", channel);
    p->generation = generation;
    chat_assets_emojis_request(p->assets, false);
    update_matches(p);
}
void emoji_picker_reaction(emoji_picker *p, const char *channel, uint64_t generation)
{
    emoji_picker_show(p, channel, generation);
    if (p)
        p->reaction = true;
}
json_t *emoji_picker_take_reaction(emoji_picker *p)
{
    json_t *choice = p ? p->reaction_choice : NULL;
    if (p)
        p->reaction_choice = NULL;
    return choice;
}

bool emoji_picker_update(emoji_picker *p, chat_assets *assets, const char *channel,
                         uint64_t generation)
{
    if (!p)
        return false;
    bool open = p->open || p->suggesting;
    if (p->assets != assets || strcmp(p->channel, channel) || p->generation != generation) {
        emoji_picker_close(p);
        p->dismissed = false;
        p->start = SIZE_MAX;
        snprintf(p->channel, sizeof(p->channel), "%s", channel);
        p->generation = generation;
    }
    p->assets = assets;
    if (p->open && p->gif && p->gifs) {
        bool changed = gif_search_poll(p->gifs, now_ms());
        size_t count = gif_search_count(p->gifs);
        gif_state state = gif_search_state(p->gifs);
        if (changed || state != p->gif_seen || count != p->gif_seen_count) {
            p->gif_seen = state;
            p->gif_seen_count = count;
            p->count = count;
            if (p->selected >= count)
                p->selected = count ? count - 1 : 0;
            snprintf(p->error, sizeof(p->error), "%s",
                     state == GIF_SEARCH_FAILED ? gif_search_error(p->gifs) : "");
            return true;
        }
        return open != (p->open || p->suggesting);
    }
    if ((p->open || p->suggesting) && p->revision != chat_assets_emoji_revision(assets)) {
        update_matches(p);
        return true;
    }
    return open != (p->open || p->suggesting);
}
bool emoji_picker_suggesting(const emoji_picker *p)
{
    return p && p->suggesting;
}
void emoji_picker_dismiss(emoji_picker *p)
{
    if (p) {
        emoji_picker_close(p);
        p->dismissed = true;
    }
}
static bool word(uint32_t c)
{
    return g_unichar_isalnum(c) || c == '_' || c == '-' || c == '+' || c == '.';
}
/* The colon at index colon ends a server emoji's :name:, as completing one
 * inserts, so another completion may start right after it. */
static bool ends_server_emoji(const emoji_picker *p, const text_buffer *b, size_t colon)
{
    for (size_t i = 0; i < chat_assets_emoji_count(p->assets); ++i) {
        text_buffer name;
        if (!text_decode(&name, chat_assets_emoji(p->assets, i)->name) || !name.length ||
            name.length + 1 > colon)
            continue;
        size_t start = colon - name.length;
        if (b->data[start - 1] == ':' &&
            !memcmp(b->data + start, name.data, name.length * sizeof(*b->data)))
            return true;
    }
    return false;
}
bool emoji_picker_suggest(emoji_picker *p, text_buffer *b, bool enabled)
{
    if (!p || p->open)
        return false;
    bool was = p->suggesting;
    if (!b || !enabled || text_selection(b, NULL, NULL)) {
        emoji_picker_close(p);
        return was;
    }
    size_t at = b->cursor;
    while (at && word(b->data[at - 1]))
        --at;
    if (!at || b->data[at - 1] != ':' ||
        (at > 1 && (word(b->data[at - 2]) || b->data[at - 2] == '/' || b->data[at - 2] == '\\' ||
                    (b->data[at - 2] == ':' && !ends_server_emoji(p, b, at - 2)))) ||
        icons_literal(b->data, at - 1)) {
        emoji_picker_close(p);
        p->dismissed = false;
        p->start = SIZE_MAX;
        return was;
    }
    text_buffer query = {0};
    query.length = query.cursor = b->cursor - at;
    memcpy(query.data, b->data + at, query.length * sizeof(*query.data));
    bool changed = p->start != at - 1 || query.length != p->search.length ||
                   memcmp(query.data, p->search.data, query.length * sizeof(*query.data));
    if (changed) {
        p->dismissed = false;
        p->selected = p->first = 0;
        p->selected_key[0] = p->error[0] = 0;
    }
    p->search = query;
    p->start = at - 1;
    p->end = b->cursor;
    while (p->end < b->length && word(b->data[p->end]))
        ++p->end;
    if (p->end < b->length && b->data[p->end] == ':')
        ++p->end;
    if (p->dismissed)
        return was;
    p->suggesting = true;
    chat_assets_emojis_request(p->assets, false);
    if (changed || !was)
        update_matches(p);
    return changed || !was;
}
static void move_selection(emoji_picker *p, int delta)
{
    if (delta < 0)
        p->selected = p->selected < (size_t)-delta ? 0 : p->selected - (size_t)-delta;
    else if (p->count)
        p->selected =
            (size_t)delta >= p->count - p->selected ? p->count - 1 : p->selected + (size_t)delta;
    remember(p);
}
static bool choose_gif(emoji_picker *p, text_buffer *editor)
{
    const gif_result *r = gif_search_result(p->gifs, p->selected);
    if (!r || !editor)
        return false;
    /* The address goes into the draft: the server turns the link into the
     * preview, so nothing is promised beyond what the draft already does. */
    char value[1100];
    snprintf(value, sizeof(value), "%s ", r->url);
    text_buffer insertion;
    text_buffer next = *editor;
    if (!text_decode(&insertion, value) || !text_insert_buffer(&next, &insertion)) {
        snprintf(p->error, sizeof(p->error), _("O endereço do GIF excede o limite do editor."));
        return false;
    }
    *editor = next;
    emoji_picker_close(p);
    return true;
}
/* Puts the item in the draft, over the name being completed if there is one. */
static bool insert_item(emoji_picker *p, text_buffer *editor, uint32_t id)
{
    if (!editor)
        return false;
    char value[256];
    if (id & ICON_CUSTOM)
        snprintf(value, sizeof(value), ":%s:", item_name(p, id));
    else
        snprintf(value, sizeof(value), "%s", item_key(p, id));
    text_buffer insertion;
    text_buffer next = *editor;
    if (p->suggesting) {
        if (p->start > p->end || p->end > next.length)
            return false;
        next.anchor = p->start;
        next.cursor = p->end;
        next.selecting = true;
    }
    if (!text_decode(&insertion, value) || !text_insert_buffer(&next, &insertion)) {
        snprintf(p->error, sizeof(p->error), _("O emoji excede o limite do editor."));
        return false;
    }
    *editor = next;
    char key[164];
    usage_key(p, id, key);
    emoji_usage_record(p->usage, key);
    emoji_picker_close(p);
    return true;
}
static bool choose(emoji_picker *p, text_buffer *editor)
{
    if (p->gif)
        return choose_gif(p, editor);
    if (p->selected >= p->count)
        return false;
    uint32_t id = p->matches[p->selected].id;
    if (p->reaction) {
        json_t *choice =
            json_pack("{s:s}", id & ICON_CUSTOM ? "emoji_id" : "unicode", item_key(p, id));
        if (!choice)
            return false;
        json_decref(p->reaction_choice);
        p->reaction_choice = choice;
        emoji_picker_close(p);
        return true;
    }
    return insert_item(p, editor, id);
}
/* Typing the colon that closes a complete name, as in :+1:, inserts the emoji
 * it names. A server emoji with that name keeps its text, which is how the
 * server knows it. */
static bool complete_name(emoji_picker *p, text_buffer *editor)
{
    char name[TEXT_UTF8_BYTES];
    if (!editor || !p->search.length || editor->cursor != p->end ||
        editor->cursor != p->start + 1 + p->search.length || !text_encode(&p->search, name))
        return false;
    const unicode_emoji *e = emoji_catalog_named(name);
    if (!e)
        return false;
    for (size_t i = 0; i < chat_assets_emoji_count(p->assets); ++i)
        if (!strcmp(chat_assets_emoji(p->assets, i)->name, name))
            return false;
    return insert_item(p, editor, (uint32_t)(emoji_catalog_index(e) + 1));
}
bool emoji_picker_key(emoji_picker *p, text_buffer *editor, int type, uint32_t key, bool *inserted)
{
    *inserted = false;
    if (emoji_picker_suggesting(p)) {
        if (type == OK && key == 27) {
            emoji_picker_dismiss(p);
            return true;
        }
        if ((type == OK && (key == '\t' || key == '\n' || key == '\r')) ||
            (type == KEY_CODE_YES && key == KEY_ENTER)) {
            *inserted = choose(p, editor);
            return true;
        }
        if (type == KEY_CODE_YES &&
            (key == KEY_UP || key == KEY_DOWN || key == KEY_PPAGE || key == KEY_NPAGE)) {
            move_selection(p, key == KEY_UP      ? -1
                              : key == KEY_DOWN  ? 1
                              : key == KEY_PPAGE ? -p->rows
                                                 : p->rows);
            return true;
        }
        if (type == OK && key == ':')
            return *inserted = complete_name(p, editor);
        return false;
    }
    if (!emoji_picker_open(p))
        return false;
    if ((type == OK && key == 27) || (shortcut_is(type, key, KEYMAP_EMOJIS))) {
        emoji_picker_close(p);
        return true;
    }
    if (shortcut_is(type, key, KEYMAP_REFRESH)) {
        if (p->gif)
            gif_query(p);
        else
            chat_assets_emojis_request(p->assets, true);
        return true;
    }
    if (type == KEY_CODE_YES && (key == KEY_UP || key == KEY_DOWN)) {
        if (p->focus == 0 || p->focus == 1) {
            p->focus = key == KEY_DOWN ? p->focus + 1 : 0;
            return true;
        }
        if (key == KEY_UP && p->selected < (size_t)p->columns) {
            p->focus = 1;
            return true;
        }
    }
    if ((type == OK && key == '\t') || (type == KEY_CODE_YES && key == KEY_BTAB)) {
        p->focus = (p->focus + (type == KEY_CODE_YES ? 2 : 1)) % 3;
        return true;
    }
    if (p->focus == 1 && type == KEY_CODE_YES && (key == KEY_LEFT || key == KEY_RIGHT)) {
        int source = p->gif ? 2 : p->server ? 1 : 0;
        select_source(p,
                      key == KEY_RIGHT ? (source < 2 ? source + 1 : 2) : (source ? source - 1 : 0));
        return true;
    }
    if ((type == OK && (key == '\n' || key == '\r')) ||
        (type == KEY_CODE_YES && key == KEY_ENTER)) {
        if (p->focus != 1)
            *inserted = choose(p, editor);
        else
            p->focus = 2;
        return true;
    }
    if (type == KEY_CODE_YES &&
        (key == KEY_UP || key == KEY_DOWN || key == KEY_PPAGE || key == KEY_NPAGE ||
         ((key == KEY_LEFT || key == KEY_RIGHT || key == KEY_HOME || key == KEY_END) &&
          p->focus == 2))) {
        p->focus = 2;
        int columns = p->columns > 0 ? p->columns : 1;
        if (key == KEY_HOME)
            p->selected = 0;
        else if (key == KEY_END && p->count)
            p->selected = p->count - 1;
        else
            move_selection(p, key == KEY_LEFT    ? -1
                              : key == KEY_RIGHT ? 1
                              : key == KEY_UP    ? -columns
                              : key == KEY_DOWN  ? columns
                                                 : (key == KEY_PPAGE ? -1 : 1) * columns *
                                                       (p->rows > 0 ? p->rows : 1));
        remember(p);
        return true;
    }
    if (type == OK && key >= 32)
        p->focus = 0;
    if (p->focus == 0) {
        if (text_edit(&p->search, type, key, p->width > 12 ? p->width - 12 : 20, false)) {
            p->error[0] = p->selected_key[0] = 0;
            p->first = 0;
            if (p->gif)
                gif_query(p);
            else
                update_matches(p);
        }
    }
    return true;
}
bool emoji_picker_mouse(emoji_picker *p, text_buffer *editor, const MEVENT *event, bool *inserted)
{
    *inserted = false;
    if (emoji_picker_suggesting(p)) {
        int y = event->y - p->top, x = event->x - p->left;
        bool click = event->bstate & (BUTTON1_PRESSED | BUTTON1_CLICKED);
        if (x < 0 || y < 0 || x >= p->width || y >= p->height) {
            if (click)
                emoji_picker_dismiss(p);
            return false;
        }
        if (event->bstate & (BUTTON4_PRESSED | BUTTON5_PRESSED))
            move_selection(p, event->bstate & BUTTON4_PRESSED ? -3 : 3);
        else if (click && y >= 1 && y < p->height - 2) {
            size_t index = p->first + (size_t)((y - 1) / p->tile_height);
            if (index < p->count) {
                p->selected = index;
                *inserted = choose(p, editor);
            }
        }
        return true;
    }
    if (!emoji_picker_open(p))
        return false;
    int y = event->y - p->top, x = event->x - p->left;
    bool click = event->bstate & (BUTTON1_PRESSED | BUTTON1_CLICKED);
    if (x < 0 || y < 0 || x >= p->width || y >= p->height) {
        if (click)
            emoji_picker_close(p);
        return true;
    }
    if (event->bstate & (BUTTON4_PRESSED | BUTTON5_PRESSED)) {
        p->focus = 2;
        move_selection(p, (event->bstate & BUTTON4_PRESSED ? -1 : 1) * p->columns);
        return true;
    }
    if (!click)
        return true;
    if (y == 1) {
        p->focus = 0;
        text_click(&p->search, p->width - 12, 0, x - 9);
    } else if (y == 2 && x >= 2 && x < 31) {
        p->focus = 1;
        select_source(p, x >= 25 ? 2 : x >= 13 ? 1 : 0);
    } else if (y >= 4 && y < 4 + p->rows * p->tile_height && x >= 2 &&
               x < 2 + p->columns * p->tile_width) {
        size_t index =
            p->first + (size_t)((y - 4) / p->tile_height * p->columns + (x - 2) / p->tile_width);
        if (index < p->count) {
            p->selected = index;
            remember(p);
            *inserted = choose(p, editor);
        }
    }
    return true;
}
void emoji_picker_draw(emoji_picker *p)
{
    if (!emoji_picker_open(p) || COLS < 30 || LINES < 12)
        return;
    int width = COLS - 8;
    if (width > 68)
        width = 68;
    int height = LINES - 4;
    if (height > 24)
        height = 24;
    int left = (COLS - width) / 2, top = (LINES - height) / 2;
    if (p->window &&
        (width != p->width || height != p->height || left != p->left || top != p->top)) {
        delwin(p->window);
        p->window = NULL;
    }
    p->width = width;
    p->height = height;
    p->left = left;
    p->top = top;
    graphics_terminal terminal = graphics_terminal_get();
    int cell_width = terminal.cell_width > 0 ? terminal.cell_width : 8;
    int cell_height = terminal.cell_height > 0 ? terminal.cell_height : 16;
    int side = graphics_scale_pixels(32, cell_height);
    int image_columns = (side + cell_width - 1) / cell_width;
    p->image_rows = (side + cell_height - 1) / cell_height;
    p->tile_width = image_columns + 2 > 12 ? image_columns + 2 : 12;
    p->tile_height = p->image_rows + 2;
    p->columns = (width - 4) / p->tile_width;
    if (p->gif) {
        p->columns = width >= 48 ? 3 : 2;
        p->image_rows = 4;
        p->tile_height = p->image_rows + 2;
    }
    /* The Linux console has no emoji glyphs: emojis are listed by name, one
     * per row, and the chosen row takes the focus fill. */
    bool list = theme_text_symbols() && !p->gif;
    if (list) {
        p->columns = 1;
        p->image_rows = 0;
        p->tile_height = 1;
    }
    if (p->columns < 1)
        p->columns = 1;
    p->tile_width = (width - 4) / p->columns;
    if (p->gif)
        image_columns = p->tile_width - 2;
    p->rows = (height - 7) / p->tile_height;
    if (p->rows < 1)
        p->rows = 1;
    size_t page = (size_t)(p->columns * p->rows);
    if (p->selected < p->first)
        p->first = p->selected / (size_t)p->columns * (size_t)p->columns;
    if (p->selected >= p->first + page)
        p->first = (p->selected / (size_t)p->columns - (size_t)p->rows + 1) * (size_t)p->columns;
    if (!p->window)
        p->window = newwin(height, width, top, left);
    if (!p->window)
        return;
    WINDOW *w = p->window;
    icons_overlay(p->icons, top, left, height, width);
    wbkgd(w, COLOR_PAIR(THEME_PANEL));
    werase(w);
    wattrset(w, COLOR_PAIR(THEME_PANEL_MUTED));
    box(w, 0, 0);
    wattrset(w, COLOR_PAIR(THEME_PANEL_ACCENT) | A_BOLD);
    text_label(w, 0, 2, width - 4,
               p->reaction ? _(" Reagir · Esc voltar ") : _(" Emojis · Esc voltar "));
    wattrset(w, COLOR_PAIR(THEME_PANEL_MUTED));
    text_label(w, 1, 2, 7, _("Buscar:"));
    wattrset(w, COLOR_PAIR(p->focus == 0 ? THEME_FOCUS_AREA : THEME_PANEL));
    mvwhline(w, 1, 9, ' ', width - 12);
    text_layout search;
    text_measure(&p->search, width - 12, &search);
    text_draw(w, &p->search, &search, search.cursor_row, 1, 1, 9);
    /* Like a tab: the chosen source is white while the row has focus. */
    int chosen = p->focus == 1 ? THEME_PROFILE_BUTTON_FOCUS : THEME_PANEL_ACCENT;
    wattrset(w, COLOR_PAIR(!p->server && !p->gif ? chosen : THEME_PANEL_MUTED) |
                    (p->focus == 1 ? A_BOLD : 0));
    text_label(w, 2, 2, 10, _("[Unicode]"));
    wattrset(w, COLOR_PAIR(p->server ? chosen : THEME_PANEL_MUTED) | (p->focus == 1 ? A_BOLD : 0));
    text_label(w, 2, 13, 11, _("[Servidor]"));
    if (p->gif_auth && !p->reaction) {
        wattrset(w, COLOR_PAIR(p->gif ? chosen : THEME_PANEL_MUTED) | (p->focus == 1 ? A_BOLD : 0));
        text_label(w, 2, 25, 5, _("[GIF]"));
    }
    for (size_t i = p->first; p->gif && i < p->count && i < p->first + page; ++i) {
        const gif_result *r = gif_search_result(p->gifs, i);
        if (!r)
            break;
        int y = 4 + (int)((i - p->first) / (size_t)p->columns) * p->tile_height;
        int x = 2 + (int)((i - p->first) % (size_t)p->columns) * p->tile_width;
        int pair = i == p->selected ? THEME_FOCUS_AREA : THEME_PANEL;
        wattrset(w, COLOR_PAIR(pair));
        for (int row = 0; row <= p->image_rows; ++row)
            mvwhline(w, y + row, x, ' ', p->tile_width - 1);
        /* Without graphics the title alone identifies the tile. */
        icons_url_picture(p->icons, w, r->thumb_url, "emoji-picker", i, y, x + 1, image_columns,
                          p->image_rows, pair);
        text_label(w, y + p->image_rows, x, p->tile_width - 1, r->title);
    }
    for (size_t i = p->first; !p->gif && i < p->count && i < p->first + page; ++i) {
        int y = 4 + (int)((i - p->first) / (size_t)p->columns) * p->tile_height;
        int x = 2 + (int)((i - p->first) % (size_t)p->columns) * p->tile_width;
        int image_x = x + (p->tile_width - image_columns) / 2;
        uint32_t id = p->matches[i].id;
        int pair = i != p->selected ? THEME_PANEL : list ? THEME_PROFILE_FOCUS : THEME_FOCUS_AREA;
        wattrset(w, COLOR_PAIR(pair));
        for (int row = 0; row <= p->image_rows; ++row)
            mvwhline(w, y + row, x, ' ', p->tile_width - 1);
        if (list) {
            char name[160];
            snprintf(name, sizeof(name), ":%s:", item_name(p, id));
            text_label(w, y, x + 1, p->tile_width - 2, name);
            continue;
        }
        icons_scope(p->icons, "emoji-picker", 0);
        if (!icons_paint_size(p->icons, w, id, y, image_x, pair, id, 32)) {
            if (id & ICON_CUSTOM)
                text_label(w, y, x, p->tile_width - 1, _(":emoji:"));
            else
                text_label(w, y, image_x, 2, item_key(p, id));
        }
        text_label(w, y + p->image_rows, x, p->tile_width - 1, item_name(p, id));
    }
    wattrset(w, COLOR_PAIR(THEME_PANEL_MUTED));
    if (!p->count)
        text_label(w, 4, 2, width - 4,
                   !p->gif                                           ? _("Nenhum emoji encontrado")
                   : gif_search_state(p->gifs) == GIF_SEARCH_LOADING ? _("Buscando GIFs…")
                   : gif_search_state(p->gifs) == GIF_SEARCH_FAILED  ? _("A busca de GIFs falhou")
                                                                     : _("Nenhum GIF encontrado"));
    char names[512] = "";
    if (!p->gif && p->selected < p->count)
        item_names(p, p->matches[p->selected].id, names, sizeof(names));
    text_label(w, height - 3, 2, width - 4,
               *p->error ? p->error
               : p->gif
                   ? (p->selected < p->count ? gif_search_result(p->gifs, p->selected)->title : "")
                   : names);
    text_label(
        w, height - 2, 2, width - 4,
        p->gif ? K_("Busca no Wikimedia Commons · Enter inserir o link · {k1:app.refresh} repetir")
        : p->server   ? chat_assets_notice(p->assets)
        : p->reaction ? K_("↑↓←→ escolher · Enter reagir · {k1:app.refresh} atualizar")
                      : K_("↑↓←→ escolher · Enter inserir · {k1:app.refresh} atualizar"));
    wnoutrefresh(w);
    /* Where the caret goes; the frame shows it once doupdate is done, as
     * emoji_picker_cursor says, so it never blinks mid-frame. */
    if (p->focus == 0)
        setsyx(top + 1, left + 9 + search.cursor_column);
}

void emoji_picker_draw_suggestions(emoji_picker *p, int cy, int cx, int left, int available)
{
    if (!emoji_picker_suggesting(p) || available < 16 || LINES < 10)
        return;
    graphics_terminal terminal = graphics_terminal_get();
    int cw = terminal.cell_width > 0 ? terminal.cell_width : 8;
    int ch = terminal.cell_height > 0 ? terminal.cell_height : 16;
    bool console = theme_text_symbols();
    int image_columns = console ? -1 : (32 + cw - 1) / cw;
    p->tile_height = (32 + ch - 1) / ch;
    if (p->tile_height < 2)
        p->tile_height = 2;
    p->columns = 1;
    p->rows = (LINES - 5) / p->tile_height;
    if (p->rows > 6)
        p->rows = 6;
    if (p->count && p->rows > (int)p->count)
        p->rows = (int)p->count;
    if (p->rows < 1)
        p->rows = 1;
    p->height = p->rows * p->tile_height + 3;
    p->width = available < 48 ? available : 48;
    p->left = cx + p->width > left + available ? left + available - p->width : cx;
    if (p->left < left)
        p->left = left;
    p->top = cy - p->height;
    if (p->top < 1)
        p->top = cy + 1;
    if (p->top + p->height > LINES - 1)
        p->top = LINES - p->height - 1;
    if (p->selected < p->first)
        p->first = p->selected;
    if (p->selected >= p->first + (size_t)p->rows)
        p->first = p->selected - (size_t)p->rows + 1;
    if (p->window)
        delwin(p->window);
    WINDOW *w = p->window = newwin(p->height, p->width, p->top, p->left);
    if (!w)
        return;
    icons_overlay(p->icons, p->top, p->left, p->height, p->width);
    leaveok(w, true);
    wbkgd(w, COLOR_PAIR(THEME_PANEL));
    werase(w);
    wattrset(w, COLOR_PAIR(THEME_PANEL_MUTED));
    box(w, 0, 0);
    wattrset(w, COLOR_PAIR(THEME_PANEL_ACCENT) | A_BOLD);
    text_label(w, 0, 2, p->width - 4, _(" Emojis · mais usados "));
    icons_scope(p->icons, "emoji-popup", 0);
    for (int row = 0; row < p->rows; ++row) {
        size_t i = p->first + (size_t)row;
        if (i >= p->count)
            break;
        uint32_t id = p->matches[i].id;
        int pair = i != p->selected ? THEME_PANEL
                   : console        ? THEME_PROFILE_FOCUS
                                    : THEME_FOCUS_AREA;
        int y = 1 + row * p->tile_height;
        wattrset(w, COLOR_PAIR(pair));
        for (int line = 0; line < p->tile_height; ++line)
            mvwhline(w, y + line, 1, ' ', p->width - 2);
        /* The console shows names alone: it has no glyph for the emoji. */
        if (!console && !icons_paint_size(p->icons, w, id, y, 2, pair, id, 32) &&
            !(id & ICON_CUSTOM))
            text_label(w, y, 2, 2, item_key(p, id));
        int x = image_columns + 3;
        text_label(w, y, x, p->width - x - 2, item_name(p, id));
        wattrset(w, COLOR_PAIR(console && i == p->selected ? pair : THEME_PANEL_MUTED));
        char source[512], aliases[384];
        alias_list(id & ICON_CUSTOM ? NULL : emoji_catalog_get(id - 1), aliases, sizeof(aliases));
        snprintf(source, sizeof(source), "%s%s%s", id & ICON_CUSTOM ? _("Servidor") : _("Unicode"),
                 *aliases ? " ·" : "", aliases);
        text_label(w, y + 1, x, p->width - x - 2, source);
    }
    wattrset(w, COLOR_PAIR(THEME_PANEL_MUTED));
    if (!p->count)
        text_label(w, 1, 2, p->width - 4, _("Nenhum emoji encontrado"));
    text_label(w, p->height - 2, 1, p->width - 2,
               *p->error ? p->error : _("↑↓ escolher · Tab/Enter inserir · Esc fechar"));
    wnoutrefresh(w);
    setsyx(cy, cx);
}

bool emoji_picker_cursor(const emoji_picker *p)
{
    return p && p->open && p->focus == 0;
}
