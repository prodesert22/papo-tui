#include "model/text/spoiler.h"

#include <glib.h>
#include <string.h>

#define NONE ((size_t)-1)

static size_t line_end(const char *text, size_t size, size_t at)
{
    const char *end = memchr(text + at, '\n', size - at);
    return end ? (size_t)(end - text) : size;
}

/* Bytes of a "spoiler:" label at text[at] with the spaces after it, or 0.
 * bold asks for the "**spoiler:**" form instead. */
static size_t label(const char *text, size_t size, size_t at, bool bold)
{
    const char *word = bold ? "**spoiler:**" : "spoiler:";
    size_t length = strlen(word);
    if (size - at <= length || g_ascii_strncasecmp(text + at, word, length))
        return 0;
    size_t end = at + length;
    if (text[end] != ' ' && text[end] != '\t')
        return 0;
    while (end < size && (text[end] == ' ' || text[end] == '\t'))
        ++end;
    return end - at;
}

/* Where a line's own text begins: after its indentation, quote marks and a
 * list bullet such as "- ", "* ", "+ ", "1. " or "1) ". */
static size_t line_text(const char *text, size_t size, size_t at)
{
    while (at < size && (text[at] == ' ' || text[at] == '\t' || text[at] == '>'))
        ++at;
    size_t bullet = at;
    if (bullet < size && text[bullet] && strchr("-*+", text[bullet]))
        ++bullet;
    else {
        while (bullet < size && g_ascii_isdigit(text[bullet]))
            ++bullet;
        if (bullet == at || bullet >= size || (text[bullet] != '.' && text[bullet] != ')'))
            return at;
        ++bullet;
    }
    if (bullet >= size || (text[bullet] != ' ' && text[bullet] != '\t'))
        return at;
    while (bullet < size && (text[bullet] == ' ' || text[bullet] == '\t'))
        ++bullet;
    return bullet;
}

/* The fence that a line opens or closes: its character and length, or 0. */
static size_t fence(const char *text, size_t size, size_t at, char *mark)
{
    while (at < size && (text[at] == ' ' || text[at] == '\t' || text[at] == '>'))
        ++at;
    if (at >= size || (text[at] != '`' && text[at] != '~'))
        return 0;
    size_t run = 0;
    while (at + run < size && text[at + run] == text[at])
        ++run;
    if (run < 3)
        return 0;
    *mark = text[at];
    return run;
}

static void add(GArray *spans, size_t open, size_t open_end, size_t close, size_t close_end)
{
    spoiler_span span = {open, open_end, close, close_end};
    g_array_append_val(spans, span);
}

/* Text after a label up to the line end holds something besides spaces. */
static bool filled(const char *text, size_t from, size_t to)
{
    for (; from < to; ++from)
        if (text[from] != ' ' && text[from] != '\t' && text[from] != '\r')
            return true;
    return false;
}

spoiler_span *spoiler_find(const char *text, size_t size, size_t *count)
{
    *count = 0;
    if (!text || !size)
        return NULL;
    GArray *spans = g_array_new(FALSE, FALSE, sizeof(spoiler_span));
    size_t pipe = NONE, fence_length = 0, at = 0;
    char fence_mark = 0;
    bool line_start = true;
    while (at < size) {
        if (line_start) {
            line_start = false;
            char mark = 0;
            size_t run = fence(text, size, at, &mark);
            if (fence_length) {
                if (run >= fence_length && mark == fence_mark)
                    fence_length = 0;
                at = line_end(text, size, at);
                continue;
            }
            if (run) {
                fence_length = run;
                fence_mark = mark;
                at = line_end(text, size, at);
                continue;
            }
            size_t start = line_text(text, size, at), length = label(text, size, start, false);
            size_t end = line_end(text, size, start);
            if (pipe == NONE && length && filled(text, start + length, end)) {
                add(spans, start, start + length, end, end);
                at = end;
                continue;
            }
        }
        char c = text[at];
        if (c == '\n') {
            line_start = true;
            ++at;
        } else if (c == '\\' && at + 1 < size && g_ascii_ispunct(text[at + 1]))
            at += 2;
        else if (c == '`') {
            /* A code span ends at the next run of as many backticks. */
            size_t run = 0;
            while (at + run < size && text[at + run] == '`')
                ++run;
            size_t close = NONE;
            for (size_t p = at + run; p < size && close == NONE;) {
                size_t other = 0;
                while (p + other < size && text[p + other] == '`')
                    ++other;
                if (other == run)
                    close = p;
                p += other ? other : 1;
            }
            at = close == NONE ? at + run : close + run;
        } else if (c == '*' && pipe == NONE && label(text, size, at, true)) {
            size_t length = label(text, size, at, true), end = line_end(text, size, at);
            if (filled(text, at + length, end)) {
                add(spans, at, at + length, end, end);
                at = end;
            } else
                at += 2;
        } else if (c == '|' && at + 1 < size && text[at + 1] == '|') {
            if (pipe == NONE)
                pipe = at;
            else {
                /* "||||" has nothing to hide and stays as written. */
                if (at > pipe + 2)
                    add(spans, pipe, pipe + 2, at, at + 2);
                pipe = NONE;
            }
            at += 2;
        } else
            ++at;
    }
    *count = spans->len;
    return (spoiler_span *)g_array_free(spans, spans->len == 0);
}

bool spoiler_present(const char *text)
{
    size_t count;
    g_free(spoiler_find(text, text ? strlen(text) : 0, &count));
    return count != 0;
}

char *spoiler_hide(const char *text)
{
    if (!text)
        return NULL;
    size_t size = strlen(text), count;
    spoiler_span *spans = spoiler_find(text, size, &count);
    if (!count)
        return g_strdup(text);
    GString *out = g_string_sized_new(size);
    size_t at = 0;
    for (size_t i = 0; i < count; ++i) {
        g_string_append_len(out, text + at, (gssize)(spans[i].open - at));
        g_string_append(out, SPOILER_MASK);
        at = spans[i].close_end;
    }
    g_string_append(out, text + at);
    g_free(spans);
    return g_string_free(out, FALSE);
}
