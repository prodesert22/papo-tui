#include "ui/components/share_dialog.h"
#include "model/text/translation.h"
#include "ui/components/button.h"
#include "ui/components/theme.h"
#include "ui/input/mouse.h"
#include "ui/input/text.h"
#include <glib.h>
#include <stdio.h>
#include <string.h>

static const int HEIGHTS[] = {720, 1080}, WIDTHS[] = {1280, 1920}, RATES[] = {5, 15, 30};
#define SOURCE_ROW 3

voice_share_kind share_dialog_kind(screen_capture_system system)
{
    switch (system) {
    case SCREEN_CAPTURE_X11:
        return VOICE_SHARE_X11;
    case SCREEN_CAPTURE_PORTAL:
        return VOICE_SHARE_PORTAL;
    case SCREEN_CAPTURE_WINDOWS:
        return VOICE_SHARE_WINDOWS;
    case SCREEN_CAPTURE_MACOS:
        return VOICE_SHARE_MACOS;
    default:
        return VOICE_SHARE_TEST;
    }
}
void share_dialog_open(share_dialog *d, const screen_capture_sources *sources, int height,
                       int framerate, bool cursor, bool audio, bool audio_offered)
{
    if (!sources || (!sources->count && sources->system != SCREEN_CAPTURE_PORTAL))
        return;
    d->sources = *sources;
    d->quality = height == 720 ? 0 : 1;
    d->rate = framerate == 5 ? 0 : framerate == 30 ? 2 : 1;
    d->cursor = cursor;
    d->audio = audio;
    d->audio_offered = audio_offered;
    /* The primary monitor, when the system tells which it is. */
    d->source = 0;
    for (size_t i = 0; i < sources->count; ++i)
        if (sources->areas[i].primary && !sources->areas[i].whole)
            d->source = i;
    d->focus = sources->count ? SHARE_FOCUS_SOURCES : SHARE_FOCUS_QUALITY;
    d->chosen = false;
    d->open = true;
}
void share_dialog_choices(const share_dialog *d, int *height, int *framerate, bool *cursor,
                          bool *audio)
{
    *height = HEIGHTS[CLAMP(d->quality, 0, 1)];
    *framerate = RATES[CLAMP(d->rate, 0, 2)];
    *cursor = d->cursor;
    *audio = d->audio;
}
void share_dialog_close(share_dialog *d)
{
    d->open = false;
    if (d->window) {
        delwin(d->window);
        d->window = NULL;
    }
}
void share_dialog_destroy(share_dialog *d)
{
    share_dialog_close(d);
}
bool share_dialog_take(share_dialog *d, voice_share_request *request)
{
    bool asked = d->sources.system == SCREEN_CAPTURE_PORTAL;
    if (!d->chosen || (!asked && d->source >= d->sources.count))
        return false;
    d->chosen = false;
    static const screen_capture_area none = {0};
    const screen_capture_area *area = asked ? &none : &d->sources.areas[d->source];
    *request = (voice_share_request){.kind = share_dialog_kind(d->sources.system),
                                     .fd = -1,
                                     .monitor = area->monitor,
                                     .x = area->x,
                                     .y = area->y,
                                     .width = area->width,
                                     .height = area->height,
                                     .cursor = d->cursor,
                                     .audio = d->audio && d->audio_offered,
                                     .max_width = WIDTHS[d->quality],
                                     .max_height = HEIGHTS[d->quality],
                                     .framerate = RATES[d->rate]};
    snprintf(request->display, sizeof(request->display), "%s", d->sources.display);
    return true;
}
static void choose(share_dialog *d)
{
    d->chosen = true;
    share_dialog_close(d);
}
static void step_focus(share_dialog *d, int delta)
{
    d->focus = (share_dialog_focus)((d->focus + SHARE_FOCUS_COUNT + delta) % SHARE_FOCUS_COUNT);
    /* Nothing to choose in a list the desktop will show itself. */
    if (d->focus == SHARE_FOCUS_SOURCES && !d->sources.count)
        d->focus = delta < 0 ? SHARE_FOCUS_CANCEL : SHARE_FOCUS_QUALITY;
    /* Nor in an option the system cannot honor. */
    if (d->focus == SHARE_FOCUS_AUDIO && !d->audio_offered)
        d->focus = delta < 0 ? SHARE_FOCUS_CURSOR : SHARE_FOCUS_START;
}
/* Rows of the list, or of the note in its place. */
static int source_rows(const share_dialog *d)
{
    return d->sources.count ? (int)d->sources.count : 2;
}
/* The blank row above the buttons. The sound's option adds a row of its own, so
 * the blank one goes where the terminal has no room for both: the dialog then
 * fits the same smallest terminal as without that option. */
static bool spaced(const share_dialog *d)
{
    return !d->audio_offered || LINES >= SOURCE_ROW + source_rows(d) + 7 + 1 + 2;
}
/* Row of the buttons, relative to the first option's. */
static int button_row(const share_dialog *d)
{
    return 3 + (d->audio_offered ? 1 : 0) + (spaced(d) ? 1 : 0);
}
static void adjust(share_dialog *d, int delta)
{
    if (d->focus == SHARE_FOCUS_QUALITY)
        d->quality = CLAMP(d->quality + delta, 0, 1);
    else if (d->focus == SHARE_FOCUS_RATE)
        d->rate = CLAMP(d->rate + delta, 0, 2);
    else if (d->focus == SHARE_FOCUS_START && delta > 0)
        d->focus = SHARE_FOCUS_CANCEL;
    else if (d->focus == SHARE_FOCUS_CANCEL && delta < 0)
        d->focus = SHARE_FOCUS_START;
}
static bool within(int x, int start, int width)
{
    return width > 0 && x >= start && x < start + width;
}
static void click(share_dialog *d, int y, int x)
{
    int rows = source_rows(d), options = SOURCE_ROW + rows + 1;
    if (y >= SOURCE_ROW && y < SOURCE_ROW + (int)d->sources.count) {
        d->source = (size_t)(y - SOURCE_ROW);
        d->focus = SHARE_FOCUS_SOURCES;
    } else if (y == options) {
        for (int i = 0; i < 2; ++i)
            if (within(x, d->quality_x[i], d->quality_width[i])) {
                d->quality = i;
                d->focus = SHARE_FOCUS_QUALITY;
            }
    } else if (y == options + 1) {
        for (int i = 0; i < 3; ++i)
            if (within(x, d->rate_x[i], d->rate_width[i])) {
                d->rate = i;
                d->focus = SHARE_FOCUS_RATE;
            }
    } else if (y == options + 2 && within(x, 2, d->cursor_width)) {
        d->cursor = !d->cursor;
        d->focus = SHARE_FOCUS_CURSOR;
    } else if (d->audio_offered && y == options + 3 && within(x, 2, d->audio_width)) {
        d->audio = !d->audio;
        d->focus = SHARE_FOCUS_AUDIO;
    } else if (y == options + button_row(d)) {
        if (within(x, d->start_x, d->start_width))
            choose(d);
        else if (within(x, d->cancel_x, d->cancel_width))
            share_dialog_close(d);
    }
}
bool share_dialog_key(share_dialog *d, int type, uint32_t key)
{
    if (!d->open)
        return false;
    if (type == OK && key == 27) {
        share_dialog_close(d);
        return true;
    }
    if (type == KEY_CODE_YES && key == KEY_MOUSE) {
        MEVENT event;
        if (ui_mouse_get(&event) != OK || !d->window)
            return true;
        int y = event.y, x = event.x;
        bool press = (event.bstate & (BUTTON1_CLICKED | BUTTON1_PRESSED)) != 0;
        if (!wmouse_trafo(d->window, &y, &x, false)) {
            if (press)
                share_dialog_close(d);
        } else if ((event.bstate & (BUTTON4_PRESSED | BUTTON5_PRESSED)) && d->sources.count) {
            size_t last = d->sources.count - 1;
            if (event.bstate & BUTTON4_PRESSED)
                d->source = d->source ? d->source - 1 : 0;
            else
                d->source = d->source < last ? d->source + 1 : last;
        } else if (press)
            click(d, y, x);
        return true;
    }
    if ((type == OK && (key == '\r' || key == '\n')) ||
        (type == KEY_CODE_YES && key == KEY_ENTER)) {
        if (d->focus == SHARE_FOCUS_CANCEL)
            share_dialog_close(d);
        else
            choose(d);
        return true;
    }
    if ((type == OK && key == '\t') || (type == KEY_CODE_YES && key == KEY_BTAB)) {
        step_focus(d, type == OK ? 1 : -1);
        return true;
    }
    if (type == OK && key == ' ') {
        if (d->focus == SHARE_FOCUS_CURSOR)
            d->cursor = !d->cursor;
        else if (d->focus == SHARE_FOCUS_AUDIO)
            d->audio = !d->audio;
        else if (d->focus == SHARE_FOCUS_START)
            choose(d);
        else if (d->focus == SHARE_FOCUS_CANCEL)
            share_dialog_close(d);
        return true;
    }
    if (type != KEY_CODE_YES)
        return true;
    if (key == KEY_UP || key == KEY_DOWN) {
        int delta = key == KEY_UP ? -1 : 1;
        /* Inside the list the arrows choose; at its ends they leave it. */
        if (d->focus == SHARE_FOCUS_SOURCES &&
            ((delta < 0 && d->source > 0) || (delta > 0 && d->source + 1 < d->sources.count)))
            d->source = (size_t)((int)d->source + delta);
        else if (d->focus == SHARE_FOCUS_CANCEL && delta < 0)
            d->focus = d->audio_offered ? SHARE_FOCUS_AUDIO : SHARE_FOCUS_CURSOR;
        else if (!(d->focus == SHARE_FOCUS_SOURCES && delta < 0) &&
                 !(d->focus == SHARE_FOCUS_QUALITY && delta < 0 && !d->sources.count) &&
                 !(d->focus >= SHARE_FOCUS_START && delta > 0))
            step_focus(d, delta);
    } else if (key == KEY_LEFT || key == KEY_RIGHT)
        adjust(d, key == KEY_LEFT ? -1 : 1);
    else if (key == KEY_HOME && d->focus == SHARE_FOCUS_SOURCES)
        d->source = 0;
    else if (key == KEY_END && d->focus == SHARE_FOCUS_SOURCES && d->sources.count)
        d->source = d->sources.count - 1;
    return true;
}

static int option(WINDOW *w, int y, int x, const char *label, bool chosen, bool focused, int *at,
                  int *width)
{
    char text[64];
    snprintf(text, sizeof(text), chosen ? "[%s]" : " %s ", label);
    int columns = text_label(NULL, 0, 0, 32, text);
    *at = x;
    *width = columns;
    wattrset(w, chosen && focused ? COLOR_PAIR(THEME_FOCUSED) | A_BOLD
                : chosen          ? COLOR_PAIR(THEME_PANEL_ACCENT) | A_BOLD
                                  : COLOR_PAIR(THEME_PANEL_MUTED));
    text_label(w, y, x, columns, text);
    return x + columns + 1;
}
WINDOW *share_dialog_draw(share_dialog *d)
{
    if (!d->open)
        return NULL;
    int rows = source_rows(d), height = SOURCE_ROW + rows + 1 + button_row(d) + 2;
    int width = COLS - 4 < 58 ? COLS - 4 : 58;
    if (COLS < 40 || LINES < height + 2)
        return NULL;
    int top = (LINES - height) / 2, left = (COLS - width) / 2;
    if (d->window && (getmaxx(d->window) != width || getmaxy(d->window) != height ||
                      getbegy(d->window) != top || getbegx(d->window) != left)) {
        delwin(d->window);
        d->window = NULL;
    }
    if (!d->window)
        d->window = newwin(height, width, top, left);
    if (!d->window)
        return NULL;
    WINDOW *w = d->window;
    wbkgd(w, COLOR_PAIR(THEME_PANEL));
    werase(w);
    wattrset(w, COLOR_PAIR(THEME_BORDER));
    box(w, 0, 0);
    wattrset(w, COLOR_PAIR(THEME_PANEL_ACCENT) | A_BOLD);
    text_label(w, 1, 2, width - 4, _("Compartilhar tela"));
    wattrset(w, COLOR_PAIR(THEME_PANEL_MUTED));
    text_label(w, 2, 2, width - 4, _("O que compartilhar:"));
    if (!d->sources.count) {
        wattrset(w, COLOR_PAIR(THEME_PANEL));
        text_label(w, SOURCE_ROW, 2, width - 4, _("O sistema pergunta qual tela ou janela"));
        text_label(w, SOURCE_ROW + 1, 2, width - 4, _("compartilhar depois de [Compartilhar]."));
    }
    for (int i = 0; i < (int)d->sources.count; ++i) {
        const screen_capture_area *area = &d->sources.areas[i];
        bool selected = (size_t)i == d->source;
        char label[192], size[48];
        snprintf(size, sizeof(size), "%d×%d", area->width, area->height);
        const char *name = *area->name                                ? area->name
                           : d->sources.count > 1                     ? _("Todas as telas")
                           : d->sources.system == SCREEN_CAPTURE_TEST ? _("Tela de teste")
                                                                      : _("Tela inteira");
        snprintf(label, sizeof(label), "%s %s · %s%s", selected ? ">" : " ", name, size,
                 area->primary && !area->whole && d->sources.count > 1 ? _(" (principal)") : "");
        wattrset(w, selected && d->focus == SHARE_FOCUS_SOURCES ? COLOR_PAIR(THEME_FOCUSED) | A_BOLD
                    : selected ? COLOR_PAIR(THEME_PANEL_ACCENT) | A_BOLD
                               : COLOR_PAIR(THEME_PANEL));
        if (selected && d->focus == SHARE_FOCUS_SOURCES)
            mvwhline(w, SOURCE_ROW + i, 2, ' ', width - 4);
        text_label(w, SOURCE_ROW + i, 2, width - 4, label);
    }
    int y = SOURCE_ROW + rows + 1;
    wattrset(w, COLOR_PAIR(d->focus == SHARE_FOCUS_QUALITY ? THEME_PANEL : THEME_PANEL_MUTED));
    int x = 2 + text_label(w, y, 2, 20, _("Qualidade:")) + 1;
    for (int i = 0; i < 2; ++i) {
        char label[16];
        snprintf(label, sizeof(label), "%dp", HEIGHTS[i]);
        x = option(w, y, x, label, i == d->quality, d->focus == SHARE_FOCUS_QUALITY,
                   &d->quality_x[i], &d->quality_width[i]);
    }
    wattrset(w, COLOR_PAIR(d->focus == SHARE_FOCUS_RATE ? THEME_PANEL : THEME_PANEL_MUTED));
    x = 2 + text_label(w, y + 1, 2, 24, _("Quadros por segundo:")) + 1;
    for (int i = 0; i < 3; ++i) {
        char label[16];
        snprintf(label, sizeof(label), "%d", RATES[i]);
        x = option(w, y + 1, x, label, i == d->rate, d->focus == SHARE_FOCUS_RATE, &d->rate_x[i],
                   &d->rate_width[i]);
    }
    char pointer[128];
    snprintf(pointer, sizeof(pointer), "[%s] %s", d->cursor ? "x" : " ", _("Mostrar o cursor"));
    wattrset(w, d->focus == SHARE_FOCUS_CURSOR ? COLOR_PAIR(THEME_FOCUSED) | A_BOLD
                                               : COLOR_PAIR(THEME_PANEL));
    d->cursor_width = text_label(w, y + 2, 2, width - 4, pointer);
    d->audio_width = 0;
    if (d->audio_offered) {
        char sound[128];
        snprintf(sound, sizeof(sound), "[%s] %s", d->audio ? "x" : " ",
                 _("Compartilhar o áudio do computador"));
        wattrset(w, d->focus == SHARE_FOCUS_AUDIO ? COLOR_PAIR(THEME_FOCUSED) | A_BOLD
                                                  : COLOR_PAIR(THEME_PANEL));
        d->audio_width = text_label(w, y + 3, 2, width - 4, sound);
    }
    const char *start = _("[Compartilhar]"), *cancel = _("[Cancelar]");
    d->start_x = 2;
    d->start_width = text_label(NULL, 0, 0, 24, start);
    d->cancel_width = text_label(NULL, 0, 0, 24, cancel);
    d->cancel_x = width - 2 - d->cancel_width;
    int buttons = y + button_row(d);
    button_draw(w, buttons, d->start_x, d->start_width, start,
                d->focus == SHARE_FOCUS_START ? BUTTON_FOCUSED : BUTTON_SELECTED, BUTTON_PANEL);
    button_draw(w, buttons, d->cancel_x, d->cancel_width, cancel,
                d->focus == SHARE_FOCUS_CANCEL ? BUTTON_FOCUSED : BUTTON_NORMAL, BUTTON_PANEL);
    wattrset(w, COLOR_PAIR(THEME_PANEL_MUTED));
    text_label(w, buttons + 1, 2, width - 4,
               _("↑↓ escolhe · ←→ ajusta · Tab · Enter compartilha · Esc"));
    wnoutrefresh(w);
    return w;
}
