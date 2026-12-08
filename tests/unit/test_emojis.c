#define _POSIX_C_SOURCE 200809L
#include "../support/test_locale.h"
#include "model/assets/catalog.h"
#include "model/conversation/history.h"
#include "model/text/emoji_catalog.h"
#include "ui/components/theme.h"
#include "ui/media/icons.h"
#include "ui/media/message_blocks.h"
#include "ui/media/message_time.h"
#include <assert.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
static const char *id = "00000000-0000-4000-8000-000000000001";
static size_t resolve(void *ctx, const uint32_t *text, size_t length, size_t at, uint32_t *icon)
{
    (void)ctx;
    const uint32_t custom[] = {':', 'c', 'a', 't', ':'};
    if (length - at >= 5 && !memcmp(text + at, custom, sizeof(custom))) {
        *icon = ICON_CUSTOM | 1;
        return 5;
    }
    size_t n;
    const unicode_emoji *e = emoji_catalog_match(text + at, length - at, &n);
    if (e) {
        *icon = (uint32_t)(emoji_catalog_index(e) + 1);
        return n;
    }
    return 0;
}
static void sequences(void)
{
    assert(emoji_catalog_count() > 3500);
    assert(!strcmp(emoji_catalog_get(emoji_catalog_order(0))->text, "😀"));
    const char *cases[] = {"😄", "👍🏽", "👨‍👩‍👧‍👦", "🇧🇷", "❤️", "1️⃣"};
    for (size_t i = 0; i < sizeof(cases) / sizeof(*cases); ++i) {
        text_buffer b;
        assert(text_decode(&b, cases[i]));
        size_t n;
        const unicode_emoji *e = emoji_catalog_match(b.data, b.length, &n);
        assert(e && n == b.length && *e->name && *e->english);
        text_icons(&b, resolve, NULL, NULL);
        text_layout l;
        text_measure(&b, 20, &l);
        assert(l.count == 2 && l.cells[0].icon && l.cells[0].width == 2 &&
               l.cells[0].end == b.length);
        b.cursor = 0;
        text_horizontal(&b, true);
        assert(b.cursor == b.length);
        text_delete(&b, true);
        assert(!b.length);
    }
    text_buffer b;
    assert(text_decode(&b, "123 # *"));
    size_t n;
    for (size_t i = 0; i < b.length; ++i)
        assert(!emoji_catalog_match(b.data + i, b.length - i, &n));
    assert(text_decode(&b, "a:cat:😄z"));
    text_icons(&b, resolve, NULL, NULL);
    text_layout l;
    text_measure(&b, 8, &l);
    assert(l.cells[1].start == 1 && l.cells[1].end == 6 && l.cells[1].width == 2);
    b.cursor = 1;
    text_horizontal(&b, true);
    assert(b.cursor == 6);
    text_delete(&b, true);
    char out[TEXT_UTF8_BYTES];
    assert(text_encode(&b, out));
    assert(!strcmp(out, "a😄z"));
    b.cursor = 1;
    b.anchor = b.length;
    b.selecting = true;
    text_buffer insertion;
    assert(text_decode(&insertion, "👍🏽"));
    assert(text_insert_buffer(&b, &insertion));
    assert(text_encode(&b, out) && !strcmp(out, "a👍🏽"));
}
/* Standard emojis answer to Discord's names; the aliases are shortcuts. */
static void names(void)
{
    const char *up[] = {"thumbsup", "+1", "thumbup", "thumbs_up"};
    const char *down[] = {"thumbsdown", "-1", "thumbdown", "thumbs_down"};
    for (size_t i = 0; i < 4; ++i) {
        const unicode_emoji *e = emoji_catalog_named(up[i]);
        assert(e && !strcmp(e->text, "👍") && !strcmp(e->name, "thumbsup"));
        assert(!strcmp(e->aliases, "+1 thumbup thumbs_up"));
        e = emoji_catalog_named(down[i]);
        assert(e && !strcmp(e->text, "👎") && !strcmp(e->name, "thumbsdown"));
    }
    const unicode_emoji *joy = emoji_catalog_named("joy");
    assert(joy && !strcmp(joy->text, "😂") && !*joy->aliases);
    assert(!strcmp(joy->portuguese, "rosto chorando de rir"));
    assert(!strcmp(joy->english, "face with tears of joy"));
    assert(!strcmp(emoji_catalog_named("thumbsup_tone3")->text, "👍🏽"));
    assert(!strcmp(emoji_catalog_named("flag_br")->text, "🇧🇷"));
    assert(!strcmp(emoji_catalog_named("piñata")->text, "🪅"));
    const char *missing[] = {
        "", "thumbs up", "Thumbsup", ":thumbsup:", "thumbsu", "thumbsupp", ":)"};
    for (size_t i = 0; i < sizeof(missing) / sizeof(*missing); ++i)
        assert(!emoji_catalog_named(missing[i]));
    assert(!emoji_catalog_named(NULL));
    /* Every emoji has a name of its own, and each name leads back to it. */
    for (size_t i = 0; i < emoji_catalog_count(); ++i) {
        const unicode_emoji *e = emoji_catalog_get(i);
        assert(*e->name && !strpbrk(e->name, " :") && emoji_catalog_named(e->name) == e);
        for (const char *alias = e->aliases; *alias;) {
            char name[128];
            size_t length = strcspn(alias, " ");
            assert(length && length < sizeof(name) && !memchr(alias, ':', length));
            memcpy(name, alias, length);
            name[length] = 0;
            assert(emoji_catalog_named(name) == e);
            alias += length + (alias[length] == ' ');
        }
    }
}
static void assets(void)
{
    chat_assets *a = chat_assets_create();
    assert(a);
    chat_assets_emojis_request(a, false);
    assert(chat_assets_emojis_wanted(a));
    json_t *e = json_pack("{s:s,s:s,s:s,s:s,s:s}", "id", id, "name", "gato 界", "format", "PNG",
                          "created_at", "2026-10-14T10:00:00+00:00", "image_blob", "AQID");
    json_t *items = json_array();
    assert(!json_array_append(items, e));
    json_t *page = json_pack("{s:O,s:b}", "emojis", items, "has_more", 1);
    assert(chat_assets_emojis_response(a, page, 200));
    assert(strstr(chat_assets_emojis_path(a), "%2B00%3A00"));
    assert(chat_assets_emoji_count(a) == 1 && access(chat_assets_emoji(a, 0)->path, R_OK) == 0);
    struct stat permissions;
    assert(!stat(chat_assets_emoji(a, 0)->path, &permissions) &&
           (permissions.st_mode & 0777) == 0600);
    chat_assets *other = chat_assets_create();
    assert(other);
    chat_assets_emojis_request(other, false);
    assert(chat_assets_emojis_response(other, page, 200));
    assert(strcmp(chat_assets_emoji(a, 0)->path, chat_assets_emoji(other, 0)->path));
    char *other_path = strdup(chat_assets_emoji(other, 0)->path);
    assert(other_path);
    chat_assets_destroy(other);
    assert(access(other_path, F_OK) != 0);
    free(other_path);
    assert(!access(chat_assets_emoji(a, 0)->path, R_OK));
    chat_assets_avatar_invalidate(a, NULL);
    chat_assets_avatar_invalidate(a, "invalid");
    /* Repeated cursors fail closed rather than issuing an endless read loop. */
    assert(!chat_assets_emojis_response(a, page, 200));
    assert(!chat_assets_emojis_wanted(a));
    chat_assets_emojis_request(a, true);
    json_object_set_new(page, "has_more", json_false());
    assert(chat_assets_emojis_response(a, page, 200));
    const author_avatar *avatar = chat_assets_avatar(a, id);
    assert(avatar && !avatar->path);
    json_t *ids = chat_assets_profiles_request(a);
    assert(json_array_size(ids) == 1);
    json_t *profile =
        json_pack("{s:s,s:s,s:s}", "id", id, "avatar_blob", "AQID", "avatar_format", "PNG");
    json_t *profiles = json_pack("{s:[O]}", "profiles", profile);
    uint64_t emoji_revision = chat_assets_emoji_revision(a);
    assert(chat_assets_profiles_response(a, profiles, 200));
    assert(chat_assets_emoji_revision(a) == emoji_revision);
    avatar = chat_assets_avatar(a, id);
    assert(avatar && avatar->path);
    char *path = strdup(avatar->path);
    assert(path);
    chat_assets_visible_begin(a);
    chat_assets_avatar_invalidate(a, id);
    assert(chat_assets_emoji_revision(a) == emoji_revision);
    assert(!chat_assets_profiles_wanted(a) && access(path, F_OK) == 0);
    avatar = chat_assets_avatar(a, id);
    assert(chat_assets_profiles_wanted(a));
    ids = chat_assets_profiles_request(a);
    assert(json_array_size(ids) == 1);
    chat_assets_cancel(a);
    assert(chat_assets_profiles_wanted(a));
    ids = chat_assets_profiles_request(a);
    assert(json_array_size(ids) == 1);
    /* A stale in-flight response must not undo a newer avatar_update. */
    chat_assets_avatar_invalidate(a, id);
    assert(chat_assets_profiles_response(a, profiles, 200));
    assert(!strcmp(chat_assets_avatar(a, id)->path, path) && chat_assets_profiles_wanted(a));
    chat_assets_destroy(a);
    assert(access(path, F_OK) != 0);
    free(path);
    json_decref(profiles);
    json_decref(profile);
    json_decref(page);
    json_decref(items);
    json_decref(e);
}
static void avatar_refresh_keeps_last_good_image(void)
{
    chat_assets *a = chat_assets_create();
    assert(a);
    assert(chat_assets_avatar(a, id));
    json_t *profiles = json_pack("{s:[{s:s,s:s}]}", "profiles", "id", id, "avatar_blob", "AQID");
    assert(profiles);
    assert(json_array_size(chat_assets_profiles_request(a)) == 1);
    assert(chat_assets_profiles_response(a, profiles, 200));
    const author_avatar *avatar = chat_assets_avatar(a, id);
    assert(avatar && avatar->path);
    char *path = strdup(avatar->path);
    assert(path);
    uint64_t revision = avatar->revision;
    chat_assets_avatar_invalidate(a, id);
    assert(avatar->path && !strcmp(avatar->path, path) && avatar->revision == revision);
    assert(json_array_size(chat_assets_profiles_request(a)) == 1);
    assert(!chat_assets_profiles_response(a, NULL, 503));
    assert(!strcmp(avatar->path, path) && !chat_assets_profiles_wanted(a));
    chat_assets_profiles_retry(a);
    assert(json_array_size(chat_assets_profiles_request(a)) == 1);
    assert(chat_assets_profiles_response(a, profiles, 200));
    /* Unchanged bytes keep both the cached image identity and its revision. */
    assert(!strcmp(avatar->path, path) && avatar->revision == revision);
    chat_assets_avatar_invalidate(a, id);
    assert(json_array_size(chat_assets_profiles_request(a)) == 1);
    json_object_set_new(json_array_get(json_object_get(profiles, "profiles"), 0), "avatar_blob",
                        json_string("!!!!"));
    chat_assets_profiles_response(a, profiles, 200);
    assert(!strcmp(avatar->path, path) && avatar->revision == revision &&
           !chat_assets_profiles_wanted(a));
    chat_assets_profiles_retry(a);
    assert(json_array_size(chat_assets_profiles_request(a)) == 1);
    json_object_set_new(json_array_get(json_object_get(profiles, "profiles"), 0), "avatar_blob",
                        json_string("BAUG"));
    assert(chat_assets_profiles_response(a, profiles, 200));
    assert(strcmp(avatar->path, path) && avatar->revision > revision && access(path, F_OK) != 0);
    free(path);
    path = strdup(avatar->path);
    assert(path);
    chat_assets_avatar_invalidate(a, id);
    assert(json_array_size(chat_assets_profiles_request(a)) == 1);
    json_object_set_new(json_array_get(json_object_get(profiles, "profiles"), 0), "avatar_blob",
                        json_string(""));
    assert(chat_assets_profiles_response(a, profiles, 200));
    assert(!avatar->path && access(path, F_OK) != 0 && !chat_assets_profiles_wanted(a));
    free(path);
    json_decref(profiles);
    chat_assets_destroy(a);
}
static void visible_avatar_inputs(void)
{
    chat_assets *a = chat_assets_create();
    assert(a);
    char ids[6][37];
    for (size_t i = 0; i < 6; ++i) {
        snprintf(ids[i], sizeof(ids[i]), "00000000-0000-4000-8000-%012zu", i + 1);
        assert(chat_assets_avatar(a, ids[i]));
    }
    /* Six legal 1.5 MiB inputs used to evict each other from a separate
     * 8 MiB avatar quota, continuously re-fetching visible authors. */
    size_t length = 2U * 1024U * 1024U;
    char *blob = malloc(length + 1);
    assert(blob);
    memset(blob, 'A', length);
    blob[length] = 0;
    while (chat_assets_profiles_wanted(a)) {
        json_t *request = chat_assets_profiles_request(a), *profiles = json_array();
        assert(request && profiles);
        size_t i;
        json_t *user;
        json_array_foreach(request, i, user) assert(!json_array_append_new(
            profiles, json_pack("{s:O,s:s}", "id", user, "avatar_blob", blob)));
        json_t *response = json_pack("{s:o}", "profiles", profiles);
        assert(response);
        assert(chat_assets_profiles_response(a, response, 200));
        json_decref(response);
    }
    for (size_t i = 0; i < 6; ++i) {
        const author_avatar *avatar = chat_assets_avatar(a, ids[i]);
        assert(avatar && avatar->path && !access(avatar->path, R_OK));
    }
    assert(!chat_assets_profiles_wanted(a));
    free(blob);
    chat_assets_destroy(a);
}
static void avatars_survive_scrolling_many_authors(void)
{
    chat_assets *a = chat_assets_create();
    assert(a);
    char first[37] = "00000000-0000-4000-8000-000000000001";
    char *saved = NULL;
    uint64_t revision = 0;
    for (size_t batch = 0; batch < 40; ++batch) {
        chat_assets_visible_begin(a);
        for (size_t i = 0; i < 4; ++i) {
            char user[37];
            snprintf(user, sizeof(user), "00000000-0000-4000-8000-%012zu", batch * 4 + i + 1);
            assert(chat_assets_avatar(a, user));
        }
        json_t *request = chat_assets_profiles_request(a), *profiles = json_array();
        assert(request && json_array_size(request) == 4 && profiles);
        size_t i;
        json_t *user;
        json_array_foreach(request, i, user) assert(!json_array_append_new(
            profiles, json_pack("{s:O,s:s}", "id", user, "avatar_blob", "AQID")));
        json_t *response = json_pack("{s:o}", "profiles", profiles);
        assert(response);
        assert(chat_assets_profiles_response(a, response, 200));
        json_decref(response);
        if (!batch) {
            const author_avatar *avatar = chat_assets_avatar(a, first);
            assert(avatar && avatar->path);
            saved = strdup(avatar->path);
            assert(saved);
            revision = avatar->revision;
        }
    }
    chat_assets_visible_begin(a);
    const author_avatar *avatar = chat_assets_avatar(a, first);
    assert(avatar && avatar->path && !strcmp(avatar->path, saved) && avatar->revision == revision);
    assert(!chat_assets_profiles_wanted(a));
    chat_assets_destroy(a);
    assert(access(saved, F_OK) != 0);
    free(saved);
}
static void time_and_header(void)
{
    assert(setenv("TZ", "UTC", 1) == 0);
    tzset();
    char stamp[128];
    assert(message_time_format("2026-10-14T12:34:56Z", 1791979200, stamp, sizeof(stamp)));
    /* Compare to libc's actual locale output, without assuming a date order. */
    struct tm expected = {
        .tm_year = 126, .tm_mon = 9, .tm_mday = 14, .tm_hour = 12, .tm_min = 34, .tm_sec = 56};
    time_t now = mktime(&expected);
    char native[128];
    strftime(native, sizeof(native), "%X", &expected);
    assert(message_time_format("2026-10-14T12:34:56Z", now, stamp, sizeof(stamp)) &&
           !strcmp(native, stamp));
    assert(message_time_format("2026-10-14T12:34:56Z", now + 86400, stamp, sizeof(stamp)) &&
           strcmp(native, stamp));
    assert(!message_time_format("invalid", now, stamp, sizeof(stamp)));
    json_t *m =
        json_pack("{s:s,s:s,s:s,s:s,s:s}", "id", id, "content", "😄 :cat:", "created_at",
                  "2026-10-14T12:34:56Z", "edited_at", "2026-10-14T12:35:56Z", "author_id", id);
    message_blocks b;
    assert(message_blocks_build_visual(&b, m, "Author Name", "", 60, true, NULL, NULL, NULL, NULL,
                                       NULL, resolve, NULL, NULL, false));
    assert(b.rows[0].header && !b.rows[1].header);
    assert(strstr(b.rows[0].segments[0].text, "editado") && b.rows[0].segments[0].x == 6);
    assert(!b.rows[1].header && b.rows[1].segments[0].x == 0 && b.rows[1].icon_count == 2);
    assert(b.rows[1].indent == b.rows[0].segments[0].x);
    message_blocks_free(&b);
    json_object_set_new(m, "webhook_id", json_string(id));
    json_object_set_new(m, "author_id", json_null());
    json_object_set_new(m, "external_author", json_pack("{s:s}", "name", "Deploy App"));
    assert(history_message_webhook(m) && !strcmp(history_message_author(NULL, m), "Deploy App"));
    assert(message_blocks_build_visual(&b, m, history_message_author(NULL, m), "", 60, true, NULL,
                                       NULL, NULL, NULL, NULL, resolve, NULL, NULL, false));
    assert(strstr(b.rows[0].segments[0].text, "Deploy App [APP]"));
    message_blocks_free(&b);
    json_object_del(m, "external_author");
    assert(!strcmp(history_message_author(NULL, m), "Webhook"));
    json_object_set_new(m, "webhook_id", json_string("invalid"));
    assert(!history_message_webhook(m));
    json_decref(m);
}
static void font_render(void)
{
    graphics_terminal t = {
        .protocol = GRAPHICS_KITTY, .supported = true, .cell_width = 8, .cell_height = 16};
    graphics_image image = {0};
    assert(icons_render_unicode("👨‍👩‍👧‍👦", 16, 16, 0x15181e, t, 77, &image));
    assert(image.data && image.columns == 2 && image.rows == 1 && image.id == 77);
    graphics_image_free(&image);
}
static void grouping(void)
{
    json_t *a = json_pack("{s:s,s:s,s:s,s:s,s:s}", "id", id, "channel_id", id, "author_id", id,
                          "content", "First", "created_at", "2026-10-14T12:34:56Z");
    json_t *b = json_deep_copy(a);
    assert(a && b);
    assert(!message_same_author(NULL, b) && message_same_author(a, b));
    const char *other = "00000000-0000-4000-8000-000000000002";
    json_object_set_new(b, "author_id", json_string(other));
    assert(!message_same_author(a, b));
    json_object_set_new(b, "author_id", json_string(id));
    json_object_set_new(b, "channel_id", json_string(other));
    assert(!message_same_author(a, b));
    json_object_set_new(b, "channel_id", json_string(id));
    json_object_set_new(b, "created_at", json_string("2026-10-14T13:34:56Z"));
    assert(message_same_author(a, b));
    json_object_set_new(b, "created_at", json_string("2026-10-14T13:34:57Z"));
    assert(!message_same_author(a, b) && !message_same_author(b, a));
    json_object_set_new(b, "created_at", json_string("2026-10-15T12:34:56Z"));
    assert(!message_same_author(a, b));
    json_object_set_new(b, "created_at", json_string("2026-10-14T12:50:00Z"));
    assert(message_same_author(a, b));
    json_object_set_new(b, "edited_at", json_string("2026-10-14T12:51:00Z"));
    assert(!message_same_author(a, b));
    json_object_del(b, "edited_at");
    json_object_set_new(a, "author_id", json_null());
    json_object_set_new(b, "author_id", json_null());
    assert(!message_same_author(a, b));
    json_object_set_new(a, "webhook_id", json_string(id));
    assert(!message_same_author(a, b));
    json_object_set_new(b, "webhook_id", json_string(id));
    assert(message_same_author(a, b));
    json_t *external = json_pack("{s:s,s:s,s:s,s:s}", "source", "discord", "id", "external-id",
                                 "name", "App", "avatar_url", "https://example.invalid/avatar.png");
    json_object_set(a, "external_author", external);
    json_object_set_new(b, "external_author", json_deep_copy(external));
    assert(message_same_author(a, b));
    const char *fields[] = {"source", "id", "name", "avatar_url"};
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i) {
        json_object_set_new(json_object_get(b, "external_author"), fields[i],
                            json_string("different"));
        assert(!message_same_author(a, b));
        json_object_set_new(b, "external_author", json_deep_copy(external));
    }
    json_object_set_new(b, "edited_at", json_string("2026-10-15T12:35:56Z"));
    message_blocks blocks;
    assert(message_blocks_build_visual(&blocks, b, "App", "", 60, true, NULL, NULL, NULL, NULL,
                                       NULL, resolve, NULL, NULL, true));
    assert(!blocks.rows[0].header && !strcmp(blocks.rows[0].segments[0].key, "content"));
    assert(blocks.rows[0].segments[0].x == 0);
    assert(blocks.rows[0].indent == 6);
    assert(!strcmp(blocks.rows[1].segments[0].key, "edited") && blocks.rows[1].segments[0].muted);
    for (size_t i = 0; i < blocks.count; ++i)
        assert(!blocks.rows[i].header);
    message_blocks_free(&blocks);
    json_object_set_new(b, "attachments",
                        json_pack("[{s:s,s:s,s:s}]", "id", other, "mime_type", "image/png",
                                  "original_file_name", "picture.png"));
    json_object_set_new(b, "embeds", json_pack("[{s:s,s:s}]", "id", other, "title", "Preview"));
    assert(message_blocks_build_visual(&blocks, b, "App", "", 60, true, NULL, NULL, NULL, NULL,
                                       NULL, resolve, NULL, NULL, true));
    assert(blocks.media_count == 1);
    bool preview = false;
    for (size_t i = 0; i < blocks.count; ++i) {
        assert(!blocks.rows[i].header);
        for (int j = 0; j < blocks.rows[i].count; ++j)
            preview |= strstr(blocks.rows[i].segments[j].text, "Preview") != NULL;
    }
    assert(preview);
    message_blocks_free(&blocks);
    json_decref(external);
    json_decref(a);
    json_decref(b);
}
/* First segment of the first row after the content whose key starts with "status". */
static const message_segment *status_below(const message_blocks *blocks)
{
    for (size_t i = 0; i < blocks->count; ++i)
        if (!blocks->rows[i].header && blocks->rows[i].count &&
            !strncmp(blocks->rows[i].segments[0].key, "status", 6))
            return &blocks->rows[i].segments[0];
    return NULL;
}
/* An unconfirmed send of the same author joins the group as the confirmed
 * message will: no avatar or header, with its status and [x] below the text. */
static void pending_sends_join_the_group(void)
{
    json_t *a = json_pack("{s:s,s:s,s:s,s:s,s:s}", "id", id, "channel_id", id, "author_id", id,
                          "content", "First", "created_at", "2026-10-14T12:34:56Z");
    json_t *b =
        json_pack("{s:s,s:s,s:s,s:s,s:s,s:s,s:s,s:b}", "id", "pending-1", "channel_id", id,
                  "author_id", id, "content", "Second", "created_at", "2026-10-14T12:35:00Z",
                  "reply_to", "", "_papo_status", "enviando", "_papo_dismiss", 1);
    assert(a && b && message_same_author(a, b));
    /* Pending sends queue behind one another in the same group. */
    assert(message_same_author(b, b));
    json_object_set_new(b, "reply_to", json_string(id));
    assert(!message_same_author(a, b));
    json_object_set_new(b, "reply_to", json_string(""));
    json_object_set_new(b, "author_id", json_string("00000000-0000-4000-8000-000000000002"));
    assert(!message_same_author(a, b));
    json_object_set_new(b, "author_id", json_string(id));
    /* An edit awaiting the server has no [x] and keeps its header. */
    json_object_del(b, "_papo_dismiss");
    assert(!message_same_author(a, b));
    json_object_set_new(b, "_papo_dismiss", json_true());

    message_blocks blocks;
    assert(message_blocks_build_visual(&blocks, b, "josé", "", 60, true, NULL, NULL, NULL, NULL,
                                       NULL, resolve, NULL, NULL, true));
    for (size_t i = 0; i < blocks.count; ++i)
        assert(!blocks.rows[i].header);
    assert(!strcmp(blocks.rows[0].segments[0].key, "content"));
    const message_segment *status = status_below(&blocks);
    assert(status == &blocks.rows[1].segments[0] && blocks.rows[1].count == 1);
    assert(!strcmp(status->key, "status:dismiss") && !strcmp(status->text, "enviando [x]"));
    /* Exactly as wide as the text: the history puts [x] on its last three cells. */
    assert(status->x == 0 && status->width == 12 && status->muted && !status->bold);
    assert(blocks.rows[1].indent == blocks.rows[0].indent);
    assert(!blocks.rows[blocks.count - 1].count);
    message_blocks_free(&blocks);

    json_object_set_new(b, "_papo_status", json_string("falhou"));
    assert(message_blocks_build_visual(&blocks, b, "josé", "", 60, true, NULL, NULL, NULL, NULL,
                                       NULL, resolve, NULL, NULL, true));
    status = status_below(&blocks);
    assert(status && !strcmp(status->text, "falhou [x]") && status->bold && !status->muted);
    message_blocks_free(&blocks);

    /* Without room for the status in the text column, as in the header, it is
     * left out: 12 cells of "enviando [x]" against 10 beside the avatar gutter. */
    json_object_set_new(b, "_papo_status", json_string("enviando"));
    assert(message_blocks_build_visual(&blocks, b, "josé", "", 16, true, NULL, NULL, NULL, NULL,
                                       NULL, resolve, NULL, NULL, true));
    assert(!status_below(&blocks));
    message_blocks_free(&blocks);

    /* Starting a group, the status stays at the right of the header. */
    assert(message_blocks_build_visual(&blocks, b, "josé", "", 60, true, NULL, NULL, NULL, NULL,
                                       NULL, resolve, NULL, NULL, false));
    assert(!status_below(&blocks));
    bool in_header = false;
    for (size_t i = 0; i < blocks.count; ++i)
        for (int k = 0; blocks.rows[i].header && k < blocks.rows[i].count; ++k)
            in_header |= !strcmp(blocks.rows[i].segments[k].key, "status:dismiss") &&
                         blocks.rows[i].segments[k].x == 48;
    assert(in_header);
    message_blocks_free(&blocks);
    json_decref(a);
    json_decref(b);
}
/* Media blends transparency into the background of the cells it covers, so
 * each pair must report the theme's own background, not a stale constant. */
static void media_backgrounds_follow_the_theme(void)
{
    assert(theme_background_rgb(THEME_PANEL) == 0x000000);
    assert(theme_background_rgb(THEME_NORMAL) == 0x000000);
    assert(theme_background_rgb(THEME_EMBED_AREA) == 0x000000);
    assert(theme_background_rgb(THEME_HISTORY_AREA) == 0x15171b);
    assert(theme_background_rgb(THEME_FOCUS_AREA) == 0x1d2026);
    assert(theme_background_rgb(THEME_PANEL_ACTIVE) == 0x302419);
    assert(theme_background_rgb(THEME_PROFILE_BUTTON_FOCUS) == 0x50381f);
    assert(theme_background_rgb(THEME_NOTIFICATION_BUTTON_FOCUS) == 0x50381f);
    assert(theme_background_rgb(THEME_TEXT_SELECTION) == 0xffb347);
}
int main(void)
{
    assert(test_utf8_locale());
    init_graphemebreak();
    media_backgrounds_follow_the_theme();
    sequences();
    names();
    assets();
    avatar_refresh_keeps_last_good_image();
    visible_avatar_inputs();
    avatars_survive_scrolling_many_authors();
    time_and_header();
    grouping();
    pending_sends_join_the_group();
    font_render();
    puts("Emoji, assets, grouping and header checks passed");
    return 0;
}
