#ifndef PAPO_SERVER_SETTINGS_H
#define PAPO_SERVER_SETTINGS_H
#include "model/conversation/server_admin.h"
#include "ui/components/tabs.h"
#include "ui/input/text.h"
#include "ui/media/icons.h"
#include <ncurses.h>
/* Configurações do servidor: one tab per category, shown only when the
 * signed-in account may act there. The modal borrows the active server's
 * model while open and owns its window, drafts and hit boxes. */
typedef enum {
    SERVER_PICK_NONE,
    SERVER_PICK_ICON,
    SERVER_PICK_EMOJI,
    SERVER_PICK_WEBHOOK
} server_settings_pick;
#define SERVER_SETTINGS_FIELDS 512
#define SERVER_SETTINGS_ROWS 128
typedef struct {
    bool open;
    history *model;
    icon_view *icons; /* Borrowed from the screen; paints emoji previews. */
    char server[129];
    admin_tab tabs[ADMIN_TABS], tab;
    int tab_count;
    bool pending; /* Some tab waits for its permission. */
    int focus;    /* 0 tabs, 1 list, 2 form, 3 close button. */
    tab_strip strip;
    WINDOW *window;
    char error[192], feedback[192];
    uint64_t seen_admin, seen_permissions, seen_users, filled;
    /* List pane: the selected entity; "" is the "new" row. */
    int list_selected, list_first;
    char selected[40];
    /* Form pane. */
    int field, field_first, confirm;
    char confirm_key[40];
    text_buffer name, aux, secret, extra;
    int name_first, aux_first, secret_first, extra_first;
    char draft_action[129], draft_actor[37];
    bool flags[8];
    int choice, choice2;
    /* Canais: where the selected channel goes when its form is saved, shown in
     * the list meanwhile. move_to is its position then, 0 while it stays, and
     * move_parent its category, as server_admin_channel_move takes it when
     * move_category is set. move_after: the move follows the name and topic,
     * which were sent first. */
    int move_to;
    char move_parent[40];
    bool move_category, move_after;
    bool dirty, awaiting; /* awaiting: a draft was sent; keep it until confirmed. */
    /* Leaving a form with unsaved changes asks for the same gesture again:
     * leave_to is the tab asked for, plus one; closing the same with Esc. */
    int leave_to;
    bool close_asked;
    /* The focused field by what it is, not where it is: fields come and go,
     * as the move buttons at either end of the list. */
    int focus_id, focus_arg;
    char focus_key[40];
    bool focus_known;
    char draft_for[40];
    admin_tab draft_tab;
    char query[129];
    /* The text field whose value was refused: shown in red, focused on the next
     * draw, until it is edited, another item is chosen or the tab changes. */
    bool invalid, invalid_pending;
    int invalid_id;
    admin_tab invalid_tab;
    server_settings_pick pick; /* Taken by the screen, which opens the file picker. */
    char emoji_name[129];      /* Name of the emoji whose image is being picked. */
    char webhook_pick[37];     /* ID of the webhook whose avatar is being picked. */
    /* Geometry and hit boxes from the last draw. */
    int top, bottom, list_x, list_w, form_x, form_w;
    int row_y[SERVER_SETTINGS_ROWS], row_index[SERVER_SETTINGS_ROWS], row_count;
    int field_y[SERVER_SETTINGS_FIELDS], field_index[SERVER_SETTINGS_FIELDS], field_rows;
    int field_x[SERVER_SETTINGS_FIELDS];
    int cursor_y, cursor_x;
    /* Where the focused FIELD_AREA was last drawn, for its keys and clicks. */
    int area_x, area_width;
    bool area_focused; /* In this frame. */
    bool cursor;
} server_settings;
/* Opens on the first tab the account may use. */
void server_settings_open(server_settings *s, history *model, icon_view *icons, const char *server);
/* Moves the open modal to tab with the item whose ID is selected chosen and
 * its form focused; false when the account may not use that tab. */
bool server_settings_show(server_settings *s, admin_tab tab, const char *selected);
void server_settings_close(server_settings *s);
void server_settings_draw(server_settings *s);
void server_settings_key(server_settings *s, int type, uint32_t key);
/* Follows permission and data changes; true when a redraw is due. */
bool server_settings_poll(server_settings *s);
bool server_settings_cursor(const server_settings *s);
bool server_settings_paste(server_settings *s, text_paste *paste);
/* The text being typed in a field that takes emoji suggestions, such as a
 * channel's topic, or NULL; borrowed until the next key. The caret is at
 * cursor_y, cursor_x once the window was drawn with it. */
text_buffer *server_settings_emoji_field(server_settings *s);
/* That text was changed by something other than the window's own keys. */
void server_settings_edited(server_settings *s);
#endif
