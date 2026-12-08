#include "platform/screen_capture.h"
#include <glib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>

/* Monitors in the order the system lists them, which is also the order of the
 * capture's monitor index. */
static BOOL CALLBACK monitor(HMONITOR handle, HDC context, LPRECT rectangle, LPARAM data)
{
    (void)context;
    (void)rectangle;
    screen_capture_sources *s = (screen_capture_sources *)data;
    int index = (int)s->display[0]++; /* Counts every monitor, listed or not. */
    MONITORINFOEXW info;
    memset(&info, 0, sizeof(info));
    info.cbSize = sizeof(info);
    if (s->count == SCREEN_CAPTURE_LIMIT || !GetMonitorInfoW(handle, (MONITORINFO *)&info))
        return TRUE;
    int width = info.rcMonitor.right - info.rcMonitor.left,
        height = info.rcMonitor.bottom - info.rcMonitor.top;
    if (width < 1 || height < 1)
        return TRUE;
    screen_capture_area *area = &s->areas[s->count++];
    *area = (screen_capture_area){.x = info.rcMonitor.left,
                                  .y = info.rcMonitor.top,
                                  .width = width,
                                  .height = height,
                                  .primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0,
                                  .monitor = index};
    /* The device path's DISPLAY1 is what is shown; printable ASCII only. */
    char *name = g_utf16_to_utf8((const gunichar2 *)info.szDevice, -1, NULL, NULL, NULL);
    const char *shown = name && g_str_has_prefix(name, "\\\\.\\") ? name + 4 : name;
    size_t used = 0;
    for (const char *c = shown ? shown : ""; *c && used + 1 < sizeof(area->name); ++c)
        if (g_ascii_isgraph(*c))
            area->name[used++] = *c;
    area->name[used] = 0;
    if (!*area->name)
        snprintf(area->name, sizeof(area->name), "%d", index + 1);
    g_free(name);
    return TRUE;
}
void screen_capture_list(screen_capture_sources *s)
{
    memset(s, 0, sizeof(*s));
    /* PAPO_SCREEN_CAPTURE_TEST: one synthetic monitor, for tests. */
    if (g_getenv("PAPO_SCREEN_CAPTURE_TEST")) {
        s->system = SCREEN_CAPTURE_TEST;
        s->areas[s->count++] =
            (screen_capture_area){.width = 1280, .height = 720, .primary = true, .whole = true};
        return;
    }
    EnumDisplayMonitors(NULL, NULL, monitor, (LPARAM)s);
    s->display[0] = 0;
    if (!s->count) {
        /* A service or a session without a desktop has no monitor. */
        s->reason = SCREEN_CAPTURE_NO_DISPLAY;
        return;
    }
    s->system = SCREEN_CAPTURE_WINDOWS;
    if (s->count == 1) {
        s->areas[0].whole = true;
        s->areas[0].name[0] = 0;
    }
}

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
