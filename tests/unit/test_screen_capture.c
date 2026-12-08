/* What the system offers for sharing the screen, from its environment. The
 * X11 listing itself needs a display: with one, "x11" as argument prints it. */
#include "platform/screen_capture.h"
#include <assert.h>
#include <glib.h>
#include <stdio.h>
#include <string.h>

int main(int argc, char **argv)
{
    screen_capture_sources s;
    if (argc > 1 && !strcmp(argv[1], "x11")) {
        screen_capture_list(&s);
        printf("system=%d reason=%d display=%s\n", (int)s.system, (int)s.reason, s.display);
        for (size_t i = 0; i < s.count; ++i)
            printf("  %s%s %dx%d+%d+%d%s\n", s.areas[i].whole ? "(all) " : "", s.areas[i].name,
                   s.areas[i].width, s.areas[i].height, s.areas[i].x, s.areas[i].y,
                   s.areas[i].primary ? " primary" : "");
        return 0;
    }
    /* One synthetic monitor is the whole source. */
    g_setenv("PAPO_SCREEN_CAPTURE_TEST", "1", TRUE);
    screen_capture_list(&s);
    assert(s.system == SCREEN_CAPTURE_TEST && s.reason == SCREEN_CAPTURE_AVAILABLE);
    assert(s.count == 1 && s.areas[0].whole && s.areas[0].primary && !*s.areas[0].name);
    assert(s.areas[0].width == 1280 && s.areas[0].height == 720);
#ifndef _WIN32
    /* Several: all together first, then each beside the previous one. */
    g_setenv("PAPO_SCREEN_CAPTURE_TEST", "3", TRUE);
    screen_capture_list(&s);
    assert(s.system == SCREEN_CAPTURE_TEST && s.count == 4);
    assert(s.areas[0].whole && s.areas[0].width == 3840 && !*s.areas[0].name);
    assert(!strcmp(s.areas[1].name, "TEST-1") && s.areas[1].primary && !s.areas[1].whole);
    assert(!strcmp(s.areas[3].name, "TEST-3") && s.areas[3].x == 2560 && !s.areas[3].primary);
    g_setenv("PAPO_SCREEN_CAPTURE_TEST", "99", TRUE);
    screen_capture_list(&s);
    assert(s.count == SCREEN_CAPTURE_LIMIT);
#ifdef __APPLE__
    /* A Mac lists its displays, each whole, in the order of [NSScreen screens];
     * a session without the window server, as over SSH, has none. */
    g_unsetenv("PAPO_SCREEN_CAPTURE_TEST");
    screen_capture_list(&s);
    if (s.system == SCREEN_CAPTURE_MACOS) {
        assert(s.count >= 1 && s.count <= SCREEN_CAPTURE_LIMIT && !*s.display);
        for (size_t i = 0; i < s.count; ++i) {
            assert(s.areas[i].width > 0 && s.areas[i].height > 0);
            assert(s.areas[i].monitor == (int)i && s.areas[i].primary == (i == 0));
            assert(s.areas[i].whole == (s.count == 1));
            assert((*s.areas[i].name != 0) == (s.count > 1));
            printf("display %d: %dx%d%s\n", s.areas[i].monitor, s.areas[i].width, s.areas[i].height,
                   s.areas[i].primary ? " primary" : "");
        }
    } else {
        assert(s.system == SCREEN_CAPTURE_NONE && s.reason == SCREEN_CAPTURE_NO_DISPLAY &&
               !s.count);
        puts("no window server in this session");
    }
#else
    /* Without the test source, the session decides. */
    g_unsetenv("PAPO_SCREEN_CAPTURE_TEST");
    g_setenv("WAYLAND_DISPLAY", "wayland-test", TRUE);
    g_setenv("DISPLAY", ":0", TRUE);
    screen_capture_list(&s);
    /* Wayland: the desktop's chooser lists nothing here, where the build has it. */
    assert(!s.count && ((s.system == SCREEN_CAPTURE_PORTAL && !s.reason) ||
                        (s.system == SCREEN_CAPTURE_NONE && s.reason == SCREEN_CAPTURE_WAYLAND)));
    g_unsetenv("WAYLAND_DISPLAY");
    g_unsetenv("DISPLAY");
    screen_capture_list(&s);
    assert(s.system == SCREEN_CAPTURE_NONE && s.reason == SCREEN_CAPTURE_NO_DISPLAY);
    /* A display that does not open, or no X11 libraries: nothing to share. */
    g_setenv("DISPLAY", ":87", TRUE);
    screen_capture_list(&s);
    assert(s.system == SCREEN_CAPTURE_NONE && s.reason == SCREEN_CAPTURE_NO_X11 && !s.count);
#endif
#else
    /* A desktop lists its monitors, each whole; a session without one says so. */
    g_unsetenv("PAPO_SCREEN_CAPTURE_TEST");
    screen_capture_list(&s);
    if (s.system == SCREEN_CAPTURE_WINDOWS) {
        assert(s.count >= 1 && s.count <= SCREEN_CAPTURE_LIMIT && !*s.display);
        for (size_t i = 0; i < s.count; ++i) {
            assert(s.areas[i].width > 0 && s.areas[i].height > 0 && s.areas[i].monitor >= 0);
            assert(s.areas[i].whole == (s.count == 1));
            assert((*s.areas[i].name != 0) == (s.count > 1));
            printf("monitor %d: %dx%d%s\n", s.areas[i].monitor, s.areas[i].width, s.areas[i].height,
                   s.areas[i].primary ? " primary" : "");
        }
    } else {
        assert(s.system == SCREEN_CAPTURE_NONE && s.reason == SCREEN_CAPTURE_NO_DISPLAY &&
               !s.count);
        puts("no desktop in this session");
    }
#endif
    puts("screen capture sources verified");
    return 0;
}
