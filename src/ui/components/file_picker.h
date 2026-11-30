#ifndef PAPO_FILE_PICKER_H
#define PAPO_FILE_PICKER_H
#include "ui/input/text.h"
#include <gio/gio.h>
typedef struct file_picker file_picker;
file_picker *file_picker_create(void);
void file_picker_destroy(file_picker *picker);
void file_picker_show(file_picker *picker);
/* The same file choice, titled for picking one profile image. */
void file_picker_show_image(file_picker *picker);
/* Save-as variant for downloads: native dialog first, terminal modal when none
 * is available. The chosen path is taken with file_picker_take_save. */
void file_picker_show_save(file_picker *picker, const char *name);
/* Names what the open save dialog saves, when it is not an attachment; title is
 * borrowed and must outlive the dialog. */
void file_picker_save_title(file_picker *picker, const char *title);
/* Marks which of several items to act on, with no file browsing. Labels are
 * copied. The result, taken once with file_picker_take_choice, holds the
 * chosen positions as decimal strings in list order; NULL means cancelled. */
void file_picker_show_choice(file_picker *picker, const char *const *labels, size_t count);
GPtrArray *file_picker_take_choice(file_picker *picker);
bool file_picker_saving(const file_picker *picker);
char *file_picker_take_save(file_picker *picker);
void file_picker_close(file_picker *picker);
bool file_picker_open(const file_picker *picker);
/* Where the caret of the focused path field is on screen, after a draw;
 * false when no field has the focus. */
bool file_picker_cursor(const file_picker *picker, int *y, int *x);
bool file_picker_poll(file_picker *picker);
bool file_picker_key(file_picker *picker, int type, uint32_t key);
bool file_picker_mouse(file_picker *picker, const MEVENT *event);
bool file_picker_paste(file_picker *picker, text_paste *paste);
/* Borrowed overlay window; register its bounds with existing media clipping. */
WINDOW *file_picker_draw(file_picker *picker);
GPtrArray *file_picker_take_files(file_picker *picker);
#endif
