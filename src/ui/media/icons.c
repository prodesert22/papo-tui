#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "ui/media/icons.h"
#include "config/app_mode.h"
#include "model/conversation/history.h"
#include "model/text/emoji_catalog.h"
#include "net/clock.h"
#include "ui/components/theme.h"
#include "ui/media/emoji_image.h"
#include "ui/media/message_blocks.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define ICON_ENTRIES 8192

typedef struct {
    uint64_t key, used;
    uint32_t id;
    uint32_t fragments[32];
} occurrence;
typedef struct {
    media_resource *resource;
    image_decode_request request;
    uint32_t occurrence;
    uint32_t fragments[32];
    uint64_t revision;
    int y, x, top, bottom;
    bool editor, overlay, navigation;
    unsigned layer;
} icon_placement;
struct icon_view {
    chat_assets *assets;
    media_cache *store; /* Borrowed from the active instance's media view. */
    uint64_t generation, tick;
    occurrence *occurrences;
    icon_placement *placements;
    size_t placement_count, placement_capacity, occurrence_capacity;
    char scope[160];
    size_t offset;
    bool font;
};
static uint64_t hash(const char *s)
{
    uint64_t n = UINT64_C(14695981039346656037);
    for (const unsigned char *p = (const unsigned char *)s; *p; ++p) {
        n ^= *p;
        n *= UINT64_C(1099511628211);
    }
    return n;
}
static uint32_t background(int pair)
{
    return theme_background_rgb(pair);
}
bool icons_render_unicode(const char *text, int width, int height, uint32_t bg,
                          graphics_terminal terminal, uint32_t id, graphics_image *image)
{
    return emoji_image_encode(text, width, height, bg, terminal, id, image);
}
static void release_placement(icon_placement *p)
{
    media_resource_hold(p->resource, false);
    media_resource_release(p->resource);
}
icon_view *icons_create(chat_assets *assets, media_cache *store)
{
    icon_view *v = calloc(1, sizeof(*v));
    if (!v)
        return NULL;
    v->assets = assets;
    v->store = store;
    v->font = emoji_image_available();
    return v;
}
void icons_begin(icon_view *v)
{
    if (!v)
        return;
    for (size_t i = 0; i < v->placement_count; ++i)
        release_placement(&v->placements[i]);
    v->placement_count = 0;
    media_cache_overlay(v->store, 0, 0, 0, 0);
    ++v->tick;
    if (app_mode_get() == APP_MODE_ULTRALIGHT) {
        free(v->occurrences);
        v->occurrences = NULL;
        v->occurrence_capacity = 0;
        free(v->placements);
        v->placements = NULL;
        v->placement_capacity = 0;
    }
}
void icons_begin_editor(icon_view *v)
{
    if (!v)
        return;
    ++v->tick;
    size_t count = 0;
    for (size_t i = 0; i < v->placement_count; ++i) {
        icon_placement p = v->placements[i];
        if (p.editor || p.overlay)
            release_placement(&p);
        else
            v->placements[count++] = p;
    }
    v->placement_count = count;
    media_cache_overlay(v->store, 0, 0, 0, 0);
}
void icons_begin_overlay(icon_view *v)
{
    if (!v)
        return;
    size_t count = 0;
    for (size_t i = 0; i < v->placement_count; ++i) {
        icon_placement p = v->placements[i];
        if (p.overlay)
            release_placement(&p);
        else
            v->placements[count++] = p;
    }
    v->placement_count = count;
    media_cache_overlay(v->store, 0, 0, 0, 0);
}
void icons_overlay(icon_view *v, int y, int x, int rows, int columns)
{
    if (v)
        media_cache_overlay(v->store, y, x, rows, columns);
}
void icons_begin_navigation(icon_view *v)
{
    if (!v)
        return;
    size_t count = 0;
    for (size_t i = 0; i < v->placement_count; ++i) {
        icon_placement p = v->placements[i];
        if (p.navigation)
            release_placement(&p);
        else
            v->placements[count++] = p;
    }
    v->placement_count = count;
}
void icons_destroy(icon_view *v)
{
    if (!v)
        return;
    icons_begin(v);
    free(v->occurrences);
    free(v->placements);
    free(v);
}
void icons_assets(icon_view *v, chat_assets *assets, media_cache *store, uint64_t generation)
{
    if (!v || (v->assets == assets && v->store == store && v->generation == generation))
        return;
    icons_begin(v);
    v->assets = assets;
    v->store = store;
    v->generation = generation;
}
void icons_scope(icon_view *v, const char *scope, size_t offset)
{
    if (v) {
        snprintf(v->scope, sizeof(v->scope), "%s", scope);
        v->offset = offset;
    }
}
bool icons_literal(const uint32_t *text, size_t at)
{
    size_t delimiter = 0;
    for (size_t i = 0; i < at;) {
        if (text[i] != '`' || (i && text[i - 1] == '\\')) {
            ++i;
            continue;
        }
        size_t end = i + 1;
        while (end < at && text[end] == '`')
            ++end;
        size_t count = end - i;
        if (!delimiter)
            delimiter = count;
        else if (count == delimiter)
            delimiter = 0;
        i = end;
    }
    if (delimiter)
        return true;
    size_t start = at;
    while (start && text[start - 1] > ' ')
        --start;
    for (size_t i = start; i + 2 < at; ++i)
        if (text[i] == ':' && text[i + 1] == '/' && text[i + 2] == '/')
            return true;
    return false;
}
size_t icons_resolve(void *context, const uint32_t *text, size_t length, size_t at, uint32_t *icon)
{
    icon_view *v = context;
    if (v)
        v->font = app_mode_get() == APP_MODE_NORMAL;
    if (app_mode_get() == APP_MODE_ULTRALIGHT)
        return 0;
    /* Emojis nas mensagens: Nomes keeps :name: and Unicode emoji as text. */
    if (theme_emoji_names() && !theme_linux_console())
        return 0;
    if (!v || at >= length)
        return 0;
    if (text[at] == ':' && !icons_literal(text, at)) {
        chat_assets_emojis_request(v->assets, false);
        size_t longest = 0;
        for (size_t i = 0; i < chat_assets_emoji_count(v->assets); ++i) {
            const server_emoji *e = chat_assets_emoji(v->assets, i);
            text_buffer name;
            if (!text_decode(&name, e->name) || name.length + 2 > length - at)
                continue;
            if (text[at + name.length + 1] == ':' && name.length + 2 > longest &&
                !memcmp(text + at + 1, name.data, name.length * sizeof(*text)) &&
                graphics_terminal_get().supported && e->path) {
                longest = name.length + 2;
                *icon = ICON_CUSTOM | (uint32_t)(i + 1);
            }
        }
        return longest;
    }
    if (text[at] < 0x23 || (text[at] > 0x39 && text[at] < 0xa9) || !v->font ||
        !graphics_terminal_get().supported)
        return 0;
    size_t consumed;
    const unicode_emoji *e = emoji_catalog_match(text + at, length - at, &consumed);
    if (!e || icons_literal(text, at))
        return 0;
    /* Catalogue pointers are stable; avoid exposing a second sequence table. */
    *icon = (uint32_t)(emoji_catalog_index(e) + 1);
    return consumed;
}
bool icons_text(icon_view *v, uint32_t icon, char *out, size_t size)
{
    if (!out || !size)
        return false;
    *out = 0;
    int written = -1;
    if (icon & ICON_CUSTOM) {
        const server_emoji *e = v ? chat_assets_emoji(v->assets, (icon & ~ICON_CUSTOM) - 1) : NULL;
        if (e)
            written = snprintf(out, size, ":%s:", e->name);
    } else if (icon) {
        const unicode_emoji *e = emoji_catalog_get(icon - 1);
        if (e && e->text)
            written = snprintf(out, size, "%s", e->text);
    }
    if (written < 0 || (size_t)written >= size) {
        *out = 0;
        return false;
    }
    return true;
}
static occurrence *occurrence_slot(icon_view *v, uint64_t key)
{
    occurrence *slot = NULL;
    for (size_t i = 0; i < v->occurrence_capacity; ++i) {
        occurrence *o = &v->occurrences[i];
        if (o->id && o->key == key) {
            o->used = v->tick;
            return o;
        }
        if (!o->id) {
            slot = o;
            break;
        }
    }
    if (!slot && v->occurrence_capacity < ICON_ENTRIES) {
        size_t previous = v->occurrence_capacity;
        size_t capacity = previous ? previous * 2 : 64;
        occurrence *grown = realloc(v->occurrences, capacity * sizeof(*grown));
        if (grown) {
            memset(grown + previous, 0, (capacity - previous) * sizeof(*grown));
            v->occurrences = grown;
            v->occurrence_capacity = capacity;
            slot = &grown[previous];
        }
    }
    if (!slot)
        for (size_t i = 0; i < v->occurrence_capacity; ++i) {
            occurrence *o = &v->occurrences[i];
            if (o->used < v->tick && (!slot || o->used < slot->used))
                slot = o;
        }
    if (!slot)
        return NULL;
    *slot = (occurrence){.key = key, .used = v->tick, .id = graphics_image_next_id()};
    for (size_t i = 0; i < G_N_ELEMENTS(slot->fragments); ++i)
        slot->fragments[i] = graphics_image_next_id();
    return slot;
}
static bool offer(icon_view *v, media_resource *resource, image_decode_request request, int y,
                  int x, int top, int bottom, size_t offset)
{
    if (!resource)
        return false;
    if (y < 0 || x < 0 || top < 0 || bottom < 0 || !graphics_terminal_get().supported) {
        media_resource_release(resource);
        return false;
    }
    if (v->placement_count == v->placement_capacity) {
        size_t capacity = v->placement_capacity ? v->placement_capacity * 2 : 64;
        icon_placement *p =
            capacity <= ICON_ENTRIES ? realloc(v->placements, capacity * sizeof(*p)) : NULL;
        if (!p) {
            media_resource_release(resource);
            return false;
        }
        v->placements = p;
        v->placement_capacity = capacity;
    }
    uint64_t key = hash(v->scope) ^ ((uint64_t)(v->offset + offset) * UINT64_C(1099511628211));
    occurrence *slot = occurrence_slot(v, key);
    if (!slot) {
        media_resource_release(resource);
        return false;
    }
    request.top = top;
    request.bottom = bottom;
    media_resource_hold(resource, true);
    media_resource_use_image(resource, false, false);
    icon_placement *p = &v->placements[v->placement_count++];
    *p = (icon_placement){
        .resource = resource,
        .request = request,
        .occurrence = slot->id,
        .y = y,
        .x = x,
        .top = top,
        .bottom = bottom,
        .navigation = !strncmp(v->scope, "notification:", 13),
        .editor = !strncmp(v->scope, "editor:", 7) || !strcmp(v->scope, "emoji-button"),
        .overlay = !strcmp(v->scope, "emoji-picker") || !strcmp(v->scope, "emoji-popup") ||
                   !strcmp(v->scope, "reaction-users") || !strcmp(v->scope, "server-settings")};
    /* The profile card and the Perfil preview lie over the cut they make. */
    p->overlay |= !strncmp(v->scope, "member:", 7) || !strncmp(v->scope, "settings:", 9);
    p->layer = p->overlay ? media_cache_overlay_count(v->store) : 0;
    memcpy(p->fragments, slot->fragments, sizeof(p->fragments));
    uint64_t now = 0;
    net_now_ms(&now);
    /* A previous variant keeps being painted while this one encodes. */
    return media_resource_image(resource, false, request, now) ||
           media_resource_fallback_image(resource, request);
}
bool icons_notification(icon_view *v, WINDOW *w, int y, int x, int columns, size_t count, int pair)
{
    graphics_terminal terminal = graphics_terminal_get();
    if (!v || !w || !v->store || terminal.protocol == GRAPHICS_TEXT ||
        terminal.protocol == GRAPHICS_CHAFA || terminal.cell_width < 1 || terminal.cell_height < 1)
        return false;
    char label[32], scope[64];
    if (count)
        snprintf(label, sizeof(label), "%zu", count);
    else
        snprintf(label, sizeof(label), "●");
    snprintf(scope, sizeof(scope), "notification:%d:%d", getbegy(w) + y, getbegx(w) + x);
    icons_scope(v, scope, 0);
    uint32_t bg = background(pair);
    image_decode_request request = {.width = columns * terminal.cell_width,
                                    .height = terminal.cell_height,
                                    .terminal = terminal,
                                    .background = bg,
                                    .notification_badge = true};
    return offer(v, media_cache_acquire_unicode(v->store, label), request, getbegy(w) + y,
                 getbegx(w) + x, 0, 0, 0);
}
static bool paint(icon_view *v, WINDOW *w, uint32_t icon, int y, int x, int pair, bool selected,
                  size_t offset, int pixels, int top, int bottom)
{
    graphics_terminal terminal = graphics_terminal_get();
    if (!v || !v->store || !terminal.supported || terminal.cell_width <= 0 ||
        terminal.cell_height <= 0)
        return false;
    media_resource *resource = NULL;
    if (icon & ICON_CUSTOM) {
        const server_emoji *e = chat_assets_emoji(v->assets, (icon & ~ICON_CUSTOM) - 1);
        if (e && e->path)
            resource = media_cache_acquire_file(v->store, e->path, e->revision);
    } else {
        const unicode_emoji *e = emoji_catalog_get(icon - 1);
        if (!e || !v->font)
            return false;
        resource = media_cache_acquire_unicode(v->store, e->text);
    }
    image_decode_request request = {
        .width = pixels ? pixels : terminal.cell_width * 2,
        .height = pixels ? pixels : terminal.cell_height,
        .terminal = terminal,
        .matte = true,
        .center = true,
        .first_frame = (icon & ICON_CUSTOM) && app_mode_get() == APP_MODE_LIGHT,
        .background = background(selected ? THEME_TEXT_SELECTION : pair),
        .max_side = icon & ICON_CUSTOM ? 2048 : 512};
    return offer(v, resource, request, getbegy(w) + y, getbegx(w) + x, top, bottom, offset);
}
bool icons_paint(void *context, WINDOW *w, uint32_t icon, int y, int x, int pair, bool selected,
                 size_t offset)
{
    return paint(context, w, icon, y, x, pair, selected, offset, 0, 0, 0);
}
bool icons_paint_size(icon_view *v, WINDOW *w, uint32_t icon, int y, int x, int pair, size_t offset,
                      int pixels)
{
    return icons_paint_clipped(v, w, icon, y, x, pair, offset, pixels, 0, 0);
}
bool icons_paint_clipped(icon_view *v, WINDOW *w, uint32_t icon, int y, int x, int pair,
                         size_t offset, int pixels, int top, int bottom)
{
    return pixels > 0 && pixels <= 512 && top >= 0 && bottom >= 0 && top + bottom < pixels &&
           paint(v, w, icon, y, x, pair, false, offset, pixels, top, bottom);
}
static bool avatar_image(icon_view *v, const author_avatar *avatar, const char *message, int y,
                         int x, int top, int bottom, int pair)
{
    if (!avatar || (!avatar->path && !avatar->url) || !v->store)
        return false;
    graphics_terminal terminal = graphics_terminal_get();
    int rows = (MESSAGE_AVATAR_PIXELS + terminal.cell_height - 1) / terminal.cell_height;
    int crop_top = top * terminal.cell_height;
    int crop_bottom = MESSAGE_AVATAR_PIXELS - (rows - bottom) * terminal.cell_height;
    if (crop_bottom < 0)
        crop_bottom = 0;
    if (crop_top + crop_bottom >= MESSAGE_AVATAR_PIXELS)
        return false;
    media_resource *resource =
        avatar->url ? media_cache_acquire_url(v->store, avatar->url, avatar->revision)
                    : media_cache_acquire_file(v->store, avatar->path, avatar->revision);
    media_resource_cache_for_session(resource);
    image_decode_request request = {.width = MESSAGE_AVATAR_PIXELS,
                                    .height = MESSAGE_AVATAR_PIXELS,
                                    .terminal = terminal,
                                    .cover = true,
                                    .center = true,
                                    .matte = true,
                                    .background = background(pair),
                                    .max_side = 512};
    icons_scope(v, message, 0);
    return offer(v, resource, request, y, x, crop_top, crop_bottom, SIZE_MAX);
}
bool icons_avatar(icon_view *v, const char *id, const char *message, int y, int x, int top,
                  int bottom, int pair)
{
    if (!v || !graphics_terminal_get().supported)
        return false;
    return avatar_image(v, chat_assets_avatar(v->assets, id), message, y, x, top, bottom, pair);
}
bool icons_message_avatar(icon_view *v, const json_t *message, int y, int x, int top, int bottom,
                          int pair)
{
    if (!v || !graphics_terminal_get().supported)
        return false;
    const author_avatar *avatar =
        history_message_webhook(message)
            ? chat_assets_webhook_avatar(v->assets, message)
            : chat_assets_avatar(v->assets,
                                 json_string_value(json_object_get(message, "author_id")));
    return avatar_image(v, avatar, json_string_value(json_object_get(message, "id")), y, x, top,
                        bottom, pair);
}
static const graphics_image *placement_image(icon_placement *p, uint64_t now)
{
    const graphics_image *image = media_resource_image(p->resource, false, p->request, now);
    return image ? image : media_resource_fallback_image(p->resource, p->request);
}
bool icons_poll(icon_view *v, bool *appeared)
{
    if (appeared)
        *appeared = false;
    if (!v)
        return false;
    uint64_t now = 0;
    net_now_ms(&now);
    bool changed = false;
    for (size_t i = 0; i < v->placement_count; ++i) {
        const graphics_image *image = placement_image(&v->placements[i], now);
        changed |= image && image->revision != v->placements[i].revision;
        /* Never presented: its cells still hold the text drawn in its place. */
        if (appeared && image && !v->placements[i].revision)
            *appeared = true;
    }
    return changed;
}
void icons_prepare(icon_view *v)
{
    if (!v)
        return;
    uint64_t now = 0;
    net_now_ms(&now);
    for (unsigned layer = 0; layer <= media_cache_overlay_count(v->store); ++layer) {
        for (size_t i = 0; i < v->placement_count; ++i) {
            icon_placement *p = &v->placements[i];
            if (p->layer != layer)
                continue;
            const graphics_image *image = placement_image(p, now);
            if (!image)
                continue;
            p->revision = image->revision;
            media_resource_place_image(p->resource, false, p->request, image, p->occurrence,
                                       p->fragments, p->y, p->x,
                                       image->protocol == GRAPHICS_KITTY ? p->top : 0,
                                       image->protocol == GRAPHICS_KITTY ? p->bottom : 0, p->layer);
        }
    }
}

int icons_banner_rows(int columns, int limit)
{
    graphics_terminal terminal = graphics_terminal_get();
    int cell_width = terminal.cell_width > 0 ? terminal.cell_width : 8;
    int cell_height = terminal.cell_height > 0 ? terminal.cell_height : 16;
    /* Height of the band in pixels is its width times 6/17, rounded to rows. */
    long height = (long)MAX(columns, 0) * cell_width * 6 / 17;
    long rows = (height + cell_height / 2) / cell_height;
    return (int)CLAMP(rows, 2, MAX(2, limit));
}
bool icons_member_picture(icon_view *v, const char *id, bool banner, const char *scope, int y,
                          int x, int columns, int rows, int pair)
{
    graphics_terminal terminal = graphics_terminal_get();
    if (!v || !v->store || !terminal.supported || app_mode_get() == APP_MODE_ULTRALIGHT ||
        terminal.cell_width < 1 || terminal.cell_height < 1 || columns < 1 || rows < 1)
        return false;
    media_resource *resource = NULL;
    if (banner)
        resource = media_cache_acquire(v->store, AUTH_MEDIA_CONTENT, id, 0, false);
    else {
        const author_avatar *avatar = chat_assets_avatar(v->assets, id);
        if (avatar && avatar->path)
            resource = media_cache_acquire_file(v->store, avatar->path, avatar->revision);
    }
    if (!resource)
        return false;
    media_resource_cache_for_session(resource);
    int width = columns * terminal.cell_width, height = rows * terminal.cell_height;
    if (!banner)
        width = height = MIN(width, height);
    image_decode_request request = {.width = width,
                                    .height = height,
                                    .terminal = terminal,
                                    .center = true,
                                    .matte = true,
                                    /* A banner fills its band, cropped at the center. */
                                    .cover = banner,
                                    .background = background(pair),
                                    .max_side = 2048};
    icons_scope(v, scope, 0);
    return offer(v, resource, request, y, x, 0, 0, 0);
}
static bool picture_request(icon_view *v, media_resource *resource, int columns, int rows, int pair,
                            bool stretch, image_decode_request *request)
{
    graphics_terminal terminal = graphics_terminal_get();
    if (!v || !resource || !terminal.supported || app_mode_get() == APP_MODE_ULTRALIGHT ||
        terminal.cell_width < 1 || terminal.cell_height < 1 || columns < 1 || rows < 1)
        return false;
    *request = (image_decode_request){.width = columns * terminal.cell_width,
                                      .height = rows * terminal.cell_height,
                                      .terminal = terminal,
                                      .center = true,
                                      .matte = true,
                                      .background = background(pair),
                                      .max_side = 4096,
                                      .stretch = stretch};
    return true;
}
bool icons_resource_picture(icon_view *v, media_resource *resource, const char *scope, int y, int x,
                            int columns, int rows, int pair, bool stretch)
{
    image_decode_request request;
    if (!picture_request(v, resource, columns, rows, pair, stretch, &request))
        return false;
    /* The caller keeps its reference; the placement takes one for the frame. */
    media_resource_ref(resource);
    icons_scope(v, scope, 0);
    return offer(v, resource, request, y, x, 0, 0, 0);
}
bool icons_resource_prepare(icon_view *v, media_resource *resource, int columns, int rows, int pair,
                            bool stretch)
{
    image_decode_request request;
    if (!picture_request(v, resource, columns, rows, pair, stretch, &request))
        return false;
    uint64_t now = 0;
    net_now_ms(&now);
    media_resource_use_image(resource, false, false);
    return media_resource_image(resource, false, request, now) != NULL;
}
bool icons_url_picture(icon_view *v, WINDOW *w, const char *url, const char *scope, size_t slot,
                       int y, int x, int columns, int rows, int pair)
{
    graphics_terminal terminal = graphics_terminal_get();
    if (!v || !w || !v->store || !url || !terminal.supported ||
        app_mode_get() == APP_MODE_ULTRALIGHT || terminal.cell_width < 1 ||
        terminal.cell_height < 1 || columns < 1 || rows < 1)
        return false;
    media_resource *resource = media_cache_acquire_url(v->store, url, 0);
    if (!resource)
        return false;
    media_resource_cache_for_session(resource);
    image_decode_request request = {.width = columns * terminal.cell_width,
                                    .height = rows * terminal.cell_height,
                                    .terminal = terminal,
                                    .center = true,
                                    .matte = true,
                                    .background = background(pair),
                                    .max_side = 1024};
    icons_scope(v, scope, 0);
    return offer(v, resource, request, getbegy(w) + y, getbegx(w) + x, 0, 0, slot);
}
