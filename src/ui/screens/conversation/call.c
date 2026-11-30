#include "model/text/translation.h"
#include "platform/screen_capture.h"
#include "ui/screens/conversation/private.h"

/* The call view: the history area of a voice channel shows a tile for each
 * member of its call, members sharing their screen first, above a bar with the
 * call's controls. Everything here runs on the UI thread and only borrows the
 * model and the voice directory; the tile list is rebuilt on every use. */

static char *call_channel(view *ui)
{
    return ui->connections->items[ui->active_tab].call_view;
}
static const char *self_id(view *ui)
{
    const char *id = auth_user_id(ui->connections->items[ui->active_tab].auth);
    return id ? id : "";
}
static const char *open_channel(view *ui)
{
    return conversation_str(history_channel(ui->model, history_selected(ui->model)), "id");
}
bool conversation_call_available(view *ui)
{
    if (!voice_available() || !ui->model)
        return false;
    const json_t *c = history_channel(ui->model, history_selected(ui->model));
    return c && !json_is_true(json_object_get(c, "_dm")) &&
           !strcmp(conversation_str(c, "type"), "voice") && history_uuid(conversation_str(c, "id"));
}
bool conversation_call_shown(view *ui)
{
    return ui->body && *call_channel(ui) && conversation_call_available(ui) &&
           !strcmp(open_channel(ui), call_channel(ui));
}
/* The active call is this server's call of the open voice channel. A call
 * being left counts as left: joining again queues after the leave. */
static voice_client *joined(view *ui)
{
    voice_client *call = voice_active();
    return call && call == history_voice(ui->model) &&
                   !strcmp(voice_channel(call), open_channel(ui)) &&
                   voice_get_state(call) != VOICE_LEAVING
               ? call
               : NULL;
}
static void collapse(view *ui);
static void portal_end(view *ui);
void conversation_call_toggle(view *ui)
{
    if (!conversation_call_available(ui))
        return;
    if (conversation_call_shown(ui)) {
        collapse(ui);
        call_channel(ui)[0] = 0;
        if (ui->focus == CALL_GRID || ui->focus == CALL_BAR)
            conversation_set_focus(ui, HISTORY_PANEL);
        return;
    }
    snprintf(call_channel(ui), sizeof(ui->connections->items[0].call_view), "%s", open_channel(ui));
    ui->navigating = false;
    conversation_selection_clear(ui);
    if (ui->focus == HISTORY_PANEL || ui->focus == CALL_VIEW_BUTTON)
        conversation_set_focus(ui, CALL_GRID);
}
bool conversation_call_open_active(view *ui)
{
    voice_client *call = voice_active();
    if (!call || call != history_voice(ui->model) || voice_get_state(call) == VOICE_LEAVING)
        return false;
    for (size_t i = 0; i < history_channel_count(ui->model); ++i) {
        if (strcmp(conversation_str(history_channel(ui->model, i), "id"), voice_channel(call)))
            continue;
        conversation_switch_list(ui, false);
        for (size_t row = 0; row < conversation_list_count(ui); ++row)
            if (conversation_list_index(ui, row) == i)
                ui->highlighted = row;
        conversation_open_channel(ui, true);
        if (history_selected(ui->model) != i)
            return false;
        snprintf(call_channel(ui), sizeof(ui->connections->items[0].call_view), "%s",
                 voice_channel(call));
        ui->navigating = false;
        conversation_selection_clear(ui);
        conversation_set_focus(ui, CALL_GRID);
        return true;
    }
    return false;
}
bool conversation_call_sync(view *ui)
{
    bool shown = conversation_call_shown(ui);
    int before = ui->focus;
    if (shown && ui->focus == HISTORY_PANEL)
        conversation_set_focus(ui, CALL_GRID);
    else if (!shown && (ui->focus == CALL_GRID || ui->focus == CALL_BAR))
        conversation_set_focus(ui, HISTORY_PANEL);
    else if (ui->focus == CALL_VIEW_BUTTON && !conversation_call_available(ui))
        conversation_set_focus(ui, HISTORY_PANEL);
    return before != ui->focus;
}

/* Tiles: members reported in the call, sharers first, plus yourself while
 * joining, before the server lists you. */
static bool listed(view *ui, const char *user)
{
    for (size_t i = 0; i < ui->call_count; ++i)
        if (!strcmp(ui->call_users[i], user))
            return true;
    return false;
}
static void add_tile(view *ui, const char *user)
{
    if (ui->call_count < CALL_TILE_LIMIT && history_uuid(user) && !listed(ui, user))
        snprintf(ui->call_users[ui->call_count++], sizeof(ui->call_users[0]), "%s", user);
}
static void collect(view *ui)
{
    ui->call_count = 0;
    voice_client *voice = history_voice(ui->model);
    const char *channel = open_channel(ui), *self = self_id(ui);
    const json_t *members = voice_members(voice, channel);
    for (int pass = 0; pass < 2; ++pass) {
        size_t i;
        json_t *id;
        json_array_foreach(members, i, id)
        {
            const char *user = json_string_value(id);
            if (user && (voice_screen_sharing(voice, channel, user) == 1) == (pass == 0))
                add_tile(ui, user);
        }
    }
    if (joined(ui) && self)
        add_tile(ui, self);
    size_t cursor = SIZE_MAX;
    for (size_t i = 0; i < ui->call_count && cursor == SIZE_MAX; ++i)
        if (!strcmp(ui->call_users[i], ui->call_selected))
            cursor = i;
    if (cursor == SIZE_MAX)
        cursor = ui->call_cursor < ui->call_count ? ui->call_cursor
                 : ui->call_count                 ? ui->call_count - 1
                                                  : 0;
    ui->call_cursor = cursor;
    snprintf(ui->call_selected, sizeof(ui->call_selected), "%s",
             ui->call_count ? ui->call_users[cursor] : "");
}
static void select_tile(view *ui, size_t index)
{
    if (index >= ui->call_count)
        return;
    ui->call_cursor = index;
    snprintf(ui->call_selected, sizeof(ui->call_selected), "%s", ui->call_users[index]);
    ui->call_first_row =
        call_grid_scroll(&ui->call_grid, ui->call_first_row, ui->call_count, index);
}

/* Thumbnails. A shared screen's tile shows its last captured frame. The view
 * asks the call for one frame of each screen in turn, only while the grid is
 * on screen, and again after THUMBNAIL_MS: the server forwards a screen only
 * to who subscribes, and each subscription makes its publisher send a
 * keyframe, so live video is kept for the expanded view. */
#define THUMBNAIL_MS 120000U
#define THUMBNAIL_RETRY_MS 30000U
static call_thumbnail *thumbnail(view *ui, const char *user)
{
    for (size_t i = 0; i < ui->call_thumbnail_count; ++i)
        if (!strcmp(ui->call_thumbnails[i].user, user))
            return &ui->call_thumbnails[i];
    return NULL;
}
static void forget_thumbnail(view *ui, size_t index)
{
    media_resource_release(ui->call_thumbnails[index].image);
    media_resource_release(ui->call_thumbnails[index].next);
    ui->call_thumbnails[index] = ui->call_thumbnails[--ui->call_thumbnail_count];
}
/* True when the tile has to be painted now: its first picture, or none. */
static bool keep_frame(view *ui, const voice_frame *frame, uint64_t now)
{
    call_thumbnail *t = thumbnail(ui, frame->publisher);
    if (!t) {
        if (ui->call_thumbnail_count == CALL_TILE_LIMIT)
            return false;
        t = &ui->call_thumbnails[ui->call_thumbnail_count++];
        *t = (call_thumbnail){0};
        snprintf(t->user, sizeof(t->user), "%s", frame->publisher);
    }
    media_resource *image =
        media_cache_pixels(media_view_cache(ui->media), frame->rgb, frame->width, frame->height);
    if (!image) {
        t->failed = now;
        return true;
    }
    /* The first picture has nothing to wait behind. */
    bool first = !t->image;
    media_resource **place = first ? &t->image : &t->next;
    media_resource_release(*place);
    *place = image;
    t->taken = now;
    t->failed = 0;
    return first;
}
/* A live screen: frames come from a subscription kept while it is shown, at
 * most one waits to be encoded, and the shown one stays until the next is
 * ready. Under a panel no frame is taken, so the cut painted around the panel
 * stays as it is. */
#define LIVE_RETRY_MS 5000U
static bool covered(view *ui)
{
    return conversation_overlay_open(ui) || conversation_panel_open(ui) ||
           r8_modal_is_open(ui->r8) || ui->duplicate_modal || ui->context_open ||
           ui->reactors_open || ui->remove_confirm || file_picker_open(ui->files) ||
           emoji_picker_open(ui->emojis) || mention_popup_open(ui->mentions) ||
           media_view_modal(ui->media) || conversation_members_modal(ui) ||
           (ui->members_open && !ui->members_reserved);
}
static bool viewable(view *ui)
{
    voice_client *call = joined(ui);
    return call && voice_screens_viewable(call) && app_mode_get() != APP_MODE_ULTRALIGHT;
}
static bool sharer(view *ui, const char *user)
{
    return *user && strcmp(user, self_id(ui)) &&
           voice_screen_sharing(history_voice(ui->model), open_channel(ui), user) == 1;
}
/* Whether the terminal may enlarge a picture over the screen's area: Kitty
 * does it without the picture being sent at the area's size, which in a large
 * window is several times a 1080p frame, each frame. Only a picture of the
 * area's own proportion is given to it, as the frames asked for at this size
 * are; one from before a resize is letterboxed here instead. */
static bool stretches(const view *ui, media_resource *picture)
{
    graphics_terminal terminal = graphics_terminal_get();
    int width = 0, height = 0;
    if (terminal.protocol != GRAPHICS_KITTY ||
        !media_resource_dimensions(picture, false, &width, &height) || width < 1 || height < 1)
        return false;
    long area_width = (long)MAX(1, ui->call_live_columns) * MAX(1, terminal.cell_width),
         area_height = (long)MAX(1, ui->call_live_rows) * MAX(1, terminal.cell_height);
    return labs(area_height * width / area_width - height) <= 2;
}
/* The pictures of a screen are the view's own, outside the media cache: the
 * one shown and the one being encoded to take its place. */
static void live_drop(view *ui)
{
    media_resource_release(ui->call_live_next);
    media_resource_release(ui->call_live_shown);
    ui->call_live_next = ui->call_live_shown = NULL;
}
static bool expand(view *ui, const char *user)
{
    voice_client *call = joined(ui);
    if (!call || !viewable(ui) || !sharer(ui, user))
        return false;
    if (strcmp(ui->call_expanded, user)) {
        live_drop(ui);
        snprintf(ui->call_expanded, sizeof(ui->call_expanded), "%s", user);
    }
    /* The live screen takes the one subscription a thumbnail would use. */
    ui->call_capturing[0] = 0;
    ui->call_live_due = ui->call_live_retry = 0;
    ui->call_live_width = ui->call_live_height = 0;
    ui->call_live_state = -1;
    voice_watch(call, user, true);
    for (size_t i = 0; i < ui->call_count; ++i)
        if (!strcmp(ui->call_users[i], user)) {
            ui->call_cursor = i;
            snprintf(ui->call_selected, sizeof(ui->call_selected), "%s", user);
        }
    return true;
}
static void collapse(view *ui)
{
    if (!*ui->call_expanded)
        return;
    voice_client *voice = ui->model ? history_voice(ui->model) : NULL;
    if (voice && !strcmp(voice_watch_publisher(voice), ui->call_expanded))
        voice_watch_stop(voice);
    voice_listen_screen(voice, "");
    /* The last frame seen is the screen's thumbnail now. */
    call_thumbnail *t = thumbnail(ui, ui->call_expanded);
    if (ui->call_live_shown && !t && ui->call_thumbnail_count < CALL_TILE_LIMIT) {
        t = &ui->call_thumbnails[ui->call_thumbnail_count++];
        *t = (call_thumbnail){0};
        snprintf(t->user, sizeof(t->user), "%s", ui->call_expanded);
    }
    if (ui->call_live_shown && t) {
        uint64_t now = 0;
        net_now_ms(&now);
        media_resource_release(t->image);
        media_resource_release(t->next);
        t->next = NULL;
        t->image = ui->call_live_shown;
        t->taken = now;
        t->failed = 0;
        ui->call_live_shown = NULL;
    }
    live_drop(ui);
    ui->call_expanded[0] = 0;
    if (ui->focus == CALL_BAR)
        conversation_set_focus(ui, CALL_GRID);
}
bool conversation_call_live(view *ui)
{
    return *ui->call_expanded && conversation_call_shown(ui) && !covered(ui);
}
bool conversation_call_back(view *ui)
{
    if (!*ui->call_expanded || !conversation_call_shown(ui))
        return false;
    collapse(ui);
    return true;
}
void conversation_call_close(view *ui)
{
    /* The desktop's capture belongs to the share and goes on in another tab;
     * a question still open is this view's to answer. */
    if (ui->connections->screen_capture_asking)
        portal_end(ui);
    collapse(ui);
    voice_client *voice = ui->model ? history_voice(ui->model) : NULL;
    if (*ui->call_capturing && voice && !strcmp(voice_watch_publisher(voice), ui->call_capturing))
        voice_watch_stop(voice);
    ui->call_capturing[0] = 0;
    while (ui->call_thumbnail_count)
        forget_thumbnail(ui, ui->call_thumbnail_count - 1);
}

/* Geometry: the grid above, the bar on the last row, a rule between them when
 * there is room. Computed before every paint and every key or click. */
static double cell_ratio(void)
{
    graphics_terminal terminal = graphics_terminal_get();
    return terminal.cell_width > 0 && terminal.cell_height > 0
               ? (double)terminal.cell_height / terminal.cell_width
               : 2.0;
}
static void measure(view *ui)
{
    collect(ui);
    int width = ui->body ? getmaxx(ui->body) : 0;
    int bar_rows = ui->visible >= 8 ? 2 : 1;
    ui->call_bar_y = ui->history_top + ui->visible - 1;
    /* A live screen: its name on the first row, the picture below it. */
    ui->call_live_top = ui->history_top + 1;
    ui->call_live_rows = MAX(0, ui->visible - bar_rows - 1);
    ui->call_live_columns = MAX(0, width - 2);
    ui->call_grid_top = ui->history_top;
    ui->call_grid_height = MAX(0, ui->visible - bar_rows);
    if (!call_grid_fit(width - 2, ui->call_grid_height, ui->call_count, cell_ratio(),
                       &ui->call_grid))
        ui->call_grid = (call_grid_layout){0};
    ui->call_first_row =
        call_grid_scroll(&ui->call_grid, ui->call_first_row, ui->call_count, ui->call_cursor);
}

/* Terminals set a colour emoji on the cell's bottom edge, so one whose drawing
 * is a block at the foot of its picture (a television, a quiet speaker) reads
 * as fallen below the text beside it: the marks here fill their picture. */
static const char *icon(bool on, const char *emoji, const char *off_emoji, const char *simple,
                        const char *off_simple, const char *text, const char *off_text)
{
    /* The same choice as the channel list's markers. */
    graphics_protocol protocol = graphics_terminal_get().protocol;
    if (theme_text_symbols())
        return on ? text : off_text;
    if (app_mode_get() != APP_MODE_NORMAL || protocol == GRAPHICS_TEXT ||
        protocol == GRAPHICS_CHAFA)
        return on ? simple : off_simple;
    return on ? emoji : off_emoji;
}
static void button_label(view *ui, call_button button, bool compact, char *out, size_t size)
{
    voice_client *call = joined(ui);
    switch (button) {
    case CALL_MICROPHONE: {
        bool on = voice_microphone_enabled();
        const char *mark = icon(on, "🎤", "🎤×", "●", "●×", "Mic", "M x");
        if (compact)
            snprintf(out, size, "[%s]", mark);
        else
            snprintf(out, size, "[%s %s]", mark, _("Microfone"));
        return;
    }
    case CALL_OUTPUT: {
        bool on = voice_output_enabled();
        const char *mark = icon(on, "🔊", "🔇", "♪", "♪×", "◀)", "◀x");
        if (compact)
            snprintf(out, size, "[%s]", mark);
        else
            snprintf(out, size, "[%s %s]", mark, _("Áudio"));
        return;
    }
    case CALL_CHAT:
        snprintf(out, size, "%s", _("[Chat]"));
        return;
    case CALL_BACK: {
        const char *mark = icon(true, "▦", "▦", "▦", "▦", "#", "#");
        if (compact)
            snprintf(out, size, "[%s]", mark);
        else
            snprintf(out, size, "[%s %s]", mark, _("Grade"));
        return;
    }
    case CALL_PREVIOUS:
        snprintf(out, size, "[%s]", icon(true, "◀", "◀", "◀", "◀", "<", "<"));
        return;
    case CALL_NEXT:
        snprintf(out, size, "[%s]", icon(true, "▶", "▶", "▶", "▶", ">", ">"));
        return;
    case CALL_SHARE: {
        voice_share_state state = voice_share_status(call);
        const char *mark = icon(true, "💻", "💻", "▣", "▣", "Tela", "Tela");
        const char *text = ui->connections->screen_capture_asking ? _("Aguardando…")
                           : state == VOICE_SHARE_IDLE            ? _("Compartilhar")
                           : state == VOICE_SHARE_STARTING        ? _("Iniciando…")
                           : state == VOICE_SHARE_LIVE            ? _("Parar")
                                                                  : _("Parando…");
        if (compact)
            snprintf(out, size, state == VOICE_SHARE_LIVE ? "[%s×]" : "[%s]", mark);
        else
            snprintf(out, size, "[%s %s]", mark, text);
        return;
    }
    case CALL_SCREEN_AUDIO: {
        bool on = voice_screen_audio_enabled();
        const char *mark = icon(on, "🎧", "🔇", "♫", "♫×", "S", "S x");
        if (compact)
            snprintf(out, size, "[%s]", mark);
        else
            snprintf(out, size, "[%s %s]", mark, _("Áudio da tela"));
        return;
    }
    case CALL_REFRESH: {
        const char *mark = icon(true, "⟳", "⟳", "⟳", "⟳", "R", "R");
        if (compact)
            snprintf(out, size, "[%s]", mark);
        else
            snprintf(out, size, "[%s %s]", mark, _("Miniaturas"));
        return;
    }
    case CALL_LEAVE:
        snprintf(out, size, "%s",
                 compact                                            ? _("[Sair]")
                 : call && voice_get_state(call) == VOICE_CONNECTED ? _("[Sair da chamada]")
                                                                    : _("[Cancelar conexão]"));
        return;
    case CALL_JOIN:
    default:
        snprintf(out, size, "%s", compact ? _("[Entrar]") : _("[Entrar na chamada]"));
        return;
    }
}
/* compact: one bit per button whose label is cut to its mark. */
static int place_buttons(view *ui, unsigned compact)
{
    int width = ui->body ? getmaxx(ui->body) : 0, x = 1;
    ui->call_compact = compact;
    for (int i = 0; i < ui->call_button_count; ++i) {
        char label[128];
        button_label(ui, ui->call_buttons[i], compact >> ui->call_buttons[i] & 1U, label,
                     sizeof(label));
        int columns = text_label(NULL, 0, 0, 64, label);
        ui->call_button_hits[i] = (click_range){x, columns};
        x += columns + 1;
    }
    return x <= width;
}
/* Sharers come first in the tiles; *at is the live one's place among them. */
static size_t sharers(view *ui, size_t *at)
{
    size_t count = 0;
    if (at)
        *at = 0;
    for (size_t i = 0; i < ui->call_count; ++i)
        if (sharer(ui, ui->call_users[i])) {
            if (at && !strcmp(ui->call_users[i], ui->call_expanded))
                *at = count;
            ++count;
        }
    return count;
}
static void step(view *ui, int delta)
{
    size_t at, count = sharers(ui, &at);
    if (count < 2)
        return;
    size_t want = (at + count + (size_t)(delta < 0 ? count - 1 : 1)) % count, seen = 0;
    for (size_t i = 0; i < ui->call_count; ++i)
        if (sharer(ui, ui->call_users[i]) && seen++ == want) {
            char user[37];
            snprintf(user, sizeof(user), "%s", ui->call_users[i]);
            expand(ui, user);
            return;
        }
}
static void layout_bar(view *ui)
{
    ui->call_button_count = 0;
    if (*ui->call_expanded) {
        ui->call_buttons[ui->call_button_count++] = CALL_BACK;
        if (sharers(ui, NULL) > 1) {
            ui->call_buttons[ui->call_button_count++] = CALL_PREVIOUS;
            ui->call_buttons[ui->call_button_count++] = CALL_NEXT;
        }
        if (voice_screen_audio(history_voice(ui->model), open_channel(ui), ui->call_expanded) == 1)
            ui->call_buttons[ui->call_button_count++] = CALL_SCREEN_AUDIO;
        ui->call_buttons[ui->call_button_count++] = CALL_MICROPHONE;
        ui->call_buttons[ui->call_button_count++] = CALL_OUTPUT;
        ui->call_buttons[ui->call_button_count++] = CALL_SHARE;
        ui->call_buttons[ui->call_button_count++] = CALL_LEAVE;
    } else if (joined(ui)) {
        ui->call_buttons[ui->call_button_count++] = CALL_MICROPHONE;
        ui->call_buttons[ui->call_button_count++] = CALL_OUTPUT;
        ui->call_buttons[ui->call_button_count++] = CALL_SHARE;
        if (voice_screens_viewable(joined(ui)) && app_mode_get() != APP_MODE_ULTRALIGHT)
            ui->call_buttons[ui->call_button_count++] = CALL_REFRESH;
        ui->call_buttons[ui->call_button_count++] = CALL_CHAT;
        ui->call_buttons[ui->call_button_count++] = CALL_LEAVE;
    } else {
        ui->call_buttons[ui->call_button_count++] = CALL_JOIN;
        ui->call_buttons[ui->call_button_count++] = CALL_CHAT;
    }
    bool present = false;
    for (int i = 0; i < ui->call_button_count; ++i)
        present |= ui->call_buttons[i] == ui->call_focus_button;
    if (!present)
        ui->call_focus_button = ui->call_buttons[0];
    /* Labels are cut in steps, only until the bar fits: the thumbnails'
     * first, then microphone and audio together, whose marks are the ones
     * beside your name, and the words that say what a button does last. */
    static const unsigned steps[] = {1U << CALL_REFRESH, 1U << CALL_MICROPHONE | 1U << CALL_OUTPUT,
                                     1U << CALL_LEAVE,   1U << CALL_SCREEN_AUDIO,
                                     1U << CALL_BACK,    1U << CALL_SHARE,
                                     1U << CALL_JOIN};
    unsigned compact = 0;
    bool fits = place_buttons(ui, compact);
    for (size_t i = 0; !fits && i < sizeof(steps) / sizeof(steps[0]); ++i) {
        compact |= steps[i];
        fits = place_buttons(ui, compact);
    }
    if (!fits) {
        /* The header still switches to the chat, r refreshes and ← → change
         * the live screen: those go first. */
        for (int i = ui->call_button_count - 1; i >= 0; --i) {
            call_button b = ui->call_buttons[i];
            if (b != CALL_CHAT && b != CALL_REFRESH && b != CALL_PREVIOUS && b != CALL_NEXT)
                continue;
            memmove(&ui->call_buttons[i], &ui->call_buttons[i + 1],
                    sizeof(ui->call_buttons[0]) * (size_t)(ui->call_button_count - i - 1));
            --ui->call_button_count;
            if (b == CALL_CHAT || b == CALL_REFRESH)
                break;
        }
        bool present = false;
        for (int i = 0; i < ui->call_button_count; ++i)
            present |= ui->call_buttons[i] == ui->call_focus_button;
        if (!present)
            ui->call_focus_button = ui->call_buttons[0];
        place_buttons(ui, compact);
    }
}

/* Ends the desktop's capture, or its question still open. */
static void portal_end(view *ui)
{
    screen_capture_end(ui->connections->screen_capture);
    ui->connections->screen_capture = NULL;
    ui->connections->screen_capture_asking = false;
}
/* [Compartilhar]: asks what to share; while sharing, stops. */
static void share_toggle(view *ui)
{
    voice_client *call = joined(ui);
    voice_share_state state = voice_share_status(call);
    if (ui->connections->screen_capture_asking) {
        portal_end(ui);
        ui->feedback = _("Compartilhamento de tela cancelado.");
        return;
    }
    if (state == VOICE_SHARE_STARTING || state == VOICE_SHARE_LIVE) {
        voice_share_stop(call);
        ui->feedback = _("Compartilhamento de tela encerrado.");
        return;
    }
    if (state == VOICE_SHARE_STOPPING)
        return;
    const char *blocked = voice_share_blocked(call);
    if (blocked) {
        ui->feedback = blocked;
        return;
    }
    screen_capture_sources sources;
    screen_capture_list(&sources);
    if (sources.system == SCREEN_CAPTURE_NONE ||
        (!sources.count && sources.system != SCREEN_CAPTURE_PORTAL)) {
        ui->feedback = sources.reason == SCREEN_CAPTURE_WAYLAND
                           ? _("O compartilhamento de tela não está disponível em sessões Wayland.")
                       : sources.reason == SCREEN_CAPTURE_NO_DISPLAY
                           ? _("Não há sessão gráfica para compartilhar a tela.")
                       : sources.reason == SCREEN_CAPTURE_NO_X11
                           ? _("Não foi possível abrir a tela X11 para compartilhar.")
                           : _("O compartilhamento de tela não está disponível neste sistema.");
        return;
    }
    if (!voice_share_captures(call, share_dialog_kind(sources.system))) {
        ui->feedback = sources.system == SCREEN_CAPTURE_PORTAL
                           ? _("Falta o plugin PipeWire do GStreamer para compartilhar a tela.")
                           : _("Esta instalação não tem a captura de tela deste sistema.");
        return;
    }
    profile_config *config = ui->connections->config;
    screen_share_config chosen =
        config
            ? config->screen_share
            : (screen_share_config){.height = 1080, .framerate = 15, .cursor = true, .audio = true};
    share_dialog_open(&ui->share, &sources, chosen.height, chosen.framerate, chosen.cursor,
                      chosen.audio, voice_share_audio(call));
}
void conversation_call_share(view *ui)
{
    voice_share_request request;
    if (!share_dialog_take(&ui->share, &request))
        return;
    /* What was chosen is how the next share starts, on this device. A file
     * that cannot be written keeps the choice for this share only. */
    int height, framerate;
    bool cursor, audio;
    share_dialog_choices(&ui->share, &height, &framerate, &cursor, &audio);
    profile_config *config = ui->connections->config;
    if (config &&
        (config->screen_share.height != height || config->screen_share.framerate != framerate ||
         config->screen_share.cursor != cursor || config->screen_share.audio != audio))
        profiles_set_screen_share(config, height, framerate, cursor, audio);
    voice_client *call = conversation_call_shown(ui) ? joined(ui) : NULL;
    if (call && request.kind == VOICE_SHARE_PORTAL) {
        /* The desktop asks what to share; the share starts with its answer. */
        portal_end(ui);
        ui->connections->screen_capture = screen_capture_ask(request.cursor);
        ui->connections->screen_capture_asking = ui->connections->screen_capture != NULL;
        ui->connections->screen_capture_request = request;
        ui->feedback = ui->connections->screen_capture
                           ? _("Escolha a tela ou janela na pergunta do sistema.")
                           : _("O sistema não ofereceu a captura de tela.");
        return;
    }
    ui->feedback = call && voice_share_start(call, &request)
                       ? _("Iniciando o compartilhamento da tela…")
                       : _("Não foi possível iniciar o compartilhamento da tela.");
}
static void activate(view *ui, call_button button)
{
    voice_client *voice = history_voice(ui->model);
    switch (button) {
    case CALL_JOIN:
        voice_join(voice, open_channel(ui));
        break;
    case CALL_MICROPHONE:
        voice_microphone_toggle();
        ui->feedback =
            voice_microphone_enabled() ? _("Microfone ativado.") : _("Microfone desativado.");
        break;
    case CALL_OUTPUT:
        voice_output_toggle();
        ui->feedback = voice_output_enabled() ? _("Áudio da chamada ativado.")
                                              : _("Áudio da chamada desativado.");
        break;
    case CALL_CHAT:
        conversation_call_toggle(ui);
        break;
    case CALL_BACK:
        collapse(ui);
        break;
    case CALL_PREVIOUS:
    case CALL_NEXT:
        step(ui, button == CALL_NEXT ? 1 : -1);
        break;
    case CALL_SHARE:
        share_toggle(ui);
        break;
    case CALL_SCREEN_AUDIO:
        voice_screen_audio_toggle();
        ui->feedback = voice_screen_audio_enabled() ? _("Áudio da tela ativado.")
                                                    : _("Áudio da tela desativado.");
        break;
    case CALL_REFRESH:
        for (size_t i = 0; i < ui->call_thumbnail_count; ++i)
            ui->call_thumbnails[i].taken = ui->call_thumbnails[i].failed = 0;
        ui->feedback = _("Atualizando as miniaturas das telas.");
        break;
    case CALL_LEAVE:
        voice_leave(joined(ui));
        break;
    default:
        break;
    }
}

/* One letter of the member's name, centered, where the picture goes. */
static void draw_initial(WINDOW *w, int y, int x, int width, int rows, const char *name)
{
    text_buffer text;
    if (!text_decode(&text, name) || !text.length)
        text_decode(&text, "?");
    /* A letter or digit first: an emoji, which the Linux console writes as
     * its :name:, only when the name has none. */
    size_t first = 0;
    while (first < text.length && !g_unichar_isalnum(text.data[first]))
        ++first;
    for (size_t k = 0; first == text.length && k < text.length; ++k)
        if (text.data[k] > ' ')
            first = k;
    text.data[0] = first < text.length ? text.data[first] : '?';
    text.length = 1;
    text.data[1] = 0;
    char initial[TEXT_UTF8_BYTES];
    if (text_encode(&text, initial)) {
        int columns = text_label(NULL, 0, 0, width, initial);
        text_label(w, y + (rows - 1) / 2, x + MAX(0, width - columns) / 2, columns, initial);
    }
}
/* heavy: thick lines, for the chosen tile. */
static void draw_box(WINDOW *w, int y, int x, int height, int width, bool heavy)
{
    if (heavy) {
        char line[3 * 256 + 1] = "";
        for (int i = 0; i < MIN(width - 2, 256); ++i)
            memcpy(line + 3 * i, "━", 4);
        text_label(w, y, x, 1, "┏");
        text_label(w, y, x + 1, width - 2, line);
        text_label(w, y, x + width - 1, 1, "┓");
        for (int row = 1; row < height - 1; ++row) {
            text_label(w, y + row, x, 1, "┃");
            text_label(w, y + row, x + width - 1, 1, "┃");
        }
        text_label(w, y + height - 1, x, 1, "┗");
        text_label(w, y + height - 1, x + 1, width - 2, line);
        text_label(w, y + height - 1, x + width - 1, 1, "┛");
        return;
    }
    mvwaddch(w, y, x, ACS_ULCORNER);
    mvwhline(w, y, x + 1, ACS_HLINE, width - 2);
    mvwaddch(w, y, x + width - 1, ACS_URCORNER);
    mvwvline(w, y + 1, x, ACS_VLINE, height - 2);
    mvwvline(w, y + 1, x + width - 1, ACS_VLINE, height - 2);
    mvwaddch(w, y + height - 1, x, ACS_LLCORNER);
    mvwhline(w, y + height - 1, x + 1, ACS_HLINE, width - 2);
    mvwaddch(w, y + height - 1, x + width - 1, ACS_LRCORNER);
}
static void draw_tile(view *ui, size_t index, int y, int x, int background)
{
    WINDOW *w = ui->body;
    const call_grid_layout *g = &ui->call_grid;
    voice_client *voice = history_voice(ui->model);
    const char *channel = open_channel(ui), *user = ui->call_users[index];
    bool selected = index == ui->call_cursor && ui->focus == CALL_GRID;
    bool speaking = voice_speaking(voice, channel, user);
    bool sharing = voice_screen_sharing(voice, channel, user) == 1;
    int muted = voice_muted(voice, channel, user);
    wattrset(w, COLOR_PAIR(background));
    for (int row = 1; row < g->tile_height - 1; ++row)
        mvwhline(w, y + row, x + 1, ' ', g->tile_width - 2);
    /* Focus outranks speaking: the selection must stay visible while people
     * talk. The chosen tile has a thick border in the selection's colours, and
     * its label row filled with them; consoles without thick lines and text
     * symbols keep the thin ones. */
    attr_t chosen = COLOR_PAIR(THEME_PANEL_ACTIVE) | A_BOLD | (theme_colors() ? 0 : A_REVERSE);
    wattrset(w, selected   ? chosen
                : speaking ? COLOR_PAIR(theme_status_pair(0x100ff00, background)) | A_BOLD
                           : COLOR_PAIR(THEME_BORDER));
    draw_box(w, y, x, g->tile_height, g->tile_width, selected && !theme_text_symbols());
    int label_background = selected ? THEME_PANEL_ACTIVE : background;
    if (selected)
        mvwhline(w, y + g->tile_height - 2, x + 1, ' ', g->tile_width - 2);
    const char *name = history_author(ui->model, user);
    int picture_rows = g->tile_height - 3, picture_columns = g->tile_width - 2;
    call_thumbnail *shot = sharing ? thumbnail(ui, user) : NULL;
    char scope[64];
    if (shot && shot->image && app_mode_get() != APP_MODE_ULTRALIGHT) {
        snprintf(scope, sizeof(scope), "call-screen:%s", user);
        icons_resource_picture(ui->icons, shot->image, scope, getbegy(w) + y + 1,
                               getbegx(w) + x + 1, picture_columns, picture_rows, background,
                               false);
    } else if (sharing) {
        /* Screens show as a label until thumbnails arrive. */
        const char *badge = icon(true, "💻", "💻", "▶", "▶", "[>]", "[>]");
        char text[128];
        snprintf(text, sizeof(text), "%s %s", badge, _("Transmitindo a tela"));
        if (text_label(NULL, 0, 0, 128, text) > picture_columns)
            snprintf(text, sizeof(text), "%s %s", badge, _("Tela"));
        if (text_label(NULL, 0, 0, 128, text) > picture_columns)
            snprintf(text, sizeof(text), "%s", badge);
        int columns = text_label(NULL, 0, 0, picture_columns, text);
        wattrset(w, COLOR_PAIR(theme_member_pair(0x1ed4245, background)) | A_BOLD);
        text_label(w, y + 1 + (picture_rows - 1) / 2, x + 1 + MAX(0, picture_columns - columns) / 2,
                   columns, text);
    } else {
        int rows = MIN(picture_rows, MAX(1, (int)(picture_columns / cell_ratio())));
        int columns = MIN(picture_columns, MAX(1, (int)(rows * cell_ratio() + 0.5)));
        int top = y + 1 + (picture_rows - rows) / 2, left = x + 1 + (picture_columns - columns) / 2;
        wattrset(w,
                 COLOR_PAIR(theme_member_pair(history_member_color(ui->model, user), background)) |
                     A_BOLD);
        draw_initial(w, top, left, columns, rows, name);
        snprintf(scope, sizeof(scope), "call:%s", user);
        icons_member_picture(ui->icons, user, false, scope, getbegy(w) + top, getbegx(w) + left,
                             columns, rows, background);
    }
    /* Label row: markers on the right, the name in what remains. */
    const char *microphone =
        muted < 0 ? NULL : icon(!muted, "[🎤]", "[🎤×]", "[●]", "[●×]", "[Mic]", "[M x]");
    int label_y = y + g->tile_height - 2, right = x + g->tile_width - 2;
    if (microphone) {
        int columns = text_label(NULL, 0, 0, 16, microphone);
        if (columns < picture_columns - 3) {
            right -= columns + 1;
            wattrset(
                w, COLOR_PAIR(theme_member_pair(muted ? 0x1ff7b72 : 0x1a0a4af, label_background)) |
                       (muted ? A_BOLD : 0) | (selected && !theme_colors() ? A_REVERSE : 0));
            text_label(w, label_y, right + 2, columns, microphone);
        }
    }
    char label[600];
    bool self = !strcmp(user, self_id(ui));
    snprintf(label, sizeof(label), "%s%s", name, self ? _(" (você)") : "");
    wattrset(w, COLOR_PAIR(theme_status_pair(speaking ? 0x100ff00 : 0x1ffffff, label_background)) |
                    (speaking || selected ? A_BOLD : 0) |
                    (selected && !theme_colors() ? A_REVERSE : 0));
    text_label(w, label_y, x + 1, MAX(1, right - x), label);
}
static void draw_live(view *ui, int background, bool focused)
{
    WINDOW *w = ui->body;
    int width = getmaxx(w);
    voice_watch_state state = joined(ui) ? voice_watch_status(joined(ui)) : VOICE_WATCH_IDLE;
    bool live =
        state == VOICE_WATCH_LIVE && !strcmp(voice_watch_publisher(joined(ui)), ui->call_expanded);
    ui->call_live_state = ui->call_live_shown ? (int)state + 8 : (int)state;
    /* First row: who is sharing, and where this screen is among the shared ones. */
    char status[128] = "";
    size_t at, count = sharers(ui, &at);
    if (state == VOICE_WATCH_FAILED)
        snprintf(status, sizeof(status), "%s", _("Sem sinal. Tentando de novo…"));
    else if (!live)
        snprintf(status, sizeof(status), "%s", _("Conectando…"));
    else if (count > 1)
        snprintf(status, sizeof(status), "%zu/%zu", at + 1, count);
    int status_columns = text_label(NULL, 0, 0, MAX(0, width / 2), status);
    char label[600];
    snprintf(label, sizeof(label), "%s %s", icon(true, "💻", "💻", "▶", "▶", "[>]", "[>]"),
             history_author(ui->model, ui->call_expanded));
    wattrset(w, COLOR_PAIR(theme_member_pair(0x1ed4245, background)) | A_BOLD);
    text_label(w, ui->history_top, 1, MAX(1, width - 3 - status_columns), label);
    wattrset(w, COLOR_PAIR(focused ? THEME_HISTORY_MUTED : THEME_PANEL_MUTED));
    text_label(w, ui->history_top, width - 1 - status_columns, status_columns, status);
    if (ui->call_live_rows < 1 || ui->call_live_columns < 1)
        return;
    if (ui->call_live_shown && app_mode_get() != APP_MODE_ULTRALIGHT) {
        icons_resource_picture(ui->icons, ui->call_live_shown, "call-live",
                               getbegy(w) + ui->call_live_top, getbegx(w) + 1,
                               ui->call_live_columns, ui->call_live_rows, background,
                               stretches(ui, ui->call_live_shown));
        return;
    }
    const char *text = state == VOICE_WATCH_FAILED
                           ? _("A transmissão não chegou. Tentando de novo…")
                           : _("Conectando à transmissão…");
    int columns = text_label(NULL, 0, 0, ui->call_live_columns, text);
    text_label(w, ui->call_live_top + (ui->call_live_rows - 1) / 2,
               1 + MAX(0, ui->call_live_columns - columns) / 2, columns, text);
}
void conversation_call_draw(view *ui)
{
    WINDOW *w = ui->body;
    if (!w)
        return;
    measure(ui);
    layout_bar(ui);
    /* The history is not painted: its clickable spans do not exist now. */
    ui->hit_count = 0;
    bool focused = ui->focus == CALL_GRID || ui->focus == CALL_BAR;
    int background = focused ? THEME_HISTORY_AREA : THEME_PANEL;
    int width = getmaxx(w);
    const call_grid_layout *g = &ui->call_grid;
    if (*ui->call_expanded)
        draw_live(ui, background, focused);
    else if (!ui->call_count || !g->columns) {
        const char *text = !ui->call_count && joined(ui) ? _("Entrando na chamada…")
                           : !ui->call_count ? _("Ninguém na chamada.")
                                             : _("Amplie o terminal para ver a chamada.");
        wattrset(w, COLOR_PAIR(focused ? THEME_HISTORY_MUTED : THEME_PANEL_MUTED));
        int columns = text_label(NULL, 0, 0, width - 4, text);
        text_label(w, ui->call_grid_top + MAX(0, ui->call_grid_height - 1) / 2,
                   MAX(2, (width - columns) / 2), columns, text);
    } else
        for (size_t i = 0; i < ui->call_count; ++i) {
            int y, x;
            if (call_grid_tile(g, ui->call_first_row, i, &y, &x))
                draw_tile(ui, i, ui->call_grid_top + y, 1 + x, background);
        }
    if (!*ui->call_expanded && g->rows > g->visible_rows && g->visible_rows > 0) {
        /* More rows than fit: say where the view is, at the grid's right edge. */
        char position[64];
        snprintf(position, sizeof(position), "%d/%d", ui->call_first_row + 1,
                 g->rows - g->visible_rows + 1);
        wattrset(w, COLOR_PAIR(focused ? THEME_HISTORY_MUTED : THEME_PANEL_MUTED));
        int columns = text_label(NULL, 0, 0, 16, position);
        text_label(w, ui->call_grid_top + ui->call_grid_height - 1, width - 1 - columns, columns,
                   position);
    }
    if (ui->call_bar_y > ui->call_grid_top + ui->call_grid_height) {
        wattrset(w, COLOR_PAIR(focused ? THEME_HISTORY_BORDER : THEME_BORDER));
        mvwhline(w, ui->call_bar_y - 1, 0, ACS_HLINE, width);
    }
    for (int i = 0; i < ui->call_button_count; ++i) {
        char label[128];
        button_label(ui, ui->call_buttons[i], ui->call_compact >> ui->call_buttons[i] & 1U, label,
                     sizeof(label));
        bool current = ui->call_buttons[i] == ui->call_focus_button;
        button_draw(w, ui->call_bar_y, ui->call_button_hits[i].x, ui->call_button_hits[i].width,
                    label,
                    current && ui->focus == CALL_BAR ? BUTTON_FOCUSED
                    : current && focused             ? BUTTON_SELECTED
                                                     : BUTTON_NORMAL,
                    BUTTON_PANEL);
    }
}

static int button_index(view *ui)
{
    for (int i = 0; i < ui->call_button_count; ++i)
        if (ui->call_buttons[i] == ui->call_focus_button)
            return i;
    return 0;
}
bool conversation_call_key(view *ui, int type, uint32_t key, bool enter)
{
    if (!conversation_call_shown(ui) || (ui->focus != CALL_GRID && ui->focus != CALL_BAR))
        return false;
    measure(ui);
    layout_bar(ui);
    if (shortcut_is(type, key, KEYMAP_CALL_MICROPHONE)) {
        activate(ui, CALL_MICROPHONE);
        return true;
    }
    if (shortcut_is(type, key, KEYMAP_CALL_OUTPUT)) {
        activate(ui, CALL_OUTPUT);
        return true;
    }
    if (shortcut_is(type, key, KEYMAP_CALL_LEAVE)) {
        activate(ui, joined(ui) ? CALL_LEAVE : CALL_JOIN);
        return true;
    }
    if (shortcut_is(type, key, KEYMAP_CALL_SHARE)) {
        if (joined(ui))
            activate(ui, CALL_SHARE);
        return true;
    }
    if (shortcut_is(type, key, KEYMAP_CALL_SCREEN_AUDIO)) {
        /* As its button: only a live screen with sound has audio to silence. */
        if (*ui->call_expanded &&
            voice_screen_audio(history_voice(ui->model), open_channel(ui), ui->call_expanded) == 1)
            activate(ui, CALL_SCREEN_AUDIO);
        return true;
    }
    if (shortcut_is(type, key, KEYMAP_CALL_REFRESH)) {
        if (!*ui->call_expanded)
            activate(ui, CALL_REFRESH);
        return true;
    }
    bool space = type == OK && key == ' ';
    if (ui->focus == CALL_BAR) {
        int at = button_index(ui);
        if (enter || space)
            activate(ui, ui->call_buttons[at]);
        else if (type == KEY_CODE_YES && (key == KEY_LEFT || key == KEY_RIGHT)) {
            at += key == KEY_RIGHT ? 1 : -1;
            if (at >= 0 && at < ui->call_button_count)
                ui->call_focus_button = ui->call_buttons[at];
            else if (at < 0)
                conversation_set_focus(ui, CHANNEL_LIST);
        } else if (type == KEY_CODE_YES && key == KEY_UP)
            conversation_set_focus(ui, CALL_GRID);
        else if (type == KEY_CODE_YES && key == KEY_DOWN && conversation_input(ui))
            conversation_set_focus(ui, MESSAGE_INPUT);
        else
            return false;
        return true;
    }
    if (*ui->call_expanded) {
        /* The live screen: ← → change it, Enter or Space go back to the grid. */
        if (enter || space)
            collapse(ui);
        else if (type == KEY_CODE_YES && (key == KEY_LEFT || key == KEY_RIGHT))
            step(ui, key == KEY_RIGHT ? 1 : -1);
        else if (type == KEY_CODE_YES && key == KEY_UP)
            conversation_set_focus(ui, CALL_VIEW_BUTTON);
        else if (type == KEY_CODE_YES && key == KEY_DOWN)
            conversation_set_focus(ui, CALL_BAR);
        else
            return type == KEY_CODE_YES &&
                   (key == KEY_PPAGE || key == KEY_NPAGE || key == KEY_HOME || key == KEY_END);
        return true;
    }
    const call_grid_layout *g = &ui->call_grid;
    size_t at = ui->call_cursor;
    if (enter || space) {
        /* A shared screen opens live; any other tile, the member's profile. */
        if (at < ui->call_count && !expand(ui, ui->call_users[at]))
            conversation_members_profile(ui, ui->call_users[at]);
        return true;
    }
    if (type != KEY_CODE_YES)
        return false;
    int columns = MAX(1, g->columns), page = MAX(1, g->visible_rows);
    bool first_column = !ui->call_count || at % (size_t)columns == 0;
    bool first_row = at < (size_t)columns,
         last_row =
             at + (size_t)columns >= ui->call_count &&
             at / (size_t)columns == (ui->call_count ? ui->call_count - 1 : 0) / (size_t)columns;
    switch (key) {
    case KEY_LEFT:
        if (first_column)
            conversation_set_focus(ui, CHANNEL_LIST);
        else
            select_tile(ui, call_grid_move(g, ui->call_count, at, -1, 0));
        return true;
    case KEY_RIGHT:
        select_tile(ui, call_grid_move(g, ui->call_count, at, 1, 0));
        return true;
    case KEY_UP:
        if (first_row)
            conversation_set_focus(ui, CALL_VIEW_BUTTON);
        else
            select_tile(ui, call_grid_move(g, ui->call_count, at, 0, -1));
        return true;
    case KEY_DOWN:
        if (last_row)
            conversation_set_focus(ui, CALL_BAR);
        else
            select_tile(ui, call_grid_move(g, ui->call_count, at, 0, 1));
        return true;
    case KEY_PPAGE:
    case KEY_NPAGE:
        select_tile(ui, call_grid_move(g, ui->call_count, at, 0, key == KEY_PPAGE ? -page : page));
        return true;
    case KEY_HOME:
        select_tile(ui, 0);
        return true;
    case KEY_END:
        if (ui->call_count)
            select_tile(ui, ui->call_count - 1);
        return true;
    default:
        return false;
    }
}
bool conversation_call_mouse(view *ui, const MEVENT *e)
{
    if (!ui->body)
        return false;
    int y = e->y, x = e->x;
    if (!wmouse_trafo(ui->body, &y, &x, false))
        return false;
    bool press = (e->bstate & (BUTTON1_PRESSED | BUTTON1_CLICKED)) != 0;
    if (y == 0 && press && conversation_call_available(ui) &&
        conversation_hit(ui->call_view_hit, x)) {
        conversation_call_toggle(ui);
        if (conversation_call_shown(ui))
            conversation_set_focus(ui, CALL_GRID);
        return true;
    }
    if (!conversation_call_shown(ui) || y < ui->history_top || y >= ui->history_top + ui->visible)
        return false;
    measure(ui);
    layout_bar(ui);
    if (*ui->call_expanded && (e->bstate & (BUTTON4_PRESSED | BUTTON5_PRESSED)))
        return true;
    if (e->bstate & (BUTTON4_PRESSED | BUTTON5_PRESSED)) {
        const call_grid_layout *g = &ui->call_grid;
        int last = MAX(0, g->rows - g->visible_rows);
        ui->call_first_row =
            CLAMP(ui->call_first_row + (e->bstate & BUTTON4_PRESSED ? -1 : 1), 0, last);
        /* Keep the selection on screen, as the wheel moves the grid. */
        size_t columns = (size_t)MAX(1, g->columns);
        size_t first = (size_t)ui->call_first_row * columns,
               end = first + (size_t)MAX(1, g->visible_rows) * columns;
        if (ui->call_cursor < first || ui->call_cursor >= end)
            select_tile(ui, MIN(ui->call_count ? ui->call_count - 1 : 0,
                                ui->call_cursor < first ? first : end - 1));
        return true;
    }
    bool menu = (e->bstate & (BUTTON3_PRESSED | BUTTON3_CLICKED)) != 0;
    if (!press && !menu)
        /* Releases and motion over the view must not start a text selection. */
        return (e->bstate & (BUTTON1_RELEASED | REPORT_MOUSE_POSITION)) != 0;
    if (y == ui->call_bar_y) {
        for (int i = 0; i < ui->call_button_count; ++i)
            if (conversation_hit(ui->call_button_hits[i], x)) {
                ui->call_focus_button = ui->call_buttons[i];
                conversation_set_focus(ui, CALL_BAR);
                if (press)
                    activate(ui, ui->call_buttons[i]);
                return true;
            }
        conversation_set_focus(ui, CALL_BAR);
        return true;
    }
    conversation_set_focus(ui, CALL_GRID);
    if (*ui->call_expanded) {
        /* A right click over the live screen goes back to the grid. */
        if (menu)
            collapse(ui);
        return true;
    }
    size_t index = call_grid_hit(&ui->call_grid, ui->call_first_row, ui->call_count,
                                 y - ui->call_grid_top, x - 1);
    if (index != SIZE_MAX) {
        select_tile(ui, index);
        char user[37];
        snprintf(user, sizeof(user), "%s", ui->call_users[index]);
        if (menu)
            conversation_members_profile(ui, user);
        else
            expand(ui, user);
    }
    return true;
}

/* Your own share: says when it starts and why it ended by itself, and keeps
 * its preview as your tile's picture. The dialog closes with the call. */
static bool share_poll(view *ui)
{
    voice_client *call = voice_active();
    if (call != history_voice(ui->model))
        call = NULL;
    int state = (int)voice_share_status(call);
    bool changed = state != ui->call_share_state;
    if (ui->connections->screen_capture_asking) {
        screen_capture_stream stream;
        screen_capture_answer answer =
            screen_capture_answered(ui->connections->screen_capture, &stream);
        voice_client *target = voice_active();
        if (target != history_voice(ui->model) || voice_get_state(target) != VOICE_CONNECTED) {
            /* The call went away, or another server is shown, while the desktop asked. */
            portal_end(ui);
            changed = true;
        } else if (answer == SCREEN_CAPTURE_GRANTED) {
            ui->connections->screen_capture_asking = false;
            ui->connections->screen_capture_request.fd = stream.fd;
            ui->connections->screen_capture_request.node = stream.node;
            ui->connections->screen_capture_request.width = stream.width;
            ui->connections->screen_capture_request.height = stream.height;
            if (voice_share_start(target, &ui->connections->screen_capture_request))
                ui->feedback = _("Iniciando o compartilhamento da tela…");
            else {
                portal_end(ui);
                ui->feedback = _("Não foi possível iniciar o compartilhamento da tela.");
            }
            state = (int)voice_share_status(call);
            changed = true;
        } else if (answer != SCREEN_CAPTURE_ASKING) {
            portal_end(ui);
            ui->feedback = answer == SCREEN_CAPTURE_DECLINED
                               ? _("Compartilhamento de tela cancelado.")
                               : _("O sistema não ofereceu a captura de tela.");
            changed = true;
        }
    } else if (ui->connections->screen_capture &&
               voice_share_status(voice_active()) == VOICE_SHARE_IDLE) {
        /* The share is over, in whichever server's call it was: the desktop
         * stops capturing. */
        portal_end(ui);
        changed = true;
    }
    if (changed) {
        if (state == VOICE_SHARE_LIVE)
            ui->feedback = _("Você está compartilhando a tela.");
        else if ((state == VOICE_SHARE_STOPPING || state == VOICE_SHARE_IDLE) &&
                 (ui->call_share_state == VOICE_SHARE_STARTING ||
                  ui->call_share_state == VOICE_SHARE_LIVE) &&
                 *voice_share_notice(call))
            ui->feedback = voice_share_notice(call);
        ui->call_share_state = state;
    }
    if (ui->share.open && (!conversation_call_shown(ui) || !joined(ui))) {
        share_dialog_close(&ui->share);
        changed = true;
    }
    voice_frame *frame = call ? voice_share_take_preview(call) : NULL;
    if (frame) {
        if (app_mode_get() != APP_MODE_ULTRALIGHT && conversation_call_shown(ui) && joined(ui)) {
            uint64_t now = 0;
            net_now_ms(&now);
            snprintf(frame->publisher, sizeof(frame->publisher), "%s", self_id(ui));
            changed |= keep_frame(ui, frame, now);
        }
        voice_frame_free(frame);
    }
    return changed;
}
static int live_pair(view *ui)
{
    return ui->focus == CALL_GRID || ui->focus == CALL_BAR ? THEME_HISTORY_AREA : THEME_PANEL;
}
static uint64_t live_interval(void)
{
    /* Kitty moves pictures cheaply; Sixel and iTerm2 send every pixel again. */
    switch (graphics_terminal_get().protocol) {
    case GRAPHICS_KITTY:
        return 33;
    case GRAPHICS_CHAFA:
    case GRAPHICS_TEXT:
        return 125;
    default:
        return 250;
    }
}
static bool live_poll(view *ui, voice_client *call, uint64_t now)
{
    bool changed = false;
    measure(ui);
    /* Kitty takes the picture compressed, so its frames are the area's own
     * pixels, up to the largest screen that is sent: text stays readable.
     * Sixel and iTerm2 write every pixel out as text and get fewer. */
    graphics_terminal terminal = graphics_terminal_get();
    bool kitty = terminal.protocol == GRAPHICS_KITTY;
    int frame_width, frame_height;
    call_grid_picture(MAX(1, ui->call_live_columns) * MAX(1, terminal.cell_width),
                      MAX(1, ui->call_live_rows) * MAX(1, terminal.cell_height), kitty ? 1920 : 640,
                      kitty ? 1080 : 360, &frame_width, &frame_height);
    if (frame_width != ui->call_live_width || frame_height != ui->call_live_height) {
        voice_watch_size(call, frame_width, frame_height);
        ui->call_live_width = frame_width;
        ui->call_live_height = frame_height;
    }
    voice_listen_screen(call, ui->call_expanded);
    voice_watch_state state = voice_watch_status(call);
    bool mine = !strcmp(voice_watch_publisher(call), ui->call_expanded);
    if (!mine || (state == VOICE_WATCH_FAILED && now >= ui->call_live_retry)) {
        /* Someone else took the subscription, or the screen did not come. */
        if (mine)
            ui->call_live_retry = now + LIVE_RETRY_MS;
        voice_watch(call, ui->call_expanded, true);
        changed = true;
    }
    int pair = live_pair(ui);
    /* Under a panel the shown frame stays: it is the one cut around the panel. */
    if (ui->call_live_next && !covered(ui) &&
        icons_resource_prepare(ui->icons, ui->call_live_next, ui->call_live_columns,
                               ui->call_live_rows, pair, stretches(ui, ui->call_live_next))) {
        media_resource_release(ui->call_live_shown);
        ui->call_live_shown = ui->call_live_next;
        ui->call_live_next = NULL;
        changed = true;
    }
    if (!ui->call_live_next && !covered(ui) && now >= ui->call_live_due) {
        voice_frame *frame = voice_watch_take(call);
        if (frame && !strcmp(frame->publisher, ui->call_expanded)) {
            ui->call_live_next = media_cache_pixels(media_view_cache(ui->media), frame->rgb,
                                                    frame->width, frame->height);
            ui->call_live_due = now + live_interval();
            if (ui->call_live_next)
                icons_resource_prepare(ui->icons, ui->call_live_next, ui->call_live_columns,
                                       ui->call_live_rows, pair, stretches(ui, ui->call_live_next));
        }
        voice_frame_free(frame);
    }
    int painted =
        ui->call_live_shown ? (int)voice_watch_status(call) + 8 : (int)voice_watch_status(call);
    return changed || painted != ui->call_live_state;
}
/* Puts the pictures that waited in their tiles, once each is ready to paint. */
static bool show_ready(view *ui)
{
    if (*ui->call_expanded || covered(ui))
        return false;
    bool changed = false;
    measure(ui);
    const call_grid_layout *g = &ui->call_grid;
    for (size_t i = 0; i < ui->call_thumbnail_count; ++i) {
        call_thumbnail *t = &ui->call_thumbnails[i];
        if (!t->next || !icons_resource_prepare(ui->icons, t->next, g->tile_width - 2,
                                                g->tile_height - 3, live_pair(ui), false))
            continue;
        media_resource_release(t->image);
        t->image = t->next;
        t->next = NULL;
        changed = true;
    }
    return changed;
}
bool conversation_call_poll(view *ui)
{
    voice_client *call = conversation_call_shown(ui) ? joined(ui) : NULL;
    bool changed = false;
    /* Members who left or stopped sharing take their thumbnail along. */
    voice_client *voice = history_voice(ui->model);
    const char *channel = *call_channel(ui) ? call_channel(ui) : "";
    for (size_t i = ui->call_thumbnail_count; i > 0; --i)
        if (!*channel ||
            voice_screen_sharing(voice, channel, ui->call_thumbnails[i - 1].user) != 1) {
            forget_thumbnail(ui, i - 1);
            changed = true;
        }
    changed |= share_poll(ui);
    changed |= show_ready(ui);
    if (*ui->call_expanded) {
        uint64_t now = 0;
        net_now_ms(&now);
        if (call && viewable(ui) && sharer(ui, ui->call_expanded))
            return live_poll(ui, call, now) || changed;
        if (call && !sharer(ui, ui->call_expanded))
            ui->feedback = _("A transmissão terminou.");
        collapse(ui);
        changed = true;
    }
    if (!call || app_mode_get() == APP_MODE_ULTRALIGHT || !voice_screens_viewable(call)) {
        if (*ui->call_capturing && call && !strcmp(voice_watch_publisher(call), ui->call_capturing))
            voice_watch_stop(call);
        ui->call_capturing[0] = 0;
        return changed;
    }
    uint64_t now = 0;
    net_now_ms(&now);
    voice_frame *frame = voice_watch_take(call);
    if (frame) {
        changed |= keep_frame(ui, frame, now);
        if (!strcmp(frame->publisher, ui->call_capturing))
            ui->call_capturing[0] = 0;
        voice_frame_free(frame);
    }
    voice_watch_state state = voice_watch_status(call);
    if (*ui->call_capturing && strcmp(voice_watch_publisher(call), ui->call_capturing))
        ui->call_capturing[0] = 0; /* Someone else asked the call for another screen. */
    if (*ui->call_capturing && state == VOICE_WATCH_FAILED) {
        call_thumbnail *t = thumbnail(ui, ui->call_capturing);
        if (!t && ui->call_thumbnail_count < CALL_TILE_LIMIT) {
            t = &ui->call_thumbnails[ui->call_thumbnail_count++];
            *t = (call_thumbnail){0};
            snprintf(t->user, sizeof(t->user), "%s", ui->call_capturing);
        }
        if (t)
            t->failed = now;
        voice_watch_stop(call);
        ui->call_capturing[0] = 0;
    }
    if (*ui->call_capturing || (state != VOICE_WATCH_IDLE && state != VOICE_WATCH_FAILED))
        return changed;
    /* The next screen whose thumbnail is missing or old, in grid order. */
    measure(ui);
    for (size_t i = 0; i < ui->call_count; ++i) {
        const char *user = ui->call_users[i];
        if (voice_screen_sharing(voice, channel, user) != 1 || !strcmp(user, self_id(ui)))
            continue;
        call_thumbnail *t = thumbnail(ui, user);
        if (t && ((t->failed && now - t->failed < THUMBNAIL_RETRY_MS) ||
                  (t->taken && now - t->taken < THUMBNAIL_MS)))
            continue;
        graphics_terminal terminal = graphics_terminal_get();
        int width = MAX(1, ui->call_grid.picture_width) * MAX(1, terminal.cell_width),
            height = MAX(1, ui->call_grid.picture_rows) * MAX(1, terminal.cell_height);
        voice_watch_size(call, MIN(width, 640), MIN(height, 360));
        if (voice_watch(call, user, false))
            snprintf(ui->call_capturing, sizeof(ui->call_capturing), "%s", user);
        break;
    }
    return changed;
}
