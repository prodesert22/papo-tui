#ifndef PAPO_SHARE_DIALOG_H
#define PAPO_SHARE_DIALOG_H
#include "net/voice/share.h"
#include "platform/screen_capture.h"
#include <ncurses.h>
#include <stdint.h>

/* "Compartilhar tela": chooses what to share and how. Owns its window; a
 * zero-initialized instance is closed. */
#define SHARE_DIALOG_SOURCES SCREEN_CAPTURE_LIMIT
typedef enum {
    SHARE_FOCUS_SOURCES,
    SHARE_FOCUS_QUALITY,
    SHARE_FOCUS_RATE,
    SHARE_FOCUS_CURSOR,
    SHARE_FOCUS_AUDIO, /* Only where the computer's sound can be shared. */
    SHARE_FOCUS_START,
    SHARE_FOCUS_CANCEL,
    SHARE_FOCUS_COUNT
} share_dialog_focus;
typedef struct {
    WINDOW *window;
    screen_capture_sources sources;
    size_t source;
    int quality, rate; /* Indexes of the options. */
    bool cursor, audio, audio_offered, chosen, open;
    share_dialog_focus focus;
    /* Columns of the option buttons in the last draw, for clicks. */
    int quality_x[2], quality_width[2], rate_x[3], rate_width[3], start_x, start_width, cancel_x,
        cancel_width, cursor_width, audio_width;
} share_dialog;

/* The capture the voice worker uses for a system's sources. */
voice_share_kind share_dialog_kind(screen_capture_system system);
/* Opens over sources, with the frames' height (720 or 1080), their rate (5,
 * 15 or 30), the pointer and the computer's sound as chosen before. The sound
 * is an option only when audio_offered, that is, where the system can share it;
 * otherwise the dialog neither shows it nor changes the choice kept. Sources
 * list at least one area, except a desktop with a chooser of its own, which is
 * asked after [Compartilhar]. */
void share_dialog_open(share_dialog *dialog, const screen_capture_sources *sources, int height,
                       int framerate, bool cursor, bool audio, bool audio_offered);
/* What the dialog shows now, in the units share_dialog_open takes. */
void share_dialog_choices(const share_dialog *dialog, int *height, int *framerate, bool *cursor,
                          bool *audio);
void share_dialog_close(share_dialog *dialog);
void share_dialog_destroy(share_dialog *dialog);
/* Consumes every key and click while open. [Compartilhar] closes it with a
 * choice to read with share_dialog_take; Esc or [Cancelar] just closes. */
bool share_dialog_key(share_dialog *dialog, int type, uint32_t key);
/* The chosen share, once; false when nothing was chosen. For a desktop with
 * its own chooser the request names no area, connection or stream yet. The
 * request asks for the sound only when the dialog offered it. */
bool share_dialog_take(share_dialog *dialog, voice_share_request *request);
/* Returns the window drawn, or NULL when closed or the terminal is too small. */
WINDOW *share_dialog_draw(share_dialog *dialog);
#endif
