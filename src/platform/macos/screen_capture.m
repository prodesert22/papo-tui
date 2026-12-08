/* The displays macOS can share, in the order of [NSScreen screens]: the voice
 * worker's capture (avfvideosrc capture-screen=true) takes the same index as
 * its device-index. Each display is shared whole; the first is the one with
 * the menu bar. */
#include "platform/screen_capture.h"
#import <AppKit/AppKit.h>
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* PAPO_SCREEN_CAPTURE_TEST=N: N synthetic monitors side by side, for tests. */
static bool test_sources(screen_capture_sources *s)
{
    const char *value = g_getenv("PAPO_SCREEN_CAPTURE_TEST");
    if (!value)
        return false;
    int monitors = CLAMP(atoi(value), 1, SCREEN_CAPTURE_LIMIT - 1);
    s->system = SCREEN_CAPTURE_TEST;
    if (monitors > 1)
        s->areas[s->count++] =
            (screen_capture_area){.width = 1280 * monitors, .height = 720, .whole = true};
    for (int i = 0; i < monitors; ++i) {
        screen_capture_area *area = &s->areas[s->count++];
        *area = (screen_capture_area){
            .x = 1280 * i, .width = 1280, .height = 720, .primary = i == 0, .whole = monitors == 1};
        if (monitors > 1)
            snprintf(area->name, sizeof(area->name), "TEST-%d", i + 1);
    }
    return true;
}

/* The system's name for a display, such as "Built-in Retina Display": valid
 * UTF-8 without control characters, cut at a character within the field. */
static void display_name(char *out, size_t size, const char *name)
{
    size_t used = 0;
    char *valid = g_utf8_make_valid(name ? name : "", -1);
    for (const char *c = valid; *c; c = g_utf8_next_char(c)) {
        gunichar character = g_utf8_get_char(c);
        size_t length = (size_t)(g_utf8_next_char(c) - c);
        if (g_unichar_iscntrl(character) || g_unichar_type(character) == G_UNICODE_FORMAT)
            continue;
        if (used + length >= size)
            break;
        memcpy(out + used, c, length);
        used += length;
    }
    out[used] = 0;
    g_free(valid);
}

void screen_capture_list(screen_capture_sources *s)
{
    memset(s, 0, sizeof(*s));
    if (test_sources(s))
        return;
    @autoreleasepool {
        /* Empty without a window server, as over SSH. */
        NSArray<NSScreen *> *screens = [NSScreen screens];
        for (NSUInteger i = 0; i < screens.count && s->count < SCREEN_CAPTURE_LIMIT; ++i) {
            NSScreen *screen = screens[i];
            NSRect frame = screen.frame;
            CGFloat scale = screen.backingScaleFactor > 0 ? screen.backingScaleFactor : 1;
            /* The capture's pixels: a Retina display has two for each point. */
            int width = (int)(frame.size.width * scale), height = (int)(frame.size.height * scale);
            if (width < 1 || height < 1)
                continue;
            screen_capture_area *area = &s->areas[s->count++];
            *area = (screen_capture_area){
                .width = width, .height = height, .primary = i == 0, .monitor = (int)i};
            display_name(area->name, sizeof(area->name), screen.localizedName.UTF8String);
            if (!*area->name)
                snprintf(area->name, sizeof(area->name), "%d", (int)i + 1);
        }
    }
    if (!s->count) {
        s->reason = SCREEN_CAPTURE_NO_DISPLAY;
        return;
    }
    s->system = SCREEN_CAPTURE_MACOS;
    if (s->count == 1) {
        s->areas[0].whole = true;
        s->areas[0].name[0] = 0;
    }
}

/* macOS asks for the Screen Recording permission itself, the first time the
 * capture starts: there is no chooser to ask first. */
screen_capture_session *screen_capture_ask(bool cursor)
{
    (void)cursor;
    return NULL;
}
screen_capture_answer screen_capture_answered(screen_capture_session *session,
                                              screen_capture_stream *stream)
{
    (void)session;
    (void)stream;
    return SCREEN_CAPTURE_FAILED;
}
void screen_capture_end(screen_capture_session *session)
{
    (void)session;
}
