#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "ui/screens/login.h"
#include "app/session_store.h"
#include "app/test_sync.h"
#include "app/update.h"
#include "config/app_mode.h"
#include "model/text/translation.h"
#include "net/auth/client.h"
#include "platform/terminal_notify.h"
#include "platform/unicode.h"
#include "ui/components/button.h"
#include "ui/components/help.h"
#include "ui/components/input_border.h"
#include "ui/components/tabs.h"
#include "ui/components/terminal_title.h"
#include "ui/components/theme.h"
#include "ui/input/mouse.h"
#include "ui/media/graphics.h"
#include "ui/media/media_service.h"
#include "ui/media/sound.h"
#include "ui/screens/profiles.h"
#include <stdint.h>

#include "model/conversation/history.h"
#include "platform/clipboard.h"
#include "platform/file_transfer.h"
#include "platform/terminal.h"
#include "ui/input/editor.h"
#include "ui/input/text.h"
#include "ui/screens/conversation.h"
#include <form.h>
#include <limits.h>
#include <ncurses.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wchar.h>
#include <wctype.h>

#define FIELD_COUNT 5
#define CONFIRM_FIELD 4
#define LOGIN_FIELD_COUNT 4
#define EXTRA_FOCUS (FIELD_COUNT + 1)
#define THEME_PROFILE_FOCUS (FIELD_COUNT + 2)
#define CHAT_FOCUS (FIELD_COUNT + 3)
#define TABS_FOCUS (FIELD_COUNT + 4)
#define RESET_FOCUS (FIELD_COUNT + 5)
#define FOCUS_COUNT (FIELD_COUNT + 6)
#define PROFILE_BUTTON _("[Selecionar perfil]")
#define RESET_BUTTON _("[Redefinir senha]")
#define CARD_HEIGHT 22
#define MIN_COLS 44
#define KEY_PASTE_START TEXT_PASTE_START
#define KEY_PASTE_END TEXT_PASTE_END

typedef struct {
    int x, width;
} tab_hit;

typedef struct {
    help_modal help;
    WINDOW *tabs; /* Server tabs above the card while another server is open. */
    WINDOW *card;
    WINDOW *header;
    WINDOW *body;
    WINDOW *footer;
    WINDOW *input;
    FORM *form;
    FIELD *fields[FIELD_COUNT + 1];
    FIELD *form_fields[FIELD_COUNT + 1];
    char saved[FIELD_COUNT][8193];
    int focus;
    int width;
    bool paste, values_ready, dragging;
    text_paste paste_data;
    text_buffer values[FIELD_COUNT]; /* Owned UTF-32; saved is the auth snapshot. */
    int scroll[FIELD_COUNT];
    bool open_chat;
    size_t previous_instance;
    /* Entries are the open servers, then the form's own server when it is not
     * one of them. tab_cursor indexes them while the tabs have focus. */
    bool tabs_shown;
    uint64_t tabs_signature;
    size_t tab_cursor, first_tab, tab_request;
    tab_hit tab_hits[INSTANCE_LIMIT + 1], back_hit, next_hit;
    /* Confirmation for removing tab entry remove_index and its saved session. */
    WINDOW *remove_window;
    bool remove_open, remove_accept;
    size_t remove_index;
    /* Context menu of tab entry menu_index, opened under the tab. */
    WINDOW *menu_window;
    bool menu_open;
    size_t menu_index;
    bool profile_active;
    bool allow_local_http;
    bool retrying; /* The saved session of this form is being read again. */
    bool server_password_error;
    bool registering, mode_changed, session_present, layout_failed;
    /* Password reset from a link: field 1 holds the link, and the username
     * typed for login waits in reset_user until the mode is left. */
    bool resetting, reset_confirmed;
    char reset_user[8193], reset_host[256];
    char validation_message[192];
    int validation_field;
    /* 1 + the input whose value was refused: red, with the cursor, until it is edited. */
    int refused_plus;
    char profile_id[PROFILE_ID_BYTES], profile_name[PROFILE_NAME_BYTES];
} login_ui;

/* Keep transport field IDs stable; confirmation belongs only to the UI. */
static int field_row(const login_ui *ui, int field)
{
    if (ui->resetting)
        return field == CONFIRM_FIELD ? 9 : field * 3;
    if (!ui->registering)
        return field * 3;
    if (field == CONFIRM_FIELD)
        return 6;
    return field == 3 ? 8 : field * 2;
}

static int visible_field_count(const login_ui *ui)
{
    return ui->registering ? FIELD_COUNT : LOGIN_FIELD_COUNT;
}

/* Field order on screen; the reset form has no server password. */
static int field_at(const login_ui *ui, int position)
{
    static const int registering[FIELD_COUNT] = {0, 1, 2, CONFIRM_FIELD, 3};
    static const int resetting[LOGIN_FIELD_COUNT] = {0, 1, 2, CONFIRM_FIELD};
    return ui->registering ? registering[position] : ui->resetting ? resetting[position] : position;
}

/* Characters per field; a reset link is longer than a username. */
static size_t field_limit(const login_ui *ui, int field)
{
    static const size_t limits[FIELD_COUNT] = {2048, 256, 1024, 1024, 1024};
    return field == 1 && ui->resetting ? 2048 : limits[field];
}

static volatile sig_atomic_t interrupted;
/* Owned for this invocation of the login/application loop. */
static instance_connections *connections;
/* A saved server that could not be reached, as opposed to a rejected session. */
static bool kept_offline(auth_client *client)
{
    return !auth_has_session(client) && !auth_session_rejected(client) &&
           *auth_instance_url(client) && session_store_saved(connections->sessions, client);
}
/* Other saved instances restored at startup become tabs as soon as their
 * snapshot is read, still connecting. restored borrows them until their first
 * validation ends. They never request history before being opened. */
static auth_client *restored[INSTANCE_LIMIT];
static size_t restored_count;
static unsigned tab_rank(const auth_client *client, void *context)
{
    return session_store_order(context, client);
}
static void restore_instance(const char *url, const char *snapshot, unsigned slot,
                             bool allow_local_http)
{
    auth_client *client = connections->count < INSTANCE_LIMIT - 1 && restored_count < INSTANCE_LIMIT
                              ? auth_create()
                              : NULL;
    if (!client)
        return;
    auth_session_restore(client, snapshot, url, allow_local_http);
    /* Bound to its own slot first: the tab is told apart by that slot's account. */
    session_store_watch(connections->sessions, client, slot);
    if (!instances_attach_offline(connections, client)) {
        session_store_unwatch(connections->sessions, client);
        auth_destroy(client);
        return;
    }
    /* Keep the order in which the servers were first saved. */
    instances_order(connections, tab_rank, connections->sessions);
    restored[restored_count++] = client;
}
static void forget_restored(const auth_client *client)
{
    for (size_t i = 0; i < restored_count; ++i)
        if (restored[i] == client) {
            memmove(restored + i, restored + i + 1, (restored_count - i - 1) * sizeof(*restored));
            --restored_count;
            return;
        }
}
/* Ends the startup validation of restored tabs. An unreachable server stays
 * listed offline with its saved session; a rejected session leaves the list. */
static void poll_restored(const auth_client *active)
{
    for (size_t i = 0; i < restored_count;) {
        auth_client *client = restored[i];
        if (auth_busy(client) && !auth_has_session(client)) {
            ++i;
            continue;
        }
        forget_restored(client);
        if (!auth_has_session(client) && !kept_offline(client)) {
            /* Let the slot observe a rejected snapshot before forgetting the client. */
            session_store_poll(connections->sessions, NULL);
            instances_detach(connections, client);
            /* The sign-in form keeps its own client to sign in again. */
            if (client != active)
                auth_destroy(client);
        }
    }
}
static void on_signal(int signal_number)
{
    (void)signal_number;
    interrupted = 1;
}

static void erase_text(char *value, size_t length)
{
    volatile unsigned char *p = (volatile unsigned char *)value;
    while (length--)
        *p++ = 0;
}

static void snapshot(login_ui *ui)
{
    if (!ui->values_ready) {
        for (int i = 0; i < FIELD_COUNT; ++i)
            text_decode(&ui->values[i], ui->saved[i]);
        ui->values_ready = true;
    }
    for (int i = 0; i < FIELD_COUNT; ++i) {
        erase_text(ui->saved[i], sizeof(ui->saved[i]));
        text_encode(&ui->values[i], ui->saved[i]);
    }
}

static void destroy_layout(login_ui *ui)
{
    if (ui->form) {
        unpost_form(ui->form);
        free_form(ui->form);
        ui->form = NULL;
    }
    for (int i = 0; i < FIELD_COUNT; ++i) {
        if (ui->fields[i]) {
            set_field_buffer(ui->fields[i], 0, "");
            free_field(ui->fields[i]);
            ui->fields[i] = NULL;
        }
    }
    memset(ui->form_fields, 0, sizeof(ui->form_fields));
    if (ui->input)
        delwin(ui->input);
    if (ui->footer)
        delwin(ui->footer);
    if (ui->body)
        delwin(ui->body);
    if (ui->header)
        delwin(ui->header);
    if (ui->card)
        delwin(ui->card);
    if (ui->tabs)
        delwin(ui->tabs);
    if (ui->remove_window)
        delwin(ui->remove_window);
    if (ui->menu_window)
        delwin(ui->menu_window);
    ui->input = ui->footer = ui->body = ui->header = ui->card = ui->tabs = NULL;
    ui->remove_window = ui->menu_window = NULL;
}

static bool layout(login_ui *ui)
{
    curs_set(0);
    snapshot(ui);
    destroy_layout(ui);
    erase();
    refresh();
    if (LINES < CARD_HEIGHT || COLS < MIN_COLS)
        return true;
    ui->width = COLS >= 70 ? 64 : COLS - 4;
    /* Keep the card below the tabs; at the minimum height they cover its top border. */
    int top = (LINES - CARD_HEIGHT) / 2;
    if (ui->tabs_shown && top < 1 && LINES > CARD_HEIGHT)
        top = 1;
    ui->card = newwin(CARD_HEIGHT, ui->width, top, (COLS - ui->width) / 2);
    if (!ui->card)
        return false;
    if (ui->tabs_shown) {
        ui->tabs = newwin(1, COLS, 0, 0);
        if (!ui->tabs)
            return false;
    }
    wbkgd(ui->card, COLOR_PAIR(THEME_NORMAL));
    /* Keep the prototype's three terminal regions separate: identity, form,
     * and feedback/controls. The form remains a subwindow of the outer card. */
    ui->header = derwin(ui->card, 3, ui->width - 4, 1, 2);
    ui->body = derwin(ui->card, 12, ui->width - 4, 4, 2);
    ui->footer = derwin(ui->card, 5, ui->width - 4, 16, 2);
    if (!ui->header || !ui->body || !ui->footer)
        return false;
    wbkgd(ui->header, COLOR_PAIR(THEME_NORMAL));
    wbkgd(ui->body, COLOR_PAIR(THEME_NORMAL));
    wbkgd(ui->footer, COLOR_PAIR(THEME_NORMAL));
    ui->input = derwin(ui->card, 10, ui->width - 8, 5, 4);
    if (!ui->input)
        return false;
    memset(ui->form_fields, 0, sizeof(ui->form_fields));
    for (int position = 0; position < visible_field_count(ui); ++position) {
        int i = field_at(ui, position);
        ui->fields[i] = new_field(1, ui->width - 8, field_row(ui, i), 0, 0, 0);
        ui->form_fields[position] = ui->fields[i];
        if (!ui->fields[i])
            return false;
        field_opts_off(ui->fields[i], O_AUTOSKIP | O_STATIC | O_BLANK | O_WRAP);
        field_opts_on(ui->fields[i], O_NO_LEFT_STRIP);
        if (i >= 2)
            field_opts_off(ui->fields[i], O_PUBLIC);
        if (i == 0 && ui->profile_active)
            field_opts_off(ui->fields[i], O_EDIT);
        set_max_field(ui->fields[i], (int)field_limit(ui, i));
        set_field_buffer(ui->fields[i], 0, ui->saved[i]);
        set_field_fore(ui->fields[i], COLOR_PAIR(THEME_NORMAL));
        set_field_back(ui->fields[i], COLOR_PAIR(THEME_INPUT));
    }
    ui->form = new_form(ui->form_fields);
    if (!ui->form)
        return false;
    /* Backspace must never become navigation at the beginning of a field. */
    form_opts_off(ui->form, O_BS_OVERLOAD | O_NL_OVERLOAD);
    set_form_win(ui->form, ui->card);
    set_form_sub(ui->form, ui->input);
    if (post_form(ui->form) != E_OK)
        return false;
    form_driver(ui->form, REQ_INS_MODE);
    set_current_field(ui->form, ui->fields[ui->focus < FIELD_COUNT ? ui->focus : 0]);

    return true;
}

/* Limit by display cells and discard controls, including remote terminal escapes. */
static const char *text(WINDOW *window, int y, int x, int width, const char *value)
{
    int cells = 0;
    while (*value && cells < width) {
        uint32_t character;
        size_t bytes = papo_utf8_next(value, &character);
        if (bytes == (size_t)-1 || bytes == (size_t)-2)
            break;
        if (!bytes)
            break;
        if (!g_unichar_isprint(character)) {
            value += bytes;
            continue;
        }
        int character_width = papo_unicode_width(character);
        if (character_width < 0 || cells + character_width > width)
            break;
        wchar_t output[3] = {L'?', 0, 0};
        papo_wchar_encode(character, output);
        mvwaddwstr(window, y, x + cells, output);
        cells += character_width;
        value += bytes;
    }
    return value;
}

/* Display cells of value as text() draws it, limited to width. */
static int text_cells(const char *value, int width)
{
    int cells = 0;
    while (*value && cells < width) {
        uint32_t character;
        size_t bytes = papo_utf8_next(value, &character);
        if (bytes == (size_t)-1 || bytes == (size_t)-2 || !bytes)
            break;
        value += bytes;
        if (!g_unichar_isprint(character))
            continue;
        int character_width = papo_unicode_width(character);
        if (character_width < 0 || cells + character_width > width)
            break;
        cells += character_width;
    }
    return cells;
}

/* Tabs are shown while another open server can be reached from this screen,
 * except while a new session is about to open its conversations. */
static bool tabs_wanted(const login_ui *ui, auth_client *client)
{
    if (ui->open_chat && auth_has_session(client))
        return false;
    for (size_t i = 0; i < connections->count; ++i)
        if (connections->items[i].auth != client)
            return true;
    return false;
}

static size_t tab_total(auth_client *client)
{
    return connections->count + !instances_contains(connections, client);
}

static size_t tab_current(auth_client *client)
{
    size_t index = instances_index(connections, client);
    return index == SIZE_MAX ? connections->count : index;
}

static size_t tab_cursor(const login_ui *ui, auth_client *client)
{
    return ui->focus == TABS_FOCUS && ui->tab_cursor < tab_total(client) ? ui->tab_cursor
                                                                         : tab_current(client);
}

/* The mark after the name of a server that does not answer. */
static const char *tab_suffix(size_t index)
{
    return index < connections->count && instances_offline(connections, index) ? " (offline)" : "";
}

/* The form's own server is named by its profile, server or URL host. */
static void tab_name(const login_ui *ui, auth_client *client, size_t index, char *label,
                     size_t size)
{
    if (index < connections->count) {
        snprintf(label, size, "%s", connections->items[index].label);
        return;
    }
    const char *url = auth_instance_url(client), *host = strstr(url, "://");
    if (ui->profile_active)
        snprintf(label, size, "%s", ui->profile_name);
    else if (*auth_server_name(client))
        snprintf(label, size, "%s", auth_server_name(client));
    else if (host && host[3]) {
        host += 3;
        snprintf(label, size, "%.*s", (int)strcspn(host, "/"), host);
    } else
        snprintf(label, size, _("Novo servidor"));
}

static void tab_label(const login_ui *ui, auth_client *client, size_t index, char *label,
                      size_t size)
{
    tab_name(ui, client, index, label, size);
    size_t length = strlen(label);
    snprintf(label + length, size - length, "%s", tab_suffix(index));
}

static int tab_width(const login_ui *ui, auth_client *client, size_t index, int available)
{
    char label[192];
    int width;
    if (tab_blocks()) {
        /* Space, name, space and the gap, with the mark outside the name's cap. */
        tab_name(ui, client, index, label, sizeof(label));
        width = tab_name_width(label) + 3 + (int)strlen(tab_suffix(index));
    } else {
        tab_label(ui, client, index, label, sizeof(label));
        width = text_cells(label, 128) + 3;
    }
    return width > available ? available : width;
}

/* Background servers change often (presence, typing, history), but this screen
 * shows only their tab labels. Redrawing for anything else would re-show the
 * caret on every event and keep the terminal from blinking it. */
static bool tabs_changed(login_ui *ui, auth_client *client)
{
    uint64_t hash = 1469598103934665603ULL;
    size_t total = tab_total(client);
    for (size_t i = 0; i < total; ++i) {
        char label[192];
        tab_label(ui, client, i, label, sizeof(label));
        for (const unsigned char *p = (const unsigned char *)label;; ++p) {
            hash = (hash ^ *p) * 1099511628211ULL;
            if (!*p)
                break;
        }
    }
    hash = (hash ^ total) * 1099511628211ULL;
    bool changed = hash != ui->tabs_signature;
    ui->tabs_signature = hash;
    return changed;
}

static void draw_tabs(login_ui *ui, auth_client *client)
{
    WINDOW *w = ui->tabs;
    int width = getmaxx(w);
    bool focused = ui->focus == TABS_FOCUS;
    size_t total = tab_total(client), current = tab_current(client),
           cursor = tab_cursor(ui, client);
    wbkgd(w, COLOR_PAIR(THEME_PANEL));
    werase(w);
    memset(ui->tab_hits, 0, sizeof(ui->tab_hits));
    ui->back_hit = ui->next_hit = (tab_hit){0};
    if (ui->first_tab >= total || cursor < ui->first_tab)
        ui->first_tab = cursor;
    for (;;) {
        int needed = ui->first_tab ? 2 : 0;
        for (size_t i = ui->first_tab; i <= cursor; ++i)
            needed += tab_width(ui, client, i, width - 4);
        if (needed <= width - 2 || ui->first_tab == cursor)
            break;
        ++ui->first_tab;
    }
    int x = 0;
    if (ui->first_tab) {
        wattrset(w, COLOR_PAIR(THEME_PANEL_ACCENT));
        text(w, 0, 0, 1, "‹");
        ui->back_hit = (tab_hit){0, 1};
        x = 2;
    }
    for (size_t i = ui->first_tab; i < total; ++i) {
        int size = tab_width(ui, client, i, width - 4);
        if (x + size > width - 2) {
            wattrset(w, COLOR_PAIR(THEME_PANEL_ACCENT));
            text(w, 0, width - 1, 1, "›");
            ui->next_hit = (tab_hit){width - 1, 1};
            break;
        }
        bool selected = i == current, active = focused && i == cursor;
        bool blocks = tab_blocks();
        int pair = blocks     ? tab_pair(selected ? TAB_SELECTED : TAB_IDLE, active, false)
                   : active   ? THEME_PROFILE_BUTTON_FOCUS
                   : selected ? THEME_PANEL_ACTIVE
                              : THEME_PANEL_MUTED;
        wattrset(w, COLOR_PAIR(pair) |
                        theme_text_attributes(selected || active ? A_BOLD : A_NORMAL, pair));
        char label[192];
        if (blocks) {
            /* Fill, space, name (fading when cut) and the "(offline)" mark. */
            const char *suffix = tab_suffix(i);
            for (int cell = 0; cell < size - 1; ++cell)
                mvwaddch(w, 0, x + cell, ' ');
            tab_name(ui, client, i, label, sizeof(label));
            int room = size - 3 - (int)strlen(suffix);
            int used = tab_name_draw(w, 0, x + 1, room > 0 ? room : 0, label, pair);
            text(w, 0, x + 1 + used, (int)strlen(suffix), suffix);
            ui->tab_hits[i] = (tab_hit){x, size};
            x += size;
            continue;
        }
        tab_label(ui, client, i, label, sizeof(label));
        mvwaddch(w, 0, x, selected ? '[' : active ? '>' : ' ');
        int used = text_cells(label, size - 3);
        text(w, 0, x + 1, size - 3, label);
        mvwaddch(w, 0, x + 1 + used, selected ? ']' : active ? '<' : ' ');
        ui->tab_hits[i] = (tab_hit){x, size};
        x += size;
    }
}

/* Entries with a server URL can be removed; an empty new form cannot. */
static bool removable(auth_client *client, size_t index)
{
    return index < connections->count ||
           (index == connections->count && !instances_contains(connections, client) &&
            *auth_instance_url(client));
}

static void confirm_remove(login_ui *ui, auth_client *client, size_t index)
{
    if (!removable(client, index))
        return;
    ui->remove_open = true;
    ui->remove_accept = false;
    ui->remove_index = index;
}

static void open_tab_menu(login_ui *ui, auth_client *client, size_t index)
{
    if (!removable(client, index) || !ui->tabs || !ui->tab_hits[index].width)
        return;
    ui->menu_open = true;
    ui->menu_index = index;
}

static void close_tab_menu(login_ui *ui)
{
    ui->menu_open = false;
    if (ui->menu_window)
        delwin(ui->menu_window);
    ui->menu_window = NULL;
    touchwin(stdscr);
}

static void draw_tab_menu(login_ui *ui, auth_client *client)
{
    if (!ui->menu_open)
        return;
    if (!removable(client, ui->menu_index) || !ui->tab_hits[ui->menu_index].width) {
        close_tab_menu(ui);
        return;
    }
    int width = COLS < 24 ? COLS : 24;
    int x = ui->tab_hits[ui->menu_index].x;
    if (x > COLS - width)
        x = COLS - width;
    if (x < 0)
        x = 0;
    if (ui->menu_window)
        delwin(ui->menu_window);
    ui->menu_window = newwin(3, width, 1, x);
    WINDOW *w = ui->menu_window;
    if (!w) {
        ui->menu_open = false;
        return;
    }
    char label[192];
    tab_label(ui, client, ui->menu_index, label, sizeof(label));
    wbkgd(w, COLOR_PAIR(THEME_PANEL));
    werase(w);
    wattrset(w, COLOR_PAIR(THEME_BORDER));
    box(w, 0, 0);
    wattrset(w, COLOR_PAIR(THEME_PANEL_MUTED));
    text(w, 0, 2, width - 4, label);
    wattrset(w, COLOR_PAIR(THEME_PANEL_ACTIVE));
    mvwhline(w, 1, 1, ' ', width - 2);
    text(w, 1, 1, width - 2, _("Remover servidor"));
    wnoutrefresh(w);
}

/* Enter or a click on the item asks to confirm the removal; Esc, m or a click
 * elsewhere closes the menu. */
static void tab_menu_key(login_ui *ui, auth_client *client, int type, uint32_t key)
{
    bool enter =
        (type == OK && (key == '\n' || key == '\r')) || (type == KEY_CODE_YES && key == KEY_ENTER);
    bool choose = enter,
         close = (type == OK && key == 27) || shortcut_is(type, key, KEYMAP_ITEM_MENU);
    if (type == KEY_CODE_YES && key == KEY_MOUSE) {
        MEVENT events[64];
        size_t count = ui_mouse_events(events, 64);
        for (size_t i = 0; i < count; ++i) {
            if (!(events[i].bstate &
                  (BUTTON1_PRESSED | BUTTON1_CLICKED | BUTTON3_PRESSED | BUTTON3_CLICKED)))
                continue;
            int y = events[i].y, x = events[i].x;
            bool inside = ui->menu_window && wmouse_trafo(ui->menu_window, &y, &x, false);
            if (inside && y == 1 && (events[i].bstate & (BUTTON1_PRESSED | BUTTON1_CLICKED)))
                choose = true;
            else if (!inside)
                close = true;
        }
    }
    if (!choose && !close)
        return;
    size_t index = ui->menu_index;
    close_tab_menu(ui);
    if (choose)
        confirm_remove(ui, client, index);
}

static void draw_remove(login_ui *ui, auth_client *client)
{
    if (!ui->remove_open)
        return;
    int width = COLS > 60 ? 56 : COLS - 4;
    if (!ui->remove_window)
        ui->remove_window = newwin(9, width, (LINES - 9) / 2, (COLS - width) / 2);
    WINDOW *w = ui->remove_window;
    if (!w) {
        ui->remove_open = false;
        return;
    }
    char label[192];
    tab_label(ui, client, ui->remove_index, label, sizeof(label));
    wbkgd(w, COLOR_PAIR(THEME_PANEL));
    werase(w);
    wattrset(w, COLOR_PAIR(THEME_BORDER));
    box(w, 0, 0);
    wattrset(w, COLOR_PAIR(THEME_PANEL_ACCENT) | A_BOLD);
    text(w, 1, 2, width - 4, _("Remover servidor?"));
    wattrset(w, COLOR_PAIR(THEME_PANEL));
    text(w, 3, 2, width - 4, label);
    text(w, 4, 2, width - 4, _("Tira a aba e apaga a sessão salva"));
    text(w, 5, 2, width - 4, "neste computador.");
    button_draw(w, 7, 2, 12, _("[Cancelar]"), ui->remove_accept ? BUTTON_NORMAL : BUTTON_FOCUSED,
                BUTTON_PANEL);
    button_draw(w, 7, width - 14, 12, _("[Remover]"),
                ui->remove_accept ? BUTTON_FOCUSED : BUTTON_NORMAL, BUTTON_PANEL);
    wnoutrefresh(w);
}

static const char *primary_button(const login_ui *ui, auth_client *client)
{
    return auth_has_session(client) ? _("[ Sair da conta ]")
           : auth_busy(client)      ? _("[ Conectando… ]")
           : ui->registering        ? _("[Criar conta]")
           : ui->resetting          ? _("[Redefinir]")
                                    : _("[ Entrar ]");
}

static const char *extra_button(const login_ui *ui, auth_client *client)
{
    if (!auth_has_session(client))
        return ui->registering || ui->resetting ? _("[Login]") : _("[Cadastro]");
    ws_state state = auth_ws_state(client);
    return state == WS_ERROR || state == WS_CLOSED ? _("[Reconectar]") : _("[Renovar]");
}

/* Whether the second button can act. A renewal waits for the request in progress, so reading
 * data in the background neither hides the button nor swallows a click on it. */
static bool extra_available(auth_client *client)
{
    ws_state state = auth_ws_state(client);
    if (auth_has_session(client) && state != WS_ERROR && state != WS_CLOSED)
        return auth_can_request_refresh(client);
    return !auth_busy(client);
}

static void draw_login(login_ui *ui, auth_client *client)
{
    /* Painting positions must not appear as the focused input's caret. */
    curs_set(0);
    if (!ui->card) {
        erase();
        text(stdscr, 0, 0, COLS, _("Amplie o terminal para 44 colunas e 22 linhas."));
        if (LINES > 1)
            text(stdscr, 1, 0, COLS, UI_HELP_HINT);
        curs_set(0);
        refresh();
        return;
    }
    snapshot(ui);
    const bool busy = auth_busy(client);
    const bool ready = auth_has_session(client);
    const char *labels[FIELD_COUNT] = {_("URL do servidor"), _("Usuário (username)"),
                                       _("Senha (password)"), _("Senha do servidor"),
                                       _("Confirmar senha")};
    if (ui->resetting) {
        labels[1] = _("Link de redefinição");
        labels[2] = _("Nova senha");
        labels[CONFIRM_FIELD] = _("Confirmar nova senha");
    }
    wattrset(ui->card, COLOR_PAIR(THEME_BORDER));
    box(ui->card, 0, 0);
    wattrset(ui->header, COLOR_PAIR(THEME_NORMAL));
    mvwhline(ui->header, 0, 0, ' ', ui->width - 4);
    wattrset(ui->header, COLOR_PAIR(THEME_ACCENT) | A_BOLD);
    mvwaddstr(ui->header, 0, 2, "papo");
    button_draw(ui->header, 0, ui->width - 6 - text_label(NULL, 0, 0, 128, PROFILE_BUTTON),
                text_label(NULL, 0, 0, 128, PROFILE_BUTTON), PROFILE_BUTTON,
                ui->focus == THEME_PROFILE_FOCUS ? BUTTON_FOCUSED : BUTTON_NORMAL, BUTTON_CANVAS);
    wattrset(ui->header, COLOR_PAIR(THEME_NORMAL));
    mvwhline(ui->header, 1, 2, ' ', ui->width - 8);
    text(ui->header, 1, 2, ui->width - 8,
         ui->registering      ? _("Crie sua conta nesta instância")
         : ui->resetting      ? _("Redefina sua senha com o link recebido")
         : ui->profile_active ? ui->profile_name
                              : _("Entre na sua comunidade"));
    wattrset(ui->header, COLOR_PAIR(THEME_BORDER));
    mvwhline(ui->header, 2, 0, ACS_HLINE, ui->width - 4);

    for (int i = 0; i < FIELD_COUNT; ++i) {
        if (!ui->fields[i])
            continue;
        bool selected = ui->focus == i && !busy && !ready;
        bool refused = ui->refused_plus == i + 1 && !busy && !ready;
        chtype attributes = COLOR_PAIR(selected ? THEME_FOCUSED : THEME_INPUT);
        if (field_back(ui->fields[i]) != attributes)
            set_field_back(ui->fields[i], attributes);
        if (field_fore(ui->fields[i]) != attributes)
            set_field_fore(ui->fields[i], attributes);
        int row = field_row(ui, i);
        /* The rows below an input are free when the fields are three apart, which
         * is where a refusal draws its frame: clear the last one. The server
         * password clears its own band below. */
        bool room = !ui->registering && i != 3;
        if (i != 3) {
            /* Whatever frame an earlier refusal left around the input goes. */
            wattrset(ui->body, COLOR_PAIR(THEME_NORMAL));
            for (int r = room ? 0 : 1; r < (room ? 3 : 2); ++r)
                mvwhline(ui->body, row + r, 1, ' ', ui->width - 6);
        }
        wattrset(ui->body, COLOR_PAIR((i == 3 && ui->server_password_error) || refused ||
                                              (*ui->validation_message && i == ui->validation_field)
                                          ? THEME_ERROR
                                      : selected ? THEME_ACCENT
                                                 : THEME_MUTED));
        text(ui->body, row, 2, ui->width - 8, labels[i]);
        /* The refused input keeps its background; a red frame goes around it, as it
         * does around the server password: a box where the rows are free, else its sides. */
        if (refused && i != 3) {
            input_border_draw(ui->body, row + 1, 2, ui->width - 8, THEME_ERROR, room, room);
            if (room) {
                wattrset(ui->body, COLOR_PAIR(THEME_ERROR));
                text(ui->body, row, 3, ui->width - 10, labels[i]);
            }
        }
    }
    wattrset(ui->body, COLOR_PAIR(THEME_MUTED));
    mvwhline(ui->body, 11, 1, ' ', ui->width - 6);
    /* The private-server error frame follows its input in either mode. */
    int server_row = field_row(ui, 3);
    if (ui->fields[3]) {
        wattrset(ui->body, COLOR_PAIR(THEME_NORMAL));
        mvwaddch(ui->body, server_row + 1, 1, ' ');
        mvwaddch(ui->body, server_row + 1, ui->width - 6, ' ');
    }
    if ((ui->server_password_error || ui->refused_plus == 4) && ui->fields[3]) {
        wattrset(ui->body, COLOR_PAIR(THEME_ERROR));
        mvwhline(ui->body, server_row, 2, ACS_HLINE, ui->width - 8);
        mvwhline(ui->body, server_row + 2, 2, ACS_HLINE, ui->width - 8);
        mvwaddch(ui->body, server_row, 1, ACS_ULCORNER);
        mvwaddch(ui->body, server_row, ui->width - 6, ACS_URCORNER);
        mvwaddch(ui->body, server_row + 2, 1, ACS_LLCORNER);
        mvwaddch(ui->body, server_row + 2, ui->width - 6, ACS_LRCORNER);
        mvwaddch(ui->body, server_row + 1, 1, ACS_VLINE);
        mvwaddch(ui->body, server_row + 1, ui->width - 6, ACS_VLINE);
        text(ui->body, server_row, 3, ui->width - 10, _("Senha do servidor *"));
    } else {
        /* Clear the previous error frame before restoring the normal label. */
        if (ui->fields[3]) {
            wattrset(ui->body,
                     COLOR_PAIR(ui->focus == 3 && !busy && !ready ? THEME_ACCENT : THEME_MUTED));
            mvwhline(ui->body, server_row, 1, ' ', ui->width - 6);
            mvwhline(ui->body, server_row + 2, 1, ' ', ui->width - 6);
            text(ui->body, server_row, 2, ui->width - 8, labels[3]);
        }
        wattrset(ui->body, COLOR_PAIR(THEME_MUTED));
        if (ready) {
            char summary[300];
            snprintf(summary, sizeof(summary), "%s · %s", auth_username(client),
                     auth_server_name(client));
            wattrset(ui->body, COLOR_PAIR(THEME_NORMAL));
            text(ui->body, 11, 2, ui->width - 8, summary);
        } else
            text(ui->body, 11, 2, ui->width - 8,
                 ui->registering || ui->resetting
                     ? _("Senha: 8+ caracteres, maiúscula e símbolo.")
                     : _("Preencha a senha do servidor se a instância for privada."));
    }

    wattrset(ui->footer, COLOR_PAIR(THEME_BORDER));
    mvwhline(ui->footer, 0, 0, ACS_HLINE, ui->width - 4);
    wattrset(ui->footer, COLOR_PAIR(THEME_NORMAL));
    mvwhline(ui->footer, 1, 2, ' ', ui->width - 8);
    const char *button = primary_button(ui, client);
    button_draw(ui->footer, 1, 2, ui->width - 8, button,
                ui->focus == FIELD_COUNT ? BUTTON_FOCUSED : BUTTON_NORMAL, BUTTON_CANVAS);
    if (extra_available(client)) {
        int column = 2 + (int)strlen(button) + 2;
        button_draw(ui->footer, 1, column, ui->width - 6 - column, extra_button(ui, client),
                    ui->focus == EXTRA_FOCUS ? BUTTON_FOCUSED : BUTTON_NORMAL, BUTTON_CANVAS);
    }
    int status_color = *ui->validation_message || auth_get_state(client) == AUTH_ERROR ||
                               auth_ws_state(client) == WS_ERROR
                           ? THEME_ERROR
                       : ready || auth_get_state(client) == AUTH_REGISTERED ||
                               auth_get_state(client) == AUTH_PASSWORD_UPDATED
                           ? THEME_SUCCESS
                           : THEME_MUTED;
    wattrset(ui->footer, COLOR_PAIR(THEME_NORMAL));
    mvwhline(ui->footer, 2, 2, ' ', ui->width - 8);
    mvwhline(ui->footer, 3, 2, ' ', ui->width - 8);
    wattrset(ui->footer, COLOR_PAIR(status_color));
    const char *message = *ui->validation_message ? ui->validation_message
                          : ui->mode_changed && auth_get_state(client) == AUTH_IDLE
                              ? ui->registering ? _("Preencha os dados para criar sua conta.")
                                : ui->resetting ? _("Cole o link recebido e escolha a nova senha.")
                                                : _("Preencha os dados para entrar.")
                              : auth_message(client);
    char status_message[384], update_message[512];
    if (clipboard_notice()) {
        snprintf(status_message, sizeof(status_message), "%s | %s", message, clipboard_notice());
        message = status_message;
    }
    /* Settings, where the details are, open only from a signed-in server. */
    if (update_notice()) {
        char notice[96];
        snprintf(notice, sizeof(notice), _("Versão %s disponível"), update_latest());
        snprintf(update_message, sizeof(update_message), "%s | %s", message, notice);
        message = update_message;
    }
    const char *remaining = text(ui->footer, 2, 2, ui->width - 8, message);
    if (*remaining) {
        const char *space = NULL;
        for (const char *p = message; p < remaining; ++p)
            if (*p == ' ')
                space = p;
        if (space && space > message) {
            char line[256];
            size_t length = (size_t)(space - message);
            if (length < sizeof(line)) {
                memcpy(line, message, length);
                line[length] = '\0';
                mvwhline(ui->footer, 2, 2, ' ', ui->width - 8);
                text(ui->footer, 2, 2, ui->width - 8, line);
                remaining = space + 1;
            }
        }
    }
    while (*remaining == ' ')
        ++remaining;
    text(ui->footer, 3, 2, ui->width - 8, remaining);
    if (!*ui->validation_message && !busy && !ready &&
        (auth_get_state(client) == AUTH_IDLE || ui->retrying) &&
        session_store_restoring(connections->sessions)) {
        mvwhline(ui->footer, 2, 2, ' ', ui->width - 8);
        mvwhline(ui->footer, 3, 2, ' ', ui->width - 8);
        text(ui->footer, 2, 2, ui->width - 8,
             ui->retrying ? _("Recuperando sessão salva…")
                          : _("Recuperando sessão… Esc: abrir login"));
    } else if (ready && !*remaining)
        text(ui->footer, 3, 2, ui->width - 8, session_store_notice(connections->sessions));
    wattrset(ui->footer, COLOR_PAIR(THEME_MUTED));
    mvwhline(ui->footer, 4, 0, ' ', ui->width - 4);
    int hint_x = 0;
    if (ready) {
        button_draw(ui->footer, 4, 0, 13, _("[Canais]"),
                    ui->focus == CHAT_FOCUS ? BUTTON_FOCUSED : BUTTON_NORMAL, BUTTON_CANVAS);
        hint_x = 15;
    } else if (!busy && !ui->resetting) {
        button_draw(ui->footer, 4, 0, text_label(NULL, 0, 0, 128, RESET_BUTTON), RESET_BUTTON,
                    ui->focus == RESET_FOCUS ? BUTTON_FOCUSED : BUTTON_NORMAL, BUTTON_CANVAS);
        hint_x = text_label(NULL, 0, 0, 128, RESET_BUTTON) + 2;
    }
    wattrset(ui->footer, COLOR_PAIR(THEME_MUTED));
    text(ui->footer, 4, hint_x, ui->width - 4 - hint_x, UI_HELP_HINT);
    for (int i = 0; i < FIELD_COUNT; ++i)
        if (ui->fields[i]) {
            wattrset(ui->input,
                     COLOR_PAIR(ui->focus == i && !busy && !ready ? THEME_FOCUSED : THEME_INPUT));
            mvwhline(ui->input, field_row(ui, i), 0, ' ', ui->width - 8);
            text_draw_field(ui->input, &ui->values[i], &ui->scroll[i], field_row(ui, i), 0,
                            ui->width - 8, i >= 2);
        }
    if (ui->focus < FIELD_COUNT && !busy && !ready) {
        text_layout measured;
        text_measure(&ui->values[ui->focus], TEXT_LIMIT * 2 + 1, &measured);
        wmove(ui->input, field_row(ui, ui->focus), measured.cursor_column - ui->scroll[ui->focus]);
    }
    /* Repaint the blank screen around the card, so a closed modal larger than
     * the card leaves nothing behind. */
    touchwin(stdscr);
    wnoutrefresh(stdscr);
    touchwin(ui->card);
    wnoutrefresh(ui->card);
    wnoutrefresh(ui->header);
    wnoutrefresh(ui->body);
    wnoutrefresh(ui->footer);
    wnoutrefresh(ui->input);
    if (ui->tabs) {
        /* At the minimum height the tabs cover the card's top border. The
         * terminal cursor follows the last refreshed window: refreshing the
         * unchanged input again only moves it back into the focused field. */
        draw_tabs(ui, client);
        wnoutrefresh(ui->tabs);
        wnoutrefresh(ui->input);
    }
    draw_tab_menu(ui, client);
    draw_remove(ui, client);
    help_draw(&ui->help);
    bool caret = !ui->help.open && !ui->remove_open && !ui->menu_open && ui->focus < FIELD_COUNT &&
                 !busy && !ready;
    /* Without a text caret, the screen reader mode shows the focused item. */
    if (!caret && theme_focus_cursor())
        caret = true;
    doupdate();
    curs_set(caret ? 1 : 0);
}
static void draw(login_ui *ui, auth_client *client)
{
    /* All of a frame, from its first byte to its cursor, for the test executable. */
    test_sync_frame_begin();
    draw_login(ui, client);
    test_sync_frame_end();
}

static void select_focus(login_ui *ui, int selected)
{
    if (ui->profile_active && selected == 0)
        selected = 1;
    if (selected < FIELD_COUNT && set_current_field(ui->form, ui->fields[selected]) != E_OK)
        return;
    if (selected != ui->focus && ui->focus < FIELD_COUNT)
        text_unselect(&ui->values[ui->focus]);
    if (selected == TABS_FOCUS && ui->focus != TABS_FOCUS)
        ui->tab_cursor = SIZE_MAX;
    ui->dragging = false;
    ui->focus = selected;
}

static bool focus_available(const login_ui *ui, auth_client *client, int selected)
{
    if (selected < FIELD_COUNT)
        return ui->fields[selected] && !auth_busy(client) && !auth_has_session(client) &&
               !(selected == 0 && ui->profile_active);
    if (selected == EXTRA_FOCUS)
        return extra_available(client);
    if (selected == FIELD_COUNT)
        return !auth_busy(client) || auth_has_session(client);
    if (selected == CHAT_FOCUS)
        return auth_has_session(client);
    if (selected == RESET_FOCUS)
        return !auth_busy(client) && !auth_has_session(client) && !ui->resetting;
    if (selected == TABS_FOCUS)
        return ui->tabs != NULL;
    return selected == THEME_PROFILE_FOCUS;
}

/* Tab follows visual reading order; arrows follow rows and columns. */
static void focus(login_ui *ui, auth_client *client, int direction)
{
    const int order[FOCUS_COUNT] = {
        TABS_FOCUS,  0,           1,           2,          CONFIRM_FIELD,      3,
        FIELD_COUNT, EXTRA_FOCUS, RESET_FOCUS, CHAT_FOCUS, THEME_PROFILE_FOCUS};
    int position = 0;
    while (position < FOCUS_COUNT && order[position] != ui->focus)
        ++position;
    for (int i = 0; i < FOCUS_COUNT; ++i) {
        position = (position + direction + FOCUS_COUNT) % FOCUS_COUNT;
        if (focus_available(ui, client, order[position])) {
            select_focus(ui, order[position]);
            return;
        }
    }
}

static void focus_vertical(login_ui *ui, auth_client *client, int direction)
{
    const int order[FIELD_COUNT + 1] = {0, 1, 2, CONFIRM_FIELD, 3, FIELD_COUNT};
    int selected = ui->focus;
    if (selected == TABS_FOCUS) {
        for (int next = 0; direction > 0 && next <= FIELD_COUNT; ++next)
            if (focus_available(ui, client, order[next])) {
                selected = order[next];
                break;
            }
    } else if (selected < FIELD_COUNT) {
        if (!focus_available(ui, client, selected))
            selected = THEME_PROFILE_FOCUS;
        else {
            int position = 0;
            while (position < FIELD_COUNT && order[position] != selected)
                ++position;
            int next = position + direction;
            for (; next >= 0 && next <= FIELD_COUNT; next += direction) {
                if (focus_available(ui, client, order[next])) {
                    selected = order[next];
                    break;
                }
            }
            if (next < 0 && focus_available(ui, client, TABS_FOCUS))
                selected = TABS_FOCUS;
        }
    } else if (selected == THEME_PROFILE_FOCUS) {
        if (direction < 0 && focus_available(ui, client, FIELD_COUNT))
            selected = FIELD_COUNT;
    } else if (selected == RESET_FOCUS) {
        selected = direction > 0 ? THEME_PROFILE_FOCUS : FIELD_COUNT;
    } else if (direction > 0)
        selected = focus_available(ui, client, RESET_FOCUS) ? RESET_FOCUS : THEME_PROFILE_FOCUS;
    else {
        /* Up from the buttons reaches the last field of the form. */
        selected = focus_available(ui, client, TABS_FOCUS) ? TABS_FOCUS : ui->focus;
        for (int position = FIELD_COUNT; position >= 0; --position)
            if (focus_available(ui, client, order[position]) && order[position] < FIELD_COUNT) {
                selected = order[position];
                break;
            }
    }
    if (focus_available(ui, client, selected))
        select_focus(ui, selected);
}

static void focus_horizontal(login_ui *ui, auth_client *client, int direction)
{
    int selected = ui->focus;
    if (selected == FIELD_COUNT && direction > 0)
        selected = EXTRA_FOCUS;
    else if (selected == EXTRA_FOCUS && direction < 0)
        selected = FIELD_COUNT;
    if (focus_available(ui, client, selected))
        select_focus(ui, selected);
}

static void apply_input_error(login_ui *ui, auth_client *client)
{
    auth_input_error error = auth_error_input(client);
    if (auth_get_state(client) != AUTH_ERROR || error == AUTH_INPUT_NONE)
        return;
    int field = error == AUTH_INPUT_RESET_LINK ? 1 : (int)error - 1;
    if (field < 0 || field >= FIELD_COUNT)
        return;
    if (error == AUTH_INPUT_SERVER_PASSWORD) {
        ui->server_password_error = true;
        erase_text(ui->saved[3], sizeof(ui->saved[3]));
        erase_text((char *)&ui->values[3], sizeof(ui->values[3]));
        text_clear(&ui->values[3]);
        if (ui->fields[3])
            set_field_buffer(ui->fields[3], 0, "");
    }
    ui->focus = field;
    ui->refused_plus = field + 1;
    if (ui->form)
        select_focus(ui, field);
}

static void validation_error(login_ui *ui, int field, const char *message)
{
    snprintf(ui->validation_message, sizeof(ui->validation_message), "%s", message);
    ui->mode_changed = true;
    ui->validation_field = field;
    ui->refused_plus = field + 1;
    select_focus(ui, field);
}

/* The host part of url, or "" when it has none. Owned by the caller. */
static char *url_host(const char *url)
{
    char reason[192], *host = NULL;
    char *base = auth_normalize_url(url, reason, sizeof(reason));
    CURLU *parsed = base ? curl_url() : NULL;
    if (!parsed || curl_url_set(parsed, CURLUPART_URL, base, 0) != CURLUE_OK ||
        curl_url_get(parsed, CURLUPART_HOST, &host, 0) != CURLUE_OK)
        host = NULL;
    char *copy = strdup(host ? host : "");
    curl_free(host);
    curl_url_cleanup(parsed);
    curl_free(base);
    return copy;
}

/* Local checks before the single-use link is sent. A link from another host
 * than the server URL goes only after a second, deliberate confirmation. */
static bool reset_ready(login_ui *ui)
{
    char token[257], host[256], reason[192];
    bool parsed = auth_reset_token(ui->saved[1], token, sizeof(token), host, sizeof(host));
    erase_text(token, sizeof(token));
    if (!parsed) {
        validation_error(ui, 1, _("Cole o link de redefinição completo, como foi recebido."));
        return false;
    }
    if (!auth_validate_password(ui->saved[2], reason, sizeof(reason))) {
        validation_error(ui, 2, reason);
        return false;
    }
    if (!*ui->saved[CONFIRM_FIELD] || strcmp(ui->saved[2], ui->saved[CONFIRM_FIELD]) != 0) {
        validation_error(ui, CONFIRM_FIELD,
                         !*ui->saved[CONFIRM_FIELD] ? _("Confirme a nova senha.")
                                                    : _("As senhas não coincidem."));
        return false;
    }
    char *server = *host ? url_host(ui->saved[0]) : NULL;
    bool other = server && *server && g_ascii_strcasecmp(server, host) != 0;
    if (other && !(ui->reset_confirmed && !strcmp(ui->reset_host, host))) {
        snprintf(ui->validation_message, sizeof(ui->validation_message),
                 _("O link é de %.48s, não de %.48s. Confira a URL ou confirme em Redefinir."),
                 host, server);
        snprintf(ui->reset_host, sizeof(ui->reset_host), "%s", host);
        ui->reset_confirmed = true;
        ui->mode_changed = true;
        ui->validation_field = 0;
        ui->refused_plus = 1;
        free(server);
        return false;
    }
    free(server);
    return true;
}

static void submit(login_ui *ui, auth_client *client)
{
    if (auth_has_session(client))
        auth_logout(client);
    else if (!auth_busy(client)) {
        snapshot(ui);
        ui->mode_changed = false;
        ui->server_password_error = false;
        ui->validation_message[0] = '\0';
        ui->refused_plus = 0;
        if (ui->registering) {
            auth_input_error error;
            if (!auth_validate_registration(ui->saved[1], ui->saved[2], &error,
                                            ui->validation_message,
                                            sizeof(ui->validation_message))) {
                ui->mode_changed = true;
                ui->validation_field = (int)error - 1;
                ui->refused_plus = ui->validation_field + 1;
                select_focus(ui, ui->validation_field);
                return;
            }
            if (!*ui->saved[CONFIRM_FIELD] || strcmp(ui->saved[2], ui->saved[CONFIRM_FIELD]) != 0) {
                snprintf(ui->validation_message, sizeof(ui->validation_message), "%s",
                         !*ui->saved[CONFIRM_FIELD] ? _("Confirme sua senha.")
                                                    : _("As senhas não coincidem."));
                ui->mode_changed = true;
                ui->validation_field = CONFIRM_FIELD;
                ui->refused_plus = CONFIRM_FIELD + 1;
                select_focus(ui, CONFIRM_FIELD);
                return;
            }
            auth_register_with_policy(client, ui->saved[0], ui->saved[1], ui->saved[2],
                                      ui->saved[3], ui->allow_local_http);
        } else if (ui->resetting) {
            if (!reset_ready(ui))
                return;
            auth_password_reset(client, ui->saved[0], ui->saved[1], ui->saved[2],
                                ui->allow_local_http);
        } else
            auth_start_with_policy(client, ui->saved[0], ui->saved[1], ui->saved[2], ui->saved[3],
                                   ui->allow_local_http);
        apply_input_error(ui, client);
    }
}

static void extra_action(login_ui *ui, auth_client *client);
static void reset_action(login_ui *ui, auth_client *client);

/* Return true when the profile selector was requested. */
static bool click_event(login_ui *ui, auth_client *client, MEVENT event)
{
    if (ui->paste || !ui->card || !ui->form)
        return false;
    if (ui->dragging && ui->focus < FIELD_COUNT && !auth_busy(client) &&
        !auth_has_session(client)) {
        if (event.bstate & (BUTTON1_PRESSED | BUTTON1_RELEASED | REPORT_MOUSE_POSITION)) {
            int column = event.x - getbegx(ui->input);
            if (column < 0 && ui->scroll[ui->focus])
                --ui->scroll[ui->focus];
            if (column >= getmaxx(ui->input))
                ++ui->scroll[ui->focus];
            if (column < 0)
                column = 0;
            if (column >= getmaxx(ui->input))
                column = getmaxx(ui->input) - 1;
            text_drag(&ui->values[ui->focus], TEXT_LIMIT * 2 + 1, 0,
                      ui->scroll[ui->focus] + column);
            if (event.bstate & BUTTON1_RELEASED)
                ui->dragging = false;
            return false;
        }
    }
    if (!(event.bstate & (BUTTON1_PRESSED | BUTTON1_CLICKED | BUTTON3_PRESSED | BUTTON3_CLICKED)) ||
        (event.bstate & REPORT_MOUSE_POSITION))
        return false;
    if (ui->tabs && event.y == 0 && (event.bstate & (BUTTON3_PRESSED | BUTTON3_CLICKED))) {
        for (size_t i = 0; i < tab_total(client); ++i)
            if (ui->tab_hits[i].width && event.x >= ui->tab_hits[i].x &&
                event.x < ui->tab_hits[i].x + ui->tab_hits[i].width) {
                open_tab_menu(ui, client, i);
                break;
            }
        return false;
    }
    if (ui->tabs && event.y == 0 && (event.bstate & (BUTTON1_PRESSED | BUTTON1_CLICKED))) {
        size_t total = tab_total(client);
        if (ui->back_hit.width && event.x < ui->back_hit.x + ui->back_hit.width) {
            select_focus(ui, TABS_FOCUS);
            ui->tab_cursor = ui->first_tab ? ui->first_tab - 1 : 0;
        } else if (ui->next_hit.width && event.x >= ui->next_hit.x) {
            select_focus(ui, TABS_FOCUS);
            size_t last = ui->first_tab;
            while (last + 1 < total && ui->tab_hits[last + 1].width)
                ++last;
            ui->tab_cursor = last + 1 < total ? last + 1 : last;
        } else
            for (size_t i = 0; i < total; ++i)
                if (ui->tab_hits[i].width && event.x >= ui->tab_hits[i].x &&
                    event.x < ui->tab_hits[i].x + ui->tab_hits[i].width) {
                    ui->tab_request = i;
                    break;
                }
        return false;
    }
    int y = event.y, x = event.x;
    if (!wmouse_trafo(ui->card, &y, &x, false))
        return false;
    if (event.bstate & (BUTTON3_PRESSED | BUTTON3_CLICKED)) {
        if (!auth_busy(client) && !auth_has_session(client) && x >= 4 && x < ui->width - 4)
            for (int i = 0; i < FIELD_COUNT; ++i)
                if (ui->fields[i] && y == 5 + field_row(ui, i)) {
                    clipboard_copy(&ui->values[i]);
                    break;
                }
        return false;
    }
    int profile_width = text_label(NULL, 0, 0, 128, PROFILE_BUTTON);
    int profile_x = ui->width - 4 - profile_width;
    if (y == 1 && x >= profile_x && x < profile_x + profile_width) {
        select_focus(ui, THEME_PROFILE_FOCUS);
        return true;
    }
    bool ready = auth_has_session(client);
    if (ready && y == 20 && x >= 2 && x < 15) {
        ui->open_chat = true;
        return true;
    }
    if (!ready && !auth_busy(client) && !ui->resetting && y == 20 && x >= 2 &&
        x < 2 + text_label(NULL, 0, 0, 128, RESET_BUTTON)) {
        select_focus(ui, RESET_FOCUS);
        reset_action(ui, client);
        return false;
    }
    if (auth_busy(client) && !ready)
        return false;
    int button_width = (int)strlen(primary_button(ui, client));
    if (y == 17 && x >= 4 && x < 4 + button_width) {
        select_focus(ui, FIELD_COUNT);
        submit(ui, client);
        return false;
    }
    int extra_x = 4 + button_width + 2;
    if (extra_available(client) && y == 17 && x >= extra_x &&
        x < extra_x + (int)strlen(extra_button(ui, client))) {
        select_focus(ui, EXTRA_FOCUS);
        extra_action(ui, client);
        return false;
    }
    if (ready || x < 4 || x >= ui->width - 4)
        return false;
    for (int i = 0; i < FIELD_COUNT; ++i) {
        if (!ui->fields[i] || (i == 0 && ui->profile_active))
            continue;
        int row = field_row(ui, i);
        if (y != 4 + row && y != 5 + row)
            continue;
        select_focus(ui, i);
        /* Clicking the label row focuses the field without reaching the text
         * buffer, so the keyboard request belongs to the focus change. */
        ui_mouse_keyboard_request();
        if (y == 4 + row)
            text_edit(&ui->values[i], KEY_CODE_YES, TEXT_CTRL_END, TEXT_LIMIT * 2 + 1, false);
        else
            text_click(&ui->values[i], TEXT_LIMIT * 2 + 1, 0, ui->scroll[i] + x - 4);
        ui->dragging = (event.bstate & BUTTON1_PRESSED) != 0 && y == 5 + row;
        return false;
    }
    return false;
}

static bool click(login_ui *ui, auth_client *client)
{
    MEVENT events[64];
    size_t count = ui_mouse_events(events, 64);
    for (size_t i = 0; i < count; ++i)
        if (click_event(ui, client, events[i]))
            return true;
    return false;
}

static void edit_field(login_ui *ui, int type, uint32_t key)
{
    text_buffer *buffer = &ui->values[ui->focus], prior = *buffer;
    if (text_edit(buffer, type, key, TEXT_LIMIT * 2 + 1, false)) {
        if (buffer->length > field_limit(ui, ui->focus))
            *buffer = prior;
        else {
            ui->validation_message[0] = 0;
            if (ui->refused_plus == ui->focus + 1)
                ui->refused_plus = 0;
            if (ui->focus <= 1)
                ui->reset_confirmed = false;
            if (ui->focus == 3)
                ui->server_password_error = false;
        }
    }
    erase_text((char *)&prior, sizeof(prior));
}

static void clear_passwords(login_ui *ui)
{
    ui->dragging = false;
    for (int i = 2; i < FIELD_COUNT; ++i) {
        erase_text(ui->saved[i], sizeof(ui->saved[i]));
        erase_text((char *)&ui->values[i], sizeof(ui->values[i]));
        text_clear(&ui->values[i]);
        ui->scroll[i] = 0;
        if (ui->fields[i])
            set_field_buffer(ui->fields[i], 0, "");
    }
}

/* Field 1 holds the username or, while resetting, the secret link. Entering
 * the reset form keeps the username aside; leaving it erases the link. */
static void swap_reset_field(login_ui *ui, bool resetting)
{
    if (resetting == ui->resetting)
        return;
    if (resetting) {
        snprintf(ui->reset_user, sizeof(ui->reset_user), "%s", ui->saved[1]);
        erase_text((char *)&ui->values[1], sizeof(ui->values[1]));
        text_clear(&ui->values[1]);
    } else {
        erase_text((char *)&ui->values[1], sizeof(ui->values[1]));
        if (!text_decode(&ui->values[1], ui->reset_user))
            text_clear(&ui->values[1]);
        erase_text(ui->reset_user, sizeof(ui->reset_user));
    }
    erase_text(ui->saved[1], sizeof(ui->saved[1]));
    ui->scroll[1] = 0;
    ui->resetting = resetting;
    ui->reset_confirmed = false;
    ui->reset_host[0] = '\0';
}

static void set_mode(login_ui *ui, auth_client *client, bool registering, bool resetting)
{
    snapshot(ui);
    clear_passwords(ui);
    auth_cancel(client);
    swap_reset_field(ui, resetting);
    ui->validation_message[0] = '\0';
    ui->refused_plus = 0;
    ui->registering = registering;
    ui->mode_changed = true;
    ui->server_password_error = false;
    ui->focus = *ui->saved[0] ? 1 : 0;
    ui->layout_failed = !layout(ui);
    if (ui->form)
        select_focus(ui, ui->focus);
}

static void reset_action(login_ui *ui, auth_client *client)
{
    if (!auth_has_session(client) && !auth_busy(client) && !ui->resetting)
        set_mode(ui, client, false, true);
}

static void extra_action(login_ui *ui, auth_client *client)
{
    if (auth_has_session(client)) {
        ws_state state = auth_ws_state(client);
        if (state == WS_ERROR || state == WS_CLOSED) {
            if (!auth_busy(client))
                auth_connect_ws(client);
        } else
            auth_request_refresh(client);
        return;
    }
    if (auth_busy(client))
        return;
    set_mode(ui, client, !ui->registering && !ui->resetting, false);
}

static int manage_profiles(login_ui *ui, auth_client **client, profile_config **config,
                           bool allow_http, bool chooser)
{
    if (!*config)
        *config = profiles_create();
    if (!*config)
        return -1;
    /* Remove all transfers, events and cookies before entering another
     * profile context. Recreating the client leaves the global budget intact. */
    instances_detach(connections, *client);
    session_store_unwatch(connections->sessions, *client);
    /* A restored tab may still be validating: it must not be polled later. */
    forget_restored(*client);
    auth_destroy(*client);
    *client = NULL;
    destroy_layout(ui);
    erase_text((char *)ui->saved, sizeof(ui->saved));
    erase_text((char *)ui->values, sizeof(ui->values));
    ui->values_ready = false;
    memset(ui->scroll, 0, sizeof(ui->scroll));
    text_paste_cancel(&ui->paste_data);
    ui->paste = ui->dragging = false;
    ui->server_password_error = false;
    ui->registering = ui->mode_changed = ui->session_present = false;
    ui->validation_message[0] = '\0';
    ui->refused_plus = 0;
    server_profile profile;
    int result = chooser ? profiles_choose(*config, allow_http, &interrupted, &profile)
                         : profiles_manage(*config, allow_http, &interrupted, &profile);
    if (result == 3)
        result = profiles_manage(*config, allow_http, &interrupted, &profile);
    if (result < 0 || result == 2)
        return result;
    const server_profile *active = result == 1 ? &profile : profiles_find(*config, ui->profile_id);
    if (active && !allow_http && strncmp(active->url, "http://", 7) == 0)
        active = NULL;
    ui->profile_active = active != NULL;
    ui->profile_id[0] = ui->profile_name[0] = '\0';
    if (active) {
        snprintf(ui->profile_id, sizeof(ui->profile_id), "%s", active->id);
        snprintf(ui->profile_name, sizeof(ui->profile_name), "%s", active->name);
        snprintf(ui->saved[0], sizeof(ui->saved[0]), "%s", active->url);
    }
    ui->focus = active ? 1 : 0;
    *client = auth_create();
    return *client && layout(ui) ? 0 : -1;
}

/* Returns 0 to the account screen, 1 to exit, or -1 on layout/profile failure. */
static bool instance_form(login_ui *ui, auth_client *client, const char *url)
{
    destroy_layout(ui);
    erase_text((char *)ui->saved, sizeof(ui->saved));
    erase_text((char *)ui->values, sizeof(ui->values));
    ui->values_ready = false;
    memset(ui->scroll, 0, sizeof(ui->scroll));
    text_paste_cancel(&ui->paste_data);
    ui->paste = ui->dragging = false;
    ui->profile_active = ui->registering = ui->mode_changed = ui->server_password_error = false;
    ui->resetting = ui->reset_confirmed = false;
    erase_text(ui->reset_user, sizeof(ui->reset_user));
    ui->reset_host[0] = '\0';
    ui->profile_id[0] = ui->profile_name[0] = ui->validation_message[0] = '\0';
    ui->session_present = auth_has_session(client);
    ui->focus = url && *url ? 1 : 0;
    ui->tabs_shown = tabs_wanted(ui, client);
    if (url) {
        snprintf(ui->saved[0], sizeof(ui->saved[0]), "%s", url);
    }
    return layout(ui);
}

/* Leaving a form that is not a tab: a saved server that could not be reached
 * stays listed offline, any other pending form is discarded. */
static void leave_form(auth_client *client)
{
    if (instances_contains(connections, client))
        return;
    if (kept_offline(client) && !auth_busy(client) && instances_attach_offline(connections, client))
        return;
    session_store_unwatch(connections->sessions, client);
    auth_destroy(client);
}

/* The client a retried session returns to: the one bound to its slot, when it
 * is still the form's or an offline tab's and waits for a session. Another
 * account's tab of the same server is never the target. */
static auth_client *resume_target(auth_client *client, auth_client *bound)
{
    if (!bound || (bound != client && !instances_contains(connections, bound)))
        return NULL;
    return !auth_has_session(bound) && !auth_busy(bound) ? bound : NULL;
}

/* Reads the saved session of an offline server again; the main loop restores
 * it when the credential provider answers. */
static void retry_saved(login_ui *ui, auth_client *client)
{
    ui->retrying = !auth_has_session(client) && !auth_busy(client) &&
                   session_store_retry(connections->sessions, client);
}

/* Opens another server from the login tabs. Activating the current offline
 * server tries its saved session again. */
static bool switch_tab(login_ui *ui, auth_client **client, size_t index)
{
    if (index >= connections->count || connections->items[index].auth == *client) {
        retry_saved(ui, *client);
        return true;
    }
    auth_client *target = connections->items[index].auth;
    leave_form(*client);
    *client = target;
    index = instances_index(connections, target);
    /* Set first: a server about to open its conversations shows no tabs. */
    ui->open_chat = auth_has_session(*client);
    if (!instance_form(ui, *client, connections->items[index].url))
        return false;
    if (!ui->open_chat && ui->form)
        select_focus(ui, TABS_FOCUS);
    if (!ui->open_chat)
        retry_saved(ui, *client);
    return true;
}

/* Removes tab entry index, which may be the form's own server, and forgets its
 * saved session. The form moves to a neighbouring server, or to an empty form
 * when none is left. Returns false on allocation or layout failure. */
static bool remove_instance(login_ui *ui, auth_client **client, size_t index)
{
    bool attached = index < connections->count;
    auth_client *target = attached ? connections->items[index].auth : *client;
    if (!attached && (index != connections->count || instances_contains(connections, *client)))
        return true;
    session_store_forget(connections->sessions, target);
    forget_restored(target);
    if (attached)
        instances_detach(connections, target);
    if (ui->previous_instance != SIZE_MAX && attached && ui->previous_instance >= index)
        ui->previous_instance =
            ui->previous_instance == index ? SIZE_MAX : ui->previous_instance - 1;
    bool visible = target == *client;
    auth_destroy(target);
    if (!visible)
        return layout(ui);
    ui->retrying = false;
    if (connections->count) {
        size_t next = index < connections->count ? index : connections->count - 1;
        *client = connections->items[next].auth;
        ui->open_chat = auth_has_session(*client);
        if (!instance_form(ui, *client, connections->items[next].url))
            return false;
        if (!ui->open_chat)
            retry_saved(ui, *client);
        return true;
    }
    *client = auth_create();
    return *client && instance_form(ui, *client, NULL);
}

/* Returns true when the open confirmation was accepted. */
static bool remove_key(login_ui *ui, int type, uint32_t key)
{
    bool enter =
        (type == OK && (key == '\n' || key == '\r')) || (type == KEY_CODE_YES && key == KEY_ENTER);
    bool accept = false, close = type == OK && key == 27;
    if ((type == OK && key == '\t') || (type == KEY_CODE_YES && key == KEY_BTAB))
        ui->remove_accept = !ui->remove_accept;
    else if (type == KEY_CODE_YES && (key == KEY_LEFT || key == KEY_RIGHT))
        ui->remove_accept = key == KEY_RIGHT;
    else if (enter) {
        accept = ui->remove_accept;
        close = true;
    } else if (type == KEY_CODE_YES && key == KEY_MOUSE && ui->remove_window) {
        MEVENT events[64];
        size_t count = ui_mouse_events(events, 64);
        for (size_t i = 0; i < count; ++i) {
            int y = events[i].y, x = events[i].x;
            if (!(events[i].bstate & (BUTTON1_PRESSED | BUTTON1_CLICKED)) ||
                !wmouse_trafo(ui->remove_window, &y, &x, false) || y != 7)
                continue;
            int width = getmaxx(ui->remove_window);
            if (x >= 2 && x < 14)
                close = true;
            else if (x >= width - 14 && x < width - 2)
                accept = close = true;
        }
    }
    if (close) {
        ui->remove_open = false;
        if (ui->remove_window)
            delwin(ui->remove_window);
        ui->remove_window = NULL;
        touchwin(stdscr);
    }
    return accept;
}

static bool take_tab_request(login_ui *ui, auth_client **client)
{
    size_t index = ui->tab_request;
    ui->tab_request = SIZE_MAX;
    return index == SIZE_MAX || switch_tab(ui, client, index);
}

static int open_history(login_ui *ui, auth_client **client, profile_config **config)
{
    ui->open_chat = false;
    if (!instances_attach(connections, *client))
        return -1;
    int action;
    bool focus_tabs = true;
    for (;;) {
        size_t selected = SIZE_MAX;
        action = history_run(*client, connections, &selected, focus_tabs, &interrupted);
        focus_tabs = true;
        if (action == HISTORY_REMOVE) {
            if (selected >= connections->count || !remove_instance(ui, client, selected))
                return -1;
            ui->open_chat = false;
            if (auth_has_session(*client) && instances_contains(connections, *client))
                continue;
            return 0;
        }
        if (action != HISTORY_SWITCH)
            break;
        if (selected >= connections->count)
            return -1;
        *client = connections->items[selected].auth;
        if (!instance_form(ui, *client, connections->items[selected].url))
            return -1;
        if (!auth_has_session(*client) && !auth_busy(*client)) {
            retry_saved(ui, *client);
            return 0;
        }
    }
    if (action == HISTORY_ADD) {
        if (connections->count == INSTANCE_LIMIT) {
            snprintf(
                ui->validation_message, sizeof(ui->validation_message),
                _("Limite de 64 conexões abertas. Saia de uma conta antes de adicionar outra."));
            return layout(ui) ? 0 : -1;
        }
        auth_client *next = auth_create();
        if (!next)
            return -1;
        ui->previous_instance = instances_index(connections, *client);
        *client = next;
        return instance_form(ui, next, NULL) ? 0 : -1;
    }
    if (!layout(ui))
        return -1;
    if (action == 1)
        return 1;
    if (action == 2) {
        int selected = manage_profiles(ui, client, config, ui->allow_local_http, true);
        if (selected < 0)
            return -1;
        if (selected == 2)
            return 1;
    }
    return 0;
}

int login_run_profiles(bool open_profiles, bool allow_local_http)
{
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) {
        fputs(_("Abra o papo-tui em um terminal interativo.\n"), stderr);
        return 1;
    }
    auth_client *client = auth_create();
    if (!client) {
        fputs(_("Não foi possível preparar a comunicação com o servidor.\n"), stderr);
        return 1;
    }
    login_ui ui = {.previous_instance = SIZE_MAX, .tab_request = SIZE_MAX};
    connections = instances_create();
    if (!connections) {
        auth_destroy(client);
        return 1;
    }
    ui.allow_local_http = allow_local_http;
    connections->allow_local_http = allow_local_http;
    connections->forget = forget_restored;
    profile_config *config = profiles_create();
    if (!config) {
        auth_destroy(client);
        instances_destroy(connections);
        connections = NULL;
        fputs(_("Não foi possível carregar os perfis locais.\n"), stderr);
        return 1;
    }
    app_mode_set(config->mode);
    language_set(config->language);
    keymap_apply_overrides(&config->shortcuts);
    accessibility_set(&config->accessibility);
    accessibility_config access = accessibility_get();
    theme_set_access(&access);
    update_init(config->update_check, config->update_prereleases);
    connections->sessions = session_store_create(config, !open_profiles);
    connections->config = config;
    interrupted = 0;
    if (!terminal_recovery_begin()) {
        auth_destroy(client);
        instances_destroy(connections);
        connections = NULL;
        profiles_destroy(config);
        fputs(_("Não foi possível preservar o estado do terminal.\n"), stderr);
        return 1;
    }
    if (!initscr()) {
        terminal_recovery_end();
        auth_destroy(client);
        instances_destroy(connections);
        connections = NULL;
        profiles_destroy(config);
        return 1;
    }
    /* raw also disables IXON, so Ctrl+Q reaches the application. */
    raw();
    nonl();
    noecho();
    keypad(stdscr, true);
    mouseinterval(0); /* Act on presses, without a delayed second click event. */
    ui_mouse_initialize(BUTTON1_PRESSED | BUTTON1_RELEASED | BUTTON1_CLICKED | BUTTON3_PRESSED |
                        BUTTON3_CLICKED | REPORT_MOUSE_POSITION);
    ui_mouse_drag_tracking(true);
    /* Acessibilidade → Mouse: Desativado leaves the mouse to the terminal. */
    if (accessibility_get().mouse_off) {
        mousemask(0, NULL);
        ui_mouse_drag_tracking(false);
    }
    text_input_init();
    timeout(30);
    set_escdelay(25);
    ui_theme theme;
    theme_init(&theme);
    terminal_interrupt_begin(on_signal);
    define_key("\033[200~", KEY_PASTE_START);
    define_key("\033[201~", KEY_PASTE_END);
    /* Accept cursor keys from terminals that retain normal cursor mode even
     * while keypad(stdscr, true) requests application mode. */
    define_key("\033[A", KEY_UP);
    define_key("\033[B", KEY_DOWN);
    define_key("\033[C", KEY_RIGHT);
    define_key("\033[D", KEY_LEFT);
    fputs("\033[?2004h", stdout);
    fflush(stdout);
    text_input_terminal_active(true);
    terminal_title_begin();
    int result = layout(&ui) ? 0 : 1;
    bool startup_restore = !open_profiles, main_restored = false;
    /* The saved session used last restores into the visible form; the others
     * become tabs once the form opens its conversations. Its slot tells it
     * from another account's session on the same server. */
    char main_url[2049];
    unsigned main_slot = 0;
    snprintf(main_url, sizeof(main_url), "%s",
             session_store_open_url(connections->sessions, &main_slot));
    if (!result && !open_profiles && *main_url && !instance_form(&ui, client, main_url))
        result = 1;
    bool quit = false, quit_pending = false;
    if (!result && open_profiles) {
        int selected = manage_profiles(&ui, &client, &config, allow_local_http, false);
        if (selected < 0)
            result = 1;
        else if (selected == 2)
            quit = true;
    }
    bool redraw = true;
    while (!result && !quit && !interrupted) {
        connections->config = config;
        /* Settle whether Normal is available before the conversation opens. */
        graphics_terminal_capability();
        if (ui.layout_failed) {
            result = 1;
            break;
        }
        if (session_store_poll(connections->sessions, client))
            redraw = true;
        const char *resume_url;
        char *snapshot;
        unsigned resume_slot;
        auth_client *bound;
        while ((snapshot = session_store_take_resume(connections->sessions, &resume_url,
                                                     &resume_slot, &bound))) {
            auth_client *target = NULL;
            if (startup_restore && !main_restored && !bound && resume_slot == main_slot) {
                target = client;
                main_restored = true;
            } else
                target = resume_target(client, bound);
            if (target) {
                /* A retried offline server restores into its own client. */
                auth_session_restore(target, snapshot, resume_url, allow_local_http);
                session_store_watch(connections->sessions, target, resume_slot);
                /* The server opened first need not be the newest: list it at
                 * its saved position now, like the other restored servers. */
                if (target == client && startup_restore && restored_count < INSTANCE_LIMIT &&
                    instances_attach_offline(connections, client)) {
                    instances_order(connections, tab_rank, connections->sessions);
                    restored[restored_count++] = client;
                }
            } else if (startup_restore && !bound)
                restore_instance(resume_url, snapshot, resume_slot, allow_local_http);
            auth_session_free(&snapshot);
            redraw = true;
        }
        if (ui.retrying && !session_store_restoring(connections->sessions)) {
            ui.retrying = false;
            redraw = true;
        }
        if (startup_restore && !session_store_restoring(connections->sessions))
            startup_restore = false;
        poll_restored(client);
        auth_state before = auth_get_state(client);
        bool before_busy = auth_busy(client);
        bool before_session = auth_has_session(client);
        ws_state ws_before = auth_ws_state(client);
        auth_realtime_active(client, true);
        auth_poll(client);
        send_editor_poll(instances_editor(connections, client));
        instances_poll(connections, client);
        if (update_poll())
            redraw = true;
        if (tabs_changed(&ui, client))
            redraw = true;
        if (before != auth_get_state(client) || before_busy != auth_busy(client))
            redraw = true;
        if (before != AUTH_ERROR && auth_get_state(client) == AUTH_ERROR)
            apply_input_error(&ui, client);
        if (ws_before != auth_ws_state(client))
            redraw = true;
        history *account_model = instances_history(connections, client);
        if (account_model) {
            history_active(account_model, false);
            if (history_poll(account_model))
                redraw = true;
        } else {
            json_t *event;
            while ((event = auth_next_event(client))) {
                instances_media_event(connections, client, event);
                json_decref(event);
            }
            if (auth_response_ready(client))
                json_decref(auth_take_response(client, NULL, NULL));
        }
        if (!before_session && auth_has_session(client)) {
            /* Only a new login opens channels. Returning from conversations or verifying
             * an existing session after renewal must keep the account view. */
            if (!ui.session_present)
                ui.open_chat = true;
            ui.server_password_error = false;
            clear_passwords(&ui);
            ui.focus = FIELD_COUNT;
            auth_connect_ws(client);
        }
        if (before != AUTH_PASSWORD_UPDATED && auth_get_state(client) == AUTH_PASSWORD_UPDATED &&
            ui.resetting) {
            /* Back to login with the username kept aside; the link is erased. */
            clear_passwords(&ui);
            swap_reset_field(&ui, false);
            ui.registering = ui.mode_changed = ui.server_password_error = false;
            ui.validation_message[0] = '\0';
            ui.refused_plus = 0;
            ui.focus = ui.values[1].length ? 2 : 1;
            if (!layout(&ui)) {
                result = 1;
                break;
            }
            if (ui.form)
                select_focus(&ui, ui.focus);
        }
        if (before != AUTH_REGISTERED && auth_get_state(client) == AUTH_REGISTERED) {
            clear_passwords(&ui);
            ui.registering = ui.mode_changed = ui.server_password_error = false;
            ui.validation_message[0] = '\0';
            ui.refused_plus = 0;
            ui.focus = 2;
            if (!layout(&ui)) {
                result = 1;
                break;
            }
            if (ui.form)
                select_focus(&ui, 2);
        }
        if (auth_has_session(client))
            ui.session_present = true;
        if (ui.session_present && !auth_has_session(client) && !auth_busy(client)) {
            /* Signing out and a password change both end the session here. */
            if (auth_get_state(client) == AUTH_IDLE ||
                auth_get_state(client) == AUTH_PASSWORD_UPDATED)
                instances_detach(connections, client);
            ui.session_present = false;
            redraw = true;
            clear_passwords(&ui);
            ui.focus = 2;
            if (ui.form)
                select_focus(&ui, 2);
        }
        file_transfer_tasks_poll();
        if (clipboard_poll())
            redraw = true;
        if (ui.tabs_shown != tabs_wanted(&ui, client)) {
            /* Restored servers can open after the form; tabs move the card. */
            ui.tabs_shown = !ui.tabs_shown;
            if (!layout(&ui)) {
                result = 1;
                break;
            }
            if (!ui.tabs_shown && ui.focus == TABS_FOCUS)
                focus(&ui, client, 1);
            redraw = true;
        }
        if (redraw) {
            draw(&ui, client);
            graphics_terminal_probe();
            terminal_notify_probe();
            theme_probe_background();
            redraw = false;
        }
        if (ui.open_chat && !ui.help.open && auth_has_session(client) && !ui.paste &&
            !startup_restore) {
            int action = open_history(&ui, &client, &config);
            if (action < 0)
                result = 1;
            else if (action == 1)
                quit = true;
            redraw = true;
            continue;
        }
        uint32_t key;
        int type = ui.paste
                       ? text_paste_read(&ui.paste_data, &key, false, graphics_terminal_input, 30)
                       : graphics_terminal_input(&key);
        if (type == ERR)
            continue;
        if (startup_restore && !(type == KEY_CODE_YES && key == KEY_RESIZE)) {
            session_store_cancel_resume(connections->sessions);
            startup_restore = false;
        }
        redraw = true;
        if (type == KEY_CODE_YES && key == KEY_RESIZE) {
            if (!layout(&ui))
                result = 1;
            continue;
        }
        if (type == KEY_CODE_YES && key == KEY_PASTE_START) {
            ui.paste = true;
            text_paste_begin(&ui.paste_data);
            ui.dragging = false;
            continue;
        }
        if (type == KEY_CODE_YES && key == KEY_PASTE_END) {
            ui.paste = false;
            if (ui.help.open) {
                help_paste(&ui.help, &ui.paste_data);
                continue;
            }
            if (!ui.help.open && ui.focus < FIELD_COUNT && !auth_busy(client) &&
                !auth_has_session(client) && !(ui.profile_active && ui.focus == 0)) {
                text_buffer *buffer = &ui.values[ui.focus];
                size_t lo = buffer->cursor, hi = lo;
                text_selection(buffer, &lo, &hi);
                if (buffer->length - (hi - lo) + ui.paste_data.text.length >
                    field_limit(&ui, ui.focus))
                    ui.paste_data.truncated = true;
                if (ui.focus <= 1)
                    ui.reset_confirmed = false;
                if (!text_paste_commit(&ui.paste_data, buffer))
                    snprintf(ui.validation_message, sizeof(ui.validation_message),
                             _("Colagem excede o limite do campo; texto preservado."));
                else
                    ui.validation_message[0] = 0;
            } else
                text_paste_cancel(&ui.paste_data);
            continue;
        }
        /* Acessibilidade → Confirmar ações que encerram: the quit key again
         * confirms, any other key only cancels. */
        bool quit_confirmed = false;
        if (quit_pending && !ui.paste && text_key_event(type, key)) {
            quit_pending = false;
            ui.validation_message[0] = 0;
            quit_confirmed = shortcut_is(type, key, KEYMAP_QUIT) || (type == OK && key == 3);
            if (!quit_confirmed)
                continue;
        }
        if (!ui.paste && shortcut_is(type, key, KEYMAP_QUIT)) {
            if (!quit_confirmed && accessibility_get().confirm_exit) {
                quit_pending = true;
                snprintf(ui.validation_message, sizeof(ui.validation_message), "%s",
                         K_("{k1:app.quit} de novo sai"));
                continue;
            }
            break;
        }
        if (!ui.paste && help_key(&ui.help, type, key))
            continue;
        if (!ui.paste && ui.menu_open) {
            tab_menu_key(&ui, client, type, key);
            continue;
        }
        if (!ui.paste && ui.remove_open) {
            if (remove_key(&ui, type, key) && !remove_instance(&ui, &client, ui.remove_index))
                result = 1;
            continue;
        }
        if (!ui.paste &&
            (shortcut_is(type, key, KEYMAP_HELP) || shortcut_is(type, key, KEYMAP_HELP_ALL))) {
            help_open(&ui.help,
                      (auth_has_session(client) ? HELP_ACCOUNT : HELP_LOGIN) |
                          (ui.focus < FIELD_COUNT && !auth_has_session(client)
                               ? HELP_FIELDS | HELP_FIELD_CLEAR
                               : 0),
                      auth_has_session(client) ? _("Conta e sessão") : _("Login e cadastro"),
                      shortcut_is(type, key, KEYMAP_HELP_ALL));
            continue;
        }
        if (!ui.paste && type == KEY_CODE_YES && key == TEXT_COPY) {
            if (ui.focus < FIELD_COUNT && !auth_busy(client) && !auth_has_session(client))
                clipboard_copy(&ui.values[ui.focus]);
            continue;
        }
        bool choose_profile = type == KEY_CODE_YES && key == KEY_MOUSE;
        if (choose_profile && !click(&ui, client)) {
            if (!take_tab_request(&ui, &client))
                result = 1;
            continue;
        }
        bool chat_enter = (type == OK && (key == '\n' || key == '\r')) ||
                          (type == KEY_CODE_YES && key == KEY_ENTER);
        if (!ui.paste && auth_has_session(client) &&
            (ui.open_chat || shortcut_is(type, key, KEYMAP_ACCOUNT) ||
             (ui.focus == CHAT_FOCUS && chat_enter))) {
            int action = open_history(&ui, &client, &config);
            if (action < 0)
                result = 1;
            else if (action == 1)
                quit = true;
            continue;
        }
        if (!ui.paste &&
            (shortcut_is(type, key, KEYMAP_QUIT) ||
             (type == OK && key == 3 &&
              (ui.focus >= FIELD_COUNT || auth_has_session(client) || auth_busy(client))))) {
            if (!quit_confirmed && accessibility_get().confirm_exit) {
                quit_pending = true;
                snprintf(ui.validation_message, sizeof(ui.validation_message), "%s",
                         K_("{k1:app.quit} de novo sai"));
                continue;
            }
            break;
        }
        if (!ui.paste && ((shortcut_is(type, key, KEYMAP_REGISTER) && !auth_has_session(client)) ||
                          (shortcut_is(type, key, KEYMAP_REFRESH) && auth_has_session(client)))) {
            extra_action(&ui, client);
            continue;
        }
        bool enter = !ui.paste && ((type == OK && (key == '\n' || key == '\r')) ||
                                   (type == KEY_CODE_YES && key == KEY_ENTER));
        if (choose_profile || (!ui.paste && shortcut_is(type, key, KEYMAP_PROFILES)) ||
            (ui.form && ui.focus == THEME_PROFILE_FOCUS && enter)) {
            int selected = manage_profiles(&ui, &client, &config, allow_local_http, true);
            if (selected < 0)
                result = 1;
            else if (selected == 2)
                quit = true;
            continue;
        }
        if (!ui.form)
            continue;
        if (type == OK && !ui.paste && key == 27) {
            if (auth_busy(client)) {
                auth_cancel(client);
                clear_passwords(&ui);
            } else if (!auth_has_session(client) && !instances_contains(connections, client) &&
                       ui.previous_instance < connections->count &&
                       auth_has_session(connections->items[ui.previous_instance].auth)) {
                auth_client *previous = connections->items[ui.previous_instance].auth;
                leave_form(client);
                client = previous;
                size_t index = instances_index(connections, client);
                if (!instance_form(&ui, client, connections->items[index].url)) {
                    result = 1;
                    break;
                }
                ui.open_chat = true;
            }
            continue;
        }
        if (!ui.paste && type == OK && key == '\t') {
            focus(&ui, client, 1);
            continue;
        }
        if (!ui.paste && type == KEY_CODE_YES && key == KEY_BTAB) {
            focus(&ui, client, -1);
            continue;
        }
        if (!ui.paste && type == KEY_CODE_YES && (key == KEY_DOWN || key == KEY_UP)) {
            focus_vertical(&ui, client, key == KEY_DOWN ? 1 : -1);
            continue;
        }
        if (!ui.paste && type == KEY_CODE_YES && ui.focus == TABS_FOCUS && key == KEY_DC) {
            confirm_remove(&ui, client, tab_cursor(&ui, client));
            continue;
        }
        if (!ui.paste && ui.focus == TABS_FOCUS &&
            (shortcut_is(type, key, KEYMAP_ITEM_MENU) || shortcut_is(type, key, KEYMAP_MENU))) {
            open_tab_menu(&ui, client, tab_cursor(&ui, client));
            continue;
        }
        if (!ui.paste && type == KEY_CODE_YES && ui.focus == TABS_FOCUS &&
            (key == KEY_LEFT || key == KEY_RIGHT)) {
            size_t cursor = tab_cursor(&ui, client), total = tab_total(client);
            if (key == KEY_LEFT && cursor)
                --cursor;
            else if (key == KEY_RIGHT && cursor + 1 < total)
                ++cursor;
            ui.tab_cursor = cursor;
            continue;
        }
        if (!ui.paste && type == KEY_CODE_YES && ui.focus >= FIELD_COUNT &&
            (key == KEY_LEFT || key == KEY_RIGHT)) {
            focus_horizontal(&ui, client, key == KEY_RIGHT ? 1 : -1);
            continue;
        }
        if (enter && ui.focus == TABS_FOCUS) {
            size_t cursor = tab_cursor(&ui, client);
            if (cursor == tab_current(client)) {
                retry_saved(&ui, client);
                focus_vertical(&ui, client, 1);
            } else if (!switch_tab(&ui, &client, cursor))
                result = 1;
            continue;
        }
        if (enter) {
            if (ui.focus == EXTRA_FOCUS)
                extra_action(&ui, client);
            else if (ui.focus == RESET_FOCUS)
                reset_action(&ui, client);
            else
                submit(&ui, client);
            continue;
        }
        if (auth_busy(client) || auth_has_session(client) || ui.focus >= FIELD_COUNT ||
            (ui.profile_active && ui.focus == 0))
            continue;
        edit_field(&ui, type, key);
    }
    help_destroy(&ui.help);
    destroy_layout(&ui);
    erase_text((char *)ui.saved, sizeof(ui.saved));
    erase_text((char *)ui.values, sizeof(ui.values));
    erase_text(ui.reset_user, sizeof(ui.reset_user));
    text_paste_cancel(&ui.paste_data);
    clipboard_shutdown();
    update_shutdown();
    text_input_terminal_active(false);
    fputs("\033[?2004l", stdout);
    fflush(stdout);
    mousemask(0, NULL);
    ui_mouse_drag_tracking(false);
    theme_restore(&theme);
    terminal_title_end();
    endwin();
    ui_mouse_shutdown();
    terminal_recovery_end();
    terminal_interrupt_end();
    if (!instances_contains(connections, client)) {
        session_store_unwatch(connections->sessions, client);
        auth_destroy(client);
    }
    media_service_stop();
    sound_shutdown();
    instances_destroy(connections);
    connections = NULL;
    profiles_destroy(config);
    if (result)
        fputs(_("Não foi possível criar a tela de login.\n"), stderr);
    /* Every worker that could borrow an expanded text has stopped. */
    keymap_shutdown();
    return result;
}

int login_run(void)
{
    return login_run_profiles(false, false);
}
