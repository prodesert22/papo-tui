#ifndef PAPO_VOICE_SHARE_H
#define PAPO_VOICE_SHARE_H
#include <stdbool.h>
/* What sharing the screen captures, and how. */
typedef enum {
    VOICE_SHARE_TEST,
    VOICE_SHARE_X11,
    VOICE_SHARE_PORTAL,  /* A PipeWire stream the desktop's chooser granted. */
    VOICE_SHARE_WINDOWS, /* One monitor of a Windows desktop. */
    VOICE_SHARE_MACOS    /* One display of a Mac, by its place in [NSScreen screens]. */
} voice_share_kind;
typedef struct {
    voice_share_kind kind;
    char display[64];          /* X11: the display name, "" for $DISPLAY. */
    int x, y, width, height;   /* The area captured; 0 x 0 is the whole source. */
    bool cursor;               /* Draws the pointer into the frames. */
    int max_width, max_height; /* Frames fit inside, keeping the area's shape. */
    int framerate;
    /* VOICE_SHARE_PORTAL: the PipeWire connection, borrowed for as long as the
     * share lasts, and the stream's node; width x height is the stream's size. */
    int fd;
    unsigned node;
    int monitor; /* WINDOWS and MACOS: the monitor's place in the system's list. */
    /* Sends what other programs play, on an audio line of its own beside the
     * screen's; ignored where voice_share_audio says it cannot be done. */
    bool audio;
} voice_share_request;
#endif
