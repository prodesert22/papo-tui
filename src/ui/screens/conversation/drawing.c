#include "app/test_sync.h"
#include "app/update.h"
#include "model/text/translation.h"
#include "ui/components/tabs.h"
#include "ui/media/hyperlinks.h"
#include "ui/screens/conversation/private.h"

static bool graphical_badge(void)
{
    graphics_protocol protocol = graphics_terminal_get().protocol;
    return protocol != GRAPHICS_TEXT && protocol != GRAPHICS_CHAFA;
}
/* The unread dot: a spot one cell wide, between • and ● in size, or its
 * small red circle in graphics terminals. */
#define NOTIFICATION_DOT theme_unread_dot()
void conversation_notification_dot(view *ui, WINDOW *window, int row, int column, int pair)
{
    attr_t previous = getattrs(window);
    wattrset(window, (theme_colors() ? COLOR_PAIR(pair) : 0) | A_BOLD);
    mvwaddstr(window, row, column, NOTIFICATION_DOT);
    if (graphical_badge())
        icons_notification(ui->icons, window, row, column, 1, 0, pair);
    wattrset(window, previous);
}
static int notification_badge(view *ui, WINDOW *window, int row, int column, size_t count, int pair)
{
    char label[32];
    if (!count)
        snprintf(label, sizeof(label), "%s", NOTIFICATION_DOT);
    else if (count <= 10) {
        int bytes = g_unichar_to_utf8((gunichar)(0x2775 + count), label);
        label[bytes] = 0;
    } else
        snprintf(label, sizeof(label), "(%zu)", count);
    attr_t previous = window ? getattrs(window) : 0;
    if (window)
        wattrset(window, (theme_colors() ? COLOR_PAIR(pair) : 0) | A_BOLD);
    int width = text_label(window, row, column, 24, label);
    if (graphical_badge()) {
        int columns = count ? MAX(2, width) : width; /* The dot stays one cell. */
        if (window) {
            if (columns > width)
                mvwaddch(window, row, column + width, ' ');
            icons_notification(ui->icons, window, row, column, columns, count, pair);
        }
        width = columns;
    }
    if (window)
        wattrset(window, previous);
    return width;
}
static int server_badge(view *ui, WINDOW *window, int row, int column, size_t count, int pair)
{
    graphics_protocol protocol = graphics_terminal_get().protocol;
    if (protocol != GRAPHICS_TEXT && protocol != GRAPHICS_CHAFA)
        return notification_badge(ui, window, row, column, count, pair);
    char label[32];
    snprintf(label, sizeof(label), "%zu", count);
    attr_t previous = window ? getattrs(window) : 0;
    if (window)
        wattrset(window, (theme_colors() ? COLOR_PAIR(pair) : 0) | A_BOLD);
    int width = text_label(window, row, column, 24, label);
    if (window)
        wattrset(window, previous);
    return width;
}

void conversation_list_button(view *ui, int button, int column, int width, const char *label)
{
    button_state state = ui->focus == LIST_BUTTONS && ui->list_button == button ? BUTTON_FOCUSED
                         : ui->list_dms == (button != 0)                        ? BUTTON_SELECTED
                                                                                : BUTTON_NORMAL;
    button_draw(ui->list, 0, column, width, label, state, BUTTON_PANEL);
    if (conversation_list_notified(ui, button != 0))
        conversation_notification_dot(ui, ui->list, 0, column + width - 1,
                                      state == BUTTON_FOCUSED    ? THEME_NOTIFICATION_BUTTON_FOCUS
                                      : state == BUTTON_SELECTED ? THEME_NOTIFICATION_SELECTED
                                                                 : THEME_NOTIFICATION);
}

/* Canais or DMs as a tab, where the terminal has the colors for it: a fill
 * with a space on each side of the label and, when one of its conversations
 * has news, the unread dot before the closing space. Returns the cells of the
 * fill. Elsewhere conversation_list_button keeps the [label] markers. */
static int list_tab(view *ui, int button, int column, const char *label)
{
    bool cursor = ui->focus == LIST_BUTTONS && ui->list_button == button;
    bool selected = ui->list_dms == (button != 0);
    bool focused = ui->focus == CHANNEL_LIST || ui->focus == LIST_BUTTONS;
    bool notified = conversation_list_notified(ui, button != 0);
    int name = text_label(NULL, 0, 0, 24, label), width = name + 2 + (notified ? 2 : 0);
    int pair = tab_pair(selected ? TAB_SELECTED : TAB_IDLE, cursor, focused);
    attr_t previous = getattrs(ui->list);
    wattrset(ui->list, COLOR_PAIR(pair) |
                           theme_text_attributes(selected || cursor ? A_BOLD : A_NORMAL, pair));
    for (int cell = 0; cell < width; ++cell)
        mvwaddch(ui->list, 0, column + cell, ' ');
    text_label(ui->list, 0, column + 1, name, label);
    if (notified)
        conversation_notification_dot(ui, ui->list, 0, column + name + 2,
                                      cursor     ? THEME_NOTIFICATION_BUTTON_FOCUS
                                      : selected ? THEME_NOTIFICATION_SELECTED
                                      : focused  ? THEME_NOTIFICATION_FOCUS
                                                 : THEME_NOTIFICATION);
    wattrset(ui->list, previous);
    return width;
}

int conversation_tab_width(view *ui, size_t index, int available)
{
    const char *name = ui->connections->items[index].label;
    /* A block is a space, the name, a space and a gap; the marked tab also has
     * its [ ] or > < inside the name's cells. */
    int width = (tab_blocks() ? tab_name_width(name) + 3 : text_label(NULL, 0, 0, 128, name) + 4) +
                (instances_offline(ui->connections, index) ? 10 : 0);
    inbox *box = history_inbox(ui->connections->items[index].model);
    size_t mentions = inbox_unread_mentions(box, NULL);
    if (history_instance_unread(ui->connections->items[index].model))
        width += 1 + server_badge(ui, NULL, 0, 0, mentions, 0);
    return width > available ? available : width;
}

/* "Foco: area": in the footer on wide screens, above the panels on narrow ones. */
static const char *focus_name(view *ui, int focus)
{
    const char *areas[] = {_("Servidores"),
                           _("Canais"),
                           _("Histórico"),
                           _("Mensagem"),
                           _("Emojis"),
                           _("Canais/DMs"),
                           _("Configurações"),
                           _("Anexos"),
                           _("Anexar"),
                           _("Membros"),
                           _("Membros"),
                           _("Buscar"),
                           _("Fixadas"),
                           _("Áudio"),
                           _("Microfone"),
                           _("Sair da chamada"),
                           _("Pressionar para falar"),
                           _("Chamada"),
                           _("Controles da chamada"),
                           _("Chat/Chamada")};
    if (focus < 0 || focus >= (int)(sizeof(areas) / sizeof(areas[0])))
        return "";
    return focus == CHANNEL_LIST ? ui->list_dms ? _("DMs") : _("Canais") : areas[focus];
}
static void conversation_focus_label(view *ui, char *label, size_t size)
{
    snprintf(label, size, _("Foco: %s"), ui->navigating ? _("Seleção") : focus_name(ui, ui->focus));
}
/* Footer hint items are a key and its action, apart like "↑/↓ move  ●  Tab";
 * the Linux console's fonts lack ●, so they are apart by • there. */
#define HINT_SEPARATOR (theme_text_symbols() ? "  •  " : "  ●  ")
/* Where each Alt+arrow leads from the focused component, one item per arrow,
 * such as "Alt + 🡱 Servidores  ●  Alt + 🡳 Áudio". Very heavy wide-headed arrows stay
 * legible at text size, where plain arrows are small. Empty when nothing is
 * reachable. */
static void alt_hint(view *ui, char *hint, size_t size)
{
    static const struct {
        int dx, dy;
        const char *arrow;
    } arrows[] = {{0, -1, "🡱"}, {0, 1, "🡳"}, {-1, 0, "🡰"}, {1, 0, "🡲"}};
    size_t used = 0;
    hint[0] = 0;
    if (ui->navigating)
        return;
    /* The Linux console keeps Alt+← and Alt+→ to switch virtual consoles:
     * the focus moves with Tab and Shift+Tab there. */
    if (theme_linux_console()) {
        g_strlcpy(hint, _("Tab / Shift+Tab: mudar foco"), size);
        return;
    }
    /* Over the conversation, the arrows belong to the window on top: the
     * settings windows change tabs and areas, the others take none. */
    if (conversation_panel_open(ui)) {
        snprintf(hint, size, _("Alt + %s %s abas%sAlt + %s %s áreas"), "🡰", "🡲", HINT_SEPARATOR,
                 "🡱", "🡳");
        return;
    }
    if (conversation_overlay_open(ui) || r8_modal_is_open(ui->r8) || ui->duplicate_modal ||
        ui->context_open || ui->reactors_open || ui->remove_confirm ||
        file_picker_open(ui->files) || emoji_picker_open(ui->emojis) ||
        media_view_modal(ui->media) || conversation_members_modal(ui))
        return;
    for (size_t i = 0; i < sizeof(arrows) / sizeof(arrows[0]); ++i) {
        int target = conversation_focus_target(ui, arrows[i].dx, arrows[i].dy);
        if (target < 0 || used >= size)
            continue;
        int n = snprintf(hint + used, size - used, "%sAlt + %s %s", used ? HINT_SEPARATOR : "",
                         arrows[i].arrow, focus_name(ui, target));
        used = n < 0 || (size_t)n >= size - used ? size : used + (size_t)n;
    }
    if (used >= size)
        hint[0] = 0;
}

void conversation_draw_tabs(view *ui)
{
    bool focused = ui->focus == SERVER_TABS;
    int width = getmaxx(ui->tabs), button_width = 13;
    ui->add_hit = (click_range){width - button_width, button_width};
    int available = ui->add_hit.x - 1;
    wbkgd(ui->tabs, COLOR_PAIR(focused ? THEME_FOCUS_AREA : THEME_PANEL));
    werase(ui->tabs);
    memset(ui->tab_hits, 0, sizeof(ui->tab_hits));
    ui->back_hit = ui->next_hit = (click_range){0};
    size_t cursor = ui->tab_cursor < ui->connections->count ? ui->tab_cursor : ui->active_tab;
    if (cursor < ui->first_tab)
        ui->first_tab = cursor;
    for (;;) {
        int needed = ui->first_tab ? 2 : 0;
        for (size_t i = ui->first_tab; i <= cursor; ++i)
            needed += conversation_tab_width(ui, i, available - 4);
        if (needed <= available - 2 || ui->first_tab == cursor)
            break;
        ++ui->first_tab;
    }
    int x = ui->first_tab ? 2 : 0;
    if (ui->first_tab) {
        wattrset(ui->tabs, COLOR_PAIR(THEME_PANEL_ACCENT));
        text_label(ui->tabs, 0, 0, 1, "‹");
        ui->back_hit = (click_range){0, 1};
    }
    for (size_t i = ui->first_tab; i < ui->connections->count; ++i) {
        int size = conversation_tab_width(ui, i, available - 4);
        if (x + size > available - 2) {
            wattrset(ui->tabs, COLOR_PAIR(THEME_PANEL_ACCENT));
            text_label(ui->tabs, 0, available - 1, 1, "›");
            ui->next_hit = (click_range){available - 1, 1};
            break;
        }
        bool selected = i == ui->active_tab, active = focused && i == ui->tab_cursor;
        bool blocks = tab_blocks();
        int pair = blocks     ? tab_pair(selected ? TAB_SELECTED : TAB_IDLE, active, focused)
                   : active   ? THEME_PROFILE_BUTTON_FOCUS
                   : selected ? THEME_PANEL_ACTIVE
                              : THEME_PANEL_MUTED;
        wattrset(ui->tabs, COLOR_PAIR(pair) |
                               theme_text_attributes(selected || active ? A_BOLD : A_NORMAL, pair));
        char label[192];
        inbox *box = history_inbox(ui->connections->items[i].model);
        size_t mentions = inbox_unread_mentions(box, NULL);
        bool notified = history_instance_unread(ui->connections->items[i].model);
        int badge_width = notified ? server_badge(ui, NULL, 0, 0, mentions, 0) : 0;
        const char *suffix = instances_offline(ui->connections, i) ? " (offline)" : "";
        int badge_pair = active              ? THEME_NOTIFICATION_BUTTON_FOCUS
                         : selected          ? THEME_NOTIFICATION_SELECTED
                         : blocks && focused ? THEME_NOTIFICATION_FOCUS
                                             : THEME_NOTIFICATION;
        int used;
        if (blocks) {
            /* Fill, space, name (fading when cut), the "(offline)" mark, the
             * badge, space; the cell after the fill separates it from the next tab. */
            for (int cell = 0; cell < size - 1; ++cell)
                mvwaddch(ui->tabs, 0, x + cell, ' ');
            int suffix_width = (int)strlen(suffix);
            int room = size - 3 - suffix_width - badge_width - (notified ? 1 : 0);
            used = 1 + tab_name_draw(ui->tabs, 0, x + 1, room > 0 ? room : 0,
                                     ui->connections->items[i].label, pair);
            used += text_label(ui->tabs, 0, x + used, suffix_width, suffix);
            if (notified) {
                mvwaddch(ui->tabs, 0, x + used++, ' ');
                server_badge(ui, ui->tabs, 0, x + used, mentions, badge_pair);
            }
            ui->tab_hits[i] = (click_range){x, size};
            x += size;
            continue;
        }
        snprintf(label, sizeof(label), "%c%s%s",
                 selected ? '['
                 : active ? '>'
                          : ' ',
                 ui->connections->items[i].label, suffix);
        used = text_label(ui->tabs, 0, x, size - 3 - badge_width - (notified ? 1 : 0), label);
        if (notified) {
            mvwaddch(ui->tabs, 0, x + used++, ' ');
            used += server_badge(ui, ui->tabs, 0, x + used, mentions, badge_pair);
        }
        mvwaddch(ui->tabs, 0, x + used, selected ? ']' : active ? '<' : ' ');
        ui->tab_hits[i] = (click_range){x, size};
        x += size;
    }
    bool adding = focused && ui->tab_cursor == ui->connections->count;
    if (tab_blocks()) {
        /* A tab of its own at the end of the strip, bold like the tab it opens. */
        int pair = tab_pair(TAB_ADD, adding, focused);
        wattrset(ui->tabs, COLOR_PAIR(pair) | theme_text_attributes(A_BOLD, pair));
        for (int cell = 0; cell < ui->add_hit.width; ++cell)
            mvwaddch(ui->tabs, 0, ui->add_hit.x + cell, ' ');
        text_label(ui->tabs, 0, ui->add_hit.x + 1, ui->add_hit.width - 2, _("+ Adicionar"));
    } else
        button_draw(ui->tabs, 0, ui->add_hit.x, ui->add_hit.width,
                    adding ? _(">+ Adicionar<") : _("[+ Adicionar]"),
                    adding ? BUTTON_FOCUSED : BUTTON_NORMAL, BUTTON_PANEL);
    ui->channels_hit = ui->conversation_hit = (click_range){0};
    if (TABS_ROWS < 2)
        return;
    /* Narrow screens show one panel at a time; this row switches between them
     * and keeps the focus label, since their footer is too short for both. */
    char summary[160];
    conversation_focus_label(ui, summary, sizeof(summary));
    wattrset(ui->tabs, COLOR_PAIR(focused ? THEME_FOCUS_MUTED : THEME_PANEL_MUTED));
    text_label(ui->tabs, 1, 0,
               width - 2 - text_label(NULL, 0, 0, 24, _("[Canais]")) -
                   text_label(NULL, 0, 0, 24, _("[Conversa]")),
               summary);
    const char *channels = _("[Canais]"), *conversation = _("[Conversa]");
    int channels_width = text_label(NULL, 0, 0, 24, channels),
        conversation_width = text_label(NULL, 0, 0, 24, conversation);
    ui->conversation_hit = (click_range){width - conversation_width, conversation_width};
    ui->channels_hit = (click_range){ui->conversation_hit.x - 1 - channels_width, channels_width};
    wattrset(ui->tabs, COLOR_PAIR(ui->show_channels ? THEME_PANEL_ACCENT : THEME_PANEL_MUTED));
    text_label(ui->tabs, 1, ui->channels_hit.x, channels_width, channels);
    wattrset(ui->tabs, COLOR_PAIR(ui->show_channels ? THEME_PANEL_MUTED : THEME_PANEL_ACCENT));
    text_label(ui->tabs, 1, ui->conversation_hit.x, conversation_width, conversation);
}

static void draw_centered(WINDOW *window, int y, const char *text)
{
    int width = getmaxx(window) - 4;
    int used = text_label(window, y, 2, width, text);
    mvwhline(window, y, 2, ' ', width);
    text_label(window, y, 2 + MAX(0, (width - used) / 2), width, text);
}
/* Replaces the history while the server cannot be reached; the session and
 * the loaded conversation are kept for when it answers again. */
static void draw_offline(view *ui, auth_client *auth)
{
    size_t index = instances_index(ui->connections, auth);
    const char *name = index == SIZE_MAX ? "" : ui->connections->items[index].name;
    char line[256];
    snprintf(line, sizeof(line), _("%s não está respondendo."), *name ? name : _("O servidor"));
    int y = ui->history_top + MAX(0, ui->visible / 2 - 2);
    attr_t muted = COLOR_PAIR(ui->focus == HISTORY_PANEL ? THEME_HISTORY_MUTED : THEME_PANEL_MUTED);
    wattrset(ui->body, COLOR_PAIR(THEME_PANEL_ACCENT) | A_BOLD);
    draw_centered(ui->body, y, _("Servidor offline"));
    wattrset(ui->body, muted);
    if (ui->visible > 2)
        draw_centered(ui->body, y + 2, line);
    if (ui->visible > 3)
        draw_centered(ui->body, y + 3, _("Reconectando automaticamente…"));
    if (ui->visible > 5)
        draw_centered(ui->body, y + 5, K_("{k1:conversation.reconnect}: reconectar agora"));
}
bool conversation_collect_notices(view *ui, auth_client *auth)
{
    voice_client *call = voice_active();
    const char *connection = NULL;
    if (!auth_has_session(auth))
        connection = auth_ws_epoch(auth) && auth_ws_state(auth) != WS_OPEN
                         ? _("Desconectado · Revalidando sessão…")
                         : _("Revalidando sessão…");
    else if (auth_server_unreachable(auth))
        connection = K_("Servidor offline · {k1:conversation.reconnect}: reconectar");
    else if (auth_ws_reconnecting(auth))
        connection = auth_ws_epoch(auth)
                         ? K_("Desconectado · {k1:conversation.reconnect}: reconectar")
                         : _("Conectando tempo real…");
    else
        switch (auth_ws_state(auth)) {
        case WS_OPEN:
            connection = _("Tempo real conectado");
            break;
        case WS_QUEUED:
        case WS_CONNECTING:
            connection = _("Conectando tempo real…");
            break;
        case WS_ERROR:
        case WS_CLOSED:
            connection = K_("Desconectado · {k1:conversation.reconnect}: reconectar");
            break;
        case WS_CLOSING:
            connection = _("Desconectado");
            break;
        default:
            break;
        }
    const char *compact_connection =
        auth_ws_state(auth) == WS_OPEN && auth_has_session(auth) && !auth_ws_reconnecting(auth)
            ? _("Conectado")
            : connection;
    bool changed =
        status_bar_set_compact(&ui->status, STATUS_CONNECTION, connection, compact_connection);
    ui->status.connection_critical = auth_ws_epoch(auth) && auth_ws_state(auth) != WS_OPEN;
    if (ui->status.connection_critical)
        changed |= status_bar_set_compact(&ui->status, STATUS_CONNECTION, connection,
                                          auth_server_unreachable(auth) ? _("Servidor offline")
                                                                        : _("Desconectado"));
    inbox *box = history_inbox(ui->model);
    char notifications[192] = "";
    if (inbox_unread(box))
        snprintf(notifications, sizeof(notifications), "%zu %s%s", inbox_unread(box),
                 inbox_unread(box) == 1 ? _("notificação") : _("notificações"),
                 inbox_has_more(box) ? "+" : "");
    changed |= status_bar_set(
        &ui->status, STATUS_NOTIFICATIONS,
        *inbox_notice(box) && !auth_server_unreachable(auth) ? inbox_notice(box) : notifications);
    changed |= status_bar_set_compact(&ui->status, STATUS_DESKTOP,
                                      ui->connections->config &&
                                              ui->connections->config->desktop_notifications
                                          ? desktop_notice(ui->connections->desktop)
                                          : "",
                                      _("Desktop indisponível"));
    char voice_status[1024];
    snprintf(voice_status, sizeof(voice_status), "%s", voice_notice(history_voice(ui->model)));
    /* Sharing your screen shows for as long as it lasts, also when short. */
    bool sharing = call && (voice_share_status(call) == VOICE_SHARE_STARTING ||
                            voice_share_status(call) == VOICE_SHARE_LIVE);
    if (call) {
        char suffix[256];
        snprintf(suffix, sizeof(suffix), "%s%s", sharing ? _(" · compartilhando a tela") : "",
                 voice_testing()       ? _(" · teste local")
                 : voice_ptt_pressed() ? _(" · transmitindo")
                                       : "");
        snprintf(voice_status, sizeof(voice_status), _("%s · %s · microfone %s · áudio %s%s"),
                 voice_get_state(call) == VOICE_CONNECTED ? _("Chamada conectada")
                                                          : _("Conectando/saindo da chamada"),
                 voice_instance(call), voice_microphone_enabled() ? "ativado" : "desativado",
                 voice_output_enabled() ? "ativado" : "desativado", suffix);
    }
    changed |= status_bar_set_compact(&ui->status, STATUS_VOICE, voice_status,
                                      sharing ? _("Compartilhando a tela")
                                      : call  ? _("Chamada de voz")
                                              : _("Falha de voz"));
    /* Shown until a password change clears the server's reuse flag. */
    changed |= status_bar_set_compact(
        &ui->status, STATUS_SECURITY,
        auth_connection_violation(auth)
            ? K_("O servidor detectou o reuso de uma sessão desta conta e encerrou as outras. "
                 "Se não foi você, troque a senha em {k1:conversation.settings} → Conta.")
            : "",
        _("Sessão reutilizada · troque a senha"));
    /* Shown until Atualizações, which has the details, is opened in this run. */
    char update_text[128] = "";
    if (update_notice())
        snprintf(update_text, sizeof(update_text),
                 K_("Versão %s disponível · {k1:conversation.settings} → Atualizações"),
                 update_latest());
    changed |= status_bar_set_compact(&ui->status, STATUS_UPDATE, update_text,
                                      _("Atualização disponível"));
    changed |= status_bar_set_compact(
        &ui->status, STATUS_SEND, *ui->editor_channel ? send_editor_feedback(ui->editor) : NULL,
        *ui->editor_channel ? send_editor_compact_notice(ui->editor) : NULL);
    /* Apply model notices in the order in which their contexts changed. */
    for (int n = 0; n < HISTORY_NOTICE_COUNT; ++n) {
        int next = -1;
        uint64_t earliest = UINT64_MAX;
        for (int kind = 0; kind < HISTORY_NOTICE_COUNT; ++kind) {
            uint64_t revision = 0;
            history_notice(ui->model, (history_notice_kind)kind, &revision);
            if (revision != ui->notice_revisions[kind] && revision < earliest) {
                next = kind;
                earliest = revision;
            }
        }
        if (next < 0)
            break;
        const char *message = history_notice(ui->model, (history_notice_kind)next, NULL);
        /* Requests fail while the server is offline; its screen says so
         * instead of each permission or loading failure. */
        if (auth_server_unreachable(auth) && next != HISTORY_NOTICE_EVENT) {
            ui->notice_revisions[next] = earliest;
            continue;
        }
        if (next == HISTORY_NOTICE_EVENT) {
            bool replaced = status_bar_set_compact(&ui->status, STATUS_EVENT, message,
                                                   history_event_compact(ui->model));
            changed |= replaced || status_bar_touch(&ui->status, STATUS_EVENT);
        } else
            changed |= status_bar_set(
                &ui->status, next == HISTORY_NOTICE_MUTATION ? STATUS_MUTATION : STATUS_HISTORY,
                message);
        ui->notice_revisions[next] = earliest;
    }
    if (auth_server_unreachable(auth)) {
        changed |= status_bar_set(&ui->status, STATUS_HISTORY, "");
        changed |= status_bar_set(&ui->status, STATUS_MUTATION, "");
    }
    int paging = history_paging_direction(ui->model);
    if (paging && paging == ui->waiting_page && !ui->at_end && ui->body) {
        uint64_t now = 0;
        net_now_ms(&now);
        char loading[128];
        snprintf(loading, sizeof(loading), _("%s Carregando próximas mensagens"),
                 theme_spinner_frame(now / 100));
        changed |= status_bar_set(&ui->status, STATUS_HISTORY, loading);
        ui->paging_notice = true;
    } else if (ui->paging_notice) {
        changed |= status_bar_set(&ui->status, STATUS_HISTORY,
                                  history_notice(ui->model, HISTORY_NOTICE_READ, NULL));
        ui->paging_notice = false;
    }
    changed |= status_bar_set(&ui->status, STATUS_EDITOR, ui->feedback);
    bool replaced_copy = status_bar_set(&ui->status, STATUS_CLIPBOARD, clipboard_notice());
    changed |= replaced_copy;
    if (ui->copy_revision != clipboard_revision()) {
        if (!replaced_copy)
            changed |= status_bar_touch(&ui->status, STATUS_CLIPBOARD);
        ui->copy_revision = clipboard_revision();
    }
    char unread[128] = "";
    if (ui->unseen)
        snprintf(unread, sizeof(unread), _("%llu novas mensagens"), (unsigned long long)ui->unseen);
    changed |= status_bar_set(&ui->status, STATUS_UNREAD, unread);
    return changed;
}

void conversation_draw_footer(view *ui)
{
    wbkgd(ui->footer, COLOR_PAIR(THEME_PANEL));
    werase(ui->footer);
    wattrset(ui->footer, COLOR_PAIR(THEME_BORDER));
    mvwhline(ui->footer, 0, 0, ACS_HLINE, getmaxx(ui->footer));
    media_view_draw_audio(ui->media, ui->footer, 0);
    /* On wide screens the focus label leads the hint; narrow screens show it
     * beside the [Canais]/[Conversa] switch instead. */
    char focus[160] = "", arrows[256], with_arrows[480], hint[200];
    if (TABS_ROWS < 2)
        conversation_focus_label(ui, focus, sizeof(focus));
    alt_hint(ui, arrows, sizeof(arrows));
    snprintf(with_arrows, sizeof(with_arrows), "%s%s%s%s%s", focus, *focus ? HINT_SEPARATOR : "",
             arrows, HINT_SEPARATOR, UI_HELP_HINT);
    snprintf(hint, sizeof(hint), "%s%s%s", focus, *focus ? HINT_SEPARATOR : "", UI_HELP_HINT);
    /* Notices keep their full text before the arrows appear; the focus label
     * then yields to notices as before when the line is too short. */
    status_bar_draw_optional(&ui->status, ui->footer, 1, *arrows ? with_arrows : "", hint,
                             UI_HELP_HINT, UI_HELP_HINT);
}

void conversation_draw_confirmation(view *ui)
{
    if (!ui->duplicate_modal)
        return;
    if (!ui->confirm) {
        int width = COLS > 60 ? 56 : COLS - 4;
        ui->confirm = newwin(9, width, (LINES - 9) / 2, (COLS - width) / 2);
        if (!ui->confirm) {
            ui->duplicate_modal = false;
            ui->feedback = _("Não foi possível abrir a confirmação.");
            return;
        }
    }
    WINDOW *modal = ui->confirm;
    int width = getmaxx(modal);
    wbkgd(modal, COLOR_PAIR(THEME_PANEL));
    werase(modal);
    wattrset(modal, COLOR_PAIR(THEME_BORDER));
    box(modal, 0, 0);
    wattrset(modal, COLOR_PAIR(THEME_PANEL_ACCENT) | A_BOLD);
    bool removing = ui->remove_server && ui->remove_index < ui->connections->count;
    text_label(modal, 1, 2, width - 4, removing ? _("Remover servidor?") : _("Reenviar mensagem?"));
    wattrset(modal, COLOR_PAIR(THEME_PANEL));
    if (removing) {
        text_label(modal, 3, 2, width - 4, ui->connections->items[ui->remove_index].name);
        text_label(modal, 4, 2, width - 4, _("Tira a aba e apaga a sessão salva"));
        text_label(modal, 5, 2, width - 4, _("neste computador."));
    } else {
        text_label(modal, 3, 2, width - 4, _("O servidor pode já ter criado"));
        text_label(modal, 4, 2, width - 4, _("esta mensagem. Reenviar pode"));
        text_label(modal, 5, 2, width - 4, _("criar uma duplicata."));
    }
    button_draw(modal, 7, 2, 12, _("[Cancelar]"), ui->reenviar ? BUTTON_NORMAL : BUTTON_FOCUSED,
                BUTTON_PANEL);
    button_draw(modal, 7, width - 14, 12, removing ? _("[Remover]") : _("[Reenviar]"),
                ui->reenviar ? BUTTON_FOCUSED : BUTTON_NORMAL, BUTTON_PANEL);
    wnoutrefresh(modal);
}

/* The toolbar uses the editor padding for its background, collapsing to a
 * single row on short terminals. Hit ranges include the entire filled button. */
static void composer_button(view *ui, int focus, const char *label, click_range *hit,
                            const char *icon_scope)
{
    int row = conversation_input_top(ui), width = 6;
    int left = getmaxx(ui->body) - (focus == ATTACH_BUTTON ? 15 : 8);
    *hit = (click_range){left, width};
    attr_t previous = getattrs(ui->body);
    attr_t attributes = COLOR_PAIR(ui->focus == focus ? THEME_PROFILE_BUTTON_FOCUS
                                                      : THEME_PROFILE_BUTTON_SELECTED) |
                        A_BOLD;
    if (!theme_colors() && ui->focus == focus)
        attributes |= A_REVERSE;
    wattrset(ui->body, attributes);
    for (int y = row - ui->editor_padding; y <= row + ui->editor_padding; ++y)
        mvwhline(ui->body, y, left, ' ', width);
    text_buffer icon;
    text_decode(&icon, label);
    if (icon_scope) {
        text_icons(&icon, icons_resolve, icons_paint, ui->icons);
        icons_scope(ui->icons, icon_scope, 0);
    }
    /* One cell is the cursor's: a four-cell console label such as [:)] fits. */
    text_measure(&icon, width - 1, &ui->measured);
    int cells = ui->measured.cursor_column;
    text_draw(ui->body, &icon, &ui->measured, 0, 1, row, left + (width - cells) / 2);
    wattrset(ui->body, previous);
}

/* One row of text people wrote, in the window's current colors, with its emoji
 * as pictures where the terminal shows them, placed under scope; line breaks
 * show as spaces. Rows redrawn with the editor alone take an "editor:" scope,
 * whose pictures those frames replace. */
static void draw_pictured(view *ui, WINDOW *w, int y, int x, int width, const char *text,
                          const char *scope)
{
    text_buffer line;
    if (width < 1 || !text_decode(&line, text))
        return;
    for (size_t i = 0; i < line.length; ++i)
        if (line.data[i] == '\n')
            line.data[i] = ' ';
    text_icons(&line, icons_resolve, icons_paint, ui->icons);
    /* As text_label: no cell is kept for a cursor at the end of the row. */
    text_measure(&line, width + 1, &ui->measured);
    icons_scope(ui->icons, scope, 0);
    text_draw(w, &line, &ui->measured, 0, 1, y, x);
}
/* A channel's topic, drawn with the history, whose pictures it shares the layer of. */
static void draw_topic(view *ui, int y, int x, int width, const char *topic, const char *channel)
{
    char scope[64];
    snprintf(scope, sizeof(scope), "topic:%s", channel);
    draw_pictured(ui, ui->body, y, x, width, topic, scope);
}

static void draw_conversation(view *ui, auth_client *auth, draw_scope scope)
{
    json_t *channel = history_channel(ui->model, history_selected(ui->model));
    char conversation[2200];
    snprintf(conversation, sizeof(conversation), "%s%s",
             json_is_true(json_object_get(channel, "_dm")) ? _("DM com ") : "",
             conversation_str(channel, "name"));
    size_t mentions = 0;
    bool unread = false;
    for (size_t i = 0; i < ui->connections->count; ++i) {
        const instance_connection *connection = &ui->connections->items[i];
        if (connection->model && auth_has_session(connection->auth)) {
            mentions += inbox_unread_mentions(history_inbox(connection->model), NULL);
            /* The server tabs' red dot: news in conversations that are not muted. */
            unread = unread || history_instance_unread(connection->model);
        }
    }
    terminal_title_set(conversation, ui->connections->items[ui->active_tab].name, mentions, unread);
    if (ui->members_open || conversation_members_modal(ui))
        scope = DRAW_ALL;
    bool paint_history = scope == DRAW_ALL || scope == DRAW_CONVERSATION;
    bool paint_navigation = paint_history || scope == DRAW_NAVIGATION;
    bool simple = app_mode_get() != APP_MODE_NORMAL ||
                  graphics_terminal_get().protocol == GRAPHICS_TEXT ||
                  graphics_terminal_get().protocol == GRAPHICS_CHAFA;
    bool paint_media = paint_history || paint_navigation || scope == DRAW_MEDIA ||
                       scope == DRAW_EDITOR || emoji_picker_open(ui->emojis) ||
                       emoji_picker_suggesting(ui->emojis) || ui->reactors_open ||
                       mention_popup_open(ui->mentions) || r8_modal_is_open(ui->r8) ||
                       conversation_overlay_open(ui) || ui->server_settings.open;
    graphics_update_begin();
    /* Opening or closing a floating panel or the media viewer recomposes the screen.
     * Force one fresh pixel presentation so terminals that anchor images to
     * text cells keep the uncovered history imagery. */
    bool viewer = media_view_modal(ui->media);
    if (ui->settings_presented != ui->settings.open ||
        ui->server_settings_presented != ui->server_settings.open ||
        ui->viewer_presented != viewer) {
        ui->settings_presented = ui->settings.open;
        ui->server_settings_presented = ui->server_settings.open;
        ui->viewer_presented = viewer;
        graphics_frame_invalidate();
    }
    curs_set(0);
    if (paint_history) {
        hyperlinks_frame_begin();
        media_view_begin(ui->media);
        icons_begin(ui->icons);
        chat_assets_visible_begin(history_assets(ui->model));
    }
    if (!paint_history && paint_media) {
        media_view_frame(ui->media);
        icons_begin_overlay(ui->icons);
    }
    if (scope == DRAW_EDITOR)
        icons_begin_editor(ui->icons);
    if (paint_navigation)
        icons_begin_navigation(ui->icons);
    if (!ui->frame) {
        erase();
        text_label(stdscr, 0, 0, COLS, _("Amplie o terminal para 44×14."));
        refresh();
        graphics_frame_prepare();
        graphics_frame_flush();
        graphics_update_end();
        return;
    }
    if (scope == DRAW_ALL) {
        werase(ui->frame);
        wattrset(ui->frame, COLOR_PAIR(THEME_BORDER));
        /* The tabs cover the box's top rows; its top edge is drawn right below them. */
        box(ui->frame, 0, 0);
        mvwhline(ui->frame, CONTENT_Y - 1, 1, ACS_HLINE, COLS - 2);
        mvwaddch(ui->frame, CONTENT_Y - 1, 0, ACS_ULCORNER);
        mvwaddch(ui->frame, CONTENT_Y - 1, COLS - 1, ACS_URCORNER);
        mvwhline(ui->frame, LINES - 4, 1, ACS_HLINE, COLS - 2);
        if (COLS >= 80)
            mvwvline(ui->frame, CONTENT_Y, ui->side + 1, ACS_VLINE, LINES - CONTENT_Y - 3);
    }
    if (paint_navigation)
        conversation_draw_tabs(ui);
    conversation_draw_footer(ui);
    if (ui->list && paint_navigation) {
        bool focused = ui->focus == CHANNEL_LIST || ui->focus == LIST_BUTTONS;
        wbkgd(ui->list, COLOR_PAIR(focused ? THEME_FOCUS_AREA : THEME_PANEL));
        werase(ui->list);
        wattrset(ui->list, COLOR_PAIR(focused ? THEME_FOCUS_MUTED : THEME_PANEL_MUTED) | A_BOLD);
        if (tab_blocks()) {
            /* Tabs like the servers': the one in use is a block of fill, and a
             * cell separates the two. */
            ui->list_dms_x = 1 + list_tab(ui, 0, 1, _("Canais")) + 1;
            ui->list_buttons_end = ui->list_dms_x + list_tab(ui, 1, ui->list_dms_x, _("DMs"));
        } else {
            /* Each button leaves room for its notification dot after the label. */
            const char *channels = _("[Canais]"), *dms = _("[DMs]");
            int channels_width = text_label(NULL, 0, 0, 24, channels) + 1;
            int dms_width = text_label(NULL, 0, 0, 24, dms) + 3;
            ui->list_dms_x = 1 + channels_width + 1;
            ui->list_buttons_end = ui->list_dms_x + dms_width;
            conversation_list_button(ui, 0, 1, channels_width, channels);
            conversation_list_button(ui, 1, ui->list_dms_x, dms_width, dms);
        }
        int rows = conversation_list_rows(ui);
        if (rows < 1)
            rows = 1;
        size_t count = conversation_list_count(ui);
        if (!count)
            text_label(ui->list, 1, 1, ui->side - 2,
                       ui->list_dms ? _("Nenhuma DM disponível.") : _("Nenhum canal disponível."));
        conversation_list_normalize(ui);
        int selected_row = (int)conversation_list_visual_row(ui, ui->highlighted);
        if (selected_row < ui->first_channel)
            ui->first_channel = selected_row;
        if (selected_row >= ui->first_channel + rows)
            ui->first_channel = selected_row - rows + 1;
        if (auth_has_session(auth))
            for (int row = 0; row < rows; ++row) {
                const char *participant = NULL;
                size_t index = conversation_list_visual_hit(ui, (size_t)(ui->first_channel + row),
                                                            &participant);
                json_t *c = conversation_list_channel(ui, index);
                if (!c)
                    break;
                if (participant) {
                    const char *channel = conversation_str(c, "id");
                    voice_client *call = history_voice(ui->model);
                    bool speaking = voice_speaking(call, channel, participant);
                    int muted = voice_muted(call, channel, participant);
                    const char *microphone = NULL, *sharing = NULL;
                    int microphone_width = 0, sharing_width = 0;
                    if (muted >= 0 && ui->side >= 14) {
                        microphone = theme_text_symbols() ? (muted ? "[M x]" : "[Mic]")
                                     : simple             ? (muted ? "[●×]" : "[●]")
                                                          : (muted ? "[🎤×]" : "[🎤]");
                        microphone_width = text_label(NULL, 0, 0, 32, microphone);
                    }
                    /* The screen marker sits left of the microphone one and is the
                     * first to go when the rail is too narrow for both. */
                    if (voice_screen_sharing(call, channel, participant) == 1 &&
                        ui->side >= (microphone ? 20 : 14)) {
                        sharing = theme_text_symbols() || simple ? "[▶]" : "[💻]";
                        sharing_width = text_label(NULL, 0, 0, 32, sharing);
                    }
                    int background = focused ? THEME_FOCUS_AREA : THEME_PANEL;
                    wattrset(ui->list, COLOR_PAIR(theme_status_pair(
                                           speaking ? 0x100ff00 : 0x1ffffff, background)) |
                                           (speaking ? A_BOLD : 0));
                    char name[512];
                    snprintf(name, sizeof(name), "  %s%s", speaking ? "● " : "  ",
                             history_author(ui->model, participant));
                    int microphone_x = ui->side - 1 - microphone_width;
                    int sharing_x = (microphone ? microphone_x - 1 : ui->side - 1) - sharing_width;
                    int marker_x = sharing ? sharing_x : microphone_x;
                    int name_width = microphone || sharing ? MAX(1, marker_x - 2) : ui->side - 2;
                    text_label(ui->list, row + 1, 1, name_width, name);
                    if (sharing) {
                        wattrset(ui->list,
                                 COLOR_PAIR(theme_member_pair(0x1ed4245, background)) | A_BOLD);
                        text_label(ui->list, row + 1, sharing_x, sharing_width, sharing);
                    }
                    if (microphone) {
                        wattrset(ui->list, COLOR_PAIR(theme_member_pair(
                                               muted ? 0x1ff7b72 : 0x1a0a4af, background)) |
                                               (muted ? A_BOLD : 0));
                        text_label(ui->list, row + 1, microphone_x, microphone_width, microphone);
                    }
                    continue;
                }
                const char *type = conversation_str(c, "type");
                bool muted =
                    inbox_conversation_muted(history_inbox(ui->model), conversation_str(c, "id"));
                bool unread = !muted && history_channel_unread(ui->model, c);
                char label[2200];
                snprintf(label, sizeof(label), "%s%s",
                         ui->list_dms                ? ""
                         : !strcmp(type, "category") ? "── "
                         : !strcmp(type, "voice")    ? "♪ "
                                                     : "# ",
                         conversation_str(c, "name"));
                if (muted)
                    g_strlcat(label, " (silenciado)", sizeof(label));
                bool selected = index == ui->highlighted && conversation_list_selectable(ui, index);
                size_t mentions =
                    inbox_unread_mentions(history_inbox(ui->model), conversation_str(c, "id"));
                /* A DM shows how many messages are unread, in the mention badge; a
                 * channel shows its mentions there and only the red dot otherwise,
                 * since the server does not count a channel's unread messages. */
                size_t count = mentions;
                if (ui->list_dms && unread) {
                    json_int_t messages = json_integer_value(json_object_get(c, "unread_count"));
                    count = messages > 0 ? (size_t)messages : mentions;
                }
                bool notified = unread || mentions;
                int badge_width = notified ? notification_badge(ui, NULL, 0, 0, count, 0) : 0;
                int pair = selected && focused
                               ? (ui->list_dms ? THEME_PROFILE_FOCUS : THEME_PROFILE_BUTTON_FOCUS)
                           : selected ? THEME_PANEL_ACTIVE
                           : focused  ? THEME_FOCUS_AREA
                                      : THEME_PANEL;
                if (ui->list_dms)
                    pair = theme_member_pair(
                        history_member_color(ui->model,
                                             conversation_str(json_object_get(c, "user"), "id")),
                        pair);
                attr_t attributes = COLOR_PAIR(pair);
                /* Bold marks the selected DM, whose badge already shows new
                 * messages; a channel with new messages turns bold. */
                if (ui->list_dms && selected)
                    attributes |= A_BOLD | theme_focus_attributes();
                else if (!ui->list_dms && (unread || mentions))
                    attributes |= A_BOLD;
                wattrset(ui->list, attributes);
                /* The highlight spans the row, including the gap before a badge. */
                if (selected)
                    mvwhline(ui->list, row + 1, 1, ' ', ui->side - 2);
                text_label(ui->list, row + 1, 1, ui->side - 2 - badge_width, label);
                if (notified)
                    notification_badge(ui, ui->list, row + 1, ui->side - 1 - badge_width, count,
                                       selected && focused ? THEME_NOTIFICATION_BUTTON_FOCUS
                                       : focused           ? THEME_NOTIFICATION_FOCUS
                                       : selected          ? THEME_NOTIFICATION_SELECTED
                                                           : THEME_NOTIFICATION);
            }
    }
    if (ui->list && paint_navigation) {
        int y = getmaxy(ui->list) - 4, w = getmaxx(ui->list);
        wattrset(ui->list, COLOR_PAIR(THEME_BORDER));
        mvwaddch(ui->list, y, 0, ACS_ULCORNER);
        mvwhline(ui->list, y, 1, ACS_HLINE, w - 2);
        mvwaddch(ui->list, y, w - 1, ACS_URCORNER);
        for (int row = y + 1; row <= y + 2; ++row) {
            mvwaddch(ui->list, row, 0, ACS_VLINE);
            mvwaddch(ui->list, row, w - 1, ACS_VLINE);
        }
        mvwaddch(ui->list, y + 3, 0, ACS_LLCORNER);
        mvwhline(ui->list, y + 3, 1, ACS_HLINE, w - 2);
        mvwaddch(ui->list, y + 3, w - 1, ACS_LRCORNER);
        /* The account box is not part of the channel list: it keeps the panel
         * background when the list has the focus, behind its name and buttons. */
        wattrset(ui->list, COLOR_PAIR(THEME_PANEL));
        for (int row = y + 1; row <= y + 2; ++row)
            mvwhline(ui->list, row, 1, ' ', w - 2);
        /* The signed-in name keeps a row of its own; the controls that used
         * to share it sit on the row below. */
        wattrset(ui->list, COLOR_PAIR(theme_member_pair(
                               history_member_color(ui->model, auth_user_id(auth)), THEME_PANEL)));
        text_label(ui->list, y + 1, 2, MAX(1, w - 3), auth_username(auth));
        bool voice = voice_available();
        /* Settings keeps the rightmost slot; the call controls sit to its left. */
        button_draw(ui->list, y + 2, w - 6, 5,
                    papo_unicode_width(0x2699) == 1 && !theme_text_symbols() ? "[⚙]" : "[*]",
                    ui->focus == SETTINGS_BUTTON ? BUTTON_FOCUSED : BUTTON_NORMAL, BUTTON_PANEL);
        ui->voice_output_hit = (click_range){0, 0};
        ui->voice_microphone_hit = (click_range){0, 0};
        if (voice) {
            /* The console's [Mic] fills its slot: keep a space before [*]. */
            int shift = theme_text_symbols() ? 1 : 0;
            ui->voice_output_hit = (click_range){w - 16 - shift, 5};
            ui->voice_microphone_hit = (click_range){w - 11 - shift, 5};
            button_draw(ui->list, y + 2, ui->voice_output_hit.x, 5,
                        theme_text_symbols() ? (voice_output_enabled() ? "[◀)]" : "[◀x]")
                        : simple             ? (voice_output_enabled() ? "[♪]" : "[♪×]")
                                             : (voice_output_enabled() ? "[🔊]" : "[🔇]"),
                        ui->focus == VOICE_OUTPUT_BUTTON ? BUTTON_FOCUSED : BUTTON_NORMAL,
                        BUTTON_PANEL);
            button_draw(ui->list, y + 2, ui->voice_microphone_hit.x, 5,
                        theme_text_symbols() ? (voice_microphone_enabled() ? "[Mic]" : "[M x]")
                        : simple             ? (voice_microphone_enabled() ? "[●]" : "[●×]")
                                             : (voice_microphone_enabled() ? "[🎤]" : "[🎤×]"),
                        ui->focus == VOICE_MICROPHONE_BUTTON ? BUTTON_FOCUSED : BUTTON_NORMAL,
                        BUTTON_PANEL);
        }
        ui->voice_leave_hit = ui->voice_ptt_hit = (click_range){0, 0};
        if (voice_active()) {
            voice_client *call = voice_active();
            char label[256];
            const char *channel_name = voice_channel(call);
            const char *instance_name = voice_instance(call);
            for (size_t i = 0; i < ui->connections->count; ++i)
                if (!strcmp(ui->connections->items[i].url, voice_instance(call))) {
                    history *model = ui->connections->items[i].model;
                    instance_name = ui->connections->items[i].name;
                    for (size_t j = 0; j < history_channel_count(model); ++j) {
                        json_t *channel = history_channel(model, j);
                        if (!strcmp(conversation_str(channel, "id"), voice_channel(call)))
                            channel_name = conversation_str(channel, "name");
                    }
                }
            snprintf(label, sizeof(label), "%s · %s", channel_name, instance_name);
            wattrset(ui->list, COLOR_PAIR(THEME_PANEL_ACCENT));
            text_label(ui->list, y - 2, 1, w - 2, label);
            const char *state = voice_get_state(call) == VOICE_CONNECTED ? _("[Sair da chamada]")
                                                                         : _("[Cancelar conexão]");
            ui->voice_leave_hit = (click_range){1, MIN(20, w - 2)};
            button_draw(ui->list, y - 1, 1, ui->voice_leave_hit.width, state,
                        ui->focus == VOICE_LEAVE_BUTTON ? BUTTON_FOCUSED : BUTTON_NORMAL,
                        BUTTON_PANEL);
            if (ui->connections->config && ui->connections->config->audio.push_to_talk) {
                /* Replace the instance label with the mouse hold target on narrow rails. */
                ui->voice_ptt_hit = (click_range){1, w - 2};
                button_draw(ui->list, y - 2, 1, w - 2,
                            voice_ptt_pressed() ? _("[Transmitindo]") : _("[Segure para falar]"),
                            ui->focus == VOICE_PTT_BUTTON ? BUTTON_FOCUSED : BUTTON_NORMAL,
                            BUTTON_PANEL);
            }
        }
    }
    if (ui->body && (paint_history || scope == DRAW_EDITOR)) {
        json_t *c = history_channel(ui->model, history_selected(ui->model));
        if (paint_history) {
            bool call = conversation_call_shown(ui);
            bool area_focus =
                ui->focus == HISTORY_PANEL || ui->focus == CALL_GRID || ui->focus == CALL_BAR;
            wbkgd(ui->body, COLOR_PAIR(THEME_PANEL));
            werase(ui->body);
            if (area_focus) {
                wattrset(ui->body, COLOR_PAIR(THEME_HISTORY_AREA));
                for (int row = 0; row < ui->history_top + ui->visible; ++row)
                    mvwhline(ui->body, row, 0, ' ', getmaxx(ui->body));
            }
            char title[2200];
            snprintf(title, sizeof(title), call ? _("%s%s · Chamada") : _("%s%s · Histórico"),
                     c ? json_is_true(json_object_get(c, "_dm"))         ? _("DM com ")
                         : !strcmp(conversation_str(c, "type"), "voice") ? "♪ "
                                                                         : "# "
                       : "",
                     c ? conversation_str(c, "name") : _("Conversa"));
            wattrset(ui->body,
                     COLOR_PAIR(area_focus ? THEME_HISTORY_MUTED : THEME_PANEL_MUTED) | A_BOLD);
            int body_width = getmaxx(ui->body);
            ui->search_hit = (click_range){body_width - 19, 5};
            ui->pins_hit = (click_range){body_width - 13, 5};
            ui->members_hit = (click_range){body_width - 7, 5};
            /* A voice channel switches its history area between chat and call. */
            ui->call_view_hit = (click_range){0, 0};
            const char *switch_label = call ? _("[Chat]") : _("[Chamada]");
            int switch_width =
                conversation_call_available(ui) ? text_label(NULL, 0, 0, 32, switch_label) : 0;
            /* The title keeps priority: the switch only shows when the title
             * still fits whole, or keeps 20 columns when it is long. */
            int title_width = text_label(NULL, 0, 0, 512, title);
            if (switch_width && body_width - 24 - switch_width >= MIN(MAX(1, title_width), 20))
                ui->call_view_hit = (click_range){body_width - 20 - switch_width, switch_width};
            text_label(ui->body, 0, 2,
                       MAX(0, body_width - 23 - (ui->call_view_hit.width ? switch_width + 1 : 0)),
                       title);
            if (ui->call_view_hit.width)
                button_draw(ui->body, 0, ui->call_view_hit.x, ui->call_view_hit.width, switch_label,
                            ui->focus == CALL_VIEW_BUTTON ? BUTTON_FOCUSED : BUTTON_NORMAL,
                            BUTTON_PANEL);
            bool console = theme_text_symbols();
            button_draw(ui->body, 0, ui->search_hit.x, ui->search_hit.width, console ? "[/]" : "🔍",
                        ui->focus == SEARCH_BUTTON ? BUTTON_FOCUSED : BUTTON_NORMAL, BUTTON_PANEL);
            button_draw(ui->body, 0, ui->pins_hit.x, ui->pins_hit.width,
                        console             ? _("[Fix]")
                        : graphical_badge() ? "📌"
                                            : "🖈",
                        ui->focus == PINS_BUTTON ? BUTTON_FOCUSED : BUTTON_NORMAL, BUTTON_PANEL);
            button_draw(ui->body, 0, ui->members_hit.x, ui->members_hit.width,
                        console ? "[@]" : "👤",
                        ui->focus == MEMBERS_BUTTON ? BUTTON_FOCUSED : BUTTON_NORMAL, BUTTON_PANEL);
            wattrset(ui->body, COLOR_PAIR(area_focus ? THEME_HISTORY_MUTED : THEME_PANEL_MUTED));
            if (ui->history_top == 3 && json_is_true(json_object_get(c, "_dm")))
                text_label(ui->body, 1, 2, getmaxx(ui->body) - 4,
                           r8_presence_label(
                               inbox_presence(history_inbox(ui->model),
                                              conversation_str(json_object_get(c, "user"), "id"))));
            else if (ui->history_top == 3)
                draw_topic(ui, 1, 2, getmaxx(ui->body) - 4, conversation_str(c, "topic"),
                           conversation_str(c, "id"));
            if (ui->history_top > 1) {
                wattrset(ui->body, COLOR_PAIR(area_focus ? THEME_HISTORY_BORDER : THEME_BORDER));
                mvwhline(ui->body, ui->history_top - 1, 0, ACS_HLINE, getmaxx(ui->body));
            }
            wattrset(ui->body, COLOR_PAIR(area_focus ? THEME_HISTORY_MUTED : THEME_PANEL_MUTED));
            conversation_selection_rows(ui);
            if (auth_server_unreachable(auth))
                draw_offline(ui, auth);
            else if (!auth_has_session(auth))
                text_label(ui->body, ui->history_top, 2, getmaxx(ui->body) - 4,
                           _("Revalidando sessão…"));
            else if (call)
                conversation_call_draw(ui);
            else if (conversation_entry_count(ui)) {
                int ignored;
                ui->first = conversation_position(ui);
                conversation_walk(ui, ui->first, true, false, &ignored);
            } else {
                text_label(ui->body, ui->history_top, 2, getmaxx(ui->body) - 4,
                           history_status(ui->model));
            }
        }
        text_buffer *editor = conversation_input(ui);
        if (scope == DRAW_EDITOR) {
            wattrset(ui->body, COLOR_PAIR(THEME_PANEL));
            for (int row = ui->editor_border; row < getmaxy(ui->body); ++row)
                mvwhline(ui->body, row, 0, ' ', getmaxx(ui->body));
        }
        bool editing = ui->focus == MESSAGE_INPUT && !ui->duplicate_modal &&
                       !file_picker_open(ui->files) && !ui->remove_confirm;
        bool refused = editor && *ui->editor_channel && send_editor_refused(ui->editor);
        wattrset(ui->body, COLOR_PAIR(refused   ? THEME_ERROR
                                      : editing ? THEME_FOCUS_BORDER
                                                : THEME_BORDER));
        mvwhline(ui->body, ui->editor_border, 0, ACS_HLINE, getmaxx(ui->body));
        wattrset(ui->body, COLOR_PAIR(editing ? THEME_FOCUS_MUTED : THEME_PANEL_MUTED));

        if (*ui->edit_message) {
            wattrset(ui->body, COLOR_PAIR(THEME_MUTED));
            text_label(ui->body, ui->editor_border, 2, getmaxx(ui->body) - 8,
                       _("Editando mensagem · Enter editar · Esc cancelar"));
            text_label(ui->body, ui->editor_border, getmaxx(ui->body) - 5, 3, "[x]");
        } else if (*conversation_reply_target(ui)) {
            char reply[TEXT_UTF8_BYTES], label[TEXT_UTF8_BYTES + 64];
            conversation_reply_label(ui, conversation_reply_target(ui), getmaxx(ui->body) - 25,
                                     reply, sizeof(reply));
            snprintf(label, sizeof(label), _("↰ Respondendo a %s"), reply);
            wattrset(ui->body, COLOR_PAIR(THEME_PANEL_MUTED));
            draw_pictured(ui, ui->body, ui->editor_border, 2, getmaxx(ui->body) - 8, label,
                          "editor:reply");
            text_label(ui->body, ui->editor_border, getmaxx(ui->body) - 5, 3, "[x]");
        }
        if (editor) {
            int height = conversation_input_height(ui), width = conversation_input_width(ui);
            if (editing)
                for (int row = 0; row < height + 2 * ui->editor_padding; ++row) {
                    wattrset(ui->body, COLOR_PAIR(THEME_FOCUS_AREA));
                    mvwhline(ui->body, ui->editor_border + 1 + row, 0, ' ', getmaxx(ui->body));
                }
            wattrset(ui->body, COLOR_PAIR(refused   ? THEME_ERROR
                                          : editing ? THEME_FOCUS_AREA
                                                    : THEME_PANEL) |
                                   (refused ? A_BOLD : 0));
            text_label(ui->body, conversation_input_top(ui), 1, 1, ">");
            text_layout *measured = &ui->measured;
            text_measure(editor, width, measured);
            if (!ui->editor_scrolling)
                text_keep_cursor(editor, measured, height);
            if (!editor->length) {
                char placeholder[2200];
                if (*ui->edit_message)
                    snprintf(placeholder, sizeof(placeholder), _("Novo texto da mensagem"));
                else
                    snprintf(placeholder, sizeof(placeholder),
                             json_is_true(json_object_get(c, "_dm")) ? _("Conversar com %s")
                                                                     : _("Conversar em #%s"),
                             conversation_str(c, "name"));
                wattrset(ui->body, COLOR_PAIR(refused   ? THEME_ERROR
                                              : editing ? THEME_FOCUS_MUTED
                                                        : THEME_PANEL_MUTED));
                text_label(ui->body, conversation_input_top(ui), conversation_input_left(ui), width,
                           placeholder);
            } else {
                char icon_scope[96];
                snprintf(icon_scope, sizeof(icon_scope), "editor:%s", ui->editor_channel);
                icons_scope(ui->icons, icon_scope, 0);
                text_draw(ui->body, editor, measured, editor->first_row, height,
                          conversation_input_top(ui), conversation_input_left(ui));
            }
            wattrset(ui->body, COLOR_PAIR(editing ? THEME_FOCUS_MUTED : THEME_PANEL_MUTED));
            if (editor->first_row)
                text_label(ui->body, conversation_input_top(ui), getmaxx(ui->body) - 2, 1, "↑");
            if (editor->first_row + height < measured->rows)
                text_label(ui->body, conversation_input_top(ui) + height - 1, getmaxx(ui->body) - 2,
                           1, "↓");
            if (editing && measured->cursor_row >= editor->first_row &&
                measured->cursor_row < editor->first_row + height) {
                wmove(ui->body,
                      conversation_input_top(ui) + measured->cursor_row - editor->first_row,
                      conversation_input_left(ui) + measured->cursor_column);
            }
            wattrset(ui->body, COLOR_PAIR(editing ? THEME_FOCUS_MUTED : THEME_PANEL_MUTED));
            if (!*ui->edit_message)
                composer_button(ui, ATTACH_BUTTON, theme_text_symbols() ? "[+]" : "📎",
                                &ui->attach_button_hit, NULL);
            composer_button(ui, EMOJI_BUTTON, theme_text_symbols() ? "[:)]" : "😄",
                            &ui->emoji_button_hit, "emoji-button");
            wattrset(ui->body, COLOR_PAIR(editing ? THEME_FOCUS_MUTED : THEME_PANEL_MUTED));
        } else {
            wattrset(ui->body, COLOR_PAIR(THEME_PANEL_MUTED));
            text_label(ui->body, conversation_input_top(ui), 3, conversation_input_width(ui),
                       auth_has_session(auth) ? _("Abra um canal de texto")
                                              : _("Confirme a sessão"));
        }
        wattrset(ui->body, COLOR_PAIR(editing ? THEME_FOCUS_BORDER : THEME_BORDER));
        mvwhline(ui->body, conversation_input_top(ui) + ui->editor_rows + ui->editor_padding, 0,
                 ACS_HLINE, getmaxx(ui->body));
        char typing[4608];
        history_typing_text(ui->model, typing, sizeof(typing));
        if (*typing && conversation_input_top(ui) + ui->editor_rows + ui->editor_padding <
                           getmaxy(ui->body) - 1) {
            wattrset(ui->body, COLOR_PAIR(THEME_PANEL_ACCENT));
            draw_pictured(ui, ui->body, getmaxy(ui->body) - 1, 3, conversation_input_width(ui),
                          typing, "editor:typing");
        }
        if (editing && editor) {
            text_layout *measured = &ui->measured;
            text_measure(editor, conversation_input_width(ui), measured);
            if (measured->cursor_row >= editor->first_row &&
                measured->cursor_row < editor->first_row + conversation_input_height(ui))
                wmove(ui->body,
                      conversation_input_top(ui) + measured->cursor_row - editor->first_row,
                      conversation_input_left(ui) + measured->cursor_column);
        }
    }
    if (scope == DRAW_ALL) {
        touchwin(ui->frame);
        wnoutrefresh(ui->frame);
    }
    if (paint_navigation) {
        wnoutrefresh(ui->tabs);
        if (ui->list)
            wnoutrefresh(ui->list);
    }
    if (ui->body && paint_history) {
        /* Force cell updates in the history viewport rather than allowing the
         * terminal's full-width scrolling region to move adjacent channels. */
        wredrawln(ui->body, ui->history_top, ui->visible);
        wnoutrefresh(ui->body);
    }
    wnoutrefresh(ui->footer);
    if (ui->focus == MESSAGE_INPUT && conversation_input(ui) && ui->body && !ui->duplicate_modal)
        wnoutrefresh(ui->body);
    conversation_attachments_draw_row(ui);
    conversation_draw_confirmation(ui);
    /* The media viewer floats over the member drawer; otherwise the drawer
     * stays above the history's media rows. */
    if (media_view_modal(ui->media))
        conversation_members_draw(ui);
    if (paint_media)
        media_view_draw(ui->media);
    /* The confirmation dialog is already painted and must stay on top. */
    if (paint_media && !ui->duplicate_modal)
        media_view_draw_rows(ui->media);
    if (!media_view_modal(ui->media))
        conversation_members_draw(ui);
    if (mention_popup_open(ui->mentions) && ui->body && conversation_input(ui)) {
        text_layout *measured = &ui->measured;
        text_measure(conversation_input(ui), conversation_input_width(ui), measured);
        WINDOW *overlay = mention_popup_draw(
            ui->mentions,
            getbegy(ui->body) + conversation_input_top(ui) + measured->cursor_row -
                conversation_input(ui)->first_row,
            getbegx(ui->body) + conversation_input_left(ui) + measured->cursor_column,
            getbegx(ui->body) + 1, getmaxx(ui->body) - 2);
        if (overlay)
            icons_overlay(ui->icons, getbegy(overlay), getbegx(overlay), getmaxy(overlay),
                          getmaxx(overlay));
    }
    if (emoji_picker_suggesting(ui->emojis) && ui->body && conversation_input(ui) &&
        !ui->settings.open && !ui->server_settings.open) {
        text_layout *measured = &ui->measured;
        text_buffer *editor = conversation_input(ui);
        text_measure(editor, conversation_input_width(ui), measured);
        emoji_picker_draw_suggestions(ui->emojis,
                                      getbegy(ui->body) + conversation_input_top(ui) +
                                          measured->cursor_row - editor->first_row,
                                      getbegx(ui->body) + conversation_input_left(ui) +
                                          measured->cursor_column,
                                      getbegx(ui->body) + 1, getmaxx(ui->body) - 2);
    }
    bool caret = false;
    if (ui->focus == MESSAGE_INPUT && conversation_input(ui) && ui->body && !ui->duplicate_modal &&
        !(r8_modal_is_open(ui->r8) || conversation_panel_open(ui)) &&
        !media_view_modal(ui->media) && !emoji_picker_open(ui->emojis) &&
        !file_picker_open(ui->files) && !ui->remove_confirm) {
        text_buffer *editor = conversation_input(ui);
        text_layout *measured = &ui->measured;
        text_measure(editor, conversation_input_width(ui), measured);
        caret = measured->cursor_row >= editor->first_row &&
                measured->cursor_row < editor->first_row + conversation_input_height(ui);
        if (caret)
            setsyx(getbegy(ui->body) + conversation_input_top(ui) + measured->cursor_row -
                       editor->first_row,
                   getbegx(ui->body) + conversation_input_left(ui) + measured->cursor_column);
    }
    if (!caret)
        setsyx(-1, -1);
    if (paint_media && ui->duplicate_modal)
        icons_begin(ui->icons);
    if (emoji_picker_open(ui->emojis)) {
        emoji_picker_draw(ui->emojis);
        caret = emoji_picker_cursor(ui->emojis);
    }
    conversation_interactions_draw(ui);
    WINDOW *overlay = r8_modal_draw(ui->r8);
    if (overlay)
        icons_overlay(ui->icons, getbegy(overlay), getbegx(overlay), getmaxy(overlay),
                      getmaxx(overlay));
    WINDOW *attachment_overlay = conversation_attachments_draw_dialog(ui);
    if (attachment_overlay) {
        icons_overlay(ui->icons, getbegy(attachment_overlay), getbegx(attachment_overlay),
                      getmaxy(attachment_overlay), getmaxx(attachment_overlay));
        int cy, cx;
        caret = !ui->remove_confirm && file_picker_cursor(ui->files, &cy, &cx);
        if (caret)
            setsyx(cy, cx);
        else
            setsyx(-1, -1);
    }
    WINDOW *help_window = help_draw(&ui->help);
    if (help_window) {
        icons_overlay(ui->icons, getbegy(help_window), getbegx(help_window), getmaxy(help_window),
                      getmaxx(help_window));
    }
    WINDOW *switcher_window = quick_switcher_draw(&ui->switcher);
    if (switcher_window)
        icons_overlay(ui->icons, getbegy(switcher_window), getbegx(switcher_window),
                      getmaxy(switcher_window), getmaxx(switcher_window));
    WINDOW *share_window = share_dialog_draw(&ui->share);
    if (share_window)
        icons_overlay(ui->icons, getbegy(share_window), getbegx(share_window),
                      getmaxy(share_window), getmaxx(share_window));
    /* The file picker chosen from Perfil stays above the settings panel. */
    bool settings_shown = ui->settings.open && !file_picker_open(ui->files);
    if (settings_shown)
        settings_draw(&ui->settings);
    bool server_shown = ui->server_settings.open && !file_picker_open(ui->files);
    if (server_shown)
        server_settings_draw(&ui->server_settings);
    /* Emoji suggestions for the field being typed in one of the two windows,
     * at its caret and inside the window. */
    WINDOW *typed_in = NULL;
    int typed_y = 0, typed_x = 0;
    if ((settings_shown || server_shown) && emoji_picker_suggesting(ui->emojis) &&
        conversation_modal_emoji_field(ui, &typed_in, &typed_y, &typed_x) && typed_in)
        emoji_picker_draw_suggestions(ui->emojis, typed_y, typed_x, getbegx(typed_in) + 1,
                                      getmaxx(typed_in) - 2);
    WINDOW *panel = settings_shown && ui->settings.window ? ui->settings.window
                    : server_shown                        ? ui->server_settings.window
                                                          : NULL;
    /* The server and settings panels cut the pictures behind them
     * themselves, before painting their own previews. */
    if (panel && !server_shown && !settings_shown)
        icons_overlay(ui->icons, getbegy(panel), getbegx(panel), getmaxy(panel), getmaxx(panel));
    if (paint_media) {
        if (!ui->duplicate_modal)
            media_view_prepare(ui->media);
        /* History media under the server panel goes before its own preview
         * is added; cached icons behind it are already cut by its overlay. */
        if ((server_shown || settings_shown) && panel)
            graphics_frame_occlude(getbegy(panel), getbegx(panel), getmaxy(panel), getmaxx(panel));
        icons_prepare(ui->icons);
        /* The player owns a direct raster rather than a cached preview. Keep
         * it below help as well; cached fragments already exclude this area. */
        if (help_window)
            graphics_frame_occlude(getbegy(help_window), getbegx(help_window), getmaxy(help_window),
                                   getmaxx(help_window));
        if (switcher_window)
            graphics_frame_occlude(getbegy(switcher_window), getbegx(switcher_window),
                                   getmaxy(switcher_window), getmaxx(switcher_window));
        if (panel && !server_shown && !settings_shown)
            graphics_frame_occlude(getbegy(panel), getbegx(panel), getmaxy(panel), getmaxx(panel));
        graphics_frame_prepare();
    }
    if (r8_modal_is_open(ui->r8) || conversation_panel_open(ui)) {
        caret = ui->settings.open ? settings_shown && settings_cursor(&ui->settings)
                : ui->server_settings.open
                    ? server_shown && server_settings_cursor(&ui->server_settings)
                    : r8_modal_cursor(ui->r8);
        if (!caret)
            setsyx(-1, -1);
    }
    if (ui->context_open || ui->reactors_open) {
        caret = false;
        setsyx(-1, -1);
    }
    if (conversation_members_modal(ui)) {
        caret = false;
        setsyx(-1, -1);
    } else if (conversation_members_cursor(ui))
        caret = true;
    if (ui->help.open) {
        help_draw(&ui->help);
        caret = false;
        setsyx(-1, -1);
    }
    if (ui->switcher.open) {
        quick_switcher_draw(&ui->switcher);
        caret = false;
        setsyx(-1, -1);
    }
    /* Without a text caret, the screen reader mode shows the focused item. */
    if (!caret && theme_focus_cursor())
        caret = true;
    hyperlinks_frame_prepare();
    doupdate();
    hyperlinks_frame_flush();
    if (paint_media)
        graphics_frame_flush();
    graphics_update_end();
    /* doupdate may visit every message while painting. Expose only the final
     * caret, after curses and direct graphics output have completed. */
    curs_set(caret ? 1 : 0);
}
void conversation_draw(view *ui, auth_client *auth, draw_scope scope)
{
    /* All of a frame, from its first byte to its cursor, for the test executable. */
    test_sync_frame_begin();
    /* ncurses takes a new terminal size as soon as it notices the signal, also
     * inside doupdate, before the loop reads its KEY_RESIZE. A frame laid out
     * for the old size is then drawn again for the new one, so no frame ends
     * at the new size showing the old layout over the cleared screen. */
    for (int pass = 0; pass < 3; ++pass) {
        if (ui->width != COLS || ui->height != LINES) {
            conversation_layout(ui);
            scope = DRAW_ALL;
        }
        draw_conversation(ui, auth, scope);
        if (ui->width == COLS && ui->height == LINES)
            break;
    }
    test_sync_frame_end();
}
