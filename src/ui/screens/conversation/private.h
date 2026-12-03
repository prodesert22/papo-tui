#ifndef PAPO_CONVERSATION_PRIVATE_H
#define PAPO_CONVERSATION_PRIVATE_H
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "app/desktop.h"
#include "app/session_store.h"
#include "config/profiles.h"
#include "model/conversation/discovery.h"
#include "model/conversation/history.h"
#include "model/conversation/members.h"
#include "model/conversation/profile_edit.h"
#include "net/clock.h"
#include "platform/clipboard.h"
#include "platform/file_transfer.h"
#include "platform/runtime.h"
#include "platform/screen_capture.h"
#include "platform/unicode.h"
#include "ui/components/button.h"
#include "ui/components/call_grid.h"
#include "ui/components/emoji_picker.h"
#include "ui/components/file_picker.h"
#include "ui/components/help.h"
#include "ui/components/mention_popup.h"
#include "ui/components/quick_switcher.h"
#include "ui/components/server_settings.h"
#include "ui/components/settings.h"
#include "ui/components/share_dialog.h"
#include "ui/components/status_bar.h"
#include "ui/components/terminal_title.h"
#include "ui/components/theme.h"
#include "ui/input/editor.h"
#include "ui/input/mouse.h"
#include "ui/input/text.h"
#include "ui/media/graphics.h"
#include "ui/media/icons.h"
#include "ui/media/media.h"
#include "ui/media/media_service.h"
#include "ui/screens/conversation.h"
#include "ui/screens/inbox.h"
#include <glib.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wctype.h>

#define PASTE_START TEXT_PASTE_START
#define PASTE_END TEXT_PASTE_END
/* Server tabs take the top rows, like on the sign-in screen: one row on wide
 * screens, plus the [Canais]/[Conversa] switch on narrow ones. The frame's top
 * edge sits right below them and the content right below that edge. The focus
 * label lives in the footer. */
#define TABS_ROWS (COLS >= 80 ? 1 : 2)
#define CONTENT_Y (TABS_ROWS + 1)
/* Options of the message context menu. */
#define MESSAGE_ACTIONS 12

enum {
    SERVER_TABS,
    CHANNEL_LIST,
    HISTORY_PANEL,
    MESSAGE_INPUT,
    EMOJI_BUTTON,
    LIST_BUTTONS,
    SETTINGS_BUTTON,
    ATTACHMENT_ROW,
    ATTACH_BUTTON,
    MEMBERS_BUTTON,
    MEMBERS_PANEL,
    SEARCH_BUTTON,
    PINS_BUTTON,
    VOICE_OUTPUT_BUTTON,
    VOICE_MICROPHONE_BUTTON,
    VOICE_LEAVE_BUTTON,
    VOICE_PTT_BUTTON,
    /* The call view replaces the history of a voice channel: its tile grid,
     * its control bar and the header button that switches chat and call. */
    CALL_GRID,
    CALL_BAR,
    CALL_VIEW_BUTTON
};
/* Tiles the call view lists, sharers first; a larger call scrolls past them. */
#define CALL_TILE_LIMIT 128
/* Buttons of the call view's control bar. */
typedef enum {
    CALL_JOIN,
    CALL_BACK,
    CALL_PREVIOUS,
    CALL_NEXT,
    CALL_SCREEN_AUDIO,
    CALL_SHARE,
    CALL_MICROPHONE,
    CALL_OUTPUT,
    CALL_REFRESH,
    CALL_CHAT,
    CALL_LEAVE,
    CALL_BUTTONS
} call_button;
/* The last frame captured of a member's shared screen, as a cache image. A
 * newer one waits in next until it is ready to paint: put in its place at
 * once, the tile would be empty meanwhile, every second for your own screen. */
typedef struct {
    char user[37];
    media_resource *image, *next;
    uint64_t taken, failed;
} call_thumbnail;
typedef enum {
    DRAW_ALL,
    DRAW_CONVERSATION,
    DRAW_NAVIGATION,
    DRAW_EDITOR,
    DRAW_MEDIA,
    DRAW_FOOTER
} draw_scope;
#define LAYOUT_BYTES (8U * 1024U * 1024U)
typedef struct {
    int x, width;
} click_range;
typedef struct {
    char id[37];
    uint64_t revision, names, dimensions, used;
    int width, height;
    bool graphics, tail_gap, continuation;
    int cell_width, cell_height, calendar_day;
    uint64_t assets;
    uint64_t reply_revision, display;
    size_t bytes;
    message_blocks blocks;
} cached_layout;
/* PENDING_HIT covers an unconfirmed send and DISMISS_HIT its [x] button; their
 * index is the outbox operation. */
enum { MESSAGE_HIT, REPLY_HIT, REACTION_HIT, DOWNLOAD_HIT, PENDING_HIT, DISMISS_HIT, SPOILER_HIT };
/* A cell of the history in message coordinates: the line within the message,
 * counted from its first row, and the body column. Survives scrolling and
 * pages loaded before it. */
typedef struct {
    char id[37];
    int line, column;
} history_point;
/* What the last paint showed on one history row. */
typedef struct {
    char id[37];
    int line;
} history_row;
typedef struct {
    char id[37];
    int kind, y, x, height, width;
    size_t index;
} message_hit;
typedef struct {
    struct member_drawer *members;
    bool members_open;
    bool delete_confirm;
    char edit_message[37];
    text_buffer edit_input;
    /* The last submitted edit: the editor closes at once and the history shows
     * the text until the server answers. A failed edit keeps its text for the
     * next edit of that message. */
    char edit_sent[37], edit_sent_text[TEXT_UTF8_BYTES];
    bool edit_sent_failed;
    /* Owned copy of the history message with the pending edit's text, keyed by
     * the model's message revision and the text's signature. */
    json_t *edit_view;
    uint64_t edit_view_revision, edit_view_signature;
    bool navigating, context_open, context_keyboard, reactors_open, reaction_picker,
        reactor_users_focus;
    char selected_message[37], action_channel[37], reaction_target[37];
    char dm_context_id[37];
    /* The context menu belongs to this unconfirmed send of the open channel. */
    uint64_t pending_context;
    char channel_context_id[37];
    /* The context menu belongs to server tab server_context_index. */
    bool server_context;
    size_t server_context_index;
    int channel_menu; /* 0 context actions, 1 mute duration, 2 notifications. */
    char centered_message[37];
    char notification_channel[37], notification_message[37];
    char notification_time[65], notification_hint[65];
    char player_message[37]; /* Ctrl+X: reopen the background audio at this message. */
    char reactor_emoji[37], reactor_unicode[65];
    uint64_t action_generation;
    size_t selected_media;
    int return_focus, menu_selected, menu_x, menu_y, selection_pending;
    /* End in message selection: select the newest entry once loading ends. */
    bool select_latest;
    int reactor_first[2], reactor_cursor, reactor_user;
    WINDOW *context_window;
    message_hit hits[2048];
    size_t hit_count;
    int selected_start, selected_end;
    GHashTable *layout_index;
    cached_layout layouts[HISTORY_MESSAGE_LIMIT];
    /* Reused on the UI thread; the view owns this large measurement buffer. */
    text_layout measured;
    size_t layout_bytes;
    uint64_t layout_sequence;
    history *model;
    r8_modal *r8;
    app_settings settings;
    bool settings_presented;
    server_settings server_settings;
    bool server_settings_presented, viewer_presented;
    help_modal help;
    quick_switcher switcher;
    share_dialog share;
    bool list_dms, initial_channel_pending;
    /* Conversation to open first: the one shown last on this server. The
     * initial channel waits briefly for it before falling back to the first. */
    char restore_conversation[37];
    uint64_t restore_deadline;
    char saved_conversation[37]; /* Last conversation recorded in view_state. */
    int list_button;
    /* Columns of the DMs tab and just past it, from the translated labels. */
    int list_dms_x, list_buttons_end;
    size_t highlights[2];
    uint64_t inbox_revision;
    uint64_t view_requested_until;
    mention_popup *mentions;
    icon_view *icons;
    emoji_picker *emojis;
    int emoji_return_focus, calendar_day;
    media_view *media;
    char block[128];
    send_editor *editor; /* Borrowed from the instance connection. */
    instance_connections *connections;
    WINDOW *frame, *tabs, *footer, *list, *body, *confirm, *attachment_bar;
    int members_reserved;
    int width, height, side, visible, first_channel, focus, first, editor_border, history_top,
        editor_rows, editor_padding, attachment_top, attachment_rows;
    size_t highlighted, active_tab, tab_cursor, first_tab;
    click_range members_hit;
    click_range voice_output_hit, voice_microphone_hit, voice_leave_hit, voice_ptt_hit;
    /* Call view (call.c); the connection's call_view names its channel.
     * call_users lists the tiles of the last paint, sharers first;
     * call_selected keeps the selected member when the order changes. Rows
     * and hits are relative to the body window. */
    char call_selected[37];
    char call_users[CALL_TILE_LIMIT][37];
    size_t call_count, call_cursor;
    int call_first_row, call_grid_top, call_grid_height, call_bar_y;
    call_grid_layout call_grid;
    call_button call_focus_button;
    call_button call_buttons[CALL_BUTTONS];
    click_range call_button_hits[CALL_BUTTONS];
    int call_button_count;
    unsigned call_compact; /* Buttons drawn with their mark only, by call_button. */
    click_range call_view_hit;
    /* Thumbnails of the screens shared in the call, captured one at a time;
     * call_capturing names the one being captured. */
    call_thumbnail call_thumbnails[CALL_TILE_LIMIT];
    size_t call_thumbnail_count;
    char call_capturing[37];
    /* The screen shown live over the whole area, when not empty. The shown
     * frame is painted until the next one is encoded; both are owned here. */
    char call_expanded[37];
    media_resource *call_live_shown, *call_live_next;
    uint64_t call_live_due, call_live_retry;
    int call_live_top, call_live_rows, call_live_columns;
    /* The frame size last asked of the call, and the state last painted. */
    int call_live_width, call_live_height, call_live_state;
    /* The state of your own share last seen, for its notices. */
    int call_share_state;
    click_range tab_hits[INSTANCE_LIMIT], add_hit, back_hit, next_hit, channels_hit,
        conversation_hit, search_hit, pins_hit, attach_button_hit, emoji_button_hit;
    char anchor[37];
    char editor_channel[64];
    /* Optimistic history entries for unconfirmed sends, owned; rebuilt when
     * an operation of the open conversation changes state. */
    json_t *pending;
    uint64_t pending_signature;
    const char *feedback;
    /* Acessibilidade: the visual alerts already shown, when the last one
     * appeared and the last flash, and a quit, sign-out or DM close waiting
     * for its key again. */
    uint64_t visual_seen;
    gint64 visual_since, last_flash;
    bool visual_shown;
    keymap_action exit_pending;
    status_bar status;
    uint64_t notice_revisions[HISTORY_NOTICE_COUNT];
    uint64_t voice_revision;
    uint64_t copy_revision;
    uint64_t retry_id;
    /* The confirmation asks to remove the server tab remove_index instead of
     * resending a message. */
    bool remove_server;
    size_t remove_index;
    uint64_t unseen;
    /* Entry above which "Novas mensagens" goes, from history_opening; SIZE_MAX
     * when nothing was new on opening or that boundary is not loaded. */
    size_t marker_index;
    int waiting_page;
    bool paging_notice;
    uint64_t menu_permissions;
    int menu_cached[MESSAGE_ACTIONS], menu_cached_count;
    size_t section, offset;
    bool at_end, paste, show_channels, layout_failed, duplicate_modal, reenviar;
    bool dragging, editor_scrolling;
    /* Mouse text selection in the history: dragging while the button is held,
     * shown until another click. Rows are owned and sized to the history. */
    history_point select_anchor, select_head;
    /* Anchor and head in history order, resolved before each paint. */
    history_point select_from, select_to;
    size_t select_from_index, select_to_index;
    bool select_dragging, select_shown, select_mapping;
    history_row *select_rows;
    int select_row_count;
    file_picker *files;
    struct downloads *downloads;     /* attachment saves in progress, or NULL */
    struct update_save *update_save; /* the newer version's package being saved, or NULL */
    GTask *attachment_task;
    GCancellable *attachment_cancel;
    char attachment_channel[64], attachment_notice[256];
    uint64_t attachment_generation, attachment_started, remove_id;
    bool attachment_clipboard, remove_confirm, remove_accept;
    WINDOW *attachment_dialog;
    int attachment_cursor, attachment_first, attachment_count;
    click_range attachment_hits[ATTACHMENT_LIMIT], attachment_remove_hits[ATTACHMENT_LIMIT];
    text_paste paste_data;
    /* Own profile changes. profile_pick: the open file picker chooses the
     * avatar (1), banner (2), server icon (3) or a new emoji (4).
     * profile_target is the model the image was picked for; profile_watch the
     * model whose outcome the footer follows. profile_server: the image in
     * preparation is the server icon (1), the emoji named pick_emoji (2) or the
     * avatar of the webhook whose ID is pick_emoji (3). */
    int profile_pick, profile_server;
    char pick_emoji[129];
    profile_image profile_kind;
    GTask *profile_task;
    GCancellable *profile_cancel;
    history *profile_target, *profile_watch;
    uint64_t profile_generation, profile_revision;
    char profile_notice[256], profile_seen[256];
    /* The channel, DM or server menu opened over news, so it offers Marcar
     * como lido; fixed while it is open, so its items keep their places. */
    bool menu_mark_read;
} view;
help_context conversation_help_context(view *ui, const char **area);
/* Call view (call.c). The open conversation is a voice channel, so its call
 * can be shown instead of its chat. */
bool conversation_call_available(view *ui);
/* The history area shows the call of the open voice channel. */
bool conversation_call_shown(view *ui);
/* Shows the call of the open voice channel, or its chat again. */
void conversation_call_toggle(view *ui);
/* Opens the active call of this server in the call view; false when this
 * server has no active call. */
bool conversation_call_open_active(view *ui);
/* Keeps the focus on what the history area shows; true when it moved. */
bool conversation_call_sync(view *ui);
void conversation_call_draw(view *ui);
/* Captures the thumbnails the grid shows; true when one changed. */
bool conversation_call_poll(view *ui);
/* Gives back the thumbnails and stops capturing. */
void conversation_call_close(view *ui);
/* [Compartilhar] in the share dialog: starts sharing what was chosen. */
void conversation_call_share(view *ui);
/* A screen is shown live: input waits only briefly so frames keep coming. */
bool conversation_call_live(view *ui);
/* Esc over the call view: from a live screen back to the grid. */
bool conversation_call_back(view *ui);
bool conversation_call_key(view *ui, int type, uint32_t key, bool enter);
/* Clicks and the wheel over the call view or its header button. */
bool conversation_call_mouse(view *ui, const MEVENT *event);
const char *conversation_str(const json_t *obj, const char *key);
size_t conversation_list_index(view *ui, size_t row);
size_t conversation_list_count(view *ui);
size_t conversation_list_visual_row(view *ui, size_t channel);
size_t conversation_list_visual_hit(view *ui, size_t row, const char **participant);
int conversation_list_rows(view *ui);
json_t *conversation_list_channel(view *ui, size_t row);
bool conversation_list_selectable(view *ui, size_t row);
size_t conversation_list_find(view *ui, size_t row, int direction);
void conversation_list_normalize(view *ui);
bool conversation_list_notified(view *ui, bool dms);
void conversation_notification_dot(view *ui, WINDOW *window, int row, int column, int pair);
void conversation_list_button(view *ui, int button, int column, int width, const char *label);
void conversation_switch_list(view *ui, bool dms);
void conversation_destroy_layout(view *ui);
bool conversation_layout(view *ui);
bool conversation_hit(click_range range, int x);
int conversation_tab_width(view *ui, size_t index, int available);
/* A floating settings panel (application or server) holds the keyboard. */
/* The text being typed in a settings window where ":" offers the emoji
 * suggestions of the message box: a channel's topic, or the account's status
 * phrase or description. NULL elsewhere. window is that settings window. */
text_buffer *conversation_modal_emoji_field(view *ui, WINDOW **window, int *y, int *x);
/* A key or a click for those suggestions while they are shown over a settings
 * window; true when it was theirs and the window must not get it. */
bool conversation_modal_emoji_input(view *ui, int type, uint32_t key);
static inline bool conversation_panel_open(const view *ui)
{
    return ui->settings.open || ui->server_settings.open;
}
/* Help or the conversation switcher: centered windows above everything that
 * take every key and keep reads, pastes and push-to-talk away from the history. */
static inline bool conversation_overlay_open(const view *ui)
{
    return ui->help.open || ui->switcher.open || ui->share.open;
}
/* Ctrl+K: lists the conversations every server has loaded and opens the one
 * chosen, switching server tabs when needed. */
void conversation_open_switcher(view *ui);
/* Opens the chosen conversation; returns a loop result when another tab must
 * take over (its index in *selected), or -1 when the current tab handled it. */
int conversation_switch_to(view *ui, const switcher_entry *entry, size_t *selected);
void conversation_open_server_settings(view *ui);
/* The message's content has text, not only attachments or blanks. */
bool conversation_message_has_text(const json_t *message);
/* Copies the content as the history shows it: mentions become @name. */
bool conversation_copy_message(view *ui, const json_t *message);
void conversation_interactions_sync(view *ui);
bool conversation_interactions_key(view *ui, int type, uint32_t key);
bool conversation_interactions_mouse(view *ui, const MEVENT *event);
void conversation_interactions_draw(view *ui);
void conversation_reactors_open(view *ui);
void conversation_reactors_key(view *ui, int type, uint32_t key);
void conversation_reactors_mouse(view *ui, const MEVENT *event);
void conversation_reactors_draw(view *ui, WINDOW *window);
void conversation_interactions_close(view *ui);
void conversation_close_dm(view *ui, const char *id);
void conversation_reply_label(view *ui, const char *id, int width, char *label, size_t capacity);
void conversation_message_hit(view *ui, const char *id, int kind, int y, int x, int height,
                              int width, size_t index);
bool conversation_accept_reaction(view *ui);
const char *conversation_reply_target(view *ui);
void conversation_draw_tabs(view *ui);
void conversation_release_layout(view *ui, cached_layout *c);
cached_layout *conversation_find_layout(view *ui, size_t index, int width);
/* History messages followed by optimistic entries on the latest page, with a
 * pending edit's text over its message. Only the walk and scrolling see these
 * entries; selection and actions use the model. */
size_t conversation_entry_count(view *ui);
json_t *conversation_entry(view *ui, size_t index);
bool conversation_entry_pending(view *ui, size_t index);
/* Cancels, dequeues or discards an unconfirmed send and reports it in the footer. */
void conversation_withdraw_send(view *ui, uint64_t id);
void conversation_account_layout(view *ui, cached_layout *c);
int conversation_walk(view *ui, int first, bool paint, bool save, int *anchor);
/* Builds released blocks again; NULL when the message cannot be laid out. */
message_blocks *conversation_entry_blocks(view *ui, size_t index, cached_layout *cached, int width);
/* History text selection with the mouse; copied when the button is released. */
void conversation_selection_rows(view *ui);
void conversation_selection_row(view *ui, int row, const char *id, int line);
void conversation_selection_paint(view *ui, size_t index, const message_row *r, int y);
bool conversation_selection_begin(view *ui, int y, int x);
void conversation_selection_drag(view *ui, int y, int x, bool released);
void conversation_selection_clear(view *ui);
void conversation_selection_destroy(view *ui);
int conversation_position(view *ui);
void conversation_scroll_history(view *ui, int delta, bool paginate);
/* Jumps to the newest messages and follows them; reload refetches the latest
 * page even when the loaded window already ends there. */
void conversation_scroll_latest(view *ui, bool reload);
text_buffer *conversation_input(view *ui);
int conversation_input_width(view *ui);
int conversation_input_left(view *ui);
int conversation_input_height(view *ui);
int conversation_input_top(view *ui);
bool conversation_input_row(view *ui, int row);
bool conversation_editor_geometry(view *ui);
bool conversation_collect_notices(view *ui, auth_client *auth);
void conversation_draw_footer(view *ui);
void conversation_draw_confirmation(view *ui);
void conversation_draw(view *ui, auth_client *auth, draw_scope scope);
void conversation_set_focus(view *ui, int focus);
/* The components Tab visits, in screen order; returns how many. */
int conversation_focus_order(view *ui, int order[24]);
/* Alt+arrow: focus the component on screen in direction (dx, dy). Returns
 * false when nothing lies that way. */
bool conversation_focus_toward(view *ui, int dx, int dy);
/* The component Alt+arrow (dx, dy) would focus, or -1. Changes nothing. */
int conversation_focus_target(view *ui, int dx, int dy);
/* The open member drawer's window, or NULL. Borrowed. */
WINDOW *conversation_members_window(view *ui);
void conversation_open_emojis(view *ui);
void conversation_open_channel(view *ui, bool voice_history);
int conversation_activate_tab(view *ui, size_t index, size_t *selected);
void conversation_cancel_edit(view *ui);
/* Saving an edit without text asks whether to delete the message instead.
 * False when deletion is not allowed; Cancel returns to the open edit. */
bool conversation_confirm_delete_edit(view *ui);
void conversation_submit(view *ui, uint64_t retry_id, bool duplicate);
void conversation_close_confirmation(view *ui);
void conversation_confirm_remove(view *ui, size_t index);
/* Opens the context menu of server tab index, below the tab. */
void conversation_open_server_menu(view *ui, size_t index, bool keyboard);
bool conversation_poll_editor(view *ui, auth_client *auth);
bool conversation_poll_model(view *ui, auth_client *auth);
bool conversation_edit(view *ui, int type, uint32_t key);
void conversation_dispose_media(void *v);
void conversation_update_media(void *v, const json_t *event);
void conversation_idle_media(void *v);
/* Returns true when the user confirmed removing ui->remove_index. */
bool conversation_handle_confirmation(view *ui, int type, uint32_t key, bool enter);
const GPtrArray *conversation_attachments(view *ui);
bool conversation_attachments_poll(view *ui, auth_client *auth);
/* Attachment downloads (downloads.c). only < 0 saves every attachment. */
bool conversation_download_available(view *ui, const json_t *message);
bool conversation_download_start(view *ui, const char *message_id, int only);
/* Context-menu entry: with more than two attachments a list asks which to save. */
bool conversation_download_menu(view *ui, const char *message_id);
bool conversation_downloads_poll(view *ui);
void conversation_downloads_close(view *ui);
/* The package of a newer version (update_save.c): asks where to save it, then
 * downloads, checks and moves it there. begin is false when a picker or another
 * save is in the way. */
bool conversation_update_save_begin(view *ui);
bool conversation_update_save_poll(view *ui);
bool conversation_update_save_busy(const view *ui);
void conversation_update_save_close(view *ui);
void conversation_attachments_open(view *ui, bool clipboard);
void conversation_profile_pick(view *ui, profile_image kind);
/* Picks the server icon or, with emoji, the image of the emoji being added. */
void conversation_server_image_pick(view *ui, server_settings_pick kind, const char *name);
/* Takes the picker's files when it was opened for the profile. */
bool conversation_profile_picked(view *ui, GPtrArray *paths);
bool conversation_profile_poll(view *ui);
void conversation_profile_close(view *ui);
/* Runs a profile command typed in the editor; false sends the text. */
bool conversation_profile_command(view *ui);
void conversation_attachments_close(view *ui);
bool conversation_attachments_key(view *ui, int type, uint32_t key);
bool conversation_attachments_mouse(view *ui, const MEVENT *event);
void conversation_members_toggle(view *ui);
/* Opens the profile card of user id, without the drawer when it is closed. */
void conversation_members_profile(view *ui, const char *id);
void conversation_members_destroy(view *ui);
bool conversation_members_poll(view *ui);
bool conversation_members_key(view *ui, int type, uint32_t key);
bool conversation_members_mouse(view *ui, const MEVENT *event);
void conversation_members_draw(view *ui);
bool conversation_members_modal(view *ui);
help_context conversation_members_help(view *ui, const char **area);
text_buffer *conversation_members_input(view *ui);
bool conversation_members_cursor(view *ui);
void conversation_attachments_draw_row(view *ui);
WINDOW *conversation_attachments_draw_dialog(view *ui);

#endif
