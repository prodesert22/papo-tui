#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "ui/media/message_blocks.h"
#include "config/app_mode.h"
#include "model/conversation/history.h"
#include "model/text/markdown.h"
#include "model/text/spoiler.h"
#include "model/text/translation.h"
#include "net/auth/session_time.h"
#include "ui/components/theme.h"
#include "ui/input/text.h"
#include "ui/media/graphics.h"
#include "ui/media/hyperlinks.h"
#include "ui/media/message_time.h"
#include <glib.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define IMAGE_GAP_COLUMNS 2
/* Messages further apart than this start a new group with their own header. */
#define GROUP_GAP_MS UINT64_C(3600000)
static const char *str(const json_t *obj, const char *key)
{
    const char *s = json_string_value(json_object_get(obj, key));
    return s ? s : "";
}
/* The server reports the MIME type it detected from the file's magic bytes.
 * That detection recognizes only a few containers, so a valid video can
 * arrive as a generic binary type. The file name extension is the remaining
 * hint available before the bytes are downloaded. */
static bool video_extension(const char *name)
{
    static const char *const extensions[] = {".mp4", ".m4v", ".mov",  ".mkv",  ".webm", ".ogv",
                                             ".avi", ".3gp", ".3g2",  ".mpg",  ".mpeg", ".mpe",
                                             ".wmv", ".flv", ".f4v",  ".m2ts", ".mts",  ".vob",
                                             ".asf", ".rm",  ".rmvb", ".divx", ".mxf"};
    const char *dot = strrchr(name, '.');
    if (!dot || !dot[1])
        return false;
    for (size_t i = 0; i < sizeof(extensions) / sizeof(*extensions); ++i)
        if (!g_ascii_strcasecmp(dot, extensions[i]))
            return true;
    return false;
}
/* An image or an audio file keeps its reported type; any other attachment is
 * a video when its name carries a known video container extension. */
static bool attachment_is_video(const char *mime, const char *name)
{
    if (g_str_has_prefix(mime, "video/"))
        return true;
    if (g_str_has_prefix(mime, "image/") || g_str_has_prefix(mime, "audio/"))
        return false;
    return video_extension(name);
}
/* Sound files the server reports as a generic or Ogg container keep their
 * player when the name carries a known audio extension. */
static bool audio_extension(const char *name)
{
    static const char *const extensions[] = {".mp3",  ".m4a", ".aac",  ".flac", ".wav",
                                             ".ogg",  ".oga", ".opus", ".wma",  ".aif",
                                             ".aiff", ".amr", ".mka",  ".weba"};
    const char *dot = strrchr(name, '.');
    if (!dot || !dot[1])
        return false;
    for (size_t i = 0; i < sizeof(extensions) / sizeof(*extensions); ++i)
        if (!g_ascii_strcasecmp(dot, extensions[i]))
            return true;
    return false;
}
/* Evaluated after attachment_is_video, so an Ogg video keeps its player. */
static bool attachment_is_audio(const char *mime, const char *name)
{
    if (g_str_has_prefix(mime, "audio/"))
        return true;
    return (!strcmp(mime, "application/ogg") || !strcmp(mime, "application/octet-stream")) &&
           audio_extension(name);
}
/* The server sniffs SVG text as XML, plain text or HTML (Go's
 * http.DetectContentType has no SVG signature) and .svgz as gzip, so the
 * name decides among those types. Other text files stay attachments. */
static bool attachment_is_svg(const char *mime, const char *name)
{
    size_t length = strcspn(mime, "; ");
    if (length == 13 && !g_ascii_strncasecmp(mime, "image/svg+xml", 13))
        return true;
    static const char *const types[] = {"text/xml",
                                        "application/xml",
                                        "text/plain",
                                        "text/html",
                                        "application/gzip",
                                        "application/x-gzip",
                                        "application/octet-stream"};
    bool generic = false;
    for (size_t i = 0; i < sizeof(types) / sizeof(*types); ++i)
        generic |= length == strlen(types[i]) && !g_ascii_strncasecmp(mime, types[i], length);
    const char *dot = strrchr(name, '.');
    return generic && dot &&
           (!g_ascii_strcasecmp(dot, ".svg") || !g_ascii_strcasecmp(dot, ".svgz"));
}
/* A message without a readable time keeps the author grouping. */
static bool close_in_time(const json_t *previous, const json_t *message)
{
    uint64_t a, b;
    if (!session_time_parse(str(previous, "created_at"), &a) ||
        !session_time_parse(str(message, "created_at"), &b))
        return true;
    return (a > b ? a - b : b - a) <= GROUP_GAP_MS;
}
bool message_same_author(const json_t *previous, const json_t *message)
{
    /* An unconfirmed send, which offers [x], joins the group and shows its
     * status below its text. An edit awaiting the server keeps its header,
     * where its status shows: the confirmed copy has one, marked edited. */
    if (!json_is_object(previous) || !json_is_object(message) ||
        (*str(message, "_papo_status") &&
         !json_is_true(json_object_get(message, "_papo_dismiss"))) ||
        strcmp(str(previous, "channel_id"), str(message, "channel_id")) ||
        !close_in_time(previous, message))
        return false;
    bool app = history_message_webhook(message);
    if (app != history_message_webhook(previous))
        return false;
    if (app) {
        if (strcmp(str(previous, "webhook_id"), str(message, "webhook_id")))
            return false;
        json_t *a = json_object_get(previous, "external_author"),
               *b = json_object_get(message, "external_author");
        const char *fields[] = {"source", "id", "name", "avatar_url"};
        for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); ++i)
            if (strcmp(str(a, fields[i]), str(b, fields[i])))
                return false;
        return true;
    }
    const char *id = str(message, "author_id");
    if (*str(message, "edited_at") || *str(message, "reply_to"))
        return false;
    return history_uuid(id) && !strcmp(str(previous, "author_id"), id);
}
static message_display display = {MESSAGE_DENSITY_NORMAL, true, true};
static uint64_t display_revision;
message_display message_display_get(void)
{
    return display;
}
bool message_display_set(message_display next)
{
    if (next.density > MESSAGE_DENSITY_COMFORTABLE)
        next.density = MESSAGE_DENSITY_NORMAL;
    if (next.density == display.density && next.timestamps == display.timestamps &&
        next.avatars == display.avatars)
        return false;
    display = next;
    ++display_revision;
    return true;
}
uint64_t message_display_revision(void)
{
    return display_revision;
}
uint64_t message_media_version(const json_t *entry)
{
    /* The moderation state is shown beside the file but never changes its
     * pixels: a live update of it must not drop an open viewer or reload. */
    json_t *stable = json_is_object(entry) ? json_copy((json_t *)entry) : NULL;
    if (stable)
        json_object_del(stable, "moderation_status");
    char *json = json_dumps(stable ? stable : entry, JSON_COMPACT | JSON_SORT_KEYS);
    json_decref(stable);
    if (!json)
        return 0;
    uint64_t hash = UINT64_C(14695981039346656037);
    for (const unsigned char *p = (const unsigned char *)json; *p; ++p) {
        hash ^= *p;
        hash *= UINT64_C(1099511628211);
    }
    free(json);
    return hash;
}
static bool reserve(message_blocks *b, size_t count)
{
    if (count <= b->capacity)
        return true;
    if (count > 262144)
        return false;
    size_t capacity = count + 32;
    message_row *rows = realloc(b->rows, capacity * sizeof(*rows));
    if (!rows)
        return false;
    memset(rows + b->capacity, 0, (capacity - b->capacity) * sizeof(*rows));
    b->rows = rows;
    b->capacity = capacity;
    return true;
}
static bool blank(message_blocks *b, bool card, bool top, bool bottom, unsigned color)
{
    if (!reserve(b, b->count + 1))
        return false;
    message_row *r = &b->rows[b->count++];
    r->card = card;
    r->top = top;
    r->bottom = bottom;
    r->color = color;
    return true;
}
/* Trailing spaces at a line end are invisible; when they overflow the column
 * they wrap alone into an extra empty row, so drop them before measuring.
 * Explicit newlines stay, keeping blank lines written by the author. */
static void trim_line_ends(text_buffer *buffer, unsigned char *styles, const char **targets)
{
    size_t out = 0, pending = 0;
    for (size_t at = 0; at < buffer->length; ++at) {
        uint32_t character = buffer->data[at];
        if (character == ' ' || character == '\t') {
            ++pending;
            continue;
        }
        if (character == '\n')
            pending = 0;
        else
            /* Styles move with their scalars. */
            for (size_t space = at - pending; pending; --pending, ++space) {
                if (styles)
                    styles[out] = styles[space];
                if (targets)
                    targets[out] = targets[space];
                buffer->data[out++] = ' ';
            }
        if (styles)
            styles[out] = styles[at];
        if (targets)
            targets[out] = targets[at];
        buffer->data[out++] = character;
    }
    buffer->length = out;
    buffer->data[out] = 0;
    if (buffer->cursor > out)
        buffer->cursor = out;
}
/* Appends one wrapped column at a specified row. Other columns can occupy the
 * same rows. All terminal controls pass through the shared Unicode decoder.
 * styles, when given, holds MARKDOWN_* bits for each scalar of value, which
 * must decode without dropping any (see text_sanitize). targets, when given
 * with styles, holds for each of those scalars the address of its bare link,
 * owned by b, or NULL. */
static bool column_styled(message_blocks *b, size_t start, const char *key, const char *value,
                          size_t offset, const unsigned char *styles, size_t styles_length,
                          const char *const *targets, int x, int width, bool bold, bool card,
                          unsigned color, size_t *end)
{
    if (width < 1)
        width = 1;
    size_t base = offset, style_base = 0, row = start;
    const char *p = value;
    unsigned char *marks = NULL;
    const char **opens = NULL;
    if (styles && !(marks = malloc(TEXT_LIMIT + 1)))
        return false;
    if (styles && targets && !(opens = malloc((TEXT_LIMIT + 1) * sizeof(*opens)))) {
        free(marks);
        return false;
    }
    do {
        text_buffer buffer;
        text_layout layout;
        const char *begin = p;
        mention_range first_mention;
        bool styled = b->resolver && (card || !strcmp(key, "content")) &&
                      mention_next(value, 0, &first_mention);
        if (!text_decode_chunk(&buffer, &p))
            goto fail;
        if (styled && *p) {
            mention_range range;
            size_t from = 0, cut = (size_t)(p - begin);
            while (mention_next(begin, from, &range)) {
                if (range.start >= cut)
                    break;
                if (range.end > cut) {
                    char *prefix = g_strndup(begin, range.start);
                    if (!prefix)
                        goto fail;
                    bool ok = text_decode(&buffer, prefix);
                    g_free(prefix);
                    if (!ok)
                        goto fail;
                    p = begin + range.start;
                    break;
                }
                from = range.end;
            }
        }
        if (styled)
            text_mentions(&buffer, b->resolver, b->resolver_context);
        if (marks) {
            for (size_t k = 0; k < buffer.length; ++k) {
                marks[k] = style_base + k < styles_length ? styles[style_base + k] : 0;
                if (opens)
                    opens[k] = style_base + k < styles_length ? targets[style_base + k] : NULL;
            }
            style_base += buffer.length;
        }
        trim_line_ends(&buffer, marks, opens);
        if (b->icon_resolver && (card || !strcmp(key, "content") || !strcmp(key, _("reply")) ||
                                 !strncmp(key, "reaction:", 9)))
            text_icons(&buffer, b->icon_resolver, b->icon_painter, b->icon_context);
        text_buffer visible;
        text_project(&buffer, &visible);
        if (card)
            text_measure_words(&buffer, width, &layout);
        else
            /* Messages have no end-of-line cursor: the full column width is
             * drawable, so ask text_measure for one extra cell to avoid
             * wrapping a cell that still fits (usually a trailing space). */
            text_measure(&buffer, width + 1, &layout);
        for (int line = 0; line < layout.rows; ++line) {
            if (!reserve(b, row + 1))
                goto fail;
            message_row *r = &b->rows[row];
            if (r->count == MESSAGE_COLUMNS)
                goto fail;
            message_segment *s = &r->segments[r->count++];
            size_t first = visible.length, last = first, source_first = buffer.length;
            for (size_t k = 0; k < layout.count; ++k)
                if (layout.cells[k].row == line) {
                    if (first == visible.length) {
                        first = layout.cells[k].display_start;
                        source_first = layout.cells[k].start;
                    }
                    last = layout.cells[k].display_end;
                }
            text_buffer part = {0};
            part.length = last - first;
            memcpy(part.data, visible.data + first, part.length * sizeof(part.data[0]));
            /* Row strings never contain newlines; wrapping is already measured. */
            while (part.length && part.data[part.length - 1] == '\n')
                --part.length;
            char encoded[TEXT_UTF8_BYTES];
            if (!text_encode(&part, encoded) || !(s->text = strdup(encoded)))
                goto fail;
            snprintf(s->key, sizeof(s->key), "%s", key);
            s->offset = base + source_first;
            s->x = x;
            s->width = width;
            s->bold = bold;
            if (styled || marks) {
                s->highlight = calloc(part.length + 1, 1);
                s->highlight_length = part.length;
                if (!s->highlight)
                    goto fail;
                for (size_t k = 0; k < layout.count; ++k) {
                    const text_cell *cell = &layout.cells[k];
                    if (cell->row != line || (!cell->mention && !marks))
                        continue;
                    unsigned char bits = cell->mention ? MARKDOWN_MENTION : 0;
                    if (marks && cell->start < buffer.length)
                        bits |= marks[cell->start];
                    for (size_t q = cell->display_start;
                         q < cell->display_end && q < first + part.length; ++q)
                        if (q >= first)
                            s->highlight[q - first] = bits;
                }
                /* Plain rows keep the ordinary label drawing. */
                bool marked = false;
                for (size_t q = 0; q < part.length && !marked; ++q)
                    marked = s->highlight[q] != 0;
                if (!styled && !marked) {
                    free(s->highlight);
                    s->highlight = NULL;
                    s->highlight_length = 0;
                }
            }
            /* The rows of a link keep its address for the terminal. */
            for (size_t k = 0; opens && s->highlight && k < layout.count; ++k) {
                const text_cell *cell = &layout.cells[k];
                if (cell->row != line || cell->start >= buffer.length || !opens[cell->start])
                    continue;
                if (!s->links && !(s->links = calloc(part.length + 1, sizeof(*s->links))))
                    goto fail;
                for (size_t q = cell->display_start;
                     q < cell->display_end && q < first + part.length; ++q)
                    if (q >= first)
                        s->links[q - first] = opens[cell->start];
            }
            for (size_t k = 0; k < layout.count; ++k)
                if (layout.cells[k].row == line && layout.cells[k].icon) {
                    message_icon_region *icons =
                        realloc(r->icons, (r->icon_count + 1) * sizeof(*icons));
                    if (!icons)
                        goto fail;
                    r->icons = icons;
                    message_icon_region *icon = &r->icons[r->icon_count++];
                    memset(icon, 0, sizeof(*icon));
                    icon->id = layout.cells[k].icon;
                    icon->x = x + layout.cells[k].column;
                    icon->offset = base + layout.cells[k].start;
                    snprintf(icon->key, sizeof(icon->key), "%s", key);
                    r->icon_painter = b->icon_painter;
                    r->icon_context = b->icon_context;
                }
            r->card = card;
            r->color = color;
            ++row;
            if (row > b->count)
                b->count = row;
        }
        base += buffer.length;
    } while (*p);
    free(marks);
    free(opens);
    *end = row;
    return true;
fail:
    free(marks);
    free(opens);
    return false;
}
static bool column(message_blocks *b, size_t start, const char *key, const char *value, int x,
                   int width, bool bold, bool card, unsigned color, size_t *end)
{
    return column_styled(b, start, key, value, 0, NULL, 0, NULL, x, width, bold, card, color, end);
}
static bool text(message_blocks *b, const char *key, const char *value, int width, bool bold,
                 bool card, unsigned color)
{
    size_t end;
    return column(b, b->count, key, value, card ? 2 : 0, width - (card ? 4 : 0), bold, card, color,
                  &end);
}
/* One run of lines of the rendered text, [from, to) in bytes and scalars. A
 * run of code block lines becomes a box: its rows are inset by one cell on
 * each side and drawn over the block background across the whole width. */
static bool markdown_run(message_blocks *b, const markdown_text *rendered,
                         const char *const *targets, size_t from, size_t to, size_t first,
                         size_t last, bool code, int width)
{
    char *part = g_strndup(rendered->text + from, to - from);
    if (!part)
        return false;
    size_t start = b->count, end;
    bool inset = code && width > 2;
    bool ok = column_styled(b, start, "content", part, first, rendered->styles + first,
                            last - first, targets ? targets + first : NULL, inset ? 1 : 0,
                            inset ? width - 2 : width, false, false, 0, &end);
    g_free(part);
    for (size_t i = start; ok && i < b->count; ++i)
        b->rows[i].code = code;
    return ok;
}
/* For each scalar of the rendered text, the address its bare link opens: an
 * address written out in the text, which is what the terminal opens when its
 * rows are hyperlinks. The label of a written link names no address of its
 * own. The array is owned by the caller and its addresses by b; NULL without
 * links, or without memory, when the text is only shown. */
static const char **link_targets(message_blocks *b, const markdown_text *rendered)
{
    const char **targets = NULL;
    const char *text = rendered->text;
    size_t byte = 0, scalar = 0;
    while (text[byte]) {
        size_t start_byte = byte, start = scalar;
        bool link = rendered->styles[scalar] & MARKDOWN_LINK;
        while (text[byte] && (bool)(rendered->styles[scalar] & MARKDOWN_LINK) == link) {
            byte = (size_t)(g_utf8_next_char(text + byte) - text);
            ++scalar;
        }
        if (!link)
            continue;
        char *label = g_strndup(text + start_byte, byte - start_byte);
        char *address = markdown_only_link(label);
        g_free(label);
        char **links = address ? realloc(b->links, (b->link_count + 1) * sizeof(*links)) : NULL;
        if (links)
            b->links = links;
        if (links && !targets)
            targets = calloc(rendered->length + 1, sizeof(*targets));
        if (!links || !targets) {
            g_free(address);
            continue;
        }
        b->links[b->link_count++] = address;
        for (size_t k = start; k < scalar; ++k)
            targets[k] = address;
    }
    return targets;
}
static bool spoiler_region(message_blocks *b, size_t start, size_t rows, int width, int button_row,
                           int button_x, int button_width, size_t index);
/* A hidden spoiler of the text shows a block for each of its characters, so
 * neither the history, a mouse selection nor a screen reader gets the text,
 * and it opens no link. Line breaks stay. */
#define SPOILER_CELL "▒"
static bool mask_spoilers(markdown_text *rendered)
{
    if (!rendered->spoilers)
        return false;
    GString *masked = g_string_sized_new(strlen(rendered->text) + 1);
    const char *p = rendered->text;
    bool any = false;
    for (size_t i = 0; i < rendered->length && *p; ++i) {
        const char *next = g_utf8_next_char(p);
        if (rendered->spoilers[i] && *p != '\n') {
            g_string_append(masked, SPOILER_CELL);
            rendered->styles[i] &= (unsigned char)~MARKDOWN_LINK;
            any = true;
        } else
            g_string_append_len(masked, p, next - p);
        p = next;
    }
    g_free(rendered->text);
    rendered->text = g_string_free(masked, FALSE);
    return any;
}
/* The message text with its Markdown rendered; the raw text when it cannot be.
 * hide keeps the text's spoilers hidden: a click on a row that holds one
 * shows them. */
static bool markdown_content(message_blocks *b, const char *value, int width, bool hide)
{
    char *clean = text_sanitize(value);
    markdown_text rendered;
    bool ok = true;
    /* Markers with nothing inside, such as an empty code block, stay visible. */
    bool visible = clean && markdown_render(clean, &rendered);
    if (visible && !rendered.text[strspn(rendered.text, " \n")]) {
        markdown_text_free(&rendered);
        visible = false;
    }
    g_free(clean);
    if (!visible) {
        char *masked = hide ? spoiler_hide(value) : NULL;
        ok = (!hide || masked) &&
             text(b, "content", masked ? masked : value, width, false, false, 0);
        g_free(masked);
        return ok;
    }
    bool masked = hide && mask_spoilers(&rendered);
    size_t first_row = b->count;
    /* Split the text into runs of plain lines and of code block lines. A
     * line belongs to a block when any of its scalars, its end included, is
     * part of one; the newline between two runs only separates their rows. */
    const char *text = rendered.text;
    const char **targets = link_targets(b, &rendered);
    size_t byte = 0, scalar = 0, run_byte = 0, run_scalar = 0;
    int run = -1;
    for (;;) {
        size_t line_byte = byte, line_scalar = scalar;
        bool code = false;
        while (text[byte] && text[byte] != '\n') {
            code |= markdown_code_block(rendered.styles[scalar]);
            byte = (size_t)(g_utf8_next_char(text + byte) - text);
            ++scalar;
        }
        bool more = text[byte] == '\n';
        if (more)
            code |= markdown_code_block(rendered.styles[scalar]);
        if (run >= 0 && code != (bool)run) {
            if (!(ok = markdown_run(b, &rendered, targets, run_byte, line_byte - 1, run_scalar,
                                    line_scalar - 1, run, width)))
                break;
            run_byte = line_byte;
            run_scalar = line_scalar;
        }
        run = code;
        if (!more) {
            ok =
                markdown_run(b, &rendered, targets, run_byte, byte, run_scalar, scalar, run, width);
            break;
        }
        ++byte;
        ++scalar;
    }
    free(targets);
    markdown_text_free(&rendered);
    for (size_t row = first_row; ok && masked && row < b->count; ++row) {
        bool hidden = false;
        for (int k = 0; k < b->rows[row].count && !hidden; ++k)
            hidden = strstr(b->rows[row].segments[k].text, SPOILER_CELL) != NULL;
        if (hidden)
            ok = spoiler_region(b, row, 1, width, 0, 0, 0, HISTORY_SPOILER_TEXT);
    }
    return ok;
}
static bool emoji_content(message_blocks *b, const char *value, int width, bool graphics,
                          bool *rendered)
{
    *rendered = false;
    graphics_terminal terminal = graphics_terminal_get();
    if (!graphics || !b->icon_resolver || !b->icon_painter || terminal.cell_width < 1 ||
        terminal.cell_height < 1)
        return true;
    glong length = 0;
    gunichar *points = g_utf8_to_ucs4(value, -1, NULL, &length, NULL);
    if (!points)
        return true;
    bool any = false;
    for (size_t at = 0; at < (size_t)length;) {
        if (g_unichar_isspace(points[at])) {
            ++at;
            continue;
        }
        uint32_t icon;
        size_t consumed =
            b->icon_resolver(b->icon_context, points + at, (size_t)length - at, 0, &icon);
        if (!consumed || consumed > (size_t)length - at) {
            g_free(points);
            return true;
        }
        any = true;
        at += consumed;
    }
    if (!any) {
        g_free(points);
        return true;
    }
    int columns = (graphics_scale_pixels(MESSAGE_EMOJI_PIXELS, terminal.cell_height) +
                   terminal.cell_width - 1) /
                  terminal.cell_width;
    if (columns > width)
        columns = width;
    /* Fill the whole cell span so adjacent emojis touch even when the cell
     * width does not divide the nominal 48-pixel preview. */
    int pixels = columns * terminal.cell_width;
    int rows = (pixels + terminal.cell_height - 1) / terminal.cell_height;
    size_t line = b->count;
    int x = 0;
    bool new_line = true;
    for (size_t at = 0; at < (size_t)length;) {
        if (g_unichar_isspace(points[at])) {
            if (points[at] == '\n' && x) {
                new_line = true;
                x = 0;
            }
            ++at;
            continue;
        }
        uint32_t id;
        size_t consumed =
            b->icon_resolver(b->icon_context, points + at, (size_t)length - at, 0, &id);
        if (!consumed || consumed > (size_t)length - at)
            goto error;
        if (x && x + columns > width) {
            new_line = true;
            x = 0;
        }
        if (new_line) {
            line = b->count;
            for (int sub = 0; sub < rows; ++sub) {
                if (!blank(b, false, false, false, 0))
                    goto error;
                message_row *r = &b->rows[line + (size_t)sub];
                message_segment *s = &r->segments[r->count++];
                snprintf(s->key, sizeof(s->key), "content:emoji:%d", sub);
                s->offset = at;
                s->width = width;
                s->text = strdup("");
                if (!s->text)
                    goto error;
            }
            new_line = false;
        }
        for (int sub = 0; sub < rows; ++sub) {
            message_row *r = &b->rows[line + (size_t)sub];
            message_icon_region *icons = realloc(r->icons, (r->icon_count + 1) * sizeof(*icons));
            if (!icons)
                goto error;
            r->icons = icons;
            message_icon_region *icon = &r->icons[r->icon_count++];
            *icon =
                (message_icon_region){.id = id, .x = x, .pixels = pixels, .row = sub, .offset = at};
            snprintf(icon->key, sizeof(icon->key), "content");
        }
        x += columns;
        at += consumed;
    }
    g_free(points);
    *rendered = true;
    return true;
error:
    g_free(points);
    return false;
}
static bool labeled(message_blocks *b, const char *key, const char *prefix, const char *value,
                    int width, bool bold, bool card, unsigned color)
{
    size_t length = strlen(prefix) + strlen(value) + 1;
    char *joined = malloc(length);
    if (!joined)
        return false;
    snprintf(joined, length, "%s%s", prefix, value);
    bool ok = text(b, key, joined, width, bold, card, color);
    free(joined);
    return ok;
}
static void style(message_blocks *b, size_t first, bool muted, bool link)
{
    for (size_t i = first; i < b->count; ++i)
        for (int j = 0; j < b->rows[i].count; ++j) {
            b->rows[i].segments[j].muted = muted;
            b->rows[i].segments[j].link = link;
        }
}
void message_file_size_label(int64_t bytes, char *label, size_t capacity)
{
    static const char *const units[] = {"bytes", "KB", "MB", "GB"};
    if (bytes < 0) {
        snprintf(label, capacity, _("tamanho desconhecido"));
        return;
    }
    double value = (double)bytes;
    size_t unit = 0;
    while (value >= 1024.0 && unit + 1 < G_N_ELEMENTS(units)) {
        value /= 1024.0;
        ++unit;
    }
    if (unit)
        snprintf(label, capacity, "%.2f %s", value, units[unit]);
    else
        snprintf(label, capacity, "%lld %s", (long long)bytes, units[unit]);
}
/* File card: icon, name as a link, size, and a download button on the right.
 * Every string is remote text and goes through the shared Unicode decoder. */
static bool file_card(message_blocks *b, const char *key, const char *name, int64_t size,
                      const char *moderation, size_t index, int width)
{
    int card_width = width > 56 ? 56 : width;
    bool button = card_width >= 16;
    size_t start = b->count, row, end, button_end;
    char icon_key[160], button_key[160], detail[96], size_text[48];
    snprintf(icon_key, sizeof(icon_key), "%s:icon", key);
    snprintf(button_key, sizeof(button_key), "%s:download", key);
    if (!blank(b, true, true, false, 0))
        return false;
    row = b->count;
    if (!column(b, row, icon_key, "▤", 2, 1, false, true, 0, &end) ||
        !column(b, row, key, name, 4, card_width - 4 - (button ? 8 : 2), false, true, 0, &end))
        return false;
    int button_x = card_width - 7;
    if (button && !column(b, row, button_key, "[ ↓ ]", button_x, 5, true, true, 0, &button_end))
        return false;
    style(b, row, false, true);
    message_file_size_label(size, size_text, sizeof(size_text));
    if (!strcmp(moderation, "sensitive") || !strcmp(moderation, "blocked"))
        snprintf(detail, sizeof(detail), _("%s · Moderação: %s"), size_text, moderation);
    else
        snprintf(detail, sizeof(detail), "%s", size_text);
    size_t detail_row = b->count;
    if (!column(b, detail_row, key, detail, 4, card_width - 6, false, true, 0, &end))
        return false;
    style(b, detail_row, true, false);
    if (!blank(b, true, false, true, 0))
        return false;
    for (size_t r = start; r < b->count; ++r)
        b->rows[r].card_width = card_width;
    if (button) {
        message_file_region *files = realloc(b->files, (b->file_count + 1) * sizeof(*files));
        if (!files)
            return false;
        b->files = files;
        b->files[b->file_count++] = (message_file_region){(int)row, button_x, 5, index};
    }
    return true;
}
/* What kind of file an attachment is, in a word; it never names the file. */
static const char *attachment_kind(const char *mime, const char *name)
{
    return !strcmp(mime, "image/gif")                                          ? "GIF"
           : g_str_has_prefix(mime, "image/") || attachment_is_svg(mime, name) ? _("Imagem")
           : attachment_is_video(mime, name)                                   ? _("Vídeo")
           : attachment_is_audio(mime, name)                                   ? _("Áudio")
                                                                               : _("Anexo");
}
static int label_cells(const char *label)
{
    text_buffer buffer;
    text_layout measured;
    if (!text_decode(&buffer, label))
        return 0;
    text_measure(&buffer, 4096, &measured);
    return measured.count ? measured.cells[measured.count - 1].column : 0;
}
static bool spoiler_region(message_blocks *b, size_t start, size_t rows, int width, int button_row,
                           int button_x, int button_width, size_t index)
{
    message_spoiler_region *spoilers =
        realloc(b->spoilers, (b->spoiler_count + 1) * sizeof(*spoilers));
    if (!spoilers)
        return false;
    b->spoilers = spoilers;
    b->spoilers[b->spoiler_count++] = (message_spoiler_region){.row = (int)start,
                                                               .rows = (int)rows,
                                                               .width = width,
                                                               .button_row = button_row,
                                                               .button_x = button_x,
                                                               .button_width = button_width,
                                                               .index = index};
    return true;
}
/* A spoiler the reader has not shown: a card with the kind of file and its
 * size, never its name or a preview, so nothing of it is downloaded. A click
 * on the card, or Mostrar spoiler in the message menu, shows it. */
static bool spoiler_card(message_blocks *b, const char *key, const char *kind, int64_t size,
                         const char *moderation, size_t index, int width)
{
    int card_width = width > 56 ? 56 : width;
    const char *label = _("[ Mostrar ]");
    int button_width = label_cells(label);
    bool button = button_width > 0 && card_width >= button_width + 16;
    int button_x = button ? card_width - button_width - 2 : 0;
    size_t start = b->count, row, end;
    char icon_key[160], button_key[160], detail[160], size_text[48];
    snprintf(icon_key, sizeof(icon_key), "%s:icon", key);
    snprintf(button_key, sizeof(button_key), "%s:show", key);
    if (!blank(b, true, true, false, 0))
        return false;
    row = b->count;
    if (!column(b, row, icon_key, "▒", 2, 1, false, true, 0, &end) ||
        !column(b, row, key, _("Spoiler"), 4, (button ? button_x - 1 : card_width - 2) - 4, true,
                true, 0, &end))
        return false;
    if (button && !column(b, row, button_key, label, button_x, button_width, true, true, 0, &end))
        return false;
    message_file_size_label(size, size_text, sizeof(size_text));
    if (!strcmp(moderation, "sensitive") || !strcmp(moderation, "blocked"))
        snprintf(detail, sizeof(detail), _("%s · %s · Moderação: %s"), kind, size_text, moderation);
    else
        snprintf(detail, sizeof(detail), "%s · %s", kind, size_text);
    size_t detail_row = b->count;
    if (!column(b, detail_row, key, detail, 4, card_width - 6, false, true, 0, &end))
        return false;
    style(b, detail_row, true, false);
    if (!blank(b, true, false, true, 0))
        return false;
    for (size_t r = start; r < b->count; ++r)
        b->rows[r].card_width = card_width;
    return spoiler_region(b, start, b->count - start, card_width, (int)row, button_x,
                          button ? button_width : 0, index);
}
void message_reaction_label(chat_assets *assets, const json_t *emoji, char *label, size_t capacity)
{
    const char *unicode = str(emoji, "unicode");
    const server_emoji *e = assets ? chat_assets_emoji_id(assets, str(emoji, "emoji_id")) : NULL;
    if (*unicode)
        snprintf(label, capacity, "%s", unicode);
    else
        snprintf(label, capacity, ":%s:", e ? e->name : "emoji");
}
static bool reaction_rows(message_blocks *b, json_t *message, int width)
{
    size_t index;
    json_t *emoji;
    int x = 0;
    json_array_foreach(json_object_get(message, "reactions"), index, emoji)
    {
        if (b->reaction_count == 20)
            break;
        if (!history_reaction_valid(emoji) || !json_is_integer(json_object_get(emoji, "count")) ||
            json_integer_value(json_object_get(emoji, "count")) <= 0)
            continue;
        char glyph[160], label[224], key[40];
        /* The icon resolver owns catalog identity; recover a custom label via
         * its context only in callers. A serialized display name is optional. */
        if (*str(emoji, "unicode"))
            snprintf(glyph, sizeof(glyph), "%s", str(emoji, "unicode"));
        else
            snprintf(glyph, sizeof(glyph),
                     ":%s:", *str(emoji, "_display_name") ? str(emoji, "_display_name") : "emoji");
        snprintf(label, sizeof(label), "[%s %lld]", glyph,
                 (long long)json_integer_value(json_object_get(emoji, "count")));
        text_buffer buffer;
        text_layout measured;
        if (!text_decode(&buffer, label))
            return false;
        text_icons(&buffer, b->icon_resolver, b->icon_painter, b->icon_context);
        text_measure(&buffer, 4096, &measured);
        int cells = measured.cells[measured.count - 1].column;
        if (cells > width) {
            text_measure(&buffer, width + 1, &measured);
            for (size_t k = 0; k + 1 < measured.count; ++k)
                if (measured.cells[k].row) {
                    buffer.length = measured.cells[k].start;
                    buffer.data[buffer.length] = 0;
                    break;
                }
            char clipped[TEXT_UTF8_BYTES];
            if (!text_encode(&buffer, clipped))
                return false;
            snprintf(label, sizeof(label), "%.*s", (int)sizeof(label) - 1, clipped);
            cells = width;
        }
        if (x && x + cells > width) {
            x = 0;
        }
        /* Each pill owns rows: place them horizontally after construction.
         * This keeps the existing bounded three-column layout unchanged. */
        size_t start = b->count;
        snprintf(key, sizeof(key), "reaction:%zu", index);
        if (!text(b, key, label, cells + 1, false, false, 0))
            return false;
        message_reaction_region *r = &b->reactions[b->reaction_count++];
        *r = (message_reaction_region){.row = (int)start,
                                       .x = x,
                                       .width = cells,
                                       .index = index,
                                       .mine = history_reaction_mine(message, emoji)};
        for (size_t j = start; j < b->count; ++j) {
            b->rows[j].x = 0;
            /* wrap_images assigns the final y; reaction tiles can share it. */
            b->rows[j].tile_width = cells;
            b->rows[j].tile_rows = 1;
            b->rows[j].reaction = true;
        }
        x += cells + IMAGE_GAP_COLUMNS;
    }
    return true;
}
static bool region(message_blocks *b, int index, size_t start, size_t end, size_t image_start,
                   int x, int width, int height)
{
    for (size_t i = start; i < end; ++i) {
        message_row *r = &b->rows[i];
        if (r->media_count == 2)
            return false;
        r->media[r->media_count++] =
            (message_media_region){index, (int)i - (int)image_start, height, x, width};
    }
    return true;
}
static int add_media(message_blocks *b, json_t *message, json_t *entry, const char *role,
                     const char *label, auth_media_kind kind, bool video)
{
    const char *id = str(entry, "id");
    if (strlen(id) != 36)
        return -1;
    size_t n = b->media_count;
    message_media *items = realloc(b->media, (n + 1) * sizeof(*items));
    if (!items)
        return -1;
    b->media = items;
    message_media *m = &items[n];
    memset(m, 0, sizeof(*m));
    snprintf(m->id, sizeof(m->id), "%s", id);
    snprintf(m->message, sizeof(m->message), "%s", str(message, "id"));
    snprintf(m->role, sizeof(m->role), "%s", role);
    snprintf(m->label, sizeof(m->label), "%s", label);
    json_t *properties = entry;
    if (kind == AUTH_MEDIA_EMBED) {
        properties = json_object_get(entry, role);
        if (!strcmp(role, "author"))
            properties = json_object_get(properties, "media");
    }
    snprintf(m->mime, sizeof(m->mime), "%s", str(properties, "mime_type"));
    snprintf(m->original_file_name, sizeof(m->original_file_name), "%s",
             str(properties, "original_file_name"));
    json_t *size = json_object_get(properties, "size_bytes");
    m->size_known = json_is_integer(size) && json_integer_value(size) >= 0;
    if (m->size_known)
        m->size_bytes = json_integer_value(size);
    json_int_t w = json_integer_value(json_object_get(properties, "width"));
    json_int_t h = json_integer_value(json_object_get(properties, "height"));
    m->source_width = w > 0 && w <= INT_MAX ? (int)w : 0;
    m->source_height = h > 0 && h <= INT_MAX ? (int)h : 0;
    snprintf(m->moderation, sizeof(m->moderation), "%s", str(entry, "moderation_status"));
    snprintf(m->created_at, sizeof(m->created_at), "%s", str(entry, "created_at"));
    snprintf(m->thumbnail_id, sizeof(m->thumbnail_id), "%s", str(entry, "thumbnail_id"));
    m->version = message_media_version(entry);
    m->position = (unsigned)n;
    m->kind = kind;
    m->video = video;
    ++b->media_count;
    return (int)n;
}
/* Hosts whose link previews are short silent loops that behave like GIFs. */
static bool gif_provider(const char *url)
{
    static const char *const hosts[] = {"giphy.com", "tenor.com", "klipy.com"};
    if (!g_str_has_prefix(url, "https://"))
        return false;
    const char *host = url + 8;
    size_t length = strcspn(host, "/:?#");
    for (size_t i = 0; i < G_N_ELEMENTS(hosts); ++i) {
        size_t n = strlen(hosts[i]);
        if (length >= n && !g_ascii_strncasecmp(host + length - n, hosts[i], n) &&
            (length == n || host[length - n - 1] == '.'))
            return true;
    }
    return false;
}
static bool media(message_blocks *b, json_t *message, json_t *entry, const char *key,
                  const char *role, const char *label, auth_media_kind kind, bool video, int width,
                  bool graphics, bool card, unsigned color, bool clip)
{
    if (app_mode_get() == APP_MODE_ULTRALIGHT)
        return labeled(b, key, video ? _("Vídeo: ") : _("Imagem: "), label, width, false, card,
                       color);
    int n = add_media(b, message, entry, role, label, kind, video);
    if (n < 0)
        return strlen(str(entry, "id")) != 36;
    b->media[n].full_width = true;
    b->media[n].clip = clip && video && graphics;
    size_t start = b->count;
    /* A graphical preview is the image itself; Ctrl+J is documented in the UI. */
    if ((!graphics || video) &&
        !labeled(b, key, video ? (graphics ? "▶ " : _("[▶ Vídeo] ")) : _("[Imagem] "), label, width,
                 false, card, color))
        return false;
    size_t image_start = b->count;
    int height = graphics && (!video || kind == AUTH_MEDIA_ATTACHMENT || b->media[n].clip) ? 6 : 0;
    b->media[n].player_cover = video && height && !b->media[n].clip;
    int media_width = width - (card ? 4 : 0);
    if (height && b->measure)
        b->measure(b->measure_context, &b->media[n], media_width, &media_width, &height);
    for (int i = 0; i < height; ++i)
        if (!blank(b, card, false, false, color))
            return false;
    if (height > 0 && !card) {
        b->rows[start].tile_width = media_width;
        b->rows[start].tile_rows = (int)(b->count - start);
    }
    return region(b, n, start, b->count, image_start, card ? 2 : 0, media_width, height);
}
/* An audio attachment is one clickable label row that opens the player. It
 * has no preview, so nothing is downloaded until the player opens. */
static bool audio_media(message_blocks *b, json_t *message, json_t *entry, const char *key,
                        const char *label, int width, bool graphics)
{
    int n = add_media(b, message, entry, "attachment", label, AUTH_MEDIA_ATTACHMENT, true);
    if (n < 0)
        return strlen(str(entry, "id")) != 36;
    b->media[n].audio = true;
    b->media[n].full_width = true;
    size_t start = b->count;
    /* Plain text under the inline player bar the media view paints. */
    (void)graphics;
    if (!labeled(b, key, "[▶] ", label, width, false, false, 0))
        return false;
    return region(b, n, start, b->count, b->count, 0, width, 0);
}
/* A direct link to an animated GIF, APNG or WebP on a site known for GIFs. The text is untrusted,
 * so only https addresses on these hosts are ever fetched. */
static bool gif_path(const char *url, size_t length, size_t from)
{
    /* The address ends at length: what follows it, such as the punctuation
     * or the || of a spoiler around it, is not part of its path. */
    size_t path = from;
    while (path < length && url[path] != '?' && url[path] != '#')
        ++path;
    static const char *const extensions[] = {".gif", ".apng", ".webp"};
    for (size_t i = 0; i < G_N_ELEMENTS(extensions); ++i) {
        size_t n = strlen(extensions[i]);
        if (path > from + n && !g_ascii_strncasecmp(url + path - n, extensions[i], n))
            return true;
    }
    return false;
}
static bool gif_link(const char *url, size_t length)
{
    static const char *const hosts[] = {"giphy.com", "tenor.com", "klipy.com", "wikimedia.org"};
    if (length < 16 || length >= sizeof(((message_media *)0)->url))
        return false;
    /* Tests point the GIF search at a local mock; its origin is trusted too. */
    const char *test = getenv("PAPO_GIF_SEARCH_URL");
    const char *scheme = test ? strstr(test, "://") : NULL;
    if (scheme) {
        size_t origin = (size_t)(scheme + 3 - test) + strcspn(scheme + 3, "/?#");
        if (length > origin && !strncmp(url, test, origin) && url[origin] == '/')
            return gif_path(url, length, origin);
    }
    if (g_ascii_strncasecmp(url, "https://", 8))
        return false;
    size_t host_length = strcspn(url + 8, "/:?#@");
    if (host_length >= length - 8 || url[8 + host_length] != '/')
        return false;
    bool known = false;
    for (size_t i = 0; i < G_N_ELEMENTS(hosts); ++i) {
        size_t n = strlen(hosts[i]);
        known |= host_length > n && !g_ascii_strncasecmp(url + 8 + host_length - n, hosts[i], n) &&
                 url[8 + host_length - n - 1] == '.';
    }
    return known && gif_path(url, length, 8 + host_length);
}
/* Draws each such link in the text as a picture that animates in place. */
static bool gif_links(message_blocks *b, json_t *message, const char *content, int width,
                      bool graphics)
{
    if (!graphics || app_mode_get() == APP_MODE_ULTRALIGHT)
        return true;
    int found = 0;
    for (const char *p = content; *p && found < 3;) {
        p += strspn(p, " \t\r\n");
        size_t length = strcspn(p, " \t\r\n");
        const char *token = p;
        p += length;
        while (length && *token == '|') {
            ++token;
            --length;
        }
        while (length && strchr(".,;:!?)>\"'|", token[length - 1]))
            --length;
        if (!gif_link(token, length))
            continue;
        ++found;
        char url[sizeof(((message_media *)0)->url)];
        snprintf(url, sizeof(url), "%.*s", (int)length, token);
        char *digest = g_compute_checksum_for_string(G_CHECKSUM_SHA256, url, -1);
        if (!digest)
            return false;
        char id[37];
        snprintf(id, sizeof(id), "%.8s-%.4s-%.4s-%.4s-%.12s", digest, digest + 8, digest + 12,
                 digest + 16, digest + 20);
        g_free(digest);
        json_t *entry = json_pack("{s:s}", "id", id);
        char key[64];
        snprintf(key, sizeof(key), "link:%d", found);
        size_t before = b->media_count;
        bool ok = entry && media(b, message, entry, key, "link", "GIF", AUTH_MEDIA_ATTACHMENT,
                                 false, width, graphics, false, 0, false);
        json_decref(entry);
        if (!ok)
            return false;
        if (b->media_count > before)
            snprintf(b->media[b->media_count - 1].url, sizeof(b->media[0].url), "%s", url);
    }
    return true;
}
/* Keep each tile's rows, strings and hit regions owned by the message. Position
 * them without merging rows or imposing a fixed number of images per line. */
static bool wrap_images(message_blocks *b, int width)
{
    size_t count = b->count;
    size_t tiles = 0;
    for (size_t i = 0; i < count; ++i)
        tiles += b->rows[i].tile_rows > 0;
    if (tiles > 1)
        for (size_t i = 0; i < count;) {
            int rows = b->rows[i].tile_rows;
            if (!rows) {
                ++i;
                continue;
            }
            if (b->rows[i].card) {
                /* Preserve each preview's text and padding, but don't reserve
                 * unused card width between neighboring images. */
                int used = 8;
                for (int j = 0; j < rows; ++j) {
                    message_row *r = &b->rows[i + j];
                    for (int k = 0; k < r->count; ++k) {
                        message_segment *s = &r->segments[k];
                        int end = s->x + text_label(NULL, 0, 0, s->width, s->text) + 2;
                        if (end > used)
                            used = end;
                    }
                    for (int k = 0; k < r->media_count; ++k) {
                        int end = r->media[k].x + r->media[k].width + 2;
                        if (end > used)
                            used = end;
                    }
                }
                if (used < b->rows[i].tile_width) {
                    b->rows[i].tile_width = used;
                    for (int j = 0; j < rows; ++j) {
                        message_row *r = &b->rows[i + j];
                        r->card_width = used;
                        for (int k = 0; k < r->count; ++k)
                            if (r->segments[k].width > used - r->segments[k].x - 2)
                                r->segments[k].width = used - r->segments[k].x - 2;
                    }
                }
            }
            i += (size_t)rows;
        }
    int y = 0, line_y = 0, right = 0, line_height = 0;
    bool line = false;
    for (size_t i = 0; i < count;) {
        int tile_width = b->rows[i].tile_width, tile_rows = b->rows[i].tile_rows;
        if (!tile_rows) {
            if (line) {
                y = line_y + line_height;
                line = false;
            }
            b->rows[i].y = y++;
            ++i;
            continue;
        }
        if (tile_width < 1 || tile_width > width || tile_rows < 1 || (size_t)tile_rows > count - i)
            return false;
        if (line && b->rows[i].reaction && i && !b->rows[i - 1].reaction) {
            y = line_y + line_height;
            line = false;
        }
        int x = 0;
        if (line) {
            int remaining = width - right;
            if (remaining < IMAGE_GAP_COLUMNS || tile_width > remaining - IMAGE_GAP_COLUMNS) {
                y = line_y + line_height;
                if (!b->rows[i].reaction) {
                    size_t gap = b->count;
                    if (!blank(b, false, false, false, 0))
                        return false;
                    b->rows[gap].y = y++;
                }
                line = false;
            } else
                x = right + IMAGE_GAP_COLUMNS;
        }
        if (!line) {
            line_y = y;
            line_height = 0;
            line = true;
        }
        for (int j = 0; j < tile_rows; ++j) {
            b->rows[i + j].x = x;
            b->rows[i + j].y = line_y + j;
        }
        right = x + tile_width;
        if (tile_rows > line_height)
            line_height = tile_rows;
        i += (size_t)tile_rows;
    }
    b->height = line ? line_y + line_height : y;
    /* Preserve the final message separator as the last logical row. */
    if (b->count > count) {
        message_row separator = b->rows[count - 1];
        memmove(b->rows + count - 1, b->rows + count, (b->count - count) * sizeof(*b->rows));
        b->rows[b->count - 1] = separator;
    }
    return true;
}
bool message_blocks_build_mentions(message_blocks *b, json_t *m, const char *author,
                                   const char *reply, int width, bool graphics,
                                   mention_resolver resolver, void *context, const char *self)
{
    return message_blocks_build_sized_mentions(b, m, author, reply, width, graphics, NULL, NULL,
                                               resolver, context, self);
}
bool message_blocks_build_sized(message_blocks *b, json_t *m, const char *author, const char *reply,
                                int width, bool graphics, message_media_measure measure,
                                void *context)
{
    return message_blocks_build_sized_mentions(b, m, author, reply, width, graphics, measure,
                                               context, NULL, NULL, NULL);
}
bool message_blocks_build_sized_mentions(message_blocks *b, json_t *m, const char *author,
                                         const char *reply, int width, bool graphics,
                                         message_media_measure measure, void *measure_context,
                                         mention_resolver resolver, void *resolver_context,
                                         const char *self)
{
    return message_blocks_build_visual(b, m, author, reply, width, graphics, measure,
                                       measure_context, resolver, resolver_context, self, NULL,
                                       NULL, NULL, false);
}
bool message_blocks_build_visual(message_blocks *b, json_t *m, const char *author,
                                 const char *reply, int width, bool graphics,
                                 message_media_measure measure, void *measure_context,
                                 mention_resolver resolver, void *resolver_context,
                                 const char *self, text_icon_resolver icons,
                                 text_icon_painter painter, void *icon_context, bool continuation)
{
    memset(b, 0, sizeof(*b));
    b->measure = measure;
    b->measure_context = measure_context;
    b->resolver = resolver;
    b->resolver_context = resolver_context;
    b->icon_resolver = icons;
    b->icon_painter = painter;
    b->icon_context = icon_context;
    b->self_mention =
        mention_notifies(m, self, json_string_value(json_object_get(m, "_reply_author")));
    if (width < 8)
        width = 8;
    graphics_terminal terminal = graphics_terminal_get();
    int author_x = graphics && terminal.cell_width > 0
                       ? (graphics_scale_pixels(MESSAGE_AVATAR_PIXELS, terminal.cell_height) +
                          terminal.cell_width - 1) /
                             terminal.cell_width
                       : 6;
    /* Without avatars the gutter goes too, initials included. */
    if (app_mode_get() == APP_MODE_ULTRALIGHT || !display.avatars)
        author_x = 0;
    if (author_x > width - 8)
        author_x = width - 8;
    char label[1600];
    /* Optimistic entries carry a local status, shown at the right edge of the
     * header, or below the text when the entry continues its author's group. */
    const char *status = str(m, "_papo_status");
    bool failed = !strcmp(status, _("falhou"));
    /* An unconfirmed send ends its status with a [x] button that removes it;
     * the segment key tells the history where to place the click target. */
    bool dismiss = *status && json_is_true(json_object_get(m, "_papo_dismiss"));
    char status_text[64];
    snprintf(status_text, sizeof(status_text), "%s%s", status, dismiss ? " [x]" : "");
    int status_width = *status ? text_label(NULL, 0, 0, 44, status_text) : 0;
    if (!continuation) {
        char timestamp[192] = "";
        if (display.timestamps)
            message_time_format(str(m, "created_at"), time(NULL), timestamp, sizeof(timestamp));
        /* Compact density drops the blank row above each author's header. */
        if (display.density != MESSAGE_DENSITY_COMPACT && !blank(b, false, false, false, 0))
            goto error;
        bool app = history_message_webhook(m);
        bool edited = *str(m, "edited_at");
        int metadata = (*timestamp ? text_label(NULL, 0, 0, 200, timestamp) + (edited ? 12 : 3)
                                   : (edited ? 10 : 0)) +
                       (app ? 6 : 0) + (status_width ? status_width + 2 : 0);
        int author_width = width - author_x - metadata;
        if (author_width < 4)
            author_width = 4;
        text_buffer name;
        if (!text_decode(&name, author))
            text_decode(&name, _("usuário"));
        text_layout name_layout;
        text_measure(&name, author_width + 1, &name_layout);
        size_t cut = name.length;
        for (size_t k = 0; k + 1 < name_layout.count; ++k)
            if (name_layout.cells[k].row) {
                cut = name_layout.cells[k].start;
                break;
            }
        if (cut < name.length && cut)
            name.data[cut - 1] = 0x2026;
        name.length = cut;
        name.data[cut] = 0;
        char author_text[TEXT_UTF8_BYTES];
        if (!text_encode(&name, author_text))
            goto error;
        snprintf(label, sizeof(label), "%.*s%s%s%s%s", 1024, author_text, app ? " [APP]" : "",
                 *timestamp ? " · " : "", timestamp, *str(m, "edited_at") ? _(" · editado") : "");
        size_t header_end;
        if (!column(b, 0, "header", label, author_x, width - author_x, true, false, 0, &header_end))
            goto error;
        if (status_width && status_width < width - author_x) {
            size_t status_end;
            if (!column(b, 0, dismiss ? "status:dismiss" : "status", status_text,
                        width - status_width, status_width, failed, false, 0, &status_end))
                goto error;
            message_row *first = &b->rows[0];
            first->segments[first->count - 1].muted = !failed;
        }
        for (size_t i = 0; i < header_end; ++i) {
            message_segment *segment = &b->rows[i].segments[0];
            text_buffer text;
            if (!text_decode(&text, segment->text))
                goto error;
            segment->highlight_length = text.length;
            segment->highlight = calloc(text.length + 1, 1);
            if (!segment->highlight)
                goto error;
            for (size_t k = 0; k < text.length; ++k)
                segment->highlight[k] = segment->offset + k < name.length;
        }
        text_buffer initials = {0}, decoded;
        /* Letters and digits that start words first: an emoji, which the Linux
         * console writes as its :name:, only when the name has none. */
        if (text_decode(&decoded, author))
            for (int pass = 0; pass < 2 && !initials.length; ++pass)
                for (size_t k = 0; k < decoded.length && initials.length < 2; ++k)
                    if ((k == 0 || decoded.data[k - 1] == ' ') && decoded.data[k] > ' ' &&
                        (pass || g_unichar_isalnum(decoded.data[k])))
                        initials.data[initials.length++] = decoded.data[k];
        char initial_text[TEXT_UTF8_BYTES];
        if (!initials.length) {
            initials.data[0] = '?';
            initials.length = 1;
        }
        if (!text_encode(&initials, initial_text))
            goto error;
        if (author_x > 1 && !column(b, 0, "header:avatar", initial_text, 1, author_x - 1, false,
                                    false, 0, &header_end))
            goto error;
        for (size_t i = 0; i < b->count; ++i)
            b->rows[i].header = true;
    }
    size_t content_start = b->count;
    width -= author_x;
    if (*str(m, "reply_to")) {
        size_t first_reply = b->count;
        if (!labeled(b, _("reply"), "↰ ", reply, width, false, false, 0))
            goto error;
        style(b, first_reply, true, false);
    }
    if (*str(m, "content")) {
        /* While its spoilers are hidden, nothing of them is enlarged or
         * fetched: those steps read the text with the spoilers masked. */
        bool hide = history_text_hidden(m), enlarged;
        char *masked = hide ? spoiler_hide(str(m, "content")) : NULL;
        const char *shown = masked ? masked : str(m, "content");
        bool ok = (!hide || masked) && emoji_content(b, shown, width, graphics, &enlarged) &&
                  (enlarged || markdown_content(b, str(m, "content"), width, hide)) &&
                  gif_links(b, m, shown, width, graphics);
        g_free(masked);
        if (!ok)
            goto error;
    }
    size_t index;
    json_t *item;
    json_array_foreach(json_object_get(m, "attachments"), index, item)
    {
        char key[128];
        snprintf(key, sizeof(key), "attachment:%s:%zu", str(item, "id"), index);
        const char *name = *str(item, "original_file_name") ? str(item, "original_file_name")
                                                            : _("arquivo sem nome");
        const char *mime = str(item, "mime_type");
        json_t *size = json_object_get(item, "size_bytes");
        bool size_known = json_is_integer(size) && json_integer_value(size) >= 0;
        bool hidden = history_spoiler_hidden(item);
        if (app_mode_get() == APP_MODE_ULTRALIGHT) {
            const char *kind = attachment_kind(mime, name);
            /* A spoiler keeps its name to itself until it is shown. */
            if (hidden)
                name = _("Spoiler");
            size_t length = strlen(name);
            if (length > SIZE_MAX - 128)
                goto error;
            char *description = malloc(length + 128);
            if (!description)
                goto error;
            if (size_known)
                snprintf(description, length + 128, "%s: %s · %lld bytes", kind, name,
                         (long long)json_integer_value(size));
            else
                snprintf(description, length + 128, "%s: %s", kind, name);
            size_t start = b->count;
            bool ok = text(b, key, description, width, false, false, 0);
            free(description);
            if (!ok ||
                (hidden && !spoiler_region(b, start, b->count - start, width, 0, 0, 0, index)))
                goto error;
            continue;
        }
        if (hidden) {
            if (!spoiler_card(b, key, attachment_kind(mime, name),
                              size_known ? (int64_t)json_integer_value(size) : -1,
                              str(item, "moderation_status"), index, width))
                goto error;
            continue;
        }
        bool video = attachment_is_video(mime, name);
        bool svg = !video && attachment_is_svg(mime, name);
        bool image = g_str_has_prefix(mime, "image/") || svg;
        if (!video && !image && attachment_is_audio(mime, name)) {
            if (!audio_media(b, m, item, key, name, width, graphics))
                goto error;
            continue;
        }
        if (!graphics || (!image && !video)) {
            if (!file_card(b, key, name,
                           json_is_integer(size) ? (int64_t)json_integer_value(size) : -1,
                           str(item, "moderation_status"), index, width))
                goto error;
        }
        size_t added = b->media_count;
        if ((image || video) && !media(b, m, item, key, "attachment", name, AUTH_MEDIA_ATTACHMENT,
                                       video, width, graphics, false, 0, false))
            goto error;
        if (svg && b->media_count > added)
            b->media[added].svg = true;
    }
    json_array_foreach(json_object_get(m, "embeds"), index, item)
    {
        if (index >= 10)
            break;
        int card_width = width > 76 ? 76 : width;
        size_t card_start = b->count, embed_media = b->media_count;
        char root[96], key[128];
        if (*str(item, "id"))
            snprintf(root, sizeof(root), "embed:%s", str(item, "id"));
        else
            snprintf(root, sizeof(root), "embed:index:%zu", index);
        unsigned color = 0;
        const char *hex = str(item, "color");
        if (strlen(hex) == 7 && hex[0] == '#') {
            char *end;
            unsigned long value = strtoul(hex + 1, &end, 16);
            if (!*end && value <= 0xffffff)
                color = (unsigned)value | 0x1000000U;
        }
        if (!blank(b, true, true, false, color))
            goto error;
        json_t *a = json_object_get(item, "author");
        json_t *clip_video = json_object_get(item, "video");
        const char *clip_mime = str(clip_video, "mime_type");
        /* The still cover would only repeat the first frame of the loop. */
        bool clip = graphics && json_is_object(clip_video) && strlen(str(item, "id")) == 36 &&
                    (!strcmp(clip_mime, "video/mp4") || !strcmp(clip_mime, "video/webm")) &&
                    (gif_provider(str(item, "url")) || gif_provider(str(clip_video, "url")));
        bool right_thumbnail = graphics && !clip && card_width >= 44 &&
                               json_is_object(json_object_get(item, "thumbnail")) &&
                               strlen(str(item, "id")) == 36 &&
                               (!strcmp(str(item, "source_type"), "custom") ||
                                json_is_object(json_object_get(item, "image")));
        size_t thumbnail_start = b->count;
        int text_width = right_thumbnail ? card_width - 14 : card_width;
        snprintf(key, sizeof(key), "%s:author", root);
        size_t author_start = b->count, author_end;
        bool avatar = graphics && json_is_object(json_object_get(a, "media")) &&
                      strlen(str(item, "id")) == 36;
        if (*str(a, "name") &&
            !column(b, author_start, key, str(a, "name"), avatar ? 7 : 2,
                    text_width - (avatar ? 9 : 4), false, true, color, &author_end))
            goto error;
        style(b, author_start, true, false);
        if (avatar) {
            while (b->count < author_start + 2)
                if (!blank(b, true, false, false, color))
                    goto error;
            int n = add_media(b, m, item, "author", _("Avatar do autor"), AUTH_MEDIA_EMBED, false);
            if (n < 0)
                goto error;
            if (!region(b, n, author_start, author_start + 2, author_start, 2, 4, 2))
                goto error;
        }
        snprintf(key, sizeof(key), "%s:site", root);
        const char *site = *str(item, "site_name") ? str(item, "site_name") : str(item, "provider");
        size_t site_start = b->count;
        if (*site && strcmp(site, str(a, "name")) &&
            !text(b, key, site, text_width, false, true, color))
            goto error;
        style(b, site_start, true, false);
        snprintf(key, sizeof(key), "%s:title", root);
        size_t title_start = b->count;
        if (*str(item, "title") && !text(b, key, str(item, "title"), text_width, true, true, color))
            goto error;
        style(b, title_start, false, *str(item, "url") != '\0');
        snprintf(key, sizeof(key), "%s:description", root);
        if (*str(item, "description")) {
            if (!blank(b, true, false, false, color) ||
                !text(b, key, str(item, "description"), text_width, false, true, color))
                goto error;
        }
        if (!*str(item, "title") && *str(item, "url")) {
            size_t url_start = b->count;
            if (!text(b, root, str(item, "url"), text_width, false, true, color))
                goto error;
            style(b, url_start, false, true);
        }
        if (right_thumbnail) {
            while (b->count < thumbnail_start + 4)
                if (!blank(b, true, false, false, color))
                    goto error;
            int thumb = add_media(b, m, item, "thumbnail", _("Miniatura"), AUTH_MEDIA_EMBED, false);
            if (thumb < 0)
                goto error;
            if (!region(b, thumb, thumbnail_start, thumbnail_start + 4, thumbnail_start,
                        card_width - 14, 12, 4))
                goto error;
        }
        json_t *fields = json_object_get(item, "fields");
        size_t count = json_array_size(fields);
        if (count > 25)
            count = 25;
        for (size_t f = 0; f < count;) {
            size_t group = 1;
            int columns = (card_width - 4) / 20;
            if (columns > 3)
                columns = 3;
            if (columns < 1)
                columns = 1;
            if (json_is_true(json_object_get(json_array_get(fields, f), "inline")))
                while (group < (size_t)columns && f + group < count &&
                       json_is_true(json_object_get(json_array_get(fields, f + group), "inline")))
                    ++group;
            if (!blank(b, true, false, false, color))
                goto error;
            size_t start = b->count, end = start;
            int colwidth = (card_width - 4 - (int)group + 1) / (int)group;
            for (size_t c = 0; c < group; ++c) {
                json_t *field = json_array_get(fields, f + c);
                size_t row;
                snprintf(key, sizeof(key), "%s:field:%zu:name", root, f + c);
                if (!column(b, start, key, str(field, "name"), 2 + (int)c * (colwidth + 1),
                            colwidth, true, true, color, &row))
                    goto error;
                snprintf(key, sizeof(key), "%s:field:%zu:value", root, f + c);
                if (!column(b, row, key, str(field, "value"), 2 + (int)c * (colwidth + 1), colwidth,
                            false, true, color, &row))
                    goto error;
                if (row > end)
                    end = row;
            }
            b->count = end;
            f += group;
        }
        snprintf(key, sizeof(key), "%s:thumbnail", root);
        if (!right_thumbnail && !clip && json_is_object(json_object_get(item, "thumbnail"))) {
            if (!blank(b, true, false, false, color) ||
                !media(b, m, item, key, "thumbnail", _("Miniatura"), AUTH_MEDIA_EMBED, false,
                       card_width, graphics, true, color, false))
                goto error;
        }
        /* image_data carries the thumbnail, or the image when there is no
         * thumbnail: only then can the image be shown. */
        if (json_is_object(json_object_get(item, "image"))) {
            if (!blank(b, true, false, false, color))
                goto error;
            snprintf(key, sizeof(key), "%s:image", root);
            if (!json_is_object(json_object_get(item, "thumbnail"))) {
                if (!media(b, m, item, key, "image", _("Imagem do embed"), AUTH_MEDIA_EMBED, false,
                           card_width, graphics, true, color, false))
                    goto error;
            } else {
                size_t unavailable_start = b->count;
                if (!text(b, root, _("Imagem adicional indisponível no backend."), card_width,
                          false, true, color))
                    goto error;
                style(b, unavailable_start, true, false);
            }
        }
        json_t *v = json_object_get(item, "video");
        if (json_is_object(v)) {
            snprintf(key, sizeof(key), "%s:video", root);
            bool direct = !strcmp(str(v, "mime_type"), "video/mp4") ||
                          !strcmp(str(v, "mime_type"), "video/webm") ||
                          !strcmp(str(v, "mime_type"), "video/ogg");
            if (direct) {
                /* Enter on the cover of this embed opens the same player. */
                for (size_t n = embed_media; !clip && n < b->media_count; ++n)
                    b->media[n].player_cover = !strcmp(b->media[n].role, "thumbnail");
                if (!media(b, m, item, key, "video", _("Abrir player"), AUTH_MEDIA_VIDEO, true,
                           card_width, graphics, true, color, clip))
                    goto error;
            } else if (!labeled(b, key, _("Vídeo externo: "), str(v, "url"), card_width, false,
                                true, color))
                goto error;
        }
        json_t *footer = json_object_get(item, "footer");
        snprintf(key, sizeof(key), "%s:footer", root);
        if (*str(footer, "text")) {
            if (!blank(b, true, false, false, color))
                goto error;
            size_t footer_start = b->count;
            if (!text(b, key, str(footer, "text"), card_width, false, true, color))
                goto error;
            style(b, footer_start, true, false);
        }
        if (!blank(b, true, false, true, color))
            goto error;
        for (size_t r = card_start; r < b->count; ++r)
            b->rows[r].card_width = card_width;
        if (graphics && json_is_object(json_object_get(item, "thumbnail")) &&
            strlen(str(item, "id")) == 36) {
            b->rows[card_start].tile_width = card_width;
            b->rows[card_start].tile_rows = (int)(b->count - card_start);
        }
    }
    if (!reaction_rows(b, m, width))
        goto error;
    if (continuation && *str(m, "edited_at")) {
        size_t marker = b->count;
        if (!text(b, "edited", "editado", width, false, false, 0))
            goto error;
        style(b, marker, true, false);
    }
    /* Exactly as wide as its text, so [x] is its last three cells. */
    if (continuation && status_width && status_width <= width) {
        size_t marker = b->count, end;
        if (!column(b, marker, dismiss ? "status:dismiss" : "status", status_text, 0, status_width,
                    failed, false, 0, &end))
            goto error;
        style(b, marker, !failed, false);
    }
    if (!blank(b, false, false, false, 0))
        goto error;
    for (size_t i = content_start; i < b->count; ++i)
        b->rows[i].indent = author_x;
    if (!wrap_images(b, width))
        goto error;
    return true;
error:
    message_blocks_free(b);
    return false;
}
bool message_blocks_build(message_blocks *b, json_t *m, const char *a, const char *r, int w, bool g)
{
    return message_blocks_build_mentions(b, m, a, r, w, g, NULL, NULL, NULL);
}
void message_blocks_free(message_blocks *b)
{
    /* capacity includes partially constructed rows on an allocation failure. */
    for (size_t i = 0; i < b->capacity; ++i)
        for (int k = 0; k < b->rows[i].count; ++k) {
            free(b->rows[i].segments[k].text);
            free(b->rows[i].segments[k].highlight);
            free(b->rows[i].segments[k].links);
        }
    for (size_t i = 0; i < b->link_count; ++i)
        g_free(b->links[i]);
    free(b->links);
    for (size_t i = 0; i < b->capacity; ++i)
        free(b->rows[i].icons);
    free(b->rows);
    free(b->media);
    free(b->files);
    free(b->spoilers);
    memset(b, 0, sizeof(*b));
}
void message_row_draw(WINDOW *w, const message_row *row, int y, int x, int width, int pair,
                      int accent, unsigned author_color)
{
    x += row->indent;
    width -= row->indent;
    if (width < 1)
        return;
    bool panel = pair != THEME_HISTORY_AREA;
    int muted = panel ? THEME_PANEL_MUTED : THEME_HISTORY_MUTED;
    int code = panel ? THEME_FOCUS_AREA : THEME_EMBED_AREA;
    wattrset(w, COLOR_PAIR(pair));
    if (row->code) {
        /* A code block is a box across the message width, as in other chat
         * clients; without colors it is drawn in reverse video. */
        pair = code;
        muted = panel ? THEME_FOCUS_MUTED : THEME_EMBED_MUTED;
        wattrset(w, COLOR_PAIR(pair) | (theme_colors() ? 0 : A_REVERSE));
        mvwhline(w, y, x, ' ', width);
    }
    if (row->card) {
        if (row->card_width > 0 && row->card_width < width)
            width = row->card_width;
        pair = THEME_EMBED_AREA;
        accent = theme_rgb_pair(row->color, THEME_EMBED_ACCENT);
        wattrset(w, COLOR_PAIR(pair));
        mvwhline(w, y, x, ' ', width);
        wattrset(w, COLOR_PAIR(accent));
        mvwaddstr(w, y, x, theme_text_symbols() ? "│" : "▎");
    }
    for (int i = 0; i < row->count; ++i) {
        const message_segment *s = &row->segments[i];
        int text_pair = pair;
        if (row->card)
            text_pair = s->muted ? THEME_EMBED_MUTED : s->link ? accent : pair;
        else if (s->muted)
            text_pair = muted;
        wattrset(w, COLOR_PAIR(text_pair) | (s->bold ? A_BOLD : 0));
        if (s->highlight) {
            text_buffer buffer;
            text_layout layout;
            if (text_decode(&buffer, s->text)) {
                text_measure(&buffer, s->width + 1, &layout);
                text_draw_styled(w, &buffer, &layout, s->highlight, s->highlight_length, 0, 1, y,
                                 x + s->x, text_pair,
                                 row->header && !strcmp(s->key, "header")
                                     ? theme_member_pair(author_color, text_pair)
                                 : row->card ? THEME_EMBED_ACCENT
                                             : accent,
                                 row->card ? THEME_EMBED_MUTED : muted,
                                 row->card ? THEME_FOCUS_AREA : code);
                /* Each run of cells of one link, as just drawn. */
                for (size_t k = 0; s->links && k + 1 < layout.count;) {
                    const text_cell *c = &layout.cells[k];
                    /* A picture drawn in the text is not written again. */
                    const char *address =
                        !c->newline && !c->row && !c->icon && c->start < s->highlight_length
                            ? s->links[c->start]
                            : NULL;
                    size_t next = k + 1;
                    int columns = c->width;
                    for (; address && next + 1 < layout.count; ++next) {
                        const text_cell *n = &layout.cells[next];
                        if (n->newline || n->row || n->icon || n->start >= s->highlight_length ||
                            s->links[n->start] != address || n->column != c->column + columns)
                            break;
                        columns += n->width;
                    }
                    if (address)
                        hyperlinks_offer(w, y, x + s->x + c->column, columns, address);
                    k = next;
                }
            }
        } else
            text_label(w, y, x + s->x, s->width, s->text);
    }
}
