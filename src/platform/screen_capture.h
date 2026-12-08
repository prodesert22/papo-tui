#ifndef PAPO_SCREEN_CAPTURE_H
#define PAPO_SCREEN_CAPTURE_H
#include <stdbool.h>
#include <stddef.h>
/* What this system can capture for sharing the screen. Plain descriptions:
 * the voice worker turns the chosen one into its capture. */
#define SCREEN_CAPTURE_LIMIT 9
typedef enum {
    SCREEN_CAPTURE_NONE,
    /* Synthetic picture, for tests (PAPO_SCREEN_CAPTURE_TEST). */
    SCREEN_CAPTURE_TEST,
    SCREEN_CAPTURE_X11,
    /* A Wayland desktop: its own chooser decides what is captured, so no
     * areas are listed; see screen_capture_ask. */
    SCREEN_CAPTURE_PORTAL,
    SCREEN_CAPTURE_WINDOWS, /* One area for each monitor, by its index. */
    SCREEN_CAPTURE_MACOS    /* One area for each display, by its place in [NSScreen screens]. */
} screen_capture_system;
typedef enum {
    SCREEN_CAPTURE_AVAILABLE,
    SCREEN_CAPTURE_NO_DISPLAY, /* No graphical session to capture. */
    SCREEN_CAPTURE_WAYLAND,    /* A Wayland session in a build without its chooser. */
    SCREEN_CAPTURE_NO_X11,     /* The X11 libraries or the display did not open. */
    SCREEN_CAPTURE_UNSUPPORTED /* This system has no capture yet. */
} screen_capture_reason;
typedef struct {
    char name[48]; /* The system's name for a monitor; "" for every monitor together. */
    int x, y, width, height;
    bool primary, whole;
    int monitor; /* WINDOWS and MACOS: the monitor's place in the system's list. */
} screen_capture_area;
typedef struct {
    screen_capture_system system;
    screen_capture_reason reason;
    char display[64]; /* X11: the display name. */
    size_t count;
    screen_capture_area areas[SCREEN_CAPTURE_LIMIT];
} screen_capture_sources;
/* Lists what can be shared now. With several monitors the first area is all
 * of them together; system is NONE, with the reason, when nothing can. */
void screen_capture_list(screen_capture_sources *sources);

/* SCREEN_CAPTURE_PORTAL: the desktop asks which screen or window to share
 * (xdg-desktop-portal's ScreenCast) and hands over a PipeWire stream. The
 * question runs on a thread of its own; the session then lasts for the share. */
typedef struct screen_capture_session screen_capture_session;
typedef enum {
    SCREEN_CAPTURE_ASKING,
    SCREEN_CAPTURE_GRANTED,
    SCREEN_CAPTURE_DECLINED, /* Closed or cancelled in the desktop's question. */
    SCREEN_CAPTURE_FAILED    /* No portal, or it refused. */
} screen_capture_answer;
typedef struct {
    int fd;            /* PipeWire connection; the session's, until it ends. */
    unsigned node;     /* The stream's node there. */
    int width, height; /* The stream's size, 0 x 0 when the desktop did not say. */
} screen_capture_stream;
/* Starts asking; cursor draws the pointer into the picture when the desktop
 * can. NULL when this build or system has no such chooser. */
screen_capture_session *screen_capture_ask(bool cursor);
/* The answer so far; GRANTED fills stream. */
screen_capture_answer screen_capture_answered(screen_capture_session *session,
                                              screen_capture_stream *stream);
/* Ends the desktop's capture, or the question still open, and frees session. */
void screen_capture_end(screen_capture_session *session);
#endif
