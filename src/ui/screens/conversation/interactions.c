#include "model/text/markdown.h"
#include "model/text/spoiler.h"
#include "model/text/translation.h"
#include "platform/browser.h"
#include "ui/input/shortcuts.h"
#include "ui/screens/conversation/private.h"

/* Declared in menu order: a horizontal line separates each group, which are
 * reactions, navigation, content, and actions on your own message. */
enum {
    SHOW_REACTORS,
    ADD_REACTION,
    REPLY,
    ORIGINAL,
    SHOW_SPOILER,
    HIDE_SPOILER,
    DOWNLOAD_ATTACHMENT,
    PIN_MESSAGE,
    VIEW_PROFILE,
    OPEN_LINK,
    COPY_TEXT,
    EDIT_MESSAGE,
    DELETE_MESSAGE
};
static int action_group(int action)
{
    return action <= ADD_REACTION ? 0 : action <= ORIGINAL ? 1 : action <= COPY_TEXT ? 2 : 3;
}
static bool action_allowed(view *ui, int action, const json_t *message);
/* Spoilers of a message still hidden, or shown: each attachment, and its text. */
static size_t spoiler_count(const json_t *message, bool shown)
{
    size_t count = 0, index;
    json_t *attachment;
    json_array_foreach(json_object_get(message, "attachments"), index, attachment) count +=
        shown ? history_spoiler_shown(attachment) : history_spoiler_hidden(attachment);
    if (history_text_spoilers(message))
        count += history_text_hidden(message) != shown;
    return count;
}
static int menu_actions(view *ui, int items[MESSAGE_ACTIONS]);

const char *conversation_reply_target(view *ui)
{
    return *ui->editor_channel ? outbox_reply(send_editor_outbox(ui->editor), ui->editor_channel)
                               : "";
}
void conversation_reply_label(view *ui, const char *id, int width, char *label, size_t capacity)
{
    history_reference_request(ui->model, id);
    json_t *m = history_find_message(ui->model, id);
    char raw[35000];
    if (json_is_object(m)) {
        /* Spoilers never show in a reply: neither the text they hide nor the
         * name of a file marked as one. */
        char *content = spoiler_hide(conversation_str(m, "content"));
        if (content && !*content) {
            json_t *attachment = json_array_get(json_object_get(m, "attachments"), 0);
            g_free(content);
            content = g_strdup(!attachment ? "[embed]"
                               : history_attachment_spoiler(attachment)
                                   ? _("[Spoiler]")
                                   : conversation_str(attachment, "original_file_name"));
        }
        snprintf(raw, sizeof(raw), "%s: %s", history_message_author(ui->model, m),
                 content ? content : "");
        g_free(content);
    } else
        snprintf(raw, sizeof(raw), "%s",
                 json_is_false(m) ? _("mensagem não disponível")
                                  : history_reference_notice(ui->model));
    text_buffer text, projected;
    const char *p = raw;
    if (!text_decode_chunk(&text, &p)) {
        snprintf(label, capacity, _("mensagem não disponível"));
        return;
    }
    for (size_t i = 0; i < text.length; ++i)
        if (text.data[i] == '\n' || text.data[i] == '\r' || text.data[i] == '\t')
            text.data[i] = ' ';
    text_mentions(&text, history_mention_name, ui->model);
    text_project(&text, &projected);
    text_layout measured;
    text_measure(&projected, width > 0 ? width : 1, &measured);
    for (size_t i = 0; i + 1 < measured.count; ++i)
        if (measured.cells[i].row) {
            size_t end = measured.cells[i].start;
            projected.length = end;
            if (end)
                projected.data[end - 1] = 0x2026;
            projected.data[end] = 0;
            break;
        }
    char encoded[TEXT_UTF8_BYTES];
    if (!text_encode(&projected, encoded))
        encoded[0] = 0;
    snprintf(label, capacity, "%s", encoded);
}
void conversation_message_hit(view *ui, const char *id, int kind, int y, int x, int height,
                              int width, size_t index)
{
    if (ui->hit_count == sizeof(ui->hits) / sizeof(ui->hits[0]) || height < 1 || width < 1)
        return;
    message_hit *hit = &ui->hits[ui->hit_count++];
    *hit = (message_hit){
        .kind = kind, .y = y, .x = x, .height = height, .width = width, .index = index};
    snprintf(hit->id, sizeof(hit->id), "%s", id);
}
void conversation_interactions_close(view *ui)
{
    if (ui->context_window) {
        delwin(ui->context_window);
        ui->context_window = NULL;
    }
    if (ui->context_open && !*ui->dm_context_id && !*ui->channel_context_id &&
        !ui->server_context && !ui->pending_context)
        history_discovery_close(ui->model);
    ui->context_open = ui->context_keyboard = ui->reactors_open = ui->delete_confirm = false;
    ui->server_context = false;
    ui->pending_context = 0;
    ui->dm_context_id[0] = ui->channel_context_id[0] = 0;
    ui->channel_menu = 0;
    ui->menu_mark_read = false;
    history_reactors_close(ui->model);
}
/* Marcar como lido on a conversation, or on every conversation of the server
 * of tab for a NULL channel; the menu closes first. */
static void mark_read(view *ui, size_t tab, const char *channel)
{
    char id[37] = "";
    if (channel)
        snprintf(id, sizeof(id), "%s", channel);
    conversation_interactions_close(ui);
    if (tab >= ui->connections->count)
        return;
    const instance_connection *connection = &ui->connections->items[tab];
    if (auth_server_unreachable(connection->auth))
        ui->feedback = _("Servidor offline. Marque como lido quando ele voltar.");
    else if (!history_mark_read(connection->model, channel ? id : NULL))
        ui->feedback = _("Nada para marcar como lido.");
}
static json_t *dm_channel(view *ui, const char *id)
{
    for (size_t i = 0; i < history_channel_count(ui->model); ++i) {
        json_t *channel = history_channel(ui->model, i);
        if (json_is_true(json_object_get(channel, "_dm")) &&
            !strcmp(conversation_str(channel, "id"), id))
            return channel;
    }
    return NULL;
}
void conversation_close_dm(view *ui, const char *id)
{
    if (!dm_channel(ui, id))
        return;
    if (outbox_pending(send_editor_outbox(ui->editor), id))
        ui->feedback = _("Aguarde o envio antes de fechar a DM.");
    else if (!inbox_close_dm(history_inbox(ui->model), id))
        ui->feedback = _("Não foi possível fechar a DM; aguarde ou tente novamente.");
}
void conversation_withdraw_send(view *ui, uint64_t id)
{
    switch (outbox_withdraw(send_editor_outbox(ui->editor), id)) {
    case OUTBOX_WITHDRAW_DEQUEUED:
        ui->feedback = _("Mensagem removida da fila.");
        break;
    case OUTBOX_WITHDRAW_CANCELLED:
        ui->feedback = _("Envio cancelado.");
        break;
    case OUTBOX_WITHDRAW_UNCERTAIN:
        ui->feedback = _("Envio cancelado, mas o servidor pode já ter recebido a mensagem.");
        break;
    case OUTBOX_WITHDRAW_DISCARDED:
        ui->feedback = _("Mensagem descartada.");
        break;
    default:
        ui->feedback = _("Não há envio para cancelar.");
        break;
    }
}
/* Unconfirmed sends cannot be selected; right-clicking one opens this menu. */
static void open_pending_context(view *ui, uint64_t id, const MEVENT *event)
{
    conversation_interactions_close(ui);
    outbox_operation operation;
    if (!outbox_get_operation(send_editor_outbox(ui->editor), id, &operation) ||
        operation.state == OUTBOX_CONFIRMED)
        return;
    ui->pending_context = id;
    ui->context_open = true;
    ui->context_keyboard = !event;
    ui->menu_selected = 0;
    if (event) {
        ui->menu_y = event->y;
        ui->menu_x = event->x;
    }
    mention_popup_close(ui->mentions);
    emoji_picker_dismiss(ui->emojis);
    ui->dragging = false;
}
static void open_dm_context(view *ui, const MEVENT *event)
{
    json_t *channel = conversation_list_channel(ui, ui->highlighted);
    if (!ui->list_dms || !channel)
        return;
    conversation_interactions_close(ui);
    snprintf(ui->dm_context_id, sizeof(ui->dm_context_id), "%s", conversation_str(channel, "id"));
    /* Only over what the list shows: a muted conversation shows no news. */
    ui->menu_mark_read = !inbox_conversation_muted(history_inbox(ui->model), ui->dm_context_id) &&
                         history_conversation_unread(ui->model, ui->dm_context_id);
    ui->context_open = true;
    ui->context_keyboard = !event;
    ui->menu_selected = 0;
    if (event) {
        ui->menu_y = event->y;
        ui->menu_x = event->x;
    }
    ui->selected_message[0] = 0;
    ui->navigating = ui->dragging = false;
    mention_popup_close(ui->mentions);
    emoji_picker_dismiss(ui->emojis);
    conversation_set_focus(ui, CHANNEL_LIST);
}
void conversation_open_server_menu(view *ui, size_t index, bool keyboard)
{
    if (index >= ui->connections->count)
        return;
    conversation_interactions_close(ui);
    ui->context_open = ui->server_context = true;
    ui->server_context_index = ui->tab_cursor = index;
    /* The same news as the tab's red dot. */
    ui->menu_mark_read = history_instance_unread(ui->connections->items[index].model);
    ui->context_keyboard = keyboard;
    ui->menu_selected = 0;
    ui->selected_message[0] = 0;
    ui->navigating = ui->dragging = false;
    mention_popup_close(ui->mentions);
    emoji_picker_dismiss(ui->emojis);
    conversation_set_focus(ui, SERVER_TABS);
}
static json_t *context_channel(view *ui)
{
    for (size_t i = 0; i < history_channel_count(ui->model); ++i) {
        json_t *channel = history_channel(ui->model, i);
        if (history_channel_visible(ui->model, i) &&
            !strcmp(conversation_str(channel, "id"), ui->channel_context_id) &&
            !json_is_true(json_object_get(channel, "_dm")) &&
            strcmp(conversation_str(channel, "type"), "category"))
            return channel;
    }
    return NULL;
}
/* Configurar canal, last, needs the permission the Canais tab needs. */
static bool channel_menu_configure(view *ui)
{
    return server_admin_tab(ui->model, ADMIN_TAB_CHANNELS) == ADMIN_SHOWN;
}
enum {
    CHANNEL_OPEN_CHAT,
    CHANNEL_MARK_READ,
    CHANNEL_MUTE,
    CHANNEL_NOTIFICATIONS,
    CHANNEL_CONFIGURE,
    CHANNEL_ITEMS
};
/* The channel menu in order: voice channels list Abrir chat first, then
 * Marcar como lido when the menu opened over news, the mute and notification
 * options, and Configurar canal last. */
static int channel_menu_items(view *ui, int items[CHANNEL_ITEMS])
{
    json_t *channel = context_channel(ui);
    int count = 0;
    if (channel && !strcmp(conversation_str(channel, "type"), "voice"))
        items[count++] = CHANNEL_OPEN_CHAT;
    if (ui->menu_mark_read)
        items[count++] = CHANNEL_MARK_READ;
    items[count++] = CHANNEL_MUTE;
    items[count++] = CHANNEL_NOTIFICATIONS;
    if (channel_menu_configure(ui))
        items[count++] = CHANNEL_CONFIGURE;
    return count;
}
static int channel_menu_item(view *ui, int index)
{
    int items[CHANNEL_ITEMS], count = channel_menu_items(ui, items);
    return index >= 0 && index < count ? items[index] : -1;
}
static int channel_menu_index(view *ui, int item)
{
    int items[CHANNEL_ITEMS], count = channel_menu_items(ui, items);
    for (int i = 0; i < count; ++i)
        if (items[i] == item)
            return i;
    return 0;
}
/* The DM menu: Marcar como lido when it opened over news, then Fechar DM. */
static int dm_menu_count(view *ui)
{
    return ui->menu_mark_read ? 2 : 1;
}
static void configure_context_channel(view *ui)
{
    char id[37];
    snprintf(id, sizeof(id), "%s", ui->channel_context_id);
    conversation_interactions_close(ui);
    conversation_open_server_settings(ui);
    if (!server_settings_show(&ui->server_settings, ADMIN_TAB_CHANNELS, id))
        ui->feedback = _("Permissão para gerenciar canais indisponível.");
}
static void open_context_chat(view *ui)
{
    char id[37];
    snprintf(id, sizeof(id), "%s", ui->channel_context_id);
    conversation_interactions_close(ui);
    for (size_t row = 0; row < conversation_list_count(ui); ++row)
        if (!strcmp(conversation_str(conversation_list_channel(ui, row), "id"), id)) {
            ui->highlighted = row;
            conversation_open_channel(ui, true);
            return;
        }
}
static void open_channel_context(view *ui, const MEVENT *event)
{
    json_t *channel = conversation_list_channel(ui, ui->highlighted);
    if (ui->list_dms || !channel || !strcmp(conversation_str(channel, "type"), "category"))
        return;
    conversation_interactions_close(ui);
    snprintf(ui->channel_context_id, sizeof(ui->channel_context_id), "%s",
             conversation_str(channel, "id"));
    ui->menu_mark_read =
        !inbox_conversation_muted(history_inbox(ui->model), ui->channel_context_id) &&
        history_conversation_unread(ui->model, ui->channel_context_id);
    ui->context_open = true;
    ui->context_keyboard = !event;
    ui->menu_selected = ui->channel_menu = 0;
    ui->selected_message[0] = 0;
    ui->navigating = ui->dragging = false;
    mention_popup_close(ui->mentions);
    emoji_picker_dismiss(ui->emojis);
    conversation_set_focus(ui, CHANNEL_LIST);
}
static const char *const notification_modes[] = {"all", "only_mentions", "off"};
static void channel_menu_activate(view *ui)
{
    inbox *box = history_inbox(ui->model);
    if (!context_channel(ui)) {
        conversation_interactions_close(ui);
        return;
    }
    if (!ui->channel_menu) {
        int item = channel_menu_item(ui, ui->menu_selected);
        if (item == CHANNEL_OPEN_CHAT) {
            open_context_chat(ui);
            return;
        }
        if (item == CHANNEL_MARK_READ) {
            mark_read(ui, ui->active_tab, ui->channel_context_id);
            return;
        }
        if (item == CHANNEL_CONFIGURE) {
            configure_context_channel(ui);
            return;
        }
        if (item < 0) {
            conversation_interactions_close(ui);
            return;
        }
        if (item == CHANNEL_MUTE && inbox_conversation_muted(box, ui->channel_context_id)) {
            if (!inbox_mute_conversation(box, ui->channel_context_id, 0))
                ui->feedback = _("Não foi possível salvar o silenciamento; arquivo preservado.");
            else
                ui->feedback = _("Canal reativado.");
            conversation_interactions_close(ui);
            return;
        }
        ui->channel_menu = item == CHANNEL_NOTIFICATIONS ? 2 : 1;
        ui->menu_selected = 0;
        if (ui->channel_menu == 2) {
            /* Show what other devices saved; the option updates when it arrives. */
            history_refresh_channel_settings(ui->model);
            const char *current = history_channel_notifications(ui->model, ui->channel_context_id);
            for (int i = 0; i < 3; ++i)
                if (current && !strcmp(current, notification_modes[i]))
                    ui->menu_selected = i;
        }
        return;
    }
    if (ui->channel_menu == 1) {
        static const int durations[] = {600, 1800, 3600, 14400, 43200, 86400, -1};
        if (!inbox_mute_conversation(box, ui->channel_context_id, durations[ui->menu_selected]))
            ui->feedback = _("Não foi possível salvar o silenciamento; arquivo preservado.");
        else
            ui->feedback = _("Canal silenciado neste cliente.");
    } else if (ui->menu_selected == 3) {
        /* The toggle keeps the submenu open, showing the mode now in effect. */
        history_set_channel_notifications_synced(
            ui->model, ui->channel_context_id,
            !history_channel_notifications_synced(ui->model, ui->channel_context_id));
        ui->feedback = NULL;
        return;
    } else {
        bool synced = history_channel_notifications_synced(ui->model, ui->channel_context_id);
        bool ok = history_set_channel_notifications(ui->model, ui->channel_context_id,
                                                    notification_modes[ui->menu_selected]);
        /* A device-only save reports its own result. */
        ui->feedback =
            ok || !synced
                ? NULL
                : _("Aguarde a configuração pendente ou atualize os canais e tente novamente.");
    }
    conversation_interactions_close(ui);
}
static size_t selected_index(view *ui)
{
    for (size_t i = 0; i < history_message_count(ui->model); ++i)
        if (!strcmp(ui->selected_message, conversation_str(history_message(ui->model, i), "id")))
            return i;
    return SIZE_MAX;
}
static void select_message(view *ui, size_t index)
{
    ui->centered_message[0] = 0;
    json_t *m = history_message(ui->model, index);
    if (!m)
        return;
    snprintf(ui->selected_message, sizeof(ui->selected_message), "%s", conversation_str(m, "id"));
    ui->selected_media = 0;
}
/* Entry index of the selected unconfirmed send, or SIZE_MAX. Its entries
 * follow the loaded history; their IDs are "pending-<operation>". */
static size_t pending_entry(view *ui)
{
    if (strncmp(ui->selected_message, "pending-", 8))
        return SIZE_MAX;
    for (size_t i = history_message_count(ui->model); i < conversation_entry_count(ui); ++i)
        if (!strcmp(ui->selected_message, conversation_str(conversation_entry(ui, i), "id")))
            return i;
    return SIZE_MAX;
}
static uint64_t pending_operation(view *ui)
{
    return pending_entry(ui) == SIZE_MAX ? 0 : g_ascii_strtoull(ui->selected_message + 8, NULL, 10);
}
static void select_entry(view *ui, size_t index)
{
    json_t *m = conversation_entry(ui, index);
    if (!m)
        return;
    ui->centered_message[0] = 0;
    snprintf(ui->selected_message, sizeof(ui->selected_message), "%s", conversation_str(m, "id"));
    ui->selected_media = 0;
}
static void open_pending_context(view *ui, uint64_t id, const MEVENT *event);
static void reveal(view *ui)
{
    int ignored;
    conversation_walk(ui, 0, false, false, &ignored);
    int first = conversation_position(ui);
    int goal = first;
    if (ui->selected_start < first)
        goal = ui->selected_start;
    else if (ui->selected_end > first + ui->visible)
        goal = ui->selected_end - ui->selected_start > ui->visible ? ui->selected_start
                                                                   : ui->selected_end - ui->visible;
    if (goal != first)
        conversation_scroll_history(ui, goal - first, false);
}
static bool begin_edit(view *ui, json_t *m);
/* The history already shows the server's text again. Reopen the failed text
 * when the reader is at an empty send editor, so Enter can try again; any
 * other time, the next edit of that message starts from it. */
static void edit_failed(view *ui)
{
    ui->edit_sent_failed = true;
    json_t *m = NULL;
    for (size_t i = 0; !m && i < history_message_count(ui->model); ++i)
        if (!strcmp(ui->edit_sent, conversation_str(history_message(ui->model, i), "id")))
            m = history_message(ui->model, i);
    text_buffer *draft = conversation_input(ui);
    if (!m)
        return;
    if (!*ui->edit_message && ui->focus == MESSAGE_INPUT && draft && !draft->length &&
        !*conversation_reply_target(ui) && !ui->context_open && !ui->duplicate_modal &&
        !ui->reactors_open && !ui->delete_confirm && begin_edit(ui, m))
        ui->feedback = _("Edição não salva; o texto voltou ao editor.");
    else
        ui->feedback = _("Edição não salva; editar a mensagem de novo recupera o texto.");
}
void conversation_interactions_sync(view *ui)
{
    const char *channel =
        conversation_str(history_channel(ui->model, history_selected(ui->model)), "id");
    uint64_t generation = auth_context_generation(ui->connections->items[ui->active_tab].auth);
    if (strcmp(ui->action_channel, channel) || ui->action_generation != generation) {
        /* A server tab's menu is about a server, not this conversation: it stays open
         * when the history settles on a channel. Its index is still checked below. */
        if (!ui->server_context)
            conversation_interactions_close(ui);
        conversation_cancel_edit(ui);
        ui->navigating = ui->reaction_picker = false;
        ui->selection_pending = 0;
        ui->select_latest = false;
        ui->selected_message[0] = 0;
        ui->centered_message[0] = 0;
        ui->hit_count = 0;
        snprintf(ui->action_channel, sizeof(ui->action_channel), "%s", channel);
        ui->action_generation = generation;
    }
    json_t *selected_message = history_find_message(ui->model, ui->selected_message);
    if (ui->delete_confirm && !action_allowed(ui, DELETE_MESSAGE, selected_message)) {
        conversation_interactions_close(ui);
        ui->feedback = _("Permissão de exclusão removida; operação cancelada.");
    }
    if (ui->reaction_picker && !action_allowed(ui, ADD_REACTION, selected_message)) {
        emoji_picker_close(ui->emojis);
        ui->reaction_picker = false;
        ui->feedback = _("Permissão para reagir indisponível.");
    }
    int available[MESSAGE_ACTIONS];
    if (*ui->dm_context_id && (!ui->list_dms || !dm_channel(ui, ui->dm_context_id)))
        conversation_interactions_close(ui);
    if (*ui->channel_context_id && (ui->list_dms || !context_channel(ui)))
        conversation_interactions_close(ui);
    if (ui->server_context && ui->server_context_index >= ui->connections->count)
        conversation_interactions_close(ui);
    outbox_operation pending;
    if (ui->pending_context &&
        (!outbox_get_operation(send_editor_outbox(ui->editor), ui->pending_context, &pending) ||
         pending.state == OUTBOX_CONFIRMED || strcmp(pending.channel_id, ui->editor_channel)))
        conversation_interactions_close(ui);
    if (ui->context_open && !*ui->dm_context_id && !*ui->channel_context_id &&
        !ui->server_context && !ui->pending_context && !ui->delete_confirm &&
        !menu_actions(ui, available)) {
        conversation_interactions_close(ui);
        ui->feedback = K_("Permissões ainda não confirmadas. Aguarde ou use {k1:app.refresh}.");
    }
    char edited[37];
    bool success;
    if (history_take_edit_result(ui->model, edited, &success) && !strcmp(edited, ui->edit_sent)) {
        if (success)
            ui->edit_sent[0] = 0;
        else
            edit_failed(ui);
    }
    if (*ui->edit_message && json_is_false(history_find_message(ui->model, ui->edit_message))) {
        conversation_cancel_edit(ui);
        ui->feedback = _("Mensagem não disponível; edição cancelada.");
    }
    if (ui->reactors_open && history_recovering(ui->model))
        conversation_interactions_close(ui);
    if (!ui->navigating)
        ui->select_latest = false;
    else if (ui->select_latest && !history_loading(ui->model) && conversation_entry_count(ui)) {
        select_entry(ui, conversation_entry_count(ui) - 1);
        ui->select_latest = false;
    }
    if (*ui->selected_message && selected_index(ui) == SIZE_MAX && pending_entry(ui) == SIZE_MAX) {
        conversation_interactions_close(ui);
        if (history_message_count(ui->model))
            select_message(ui, history_message_count(ui->model) - 1);
        else
            ui->selected_message[0] = 0;
    }
    size_t selected = selected_index(ui);
    if (ui->selection_pending && selected != SIZE_MAX) {
        if (ui->selection_pending < 0 && selected > 0) {
            select_message(ui, selected - 1);
            ui->selection_pending = 0;
            reveal(ui);
        } else if (ui->selection_pending > 0 && selected + 1 < history_message_count(ui->model)) {
            select_message(ui, selected + 1);
            ui->selection_pending = 0;
            reveal(ui);
        }
    }
    char target[37];
    if (history_take_jump(ui->model, target)) {
        if (*ui->player_message && !strcmp(target, ui->player_message)) {
            ui->player_message[0] = 0;
            media_view_audio_resume(ui->media);
        }
        r8_modal_location_complete(ui->r8, target);
        snprintf(ui->selected_message, sizeof(ui->selected_message), "%s", target);
        ui->navigating = true;
        ui->return_focus = HISTORY_PANEL;
        conversation_set_focus(ui, HISTORY_PANEL);
        snprintf(ui->anchor, sizeof(ui->anchor), "%s", target);
        ui->block[0] = 0;
        ui->offset = 0;
        ui->at_end = false;
        ui->selected_media = 0;
        snprintf(ui->centered_message, sizeof(ui->centered_message), "%s", target);
    }
}
static void open_context(view *ui, const MEVENT *event)
{
    conversation_interactions_close(ui);
    if (selected_index(ui) == SIZE_MAX)
        return;
    int available[MESSAGE_ACTIONS];
    if (!menu_actions(ui, available)) {
        ui->feedback = K_("Permissões ainda não confirmadas. Aguarde ou use {k1:app.refresh}.");
        return;
    }
    ui->context_open = true;
    history_pins_open(ui->model);
    ui->menu_selected = 0;
    ui->menu_cached_count = 0;
    ui->menu_permissions = 0;
    ui->context_keyboard = !event;
    if (event) {
        ui->menu_y = event->y;
        ui->menu_x = event->x;
    }
    mention_popup_close(ui->mentions);
    emoji_picker_dismiss(ui->emojis);
    ui->dragging = false;
}
static bool message_is_own(view *ui, const json_t *m)
{
    return permissions_message(auth_permissions(ui->connections->items[ui->active_tab].auth), m,
                               true) == PERMISSION_ALLOWED;
}
static bool begin_edit(view *ui, json_t *m)
{
    if (!message_is_own(ui, m) || !conversation_input(ui))
        return false;
    const char *id = conversation_str(m, "id"), *content = conversation_str(m, "content");
    /* Start from a failed edit's text, or from one still awaiting the server. */
    bool recovered = ui->edit_sent_failed && !strcmp(ui->edit_sent, id);
    const char *pending;
    if (recovered)
        content = ui->edit_sent_text;
    else if (history_pending_edit(ui->model, id, &pending))
        content = pending;
    text_buffer next;
    if (!text_decode(&next, content)) {
        ui->feedback = _("Mensagem excede o limite do editor; edição não iniciada.");
        return false;
    }
    if (recovered) {
        ui->edit_sent[0] = 0;
        ui->edit_sent_failed = false;
    }
    ui->edit_input = next;
    snprintf(ui->edit_message, sizeof(ui->edit_message), "%s", id);
    ui->navigating = ui->dragging = ui->editor_scrolling = false;
    ui->feedback = NULL;
    mention_popup_close(ui->mentions);
    emoji_picker_dismiss(ui->emojis);
    conversation_set_focus(ui, MESSAGE_INPUT);
    snprintf(ui->selected_message, sizeof(ui->selected_message), "%s", ui->edit_message);
    ui->navigating = true;
    reveal(ui);
    ui->navigating = false;
    return true;
}
static bool action_allowed(view *ui, int action, const json_t *message)
{
    if (!json_is_object(message))
        return false;
    permissions *p = auth_permissions(ui->connections->items[ui->active_tab].auth);
    if (action == EDIT_MESSAGE || action == DELETE_MESSAGE)
        return permissions_message(p, message, action == EDIT_MESSAGE) == PERMISSION_ALLOWED;
    if (action == SHOW_SPOILER || action == HIDE_SPOILER)
        return spoiler_count(message, action == HIDE_SPOILER) > 0;
    if (action == DOWNLOAD_ATTACHMENT)
        return conversation_download_available(ui, message) &&
               history_permission(ui->model, PERMISSION_READ_CHANNEL) == PERMISSION_ALLOWED;
    if (action == PIN_MESSAGE && permissions_role(p, PERMISSION_PIN_MESSAGE) != PERMISSION_ALLOWED)
        return false;
    /* Only a message whose text is a single link, so the address that
     * opens is the one the message shows and nothing else. */
    if (action == OPEN_LINK) {
        char *link = markdown_only_link(conversation_str(message, "content"));
        bool only = link != NULL;
        g_free(link);
        if (!only)
            return false;
    }
    /* Only messages with text; attachments alone have nothing to copy. */
    if (action == COPY_TEXT && !conversation_message_has_text(message))
        return false;
    /* Applications have no user profile. */
    if (action == VIEW_PROFILE)
        return !history_message_webhook(message) &&
               history_uuid(conversation_str(message, "author_id"));
    return history_permission(ui->model, action == ADD_REACTION || action == REPLY
                                             ? PERMISSION_SEND_MESSAGES
                                             : PERMISSION_READ_CHANNEL) == PERMISSION_ALLOWED;
}
static int menu_actions(view *ui, int items[MESSAGE_ACTIONS])
{
    json_t *m = history_find_message(ui->model, ui->selected_message);
    int count = 0;
    for (int action = SHOW_REACTORS; action <= DELETE_MESSAGE; ++action)
        if (action_allowed(ui, action, m) &&
            (action != ORIGINAL || *conversation_str(m, "reply_to")))
            items[count++] = action;
    uint64_t revision =
        permissions_revision(auth_permissions(ui->connections->items[ui->active_tab].auth));
    if (ui->menu_permissions != revision) {
        int selected =
            ui->menu_selected < ui->menu_cached_count ? ui->menu_cached[ui->menu_selected] : -1;
        ui->menu_selected = 0;
        for (int i = 0; i < count; ++i)
            if (items[i] == selected)
                ui->menu_selected = i;
        ui->menu_permissions = revision;
    }
    memcpy(ui->menu_cached, items, (size_t)count * sizeof(*items));
    ui->menu_cached_count = count;
    return count;
}
/* The message menu is the only one with groups. Dividers sit between
 * neighbouring items of different groups, so an empty group leaves no line. */
static bool grouped_menu(const view *ui)
{
    return ui->context_open && !ui->reactors_open && !ui->delete_confirm &&
           !*ui->channel_context_id && !*ui->dm_context_id && !ui->server_context &&
           !ui->pending_context;
}
static int menu_dividers(view *ui, const int *items, int count)
{
    int dividers = 0;
    for (int i = 1; grouped_menu(ui) && i < count; ++i)
        dividers += action_group(items[i]) != action_group(items[i - 1]);
    return dividers;
}
/* Row inside the menu box (below the border) of item i. */
static int menu_item_row(view *ui, const int *items, int i)
{
    return 1 + i + menu_dividers(ui, items, i + 1);
}
enum { SERVER_SETTINGS, SERVER_MARK_READ, SERVER_REMOVE, SERVER_ITEMS };
/* The active server's menu opens its settings first; Marcar como lido follows
 * when the menu opened over the tab's news, so the menu key and Enter still
 * open the settings instead of reading the whole server; Remover servidor
 * stays last. */
static int server_menu_items(view *ui, int items[SERVER_ITEMS])
{
    int count = 0;
    if (ui->server_context_index == ui->active_tab)
        items[count++] = SERVER_SETTINGS;
    if (ui->menu_mark_read)
        items[count++] = SERVER_MARK_READ;
    items[count++] = SERVER_REMOVE;
    return count;
}
static int menu_count(view *ui)
{
    int items[MESSAGE_ACTIONS];
    return *ui->channel_context_id ? ui->channel_menu == 1   ? 7
                                     : ui->channel_menu == 2 ? 4
                                                             : channel_menu_items(ui, items)
           : ui->server_context    ? server_menu_items(ui, items)
           : *ui->dm_context_id    ? dm_menu_count(ui)
           : ui->pending_context   ? 1
           : ui->delete_confirm    ? 2
                                   : menu_actions(ui, items);
}
static void message_action(view *ui, int action)
{
    json_t *m = history_find_message(ui->model, ui->selected_message);
    if (!action_allowed(ui, action, m)) {
        ui->feedback = _("Permissão indisponível para esta ação.");
        return;
    }
    char original[37], author[37];
    snprintf(original, sizeof(original), "%s", conversation_str(m, "reply_to"));
    snprintf(author, sizeof(author), "%s", conversation_str(m, "author_id"));
    int pinned = history_pin_state(ui->model, ui->selected_message);
    if (action == PIN_MESSAGE && pinned < 0)
        return;
    bool keyboard = ui->context_keyboard;
    conversation_interactions_close(ui);
    if (action == PIN_MESSAGE) {
        if (!history_pin_message(ui->model, ui->selected_message, pinned == 1))
            ui->feedback = _("Não foi possível preparar a fixação; atualize e tente novamente.");
    } else if (action == DELETE_MESSAGE) {
        ui->context_open = ui->delete_confirm = true;
        ui->context_keyboard = keyboard;
        ui->menu_selected = 0;
    } else if (action == EDIT_MESSAGE)
        begin_edit(ui, m);
    else if (action == SHOW_REACTORS)
        conversation_reactors_open(ui);
    else if (action == ADD_REACTION) {
        snprintf(ui->reaction_target, sizeof(ui->reaction_target), "%s", ui->selected_message);
        ui->reaction_picker = true;
        ui->emoji_return_focus = ui->focus;
        emoji_picker_reaction(ui->emojis, ui->action_channel, ui->action_generation);
    } else if (action == REPLY) {
        conversation_cancel_edit(ui);
        if (outbox_set_reply(send_editor_outbox(ui->editor), ui->editor_channel,
                             ui->selected_message)) {
            ui->navigating = false;
            conversation_set_focus(ui, MESSAGE_INPUT);
        }
    } else if (action == ORIGINAL && *original)
        history_jump(ui->model, original);
    else if (action == SHOW_SPOILER)
        history_reveal_spoilers(ui->model, ui->selected_message, HISTORY_SPOILERS);
    else if (action == HIDE_SPOILER)
        history_hide_spoilers(ui->model, ui->selected_message);
    else if (action == DOWNLOAD_ATTACHMENT)
        conversation_download_menu(ui, ui->selected_message);
    else if (action == VIEW_PROFILE)
        conversation_members_profile(ui, author);
    else if (action == OPEN_LINK) {
        char *link = markdown_only_link(conversation_str(m, "content"));
        ui->feedback = link && browser_open(link) ? _("Link aberto no navegador.")
                                                  : _("Falha ao abrir o navegador.");
        g_free(link);
    } else if (action == COPY_TEXT && !conversation_copy_message(ui, m))
        ui->feedback = _("Não foi possível copiar o texto.");
}
static void menu_activate(view *ui)
{
    if (ui->pending_context) {
        uint64_t id = ui->pending_context;
        conversation_interactions_close(ui);
        conversation_withdraw_send(ui, id);
        return;
    }
    if (*ui->channel_context_id) {
        channel_menu_activate(ui);
        return;
    }
    if (*ui->dm_context_id) {
        char id[37];
        snprintf(id, sizeof(id), "%s", ui->dm_context_id);
        if (ui->menu_mark_read && ui->menu_selected == 0) {
            mark_read(ui, ui->active_tab, id);
            return;
        }
        conversation_interactions_close(ui);
        conversation_close_dm(ui, id);
        return;
    }
    if (ui->server_context) {
        size_t index = ui->server_context_index;
        int items[SERVER_ITEMS], count = server_menu_items(ui, items);
        int item = ui->menu_selected >= 0 && ui->menu_selected < count ? items[ui->menu_selected]
                                                                       : SERVER_ITEMS;
        if (item == SERVER_MARK_READ) {
            mark_read(ui, index, NULL);
            return;
        }
        conversation_interactions_close(ui);
        if (item == SERVER_SETTINGS)
            conversation_open_server_settings(ui);
        else if (item == SERVER_REMOVE)
            conversation_confirm_remove(ui, index);
        return;
    }
    if (ui->delete_confirm) {
        bool remove = ui->menu_selected == 1;
        conversation_interactions_close(ui);
        if (remove) {
            if (!history_delete_message(ui->model, ui->selected_message))
                ui->feedback =
                    _("Não foi possível preparar a exclusão; aguarde ou tente novamente.");
            else if (!strcmp(ui->edit_message, ui->selected_message))
                conversation_cancel_edit(ui);
        }
        return;
    }
    int items[MESSAGE_ACTIONS];
    int count = menu_actions(ui, items);
    if (ui->menu_selected >= 0 && ui->menu_selected < count)
        message_action(ui, items[ui->menu_selected]);
}
bool conversation_confirm_delete_edit(view *ui)
{
    json_t *m = history_find_message(ui->model, ui->edit_message);
    if (!action_allowed(ui, DELETE_MESSAGE, m))
        return false;
    conversation_interactions_close(ui);
    mention_popup_close(ui->mentions);
    emoji_picker_dismiss(ui->emojis);
    /* The same confirmation as the menu's Excluir mensagem, beside the message. */
    snprintf(ui->selected_message, sizeof(ui->selected_message), "%s", ui->edit_message);
    ui->context_open = ui->delete_confirm = ui->context_keyboard = true;
    ui->menu_selected = 0;
    reveal(ui);
    return true;
}
bool conversation_accept_reaction(view *ui)
{
    json_t *choice = emoji_picker_take_reaction(ui->emojis);
    if (!choice)
        return false;
    if (!history_react(ui->model, ui->reaction_target, choice, false))
        ui->feedback = _("Não foi possível preparar a reação; aguarde ou tente novamente.");
    json_decref(choice);
    ui->reaction_picker = false;
    conversation_set_focus(ui, ui->emoji_return_focus);
    return true;
}
bool conversation_interactions_key(view *ui, int type, uint32_t key)
{
    /* LF is Ctrl+J, which toggles message selection below. */
    bool enter = (type == OK && key == '\r') || (type == KEY_CODE_YES && key == KEY_ENTER);
    if (ui->context_open || ui->reactors_open) {
        if (type == KEY_CODE_YES && key == KEY_MOUSE)
            return false;
        if (*ui->channel_context_id && ui->channel_menu &&
            ((type == OK && key == 27) || (type == KEY_CODE_YES && key == KEY_LEFT))) {
            int item = ui->channel_menu == 2 ? CHANNEL_NOTIFICATIONS : CHANNEL_MUTE;
            ui->channel_menu = 0;
            ui->menu_selected = channel_menu_index(ui, item);
            return true;
        }
        if ((type == OK && key == 27) ||
            (shortcut_is(type, key, KEYMAP_ITEM_MENU) && ui->context_open)) {
            conversation_interactions_close(ui);
            return true;
        }
        if (ui->context_open) {
            if (shortcut_is(type, key, KEYMAP_REFRESH)) {
                if (*ui->channel_context_id)
                    history_reload_channels(ui->model);
                else if (*ui->dm_context_id)
                    inbox_refresh(history_inbox(ui->model));
                else if (!ui->server_context && !ui->pending_context)
                    history_pins_refresh(ui->model);
            }
            if (type == KEY_CODE_YES && key == KEY_UP && ui->menu_selected)
                --ui->menu_selected;
            if (type == KEY_CODE_YES && key == KEY_DOWN && ui->menu_selected + 1 < menu_count(ui))
                ++ui->menu_selected;
            if (enter || (*ui->channel_context_id && !ui->channel_menu && type == KEY_CODE_YES &&
                          key == KEY_RIGHT))
                menu_activate(ui);
        } else
            conversation_reactors_key(ui, type, key);
        return true;
    }
    if (ui->focus == SERVER_TABS && shortcut_is(type, key, KEYMAP_ITEM_MENU)) {
        conversation_open_server_menu(ui, ui->tab_cursor, true);
        return true;
    }
    if (ui->focus == CHANNEL_LIST && shortcut_is(type, key, KEYMAP_ITEM_MENU)) {
        if (ui->list_dms)
            open_dm_context(ui, NULL);
        else
            open_channel_context(ui, NULL);
        return true;
    }
    if (type == OK && key == 27 && *ui->edit_message) {
        conversation_cancel_edit(ui);
        ui->navigating = false;
        conversation_set_focus(ui, MESSAGE_INPUT);
        return true;
    }
    text_buffer *input = conversation_input(ui);
    if (!ui->navigating && ui->focus == MESSAGE_INPUT && input && !input->length &&
        !*ui->edit_message && type == KEY_CODE_YES && key == KEY_UP) {
        for (size_t i = history_message_count(ui->model); i > 0; --i) {
            json_t *m = history_message(ui->model, i - 1);
            if (message_is_own(ui, m)) {
                begin_edit(ui, m);
                return true;
            }
        }
        ui->feedback = _("Nenhuma mensagem própria no histórico carregado para editar.");
        return true;
    }
    if (shortcut_is(type, key, KEYMAP_SELECT)) {
        ui->centered_message[0] = 0;
        if (!ui->body)
            return true;
        if (ui->navigating) {
            ui->navigating = false;
            conversation_set_focus(ui, ui->return_focus);
        } else {
            ui->return_focus = ui->focus;
            conversation_set_focus(ui, HISTORY_PANEL);
            ui->navigating = true;
            for (size_t i = ui->hit_count; i > 0; --i)
                if (ui->hits[i - 1].kind == MESSAGE_HIT || ui->hits[i - 1].kind == PENDING_HIT) {
                    snprintf(ui->selected_message, sizeof(ui->selected_message), "%s",
                             ui->hits[i - 1].id);
                    break;
                }
            if (selected_index(ui) == SIZE_MAX && pending_entry(ui) == SIZE_MAX &&
                conversation_entry_count(ui))
                select_entry(ui, conversation_entry_count(ui) - 1);
            ui->selected_media = 0;
            reveal(ui);
        }
        return true;
    }
    if (!ui->navigating && type == OK && key == 27 &&
        (ui->focus == MESSAGE_INPUT || ui->focus == EMOJI_BUTTON) &&
        *conversation_reply_target(ui)) {
        outbox_set_reply(send_editor_outbox(ui->editor), ui->editor_channel, NULL);
        conversation_set_focus(ui, MESSAGE_INPUT);
        return true;
    }
    if (!ui->navigating)
        return false;
    if (type == OK && key == 27) {
        ui->centered_message[0] = 0;
        ui->navigating = false;
        conversation_set_focus(ui, ui->return_focus);
        return true;
    }
    /* Unconfirmed sends follow the history: arrows move through them, Enter or
     * the menu key offers their actions and Delete removes the send at once. */
    size_t pending = pending_entry(ui);
    if (pending != SIZE_MAX) {
        size_t loaded = history_message_count(ui->model);
        if (type == KEY_CODE_YES && key == KEY_UP) {
            if (pending > loaded)
                select_entry(ui, pending - 1);
            else if (loaded)
                select_message(ui, loaded - 1);
        } else if (type == KEY_CODE_YES && key == KEY_DOWN) {
            if (pending + 1 < conversation_entry_count(ui))
                select_entry(ui, pending + 1);
        } else if (type == KEY_CODE_YES && key == KEY_DC)
            conversation_withdraw_send(ui, pending_operation(ui));
        else if (enter || shortcut_is(type, key, KEYMAP_ITEM_MENU))
            open_pending_context(ui, pending_operation(ui), NULL);
        else if (shortcut_is(type, key, KEYMAP_REPLY) || shortcut_is(type, key, KEYMAP_REACT) ||
                 shortcut_is(type, key, KEYMAP_REACTORS))
            ui->feedback = _("Aguarde a confirmação do servidor para agir nesta mensagem.");
        else
            return type == KEY_CODE_YES && (key == KEY_LEFT || key == KEY_RIGHT);
        reveal(ui);
        return true;
    }
    int action = shortcut_is(type, key, KEYMAP_REPLY)      ? 2
                 : shortcut_is(type, key, KEYMAP_REACT)    ? 1
                 : shortcut_is(type, key, KEYMAP_REACTORS) ? 0
                                                           : -1;
    if (action >= 0) {
        if (selected_index(ui) != SIZE_MAX)
            message_action(ui, action);
        return true;
    }
    size_t index = selected_index(ui), count = history_message_count(ui->model);
    if (type == KEY_CODE_YES && (key == KEY_UP || key == KEY_DOWN)) {
        ui->select_latest = false;
        if (key == KEY_UP && index && index != SIZE_MAX)
            select_message(ui, index - 1);
        else if (key == KEY_DOWN && index + 1 < count)
            select_message(ui, index + 1);
        else if (key == KEY_DOWN && index + 1 == count && conversation_entry_count(ui) > count)
            select_entry(ui, count);
        else if (key == KEY_UP && history_has_more(ui->model)) {
            ui->selection_pending = -1;
            history_older(ui->model);
        } else if (key == KEY_DOWN && history_has_newer(ui->model)) {
            ui->selection_pending = 1;
            history_newer(ui->model);
        }
        reveal(ui);
        return true;
    }
    if (shortcut_is(type, key, KEYMAP_ITEM_MENU)) {
        reveal(ui);
        open_context(ui, NULL);
        return true;
    }
    if (index != SIZE_MAX && ui->body &&
        (enter || (type == KEY_CODE_YES && (key == KEY_LEFT || key == KEY_RIGHT)))) {
        int ignored;
        conversation_walk(ui, 0, false, false, &ignored);
        cached_layout *c = conversation_find_layout(ui, index, getmaxx(ui->body) - 4);
        size_t media_count = c->blocks.media_count;
        if (media_count) {
            if (ui->selected_media >= media_count)
                ui->selected_media = 0;
            if (type == KEY_CODE_YES && key == KEY_LEFT)
                ui->selected_media = (ui->selected_media + media_count - 1) % media_count;
            if (type == KEY_CODE_YES && key == KEY_RIGHT)
                ui->selected_media = (ui->selected_media + 1) % media_count;
            if (enter)
                media_view_open(ui->media, &c->blocks.media[ui->selected_media]);
        }
        return true;
    }
    if ((type == OK && key >= 32 && iswprint((wint_t)key)) || (type == OK && key == '\t') ||
        (type == KEY_CODE_YES && key == KEY_BTAB))
        ui->navigating = false;
    return false;
}
bool conversation_interactions_mouse(view *ui, const MEVENT *event)
{
    bool right = (event->bstate & (BUTTON3_PRESSED | BUTTON3_CLICKED)) != 0;
    bool left = (event->bstate & (BUTTON1_PRESSED | BUTTON1_CLICKED)) != 0;
    if (ui->context_open || ui->reactors_open) {
        if (ui->context_window) {
            int y = event->y - getbegy(ui->context_window),
                x = event->x - getbegx(ui->context_window);
            bool inside = y >= 0 && x >= 0 && y < getmaxy(ui->context_window) &&
                          x < getmaxx(ui->context_window);
            if (inside && ui->reactors_open)
                conversation_reactors_mouse(ui, event);
            else if (left && inside && ui->context_open && y >= 1) {
                int items[MESSAGE_ACTIONS], count = menu_count(ui), hit = -1;
                if (grouped_menu(ui)) {
                    menu_actions(ui, items);
                    for (int i = 0; i < count; ++i)
                        if (menu_item_row(ui, items, i) == y)
                            hit = i;
                } else if (y <= count)
                    hit = y - 1;
                if (hit >= 0) {
                    ui->menu_selected = hit;
                    menu_activate(ui);
                }
            } else if ((left || right) && !inside)
                conversation_interactions_close(ui);
        }
        return true;
    }
    if (!left && !right)
        return false;
    if (right && ui->list) {
        int y = event->y, x = event->x;
        if (wmouse_trafo(ui->list, &y, &x, false) && y >= 1 && y <= conversation_list_rows(ui)) {
            const char *participant = NULL;
            size_t row =
                conversation_list_visual_hit(ui, (size_t)(ui->first_channel + y - 1), &participant);
            if (!participant && conversation_list_selectable(ui, row)) {
                ui->highlighted = row;
                if (ui->list_dms)
                    open_dm_context(ui, event);
                else
                    open_channel_context(ui, event);
            }
            return true;
        }
    }
    if (left && ui->body && *ui->edit_message &&
        event->y == getbegy(ui->body) + ui->editor_border) {
        if (event->x >= getbegx(ui->body) + getmaxx(ui->body) - 5)
            conversation_cancel_edit(ui);
        return true;
    }
    if (left && ui->body && *conversation_reply_target(ui) &&
        event->y == getbegy(ui->body) + ui->editor_border) {
        if (event->x >= getbegx(ui->body) + getmaxx(ui->body) - 5)
            outbox_set_reply(send_editor_outbox(ui->editor), ui->editor_channel, NULL);
        else
            history_jump(ui->model, conversation_reply_target(ui));
        return true;
    }
    for (size_t i = ui->hit_count; i > 0; --i) {
        const message_hit *hit = &ui->hits[i - 1];
        if (event->y < hit->y || event->y >= hit->y + hit->height || event->x < hit->x ||
            event->x >= hit->x + hit->width)
            continue;
        if (hit->kind == DISMISS_HIT && left) {
            conversation_withdraw_send(ui, hit->index);
            return true;
        }
        if (hit->kind == DISMISS_HIT)
            continue;
        if (hit->kind == PENDING_HIT) {
            if (right)
                open_pending_context(ui, hit->index, event);
            else if (ui->navigating)
                snprintf(ui->selected_message, sizeof(ui->selected_message), "%s", hit->id);
            else
                continue;
            return true;
        }
        if (right) {
            ui->centered_message[0] = 0;
            snprintf(ui->selected_message, sizeof(ui->selected_message), "%s", hit->id);
            ui->selected_media = 0;
            open_context(ui, event);
            return true;
        }
        json_t *m = history_find_message(ui->model, hit->id);
        if (hit->kind == REPLY_HIT) {
            history_jump(ui->model, conversation_str(m, "reply_to"));
            return true;
        }
        if (hit->kind == DOWNLOAD_HIT) {
            conversation_download_start(ui, hit->id, (int)hit->index);
            return true;
        }
        if (hit->kind == SPOILER_HIT) {
            history_reveal_spoilers(ui->model, hit->id, hit->index);
            return true;
        }
        if (hit->kind == REACTION_HIT) {
            json_t *emoji = json_array_get(json_object_get(m, "reactions"), hit->index);
            if (!history_react(ui->model, hit->id, emoji, history_reaction_mine(m, emoji)))
                ui->feedback = _("Aguarde a reação pendente antes de tentar novamente.");
            return true;
        }
        if (ui->navigating) {
            ui->centered_message[0] = 0;
            snprintf(ui->selected_message, sizeof(ui->selected_message), "%s", hit->id);
            ui->selected_media = 0;
        }
        return false;
    }
    return false;
}
void conversation_interactions_draw(view *ui)
{
    if (!ui->context_open && !ui->reactors_open)
        return;
    int width = MIN(COLS - 2, ui->reactors_open                               ? 76
                              : *ui->channel_context_id || ui->server_context ? 34
                                                                              : 30);
    int rows[MESSAGE_ACTIONS];
    int height = ui->reactors_open ? MIN(LINES - 2, 20) : menu_count(ui) + 2;
    if (grouped_menu(ui))
        height += menu_dividers(ui, rows, menu_actions(ui, rows));
    if (width < 8 || height < (ui->reactors_open ? 4 : 3))
        return;
    int y = ui->reactors_open ? (LINES - height) / 2 : CLAMP(ui->menu_y, 0, LINES - height);
    int x = ui->reactors_open ? (COLS - width) / 2 : CLAMP(ui->menu_x, 0, COLS - width);
    if (ui->server_context && ui->tabs) {
        /* Under its tab, keeping the tab name visible. */
        click_range tab = ui->tab_hits[ui->server_context_index];
        y = CLAMP(getbegy(ui->tabs) + 1, 0, LINES - height);
        x = CLAMP(getbegx(ui->tabs) + (tab.width ? tab.x : 0), 0, COLS - width);
    } else if ((*ui->dm_context_id || *ui->channel_context_id) && ui->list) {
        int row = getbegy(ui->list) + 1 + (int)conversation_list_visual_row(ui, ui->highlighted) -
                  ui->first_channel;
        int left = getbegx(ui->list) - width - 1;
        int right = getbegx(ui->list) + getmaxx(ui->list) + 1;
        y = CLAMP(row, 0, LINES - height);
        if (left >= 0)
            x = left;
        else if (right + width <= COLS)
            x = right;
        else {
            x = 0;
            y = row + 1 + height <= LINES ? row + 1 : MAX(0, row - height);
        }
    } else if (ui->context_keyboard && ui->body) {
        int top = getbegy(ui->body) + ui->history_top;
        y = CLAMP(top + ui->selected_start - ui->first + 1, top,
                  MAX(top, top + ui->visible - height));
        x = getbegx(ui->body) + getmaxx(ui->body) - width - 2;
        y = CLAMP(y, 0, LINES - height);
        x = CLAMP(x, 0, COLS - width);
    }
    if (ui->context_window)
        delwin(ui->context_window);
    ui->context_window = newwin(height, width, y, x);
    if (!ui->context_window)
        return;
    WINDOW *w = ui->context_window;
    icons_overlay(ui->icons, y, x, height, width);
    wbkgd(w, COLOR_PAIR(THEME_PANEL));
    box(w, 0, 0);
    if (*ui->channel_context_id) {
        const char *mute_labels[] = {_("10 minutos"),     _("30 minutos"), _("1 hora"),
                                     _("4 horas"),        _("12 horas"),   _("24 horas"),
                                     _("Até eu reativar")};
        const char *notify_labels[] = {_("Todas as mensagens"), _("Apenas menções"), _("Nada")};
        const char *current = history_channel_notifications(ui->model, ui->channel_context_id);
        wattrset(w, COLOR_PAIR(THEME_PANEL_MUTED));
        text_label(w, 0, 2, width - 4,
                   ui->channel_menu == 1   ? _("Silenciar canal")
                   : ui->channel_menu == 2 ? _("Notificações do canal")
                                           : _("Canal"));
        for (int i = 0; i < menu_count(ui); ++i) {
            wattrset(w, COLOR_PAIR(i == ui->menu_selected ? THEME_PANEL_ACTIVE : THEME_PANEL));
            mvwhline(w, i + 1, 1, ' ', width - 2);
            if (i == ui->menu_selected)
                theme_focus_here(w, i + 1, 2);
            char label[96];
            if (ui->channel_menu == 1)
                snprintf(label, sizeof(label), "%s", mute_labels[i]);
            else if (ui->channel_menu == 2 && i == 3)
                snprintf(label, sizeof(label), _("[%c] Sincronizar com o servidor"),
                         history_channel_notifications_synced(ui->model, ui->channel_context_id)
                             ? 'x'
                             : ' ');
            else if (ui->channel_menu == 2)
                snprintf(label, sizeof(label), "[%c] %s",
                         current && !strcmp(current, notification_modes[i]) ? 'x' : ' ',
                         notify_labels[i]);
            else {
                int item = channel_menu_item(ui, i);
                snprintf(
                    label, sizeof(label), "%s",
                    item == CHANNEL_OPEN_CHAT       ? _("Abrir chat")
                    : item == CHANNEL_MARK_READ     ? _("Marcar como lido")
                    : item == CHANNEL_CONFIGURE     ? _("Configurar canal…")
                    : item == CHANNEL_NOTIFICATIONS ? _("Notificações…")
                    : inbox_conversation_muted(history_inbox(ui->model), ui->channel_context_id)
                        ? _("Reativar canal")
                        : _("Silenciar canal…"));
            }
            text_label(w, i + 1, 1, width - 2, label);
        }
    } else if (*ui->dm_context_id) {
        int count = dm_menu_count(ui);
        for (int i = 0; i < count; ++i) {
            bool selected = i == ui->menu_selected;
            wattrset(w, COLOR_PAIR(selected ? THEME_PANEL_ACTIVE : THEME_PANEL));
            mvwhline(w, i + 1, 1, ' ', width - 2);
            if (selected)
                theme_focus_here(w, i + 1, 2);
            text_label(w, i + 1, 1, width - 2,
                       i + 1 < count ? _("Marcar como lido") : _("Fechar DM"));
        }
    } else if (ui->pending_context) {
        outbox_operation operation;
        bool known =
            outbox_get_operation(send_editor_outbox(ui->editor), ui->pending_context, &operation);
        wattrset(w, COLOR_PAIR(THEME_PANEL_ACTIVE));
        mvwhline(w, 1, 1, ' ', width - 2);
        theme_focus_here(w, 1, 2);
        text_label(w, 1, 1, width - 2,
                   !known                              ? ""
                   : operation.state == OUTBOX_QUEUED  ? _("Remover da fila")
                   : operation.state == OUTBOX_SENDING ? _("Cancelar envio")
                                                       : _("Descartar mensagem"));
    } else if (ui->server_context) {
        wattrset(w, COLOR_PAIR(THEME_PANEL_MUTED));
        text_label(w, 0, 2, width - 4, ui->connections->items[ui->server_context_index].name);
        int items[SERVER_ITEMS], count = server_menu_items(ui, items);
        for (int i = 0; i < count; ++i) {
            bool selected = i == ui->menu_selected;
            wattrset(w, COLOR_PAIR(selected ? THEME_PANEL_ACTIVE : THEME_PANEL));
            mvwhline(w, i + 1, 1, ' ', width - 2);
            if (selected)
                theme_focus_here(w, i + 1, 2);
            text_label(w, i + 1, 1, width - 2,
                       items[i] == SERVER_MARK_READ  ? _("Marcar como lido")
                       : items[i] == SERVER_SETTINGS ? _("Configurações do servidor")
                                                     : _("Remover servidor"));
        }
    } else if (ui->context_open) {
        json_t *selected = history_find_message(ui->model, ui->selected_message);
        size_t hidden = spoiler_count(selected, false), shown = spoiler_count(selected, true);
        const char *labels[] = {
            _("Ver quem reagiu"),
            _("Adicionar reação"),
            _("Responder"),
            _("Ir para mensagem original"),
            hidden > 1 ? _("Mostrar spoilers") : _("Mostrar spoiler"),
            shown > 1 ? _("Ocultar spoilers") : _("Ocultar spoiler"),
            json_array_size(json_object_get(history_find_message(ui->model, ui->selected_message),
                                            "attachments")) > 1
                ? _("Baixar anexos")
                : _("Baixar anexo"),
            history_pin_state(ui->model, ui->selected_message) < 0
                ? K_("Fixação indisponível ({k1:app.refresh})")
            : history_pin_state(ui->model, ui->selected_message) ? _("Desafixar mensagem")
                                                                 : _("Fixar mensagem"),
            _("Ver perfil"),
            _("Abrir no navegador"),
            _("Copiar texto"),
            _("Editar mensagem"),
            _("Excluir mensagem")};
        int items[MESSAGE_ACTIONS];
        menu_actions(ui, items);
        if (ui->delete_confirm)
            text_label(w, 0, 2, width - 4, _("Excluir mensagem?"));
        for (int i = 0; i < menu_count(ui); ++i) {
            bool destructive = ui->delete_confirm && i == 1;
            bool selected = i == ui->menu_selected;
            int pair = destructive && selected ? THEME_DESTRUCTIVE
                       : selected              ? THEME_PANEL_ACTIVE
                                               : THEME_PANEL;
            wattrset(w, COLOR_PAIR(pair) | (destructive && selected ? A_BOLD : 0));
            int row = ui->delete_confirm ? i + 1 : menu_item_row(ui, items, i);
            if (!ui->delete_confirm && i && action_group(items[i]) != action_group(items[i - 1])) {
                wattrset(w, COLOR_PAIR(THEME_BORDER));
                mvwhline(w, row - 1, 1, ACS_HLINE, width - 2);
                wattrset(w, COLOR_PAIR(pair));
            }
            if (destructive)
                mvwhline(w, row, 1, ' ', width - 2);
            text_label(w, row, 1, width - 2,
                       ui->delete_confirm ? i ? _("Excluir mensagem") : _("Cancelar")
                                          : labels[items[i]]);
        }
    } else
        conversation_reactors_draw(ui, w);
    wnoutrefresh(w);
}
