#ifndef PAPO_SPOILER_H
#define PAPO_SPOILER_H

#include <stdbool.h>
#include <stddef.h>

/* What a hidden spoiler shows in previews, such as replies and notifications. */
#define SPOILER_MASK "▒▒▒▒▒"

/* A spoiler of a message's text, in bytes of that text. The opening marker
 * or label [open, open_end) and the closing marker [close, close_end) are not
 * shown; what lies between them is hidden until the reader shows it. */
typedef struct {
    size_t open, open_end, close, close_end;
} spoiler_span;

/* The spoilers of a message's text, in order. Three forms are recognized,
 * never inside code spans or fenced code blocks:
 * - ||text||, as on Discord; a '|' after a backslash is not a marker;
 * - **spoiler:** followed by a space, anywhere, as the Discord bridge writes
 *   a Discord spoiler: the rest of that line is the spoiler;
 * - spoiler: followed by a space at the start of a line, after quote marks
 *   or a list bullet: the rest of that line is the spoiler.
 * "spoiler" is matched in any case. The label and its spaces are hidden with
 * the markers, so only the text after the colon is shown. Returns an owned
 * array (g_free) of *count spans, or NULL with *count 0 when there is none or
 * no memory. text is valid UTF-8 of size bytes. */
spoiler_span *spoiler_find(const char *text, size_t size, size_t *count);
bool spoiler_present(const char *text);
/* An owned copy (g_free) of text with each spoiler, its markers included,
 * written as SPOILER_MASK; NULL only without memory or for NULL text. */
char *spoiler_hide(const char *text);

#endif
