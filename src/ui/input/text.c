#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#include "ui/input/text.h"
#include "app/test_sync.h"
#include "model/text/emoji_catalog.h"
#include "model/text/markdown.h"
#include "model/text/translation.h"
#ifdef _WIN32
#include "platform/runtime.h"
#endif
#include "platform/unicode.h"
#include "ui/components/theme.h"
#include "ui/input/mouse.h"
#include "ui/input/shortcuts.h"
#include <stdint.h>

#include <glib.h>
#include <limits.h>
#include <linebreak.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>
#include <wordbreak.h>

void text_input_init(void)
{
#ifndef _WIN32
    /* VTE and xterm toggle the erase code for Ctrl+Backspace: when Backspace
     * is ^? (0x7f) the modified key arrives as ^H (0x08), and vice versa.
     * Register that alternate code as Ctrl+Backspace so ordinary Backspace
     * still deletes one character. Terminals with another erase character do
     * not distinguish the keys; Ctrl+W remains available. */
    int erase = erasechar();
    if (erase == 0x08)
        define_key("\177", TEXT_CTRL_BACKSPACE);
    else if (erase == 0x7f)
        define_key("\010", TEXT_CTRL_BACKSPACE);
#endif
    define_key("\033[I", TEXT_FOCUS_IN);
    define_key("\033[O", TEXT_FOCUS_OUT);
    for (int flags = 0; flags < 32; ++flags) {
        char sequence[24];
        snprintf(sequence, sizeof(sequence), "\033[?%du", flags);
        define_key(sequence, TEXT_KEYBOARD_SUPPORTED);
    }
    init_graphemebreak();
    init_wordbreak();
    define_key("\033[200~", TEXT_PASTE_START);
    define_key("\033[201~", TEXT_PASTE_END);
    /* ncurses owns sequence decoding. CSI-u disambiguates Ctrl+Shift+C from
     * Ctrl+C; accept xterm's modifyOtherKeys encoding as well. CapsLock and
     * NumLock add 64/128 to the modifier; neither changes the intended key. */
    for (int locks = 0; locks <= 192; locks += 64)
        for (int ascii = 32; ascii <= 126; ++ascii)
            for (int modifier = 5; modifier <= 6; ++modifier) {
                int key = TEXT_IGNORED;
                if ((ascii >= 'a' && ascii <= 'z') || (ascii >= 'A' && ascii <= 'Z') ||
                    (ascii >= '[' && ascii <= '_') || ascii == '@' || ascii == ' ')
                    key = TEXT_CONTROL_BASE + (ascii & 31);
                if (modifier == 6 && (ascii == 'c' || ascii == 'C'))
                    key = TEXT_COPY;
                if (ascii == '/')
                    key = TEXT_CONTROL_BASE + 31; /* Ctrl+/ has the legacy Ctrl+_ value. */
                char sequence[32];
                snprintf(sequence, sizeof(sequence), "\033[%d;%du", ascii, modifier + locks);
                define_key(sequence, key);
                snprintf(sequence, sizeof(sequence), "\033[27;%d;%d~", modifier + locks, ascii);
                define_key(sequence, key);
            }
    const int codes[] = {27, 13, 9, 127};
    for (size_t i = 0; i < sizeof(codes) / sizeof(codes[0]); ++i) {
        char sequence[32];
        int key = codes[i] == 127 ? KEY_BACKSPACE : TEXT_CONTROL_BASE + codes[i];
        snprintf(sequence, sizeof(sequence), "\033[%du", codes[i]);
        define_key(sequence, key);
        for (int locks = 0; locks <= 192; locks += 64) {
            snprintf(sequence, sizeof(sequence), "\033[%d;%du", codes[i], 1 + locks);
            define_key(sequence, key);
            if (codes[i] == 9) {
                snprintf(sequence, sizeof(sequence), "\033[9;%du", 2 + locks);
                define_key(sequence, KEY_BTAB);
            }
        }
    }
    for (int locks = 0; locks <= 192; locks += 64) {
        char sequence[32];
        snprintf(sequence, sizeof(sequence), "\033[13;%du", 2 + locks);
        define_key(sequence, TEXT_SHIFT_ENTER);
        snprintf(sequence, sizeof(sequence), "\033[27;%d;13~", 2 + locks);
        define_key(sequence, TEXT_SHIFT_ENTER);
        snprintf(sequence, sizeof(sequence), "\033[57414;%du", 2 + locks);
        define_key(sequence, TEXT_SHIFT_ENTER);
    }
    for (int locks = 0; locks <= 192; locks += 64) {
        char sequence[32];
        snprintf(sequence, sizeof(sequence), "\033[127;%du", 5 + locks);
        define_key(sequence, TEXT_CTRL_BACKSPACE);
        snprintf(sequence, sizeof(sequence), "\033[27;%d;127~", 5 + locks);
        define_key(sequence, TEXT_CTRL_BACKSPACE);
    }
    /* Kitty's protocol reports Command+Backspace (Super) as CSI 127 ; 1+8 u. */
    for (int locks = 0; locks <= 192; locks += 64) {
        char sequence[32];
        snprintf(sequence, sizeof(sequence), "\033[127;%du", 9 + locks);
        define_key(sequence, TEXT_SUPER_BACKSPACE);
    }
    define_key("\033[27;2;9~", KEY_BTAB);
    /* What most terminals send for Shift+Tab, also the Linux console's keymap,
     * whose description names another sequence and leaves this one unnamed. */
    define_key("\033[Z", KEY_BTAB);
    const char suffix[] = "DCABHF";
    const int modifiers[] = {1, 2, 5, 6};
    const int plain_keys[] = {KEY_LEFT, KEY_RIGHT, KEY_UP, KEY_DOWN, KEY_HOME, KEY_END};
    const int keypad_directions[] = {57417, 57418, 57419, 57420, 57423, 57424};
    for (int locks = 0; locks <= 192; locks += 64)
        for (int group = 0; group < 4; ++group)
            for (int direction = 0; direction < 6; ++direction) {
                int key =
                    group ? TEXT_SHIFT_LEFT + (group - 1) * 6 + direction : plain_keys[direction];
                char sequence[24];
                snprintf(sequence, sizeof(sequence), "\033[1;%d%c", modifiers[group] + locks,
                         suffix[direction]);
                define_key(sequence, key);
                snprintf(sequence, sizeof(sequence), "\033[%d;%du", keypad_directions[direction],
                         modifiers[group] + locks);
                define_key(sequence, key);
                if (!group && !locks) {
                    snprintf(sequence, sizeof(sequence), "\033[%du", keypad_directions[direction]);
                    define_key(sequence, key);
                }
                if (direction >= 4) {
                    snprintf(sequence, sizeof(sequence), "\033[%d;%d~", direction == 4 ? 1 : 4,
                             modifiers[group] + locks);
                    define_key(sequence, key);
                    snprintf(sequence, sizeof(sequence), "\033[%d;%d~", direction == 4 ? 7 : 8,
                             modifiers[group] + locks);
                    define_key(sequence, key);
                }
            }
    /* Alt+arrows: xterm-style modifier 3, also with Kitty's keypad codes. The
     * Esc-prefixed form of rxvt is not registered: it is the same input as Esc
     * pressed just before an arrow, which must keep closing or going back. */
    const int alt_keys[] = {TEXT_ALT_LEFT, TEXT_ALT_RIGHT, TEXT_ALT_UP, TEXT_ALT_DOWN};
    for (int direction = 0; direction < 4; ++direction) {
        char sequence[24];
        for (int locks = 0; locks <= 192; locks += 64) {
            snprintf(sequence, sizeof(sequence), "\033[1;%d%c", 3 + locks, suffix[direction]);
            define_key(sequence, alt_keys[direction]);
            snprintf(sequence, sizeof(sequence), "\033[%d;%du", keypad_directions[direction],
                     3 + locks);
            define_key(sequence, alt_keys[direction]);
        }
    }
#ifdef __APPLE__
    /* macOS terminals send Option+Left and Option+Right as ESC b and ESC f, readline's word
     * motions, while Option+Up and Option+Down arrive as Alt arrows; the letter was typed instead.
     * Esc and a letter pressed by hand come further apart than the escape delay (25 ms). */
    define_key("\033b", TEXT_ALT_LEFT);
    define_key("\033f", TEXT_ALT_RIGHT);
#endif
    /* Disambiguation also gives non-text keypad keys their own CSI-u codes. */
    const int keypad_codes[] = {57414, 57421, 57422, 57425, 57426};
    const int keypad_keys[] = {KEY_ENTER, KEY_PPAGE, KEY_NPAGE, KEY_IC, KEY_DC};
    for (size_t i = 0; i < sizeof(keypad_codes) / sizeof(keypad_codes[0]); ++i) {
        char sequence[32];
        snprintf(sequence, sizeof(sequence), "\033[%du", keypad_codes[i]);
        define_key(sequence, keypad_keys[i]);
        for (int locks = 0; locks <= 192; locks += 64) {
            snprintf(sequence, sizeof(sequence), "\033[%d;%du", keypad_codes[i], 1 + locks);
            define_key(sequence, keypad_keys[i]);
        }
    }
    const int numbers[] = {2, 3, 5, 6, 11, 12, 13, 14, 15, 17, 18, 19, 20, 21, 23, 24};
    const int keys[] = {KEY_IC,   KEY_DC,    KEY_PPAGE, KEY_NPAGE, KEY_F(1), KEY_F(2),
                        KEY_F(3), KEY_F(4),  KEY_F(5),  KEY_F(6),  KEY_F(7), KEY_F(8),
                        KEY_F(9), KEY_F(10), KEY_F(11), KEY_F(12)};
    for (size_t i = 0; i < sizeof(numbers) / sizeof(numbers[0]); ++i)
        for (int locks = 0; locks <= 192; locks += 64) {
            char sequence[32];
            snprintf(sequence, sizeof(sequence), "\033[%d;%d~", numbers[i], 1 + locks);
            define_key(sequence, keys[i]);
        }
    /* Shift+PageUp/PageDown scroll a full page where the terminal reports the
     * modified key: xterm's modifyOtherKeys and Kitty keep the legacy page
     * numbering with a modifier, as CSI ~ or CSI u. */
    const int page_numbers[] = {5, 6};
    const int page_codes[] = {57421, 57422};
    const int page_keys[] = {TEXT_SHIFT_PAGE_UP, TEXT_SHIFT_PAGE_DOWN};
    for (size_t i = 0; i < sizeof(page_numbers) / sizeof(page_numbers[0]); ++i)
        for (int locks = 0; locks <= 192; locks += 64) {
            char sequence[32];
            snprintf(sequence, sizeof(sequence), "\033[%d;%d~", page_numbers[i], 2 + locks);
            define_key(sequence, page_keys[i]);
            snprintf(sequence, sizeof(sequence), "\033[%d;%du", page_codes[i], 2 + locks);
            define_key(sequence, page_keys[i]);
        }
    for (int i = 0; i < 4; ++i)
        for (int locks = 0; locks <= 192; locks += 64) {
            char sequence[32];
            snprintf(sequence, sizeof(sequence), "\033[1;%d%c", 1 + locks, "PQRS"[i]);
            define_key(sequence, KEY_F(i + 1));
        }
}
static bool focus_known, terminal_focused, input_active, keyboard_active;
static bool keyboard_events_requested, keyboard_events_active, event_keys_defined;
/* The terminal reports press, repeat and release events only while
 * push-to-talk needs the release. Every registered key then needs its
 * event-type variants, and ncurses compares each definition against the whole
 * keymap, so the variants are added the first time the mode is requested
 * instead of on every start. */
static void define_event_key(int code, const char *sequence)
{
    size_t length = strlen(sequence);
    if (length < 4 || length >= 60 || sequence[0] != 27 || sequence[1] != '[' ||
        strchr(sequence, ':') || sequence[2] < '0' || sequence[2] > '9')
        return;
    char last = sequence[length - 1];
    if (last != 'u' && last != '~' && (last < 'A' || last > 'Z'))
        return;
    char extended[80];
    for (int event = 1; event <= 3; ++event) {
        snprintf(extended, sizeof(extended), "%.*s%s:%d%c", (int)length - 1, sequence,
                 strchr(sequence, ';') ? "" : ";1", event, last);
        define_key(extended, event == 3 ? TEXT_IGNORED : code);
    }
}
static void define_event_keys(void)
{
    if (event_keys_defined)
        return;
    event_keys_defined = true;
    /* Ordinary keys keep their code for press and repeat; the release is
     * consumed so that its tail never reaches the editor as text. */
    for (int code = KEY_MIN; code < TEXT_CONTROL_BASE + 32; ++code)
        for (int occurrence = 0;; ++occurrence) {
            char *sequence = keybound(code, occurrence);
            if (!sequence)
                break;
            define_event_key(code, sequence);
            free(sequence);
        }
}

/* Push-to-talk mappings are temporary: while a call is active the chosen
 * combination must reach the conversation loop as press/release events, then
 * ordinary text editing has to regain the same sequences. Keep every
 * sequence defined here so changing the binding can remove and rebuild it.
 * Command keys the base decoder cannot tell apart (Alt+letter,
 * Ctrl+Shift+letter, Ctrl+digit, modified function keys) are registered the
 * same way, each to its own TEXT_BINDING_BASE code; push-to-talk is applied
 * after them, so it keeps priority during calls. */
#define PTT_SEQUENCE_LIMIT 96
#define BINDING_SEQUENCE_LIMIT 1024
#define BINDING_LIMIT (TEXT_BINDING_END - TEXT_BINDING_BASE)
typedef struct {
    char text[64];
} ptt_sequence;
typedef struct {
    ptt_sequence *items;
    size_t count, limit;
} sequence_table;
static ptt_sequence ptt_sequences[PTT_SEQUENCE_LIMIT];
static ptt_sequence binding_sequences[BINDING_SEQUENCE_LIMIT];
static sequence_table ptt_table = {ptt_sequences, 0, PTT_SEQUENCE_LIMIT};
static sequence_table binding_table = {binding_sequences, 0, BINDING_SEQUENCE_LIMIT};
/* Where the generator below stores, and the codes it gives each event. */
static sequence_table *store_table = &ptt_table;
static int target_press = TEXT_PTT_PRESS, target_repeat = TEXT_IGNORED,
           target_release = TEXT_PTT_RELEASE;
static key_binding ptt_binding;
static bool ptt_configured;
static key_binding bindings[BINDING_LIMIT];
static size_t binding_count;
/* A legacy terminal repeats the control byte while the key is held. Suppress
 * those repeats so a held key performs one toggle instead of switching the
 * microphone on and off at the keyboard repeat rate. */
#define PTT_TOGGLE_REPEAT_US (600 * 1000)
static int64_t ptt_toggle_last;

typedef struct {
    bool active, pushed, have;
    key_binding binding;
} capture_state;
static capture_state capture;

static void ptt_store(const char *sequence, int code)
{
    sequence_table *table = store_table;
    size_t length = sequence ? strlen(sequence) : 0;
    if (!length || length >= sizeof(table->items[0].text) || table->count >= table->limit)
        return;
    for (size_t i = 0; i < table->count; ++i)
        if (!strcmp(table->items[i].text, sequence)) {
            /* Generic event definitions may have overwritten this sequence. */
            define_key(sequence, code);
            return;
        }
    define_key(sequence, code);
    snprintf(table->items[table->count++].text, sizeof(table->items[0].text), "%s", sequence);
}

static void sequences_remove(sequence_table *table)
{
    for (size_t i = 0; i < table->count; ++i)
        define_key(table->items[i].text, 0);
    table->count = 0;
}

static void bindings_apply(void);
/* Recreates the base definitions a registration replaced, including their
 * event-type variants, then the command keys. text_input_init() holds the
 * base definitions. */
static void base_rebuild(void)
{
    event_keys_defined = false;
    text_input_init();
    if (keyboard_events_requested)
        define_event_keys();
    bindings_apply();
}

static void ptt_clear(void)
{
    sequences_remove(&ptt_table);
    ptt_toggle_last = 0;
    if (!ptt_configured)
        return;
    ptt_configured = false;
    base_rebuild();
}

static void ptt_add_csi_u_events(unsigned code, unsigned modifiers)
{
    unsigned modifier = modifiers + 1;
    char sequence[64];
    snprintf(sequence, sizeof(sequence), "\033[%u;%uu", code, modifier);
    ptt_store(sequence, target_press);
    snprintf(sequence, sizeof(sequence), "\033[%u;%u:1u", code, modifier);
    ptt_store(sequence, target_press);
    snprintf(sequence, sizeof(sequence), "\033[%u;%u:2u", code, modifier);
    ptt_store(sequence, target_repeat);
    snprintf(sequence, sizeof(sequence), "\033[%u;%u:3u", code, modifier);
    ptt_store(sequence, target_release);
}

static void ptt_add_tilde_events(unsigned number, unsigned modifiers)
{
    unsigned modifier = modifiers + 1;
    char sequence[64];
    if (modifiers)
        snprintf(sequence, sizeof(sequence), "\033[%u;%u~", number, modifier);
    else
        snprintf(sequence, sizeof(sequence), "\033[%u~", number);
    ptt_store(sequence, target_press);
    for (unsigned event = 1; event <= 3; ++event) {
        snprintf(sequence, sizeof(sequence), "\033[%u;%u:%u~", number, modifier, event);
        ptt_store(sequence, event == 3   ? target_release
                            : event == 2 ? target_repeat
                                         : target_press);
    }
}

static void ptt_add_final_events(unsigned number, unsigned modifiers, char final)
{
    unsigned modifier = modifiers + 1;
    char sequence[64];
    if (number == 1 && !modifiers)
        snprintf(sequence, sizeof(sequence), "\033[%c", final);
    else
        snprintf(sequence, sizeof(sequence), "\033[%u;%u%c", number, modifier, final);
    ptt_store(sequence, target_press);
    for (unsigned event = 1; event <= 3; ++event) {
        snprintf(sequence, sizeof(sequence), "\033[%u;%u:%u%c", number, modifier, event, final);
        ptt_store(sequence, event == 3   ? target_release
                            : event == 2 ? target_repeat
                                         : target_press);
    }
}

static unsigned shifted_character(unsigned code)
{
    if (code >= 'a' && code <= 'z')
        return code - 'a' + 'A';
    static const char pairs[] = "1!2@3#4$5%6^7&8*9(0)-_=+[{]}\\|;:'\",<.>/?`~";
    for (size_t i = 0; pairs[i] && pairs[i + 1]; i += 2)
        if ((unsigned char)pairs[i] == code)
            return (unsigned char)pairs[i + 1];
    return code;
}

static bool unshifted_character(unsigned code, unsigned *base)
{
    if (code >= 'A' && code <= 'Z') {
        *base = code - 'A' + 'a';
        return true;
    }
    static const char pairs[] = "1!2@3#4$5%6^7&8*9(0)-_=+[{]}\\|;:'\",<.>/?`~";
    for (size_t i = 0; pairs[i] && pairs[i + 1]; i += 2)
        if ((unsigned char)pairs[i + 1] == code) {
            *base = (unsigned char)pairs[i];
            return true;
        }
    return false;
}

static void normalize_character(key_binding *binding)
{
    if (binding->kind != KEY_BINDING_CHAR ||
        !(binding->modifiers & (KEY_BINDING_CTRL | KEY_BINDING_ALT | KEY_BINDING_SUPER)))
        return;
    unsigned base;
    if (unshifted_character(binding->code, &base)) {
        binding->code = base;
        binding->modifiers |= KEY_BINDING_SHIFT;
    }
}

static void ptt_add_legacy_ctrl(const key_binding *binding)
{
    unsigned byte = key_binding_legacy_ctrl_byte(binding);
    if (!byte)
        return;
    char sequence[2] = {(char)byte, 0};
    ptt_store(sequence, TEXT_PTT_TOGGLE);
}

static void ptt_add_legacy_alt(unsigned code, unsigned modifiers)
{
    if (!(modifiers & KEY_BINDING_ALT) || (modifiers & (KEY_BINDING_CTRL | KEY_BINDING_SUPER)))
        return;
    if (modifiers & KEY_BINDING_SHIFT)
        code = shifted_character(code);
    char sequence[16];
    int length = g_unichar_to_utf8((gunichar)code, sequence + 1);
    if (length <= 0 || length >= (int)sizeof(sequence) - 1)
        return;
    sequence[0] = 27;
    sequence[length + 1] = 0;
    ptt_store(sequence, target_press);
}

static unsigned kitty_code(key_binding_code code)
{
    switch (code) {
    case KEY_BINDING_INSERT:
        return 57348;
    case KEY_BINDING_DELETE:
        return 57349;
    case KEY_BINDING_LEFT:
        return 57350;
    case KEY_BINDING_RIGHT:
        return 57351;
    case KEY_BINDING_UP:
        return 57352;
    case KEY_BINDING_DOWN:
        return 57353;
    case KEY_BINDING_PAGE_UP:
        return 57354;
    case KEY_BINDING_PAGE_DOWN:
        return 57355;
    case KEY_BINDING_HOME:
        return 57356;
    case KEY_BINDING_END:
        return 57357;
    case KEY_BINDING_ENTER:
        return 13;
    case KEY_BINDING_TAB:
        return 9;
    case KEY_BINDING_BACKSPACE:
        return 127;
    case KEY_BINDING_ESCAPE:
        return 27;
    default:
        return 57363 + (unsigned)(code - KEY_BINDING_F1 + 1);
    }
}

static void ptt_add_key(key_binding_code code, unsigned modifiers)
{
    ptt_add_csi_u_events(kitty_code(code), modifiers);
    unsigned modifier = modifiers + 1;
    char sequence[64];
    bool control = code == KEY_BINDING_ENTER || code == KEY_BINDING_TAB ||
                   code == KEY_BINDING_BACKSPACE || code == KEY_BINDING_ESCAPE;
    /* xterm modifyOtherKeys reports control keys as ESC [ 27 ; mod ; code ~.
     * Its bit 8 is Meta, not Super: Super has only the CSI u form above. */
    if (control && (modifiers & KEY_BINDING_SUPER))
        return;
    if (control) {
        snprintf(sequence, sizeof(sequence), "\033[27;%u;%uu", modifier, kitty_code(code));
        ptt_store(sequence, target_press);
        snprintf(sequence, sizeof(sequence), "\033[27;%u;%u~", modifier, kitty_code(code));
        ptt_store(sequence, target_press);
        if (!(modifiers & KEY_BINDING_CTRL) && (modifiers & KEY_BINDING_ALT)) {
            char legacy[3] = {27, 0, 0};
            legacy[1] = code == KEY_BINDING_ENTER    ? '\r'
                        : code == KEY_BINDING_TAB    ? '\t'
                        : code == KEY_BINDING_ESCAPE ? 27
                                                     : '\177';
            ptt_store(legacy, target_press);
        }
        if (code == KEY_BINDING_TAB && (modifiers & KEY_BINDING_SHIFT))
            ptt_store("\033[Z", target_press);
        return;
    }
    if (!modifiers) {
        switch (code) {
        case KEY_BINDING_UP:
            ptt_store("\033[A", target_press);
            ptt_store("\033OA", target_press);
            break;
        case KEY_BINDING_DOWN:
            ptt_store("\033[B", target_press);
            ptt_store("\033OB", target_press);
            break;
        case KEY_BINDING_RIGHT:
            ptt_store("\033[C", target_press);
            ptt_store("\033OC", target_press);
            break;
        case KEY_BINDING_LEFT:
            ptt_store("\033[D", target_press);
            ptt_store("\033OD", target_press);
            break;
        case KEY_BINDING_HOME:
            ptt_store("\033[H", target_press);
            ptt_store("\033OH", target_press);
            break;
        case KEY_BINDING_END:
            ptt_store("\033[F", target_press);
            ptt_store("\033OF", target_press);
            break;
        case KEY_BINDING_F1:
            ptt_store("\033OP", target_press);
            break;
        case KEY_BINDING_F2:
            ptt_store("\033OQ", target_press);
            break;
        case KEY_BINDING_F3:
            ptt_store("\033OR", target_press);
            break;
        case KEY_BINDING_F4:
            ptt_store("\033OS", target_press);
            break;
        default:
            break;
        }
    }
    switch (code) {
    case KEY_BINDING_UP:
    case KEY_BINDING_DOWN:
    case KEY_BINDING_LEFT:
    case KEY_BINDING_RIGHT:
    case KEY_BINDING_HOME:
    case KEY_BINDING_END: {
        static const char finals[] = "ABDCHF";
        char final = finals[code - KEY_BINDING_UP];
        ptt_add_final_events(1, modifiers, final);
        snprintf(sequence, sizeof(sequence), "\033O1;%u%c", modifier, final);
        ptt_store(sequence, target_press);
        if (code == KEY_BINDING_HOME)
            ptt_add_tilde_events(7, modifiers);
        else if (code == KEY_BINDING_END)
            ptt_add_tilde_events(8, modifiers);
        break;
    }
    case KEY_BINDING_INSERT:
        ptt_add_tilde_events(2, modifiers);
        break;
    case KEY_BINDING_DELETE:
        ptt_add_tilde_events(3, modifiers);
        break;
    case KEY_BINDING_PAGE_UP:
        ptt_add_tilde_events(5, modifiers);
        break;
    case KEY_BINDING_PAGE_DOWN:
        ptt_add_tilde_events(6, modifiers);
        break;
    case KEY_BINDING_F1:
    case KEY_BINDING_F2:
    case KEY_BINDING_F3:
    case KEY_BINDING_F4: {
        static const unsigned numbers[] = {11, 12, 13, 14};
        static const char finals[] = "PQRS";
        unsigned index = (unsigned)(code - KEY_BINDING_F1);
        if (modifiers)
            ptt_add_final_events(1, modifiers, finals[index]);
        ptt_add_tilde_events(numbers[index], modifiers);
        break;
    }
    case KEY_BINDING_F5:
    case KEY_BINDING_F6:
    case KEY_BINDING_F7:
    case KEY_BINDING_F8:
    case KEY_BINDING_F9:
    case KEY_BINDING_F10:
    case KEY_BINDING_F11:
    case KEY_BINDING_F12: {
        static const unsigned numbers[] = {15, 17, 18, 19, 20, 21, 23, 24};
        ptt_add_tilde_events(numbers[code - KEY_BINDING_F5], modifiers);
        break;
    }
    default:
        break;
    }
}

static void ptt_add_char(unsigned code, unsigned modifiers)
{
    /* xterm's modifyOtherKeys has no Super: its bit 8 is Meta. */
    bool other_keys = !(modifiers & KEY_BINDING_SUPER);
    ptt_add_csi_u_events(code, modifiers);
    char sequence[64];
    snprintf(sequence, sizeof(sequence), "\033[27;%u;%u~", modifiers + 1, code);
    if (other_keys)
        ptt_store(sequence, target_press);
    ptt_add_legacy_alt(code, modifiers);
    unsigned shifted = shifted_character(code);
    if (shifted != code && (modifiers & KEY_BINDING_SHIFT)) {
        ptt_add_csi_u_events(shifted, modifiers);
        snprintf(sequence, sizeof(sequence), "\033[27;%u;%u~", modifiers + 1, shifted);
        if (other_keys)
            ptt_store(sequence, target_press);
        ptt_add_legacy_alt(shifted, modifiers);
    }
}

static void ptt_apply(void)
{
    if (!ptt_configured)
        return;
    store_table = &ptt_table;
    target_press = TEXT_PTT_PRESS;
    target_repeat = TEXT_IGNORED;
    target_release = TEXT_PTT_RELEASE;
    if (ptt_binding.kind == KEY_BINDING_CHAR) {
        ptt_add_char(ptt_binding.code, ptt_binding.modifiers);
        ptt_add_legacy_ctrl(&ptt_binding);
    } else if (ptt_binding.kind == KEY_BINDING_KEY)
        ptt_add_key((key_binding_code)ptt_binding.code, ptt_binding.modifiers);
}

static void bindings_apply(void)
{
    store_table = &binding_table;
    for (size_t i = 0; i < binding_count; ++i) {
        /* Repeats act again, as with ordinary keys; releases are consumed. */
        target_press = target_repeat = TEXT_BINDING_BASE + (int)i;
        target_release = TEXT_IGNORED;
        if (bindings[i].kind == KEY_BINDING_CHAR)
            ptt_add_char(bindings[i].code, bindings[i].modifiers);
        else if (bindings[i].kind == KEY_BINDING_KEY)
            ptt_add_key((key_binding_code)bindings[i].code, bindings[i].modifiers);
    }
    store_table = &ptt_table;
    target_press = TEXT_PTT_PRESS;
    target_repeat = TEXT_IGNORED;
    target_release = TEXT_PTT_RELEASE;
}

void text_bindings_configure(const key_binding *keys, size_t count)
{
    if (count > BINDING_LIMIT)
        count = BINDING_LIMIT;
    if (count == binding_count && (!count || !memcmp(keys, bindings, count * sizeof(*keys))))
        return;
    bool registered = binding_count > 0;
    sequences_remove(&binding_table);
    if (count)
        memcpy(bindings, keys, count * sizeof(*keys));
    binding_count = count;
    if (registered)
        base_rebuild();
    else
        bindings_apply();
    if (ptt_configured) {
        sequences_remove(&ptt_table);
        ptt_apply();
    }
}

bool text_binding_key(uint32_t key, key_binding *binding)
{
    if (key < TEXT_BINDING_BASE || key >= TEXT_BINDING_BASE + binding_count)
        return false;
    *binding = bindings[key - TEXT_BINDING_BASE];
    return true;
}

void text_push_to_talk_configure(const key_binding *binding)
{
    bool wanted = binding && key_binding_valid(binding);
    if (!wanted) {
        ptt_clear();
        return;
    }
    if (ptt_configured && key_binding_equal(&ptt_binding, binding))
        return;
    if (ptt_configured)
        ptt_clear();
    ptt_binding = *binding;
    ptt_configured = true;
    ptt_apply();
}

typedef enum {
    CAPTURE_NONE,
    CAPTURE_PRESS,
    CAPTURE_RELEASE,
    CAPTURE_IGNORED,
    CAPTURE_CANCELLED,
    CAPTURE_RESIZE
} capture_result;

static bool capture_printable(unsigned code, unsigned modifiers, key_binding *binding)
{
    /* Kitty reports modifiers and other functional keys in the private-use
     * area. Ignoring them keeps the capture open for the actual key. */
    if (code < 0x20 || code == 0x7f || (code >= 0xe000 && code <= 0xf8ff) ||
        !g_unichar_isprint((gunichar)code))
        return false;
    binding->kind = KEY_BINDING_CHAR;
    binding->code = code;
    binding->modifiers = modifiers;
    normalize_character(binding);
    return true;
}

static bool capture_control(unsigned value, unsigned extra, key_binding *binding)
{
    binding->modifiers = extra;
    binding->kind = KEY_BINDING_KEY;
    switch (value) {
    case 0:
        binding->kind = KEY_BINDING_CHAR;
        binding->code = ' ';
        binding->modifiers |= KEY_BINDING_CTRL;
        return true;
    case 0x09:
        binding->code = KEY_BINDING_TAB;
        return true;
    case 0x0a:
    case 0x0d:
        binding->code = KEY_BINDING_ENTER;
        return true;
    case 0x1b:
        binding->code = KEY_BINDING_ESCAPE;
        return true;
    case 0x08:
    case 0x7f:
        binding->code = KEY_BINDING_BACKSPACE;
        return true;
    case 0x1c:
        binding->kind = KEY_BINDING_CHAR;
        binding->code = '\\';
        binding->modifiers |= KEY_BINDING_CTRL;
        return true;
    case 0x1d:
        binding->kind = KEY_BINDING_CHAR;
        binding->code = ']';
        binding->modifiers |= KEY_BINDING_CTRL;
        return true;
    case 0x1e:
        binding->kind = KEY_BINDING_CHAR;
        binding->code = '^';
        binding->modifiers |= KEY_BINDING_CTRL;
        return true;
    case 0x1f:
        binding->kind = KEY_BINDING_CHAR;
        binding->code = '_';
        binding->modifiers |= KEY_BINDING_CTRL;
        return true;
    default:
        if (value >= 1 && value <= 26) {
            binding->kind = KEY_BINDING_CHAR;
            binding->code = 'a' + value - 1;
            binding->modifiers |= KEY_BINDING_CTRL;
            return true;
        }
        return false;
    }
}

static bool capture_code(unsigned code, unsigned modifiers, key_binding *binding)
{
    binding->modifiers = modifiers & KEY_BINDING_MODIFIERS;
    switch (code) {
    case 27:
        binding->kind = KEY_BINDING_KEY;
        binding->code = KEY_BINDING_ESCAPE;
        return true;
    case 13:
        binding->kind = KEY_BINDING_KEY;
        binding->code = KEY_BINDING_ENTER;
        return true;
    case 9:
        binding->kind = KEY_BINDING_KEY;
        binding->code = KEY_BINDING_TAB;
        return true;
    case 127:
        binding->kind = KEY_BINDING_KEY;
        binding->code = KEY_BINDING_BACKSPACE;
        return true;
    case 57348:
    case 57349:
        binding->kind = KEY_BINDING_KEY;
        binding->code = code == 57348 ? KEY_BINDING_INSERT : KEY_BINDING_DELETE;
        return true;
    case 57350:
    case 57351:
    case 57352:
    case 57353:
        binding->kind = KEY_BINDING_KEY;
        binding->code = code == 57350   ? KEY_BINDING_LEFT
                        : code == 57351 ? KEY_BINDING_RIGHT
                        : code == 57352 ? KEY_BINDING_UP
                                        : KEY_BINDING_DOWN;
        return true;
    case 57354:
    case 57355:
        binding->kind = KEY_BINDING_KEY;
        binding->code = code == 57354 ? KEY_BINDING_PAGE_UP : KEY_BINDING_PAGE_DOWN;
        return true;
    case 57356:
    case 57357:
        binding->kind = KEY_BINDING_KEY;
        binding->code = code == 57356 ? KEY_BINDING_HOME : KEY_BINDING_END;
        return true;
    default:
        if (code >= 57364 && code <= 57375) {
            binding->kind = KEY_BINDING_KEY;
            binding->code = KEY_BINDING_F1 + code - 57364;
            return true;
        }
        return capture_printable(code, binding->modifiers, binding);
    }
}

static size_t capture_params(const char *text, int *values, size_t maximum, int *event)
{
    char copy[64];
    snprintf(copy, sizeof(copy), "%s", text);
    *event = 0;
    size_t count = 0;
    char *save = NULL;
    for (char *token = strtok_r(copy, ";", &save); token && count < maximum;
         token = strtok_r(NULL, ";", &save)) {
        char *colon = strchr(token, ':');
        if (colon) {
            *colon = 0;
            *event = (int)strtol(colon + 1, NULL, 10);
        }
        values[count++] = (int)strtol(token, NULL, 10);
    }
    return count;
}

static bool capture_number(int number, unsigned modifiers, key_binding *binding)
{
    binding->modifiers = modifiers;
    binding->kind = KEY_BINDING_KEY;
    switch (number) {
    case 1:
    case 7:
        binding->code = KEY_BINDING_HOME;
        return true;
    case 2:
        binding->code = KEY_BINDING_INSERT;
        return true;
    case 3:
        binding->code = KEY_BINDING_DELETE;
        return true;
    case 4:
    case 8:
        binding->code = KEY_BINDING_END;
        return true;
    case 5:
        binding->code = KEY_BINDING_PAGE_UP;
        return true;
    case 6:
        binding->code = KEY_BINDING_PAGE_DOWN;
        return true;
    default:
        break;
    }
    static const int function_numbers[] = {11, 12, 13, 14, 15, 17, 18, 19, 20, 21, 23, 24};
    for (size_t i = 0; i < sizeof(function_numbers) / sizeof(function_numbers[0]); ++i)
        if (number == function_numbers[i]) {
            binding->code = KEY_BINDING_F1 + (unsigned)i;
            return true;
        }
    return false;
}

static bool capture_sgr_mouse(const char *params, bool press, key_binding *binding)
{
    char copy[64];
    snprintf(copy, sizeof(copy), "%s", params + 1);
    char *save = NULL;
    char *button_text = strtok_r(copy, ";", &save);
    if (!button_text)
        return false;
    char *x = strtok_r(NULL, ";", &save);
    char *y = strtok_r(NULL, ";", &save);
    if (!x || !y)
        return false;
    int button = (int)strtol(button_text, NULL, 10);
    if (!press || (button & 32))
        return false;
    button &= ~(4 | 8 | 16 | 32);
    if (button != 64 && button != 65)
        return false;
    binding->kind = KEY_BINDING_MOUSE;
    binding->code = button == 64 ? 4 : 5;
    binding->modifiers = 0;
    return true;
}

static capture_result capture_csi(key_binding *binding)
{
    char sequence[64];
    size_t used = 0;
    char final = 0;
    for (;;) {
        uint32_t next;
        int type = text_read_raw(&next);
        if (type == ERR) {
            if (!used) {
                binding->kind = KEY_BINDING_CHAR;
                binding->code = '[';
                binding->modifiers = KEY_BINDING_ALT;
                return CAPTURE_PRESS;
            }
            return CAPTURE_IGNORED;
        }
        if (type != OK || next > 0x7e || used + 1 >= sizeof(sequence))
            return CAPTURE_IGNORED;
        sequence[used++] = (char)next;
        if (next >= 0x40 && next <= 0x7e) {
            final = (char)next;
            break;
        }
        if (next < 0x20)
            return CAPTURE_IGNORED;
    }
    sequence[--used] = 0;
    /* The Linux console sends F1 to F5 as ESC [ [ A to E. */
    if (final == '[' && !used) {
        uint32_t letter;
        if (text_read_raw(&letter) != OK || letter < 'A' || letter > 'E')
            return CAPTURE_IGNORED;
        binding->kind = KEY_BINDING_KEY;
        binding->code = KEY_BINDING_F1 + (unsigned)(letter - 'A');
        binding->modifiers = 0;
        return CAPTURE_PRESS;
    }
    if (final == 'M' || final == 'm') {
        if (!used && final == 'M') {
            /* X10 mouse reports append three bytes after ESC [ M. */
            uint32_t raw[3];
            for (size_t i = 0; i < sizeof(raw) / sizeof(raw[0]); ++i)
                if (text_read_raw(&raw[i]) != OK)
                    return CAPTURE_IGNORED;
            int button = (int)raw[0] - 32;
            if ((button & 32) || button < 0)
                return CAPTURE_IGNORED;
            button &= ~(4 | 8 | 16);
            if (button == 64 || button == 65) {
                binding->kind = KEY_BINDING_MOUSE;
                binding->code = button == 64 ? 4 : 5;
                binding->modifiers = 0;
                return CAPTURE_PRESS;
            }
            return CAPTURE_IGNORED;
        }
        if (sequence[0] != '<')
            return CAPTURE_IGNORED;
        return capture_sgr_mouse(sequence, final == 'M', binding) ? CAPTURE_PRESS : CAPTURE_IGNORED;
    }
    int values[8], event;
    size_t count = capture_params(sequence, values, sizeof(values) / sizeof(values[0]), &event);
    if (event == 2 || event == 3)
        return CAPTURE_IGNORED;
    unsigned modifier = count >= 2 && values[1] > 0 ? (unsigned)values[1] - 1 : 0;
    modifier &= KEY_BINDING_MODIFIERS;
    /* ESC [ 27 ; mod ; code is xterm's modifyOtherKeys, where bit 8 is Meta. */
    if (count >= 3 && values[0] == 27)
        modifier &= ~(unsigned)KEY_BINDING_SUPER;
    if (final == 'u') {
        if (!count)
            return CAPTURE_IGNORED;
        if (count >= 3 && values[0] == 27) {
            if (!capture_code((unsigned)values[2], modifier, binding))
                return CAPTURE_IGNORED;
        } else if (!capture_code((unsigned)values[0], modifier, binding))
            return CAPTURE_IGNORED;
        return CAPTURE_PRESS;
    }
    if (final == '~') {
        if (!count)
            return CAPTURE_IGNORED;
        if (count >= 3 && values[0] == 27) {
            if (!capture_code((unsigned)values[2], modifier, binding))
                return CAPTURE_IGNORED;
        } else if (!capture_number(values[0], modifier, binding))
            return CAPTURE_IGNORED;
        return CAPTURE_PRESS;
    }
    if (final >= 'A' && final <= 'Z') {
        static const char finals[] = "ABDCHF";
        static const key_binding_code codes[] = {KEY_BINDING_UP,   KEY_BINDING_DOWN,
                                                 KEY_BINDING_LEFT, KEY_BINDING_RIGHT,
                                                 KEY_BINDING_HOME, KEY_BINDING_END};
        for (size_t i = 0; i < sizeof(codes) / sizeof(codes[0]); ++i)
            if (final == finals[i]) {
                binding->kind = KEY_BINDING_KEY;
                binding->code = codes[i];
                binding->modifiers = modifier;
                return CAPTURE_PRESS;
            }
        static const char function_finals[] = "PQRS";
        for (size_t i = 0; i < sizeof(function_finals) - 1; ++i)
            if (final == function_finals[i]) {
                binding->kind = KEY_BINDING_KEY;
                binding->code = KEY_BINDING_F1 + (unsigned)i;
                binding->modifiers = modifier;
                return CAPTURE_PRESS;
            }
        if (final == 'Z') {
            binding->kind = KEY_BINDING_KEY;
            binding->code = KEY_BINDING_TAB;
            binding->modifiers = KEY_BINDING_SHIFT;
            return CAPTURE_PRESS;
        }
    }
    return CAPTURE_IGNORED;
}

static capture_result capture_ss3(key_binding *binding)
{
    uint32_t next;
    int type = text_read_raw(&next);
    if (type == ERR) {
        binding->kind = KEY_BINDING_CHAR;
        binding->code = 'O';
        binding->modifiers = KEY_BINDING_ALT;
        return CAPTURE_PRESS;
    }
    if (type != OK || next < 0x40 || next > 0x7e)
        return CAPTURE_IGNORED;
    char final = (char)next;
    if (final >= 'A' && final <= 'D') {
        binding->kind = KEY_BINDING_KEY;
        binding->code = KEY_BINDING_UP + (unsigned)(final - 'A');
        binding->modifiers = 0;
        return CAPTURE_PRESS;
    }
    if (final == 'H' || final == 'F') {
        binding->kind = KEY_BINDING_KEY;
        binding->code = final == 'H' ? KEY_BINDING_HOME : KEY_BINDING_END;
        binding->modifiers = 0;
        return CAPTURE_PRESS;
    }
    if (final >= 'P' && final <= 'S') {
        binding->kind = KEY_BINDING_KEY;
        binding->code = KEY_BINDING_F1 + (unsigned)(final - 'P');
        binding->modifiers = 0;
        return CAPTURE_PRESS;
    }
    return CAPTURE_IGNORED;
}

static capture_result capture_parse(key_binding *binding)
{
    uint32_t first;
    int type = text_read_raw(&first);
    if (type == ERR)
        return CAPTURE_NONE;
    if (type == KEY_CODE_YES)
        return first == KEY_RESIZE ? CAPTURE_RESIZE : CAPTURE_IGNORED;
    if (first == 27) {
        uint32_t second;
        type = text_read_raw(&second);
        if (type == ERR)
            return CAPTURE_CANCELLED;
        if (type == KEY_CODE_YES)
            return second == KEY_RESIZE ? CAPTURE_RESIZE : CAPTURE_IGNORED;
        if (second == '[')
            return capture_csi(binding);
        if (second == 'O')
            return capture_ss3(binding);
        if (second == 27) {
            binding->kind = KEY_BINDING_KEY;
            binding->code = KEY_BINDING_ESCAPE;
            binding->modifiers = KEY_BINDING_ALT;
            return CAPTURE_PRESS;
        }
        if (capture_printable(second, KEY_BINDING_ALT, binding))
            return CAPTURE_PRESS;
        if (capture_control(second, KEY_BINDING_ALT, binding))
            return CAPTURE_PRESS;
        return CAPTURE_IGNORED;
    }
    if (first < 0x20 || first == 0x7f) {
        if (capture_control(first, 0, binding))
            return CAPTURE_PRESS;
        return CAPTURE_IGNORED;
    }
    if (capture_printable(first, 0, binding))
        return CAPTURE_PRESS;
    return CAPTURE_IGNORED;
}

static void capture_finish(void)
{
    capture.active = false;
    capture.have = false;
    if (stdscr)
        keypad(stdscr, TRUE);
    if (capture.pushed) {
        fputs("\033[<u", stdout);
        capture.pushed = false;
    }
    if (keyboard_active)
        fputs(keyboard_events_requested ? "\033[=3u" : "\033[=1u", stdout);
    fflush(stdout);
    keyboard_events_active = keyboard_active && keyboard_events_requested;
}

bool text_capture_begin(void)
{
    if (!stdscr)
        return false;
    if (capture.active) {
        capture.have = false;
        return true;
    }
    capture.active = true;
    capture.have = false;
    keypad(stdscr, FALSE);
    if (input_active) {
        /* Ask for disambiguated keys, event types and every key as an escape
         * sequence while curses is bypassed. The previous flags are popped on
         * completion. */
        fputs("\033[>11u", stdout);
        fflush(stdout);
        capture.pushed = true;
    }
    return true;
}

bool text_capture_active(void)
{
    return capture.active;
}

void text_capture_cancel(void)
{
    if (capture.active)
        capture_finish();
}

bool text_capture_take(key_binding *binding)
{
    if (!capture.active || !capture.have || !binding)
        return false;
    *binding = capture.binding;
    capture_finish();
    return true;
}

static int capture_read(uint32_t *key)
{
    key_binding binding;
    capture_result result = capture_parse(&binding);
    if (result == CAPTURE_NONE)
        return ERR;
    if (result == CAPTURE_CANCELLED) {
        capture_finish();
        *key = TEXT_CAPTURE_CANCELLED;
        return KEY_CODE_YES;
    }
    /* With the kitty protocol a lone Esc arrives as CSI 27 u: it cancels too. */
    if (result == CAPTURE_PRESS && binding.kind == KEY_BINDING_KEY &&
        binding.code == KEY_BINDING_ESCAPE && !binding.modifiers)
        result = CAPTURE_CANCELLED;
    if (result == CAPTURE_CANCELLED) {
        capture_finish();
        *key = TEXT_CAPTURE_CANCELLED;
        return KEY_CODE_YES;
    }
    if (result == CAPTURE_PRESS) {
        capture.binding = binding;
        capture.have = true;
        *key = TEXT_CAPTURED;
        return KEY_CODE_YES;
    }
    if (result == CAPTURE_RESIZE) {
        *key = KEY_RESIZE;
        return KEY_CODE_YES;
    }
    *key = TEXT_IGNORED;
    return KEY_CODE_YES;
}

void text_input_event_reporting(bool enabled)
{
    keyboard_events_requested = enabled;
    if (capture.active)
        return;
    if (!enabled) {
        if (keyboard_active && keyboard_events_active) {
            fputs("\033[=1u", stdout);
            fflush(stdout);
            keyboard_events_active = false;
        }
        return;
    }
    if (!keyboard_active)
        return; /* The support reply registers the keys before the mode starts. */
    bool refresh = !event_keys_defined;
    define_event_keys();
    if (refresh) {
        bindings_apply();
        ptt_apply();
    }
    if (!keyboard_events_active) {
        fputs("\033[=3u", stdout);
        fflush(stdout);
        keyboard_events_active = true;
    }
}
bool text_keyboard_events_supported(void)
{
    return keyboard_active;
}
bool text_terminal_focused(void)
{
    return focus_known && terminal_focused;
}
bool text_terminal_focus_unknown(void)
{
    return !focus_known;
}
int text_read_raw(uint32_t *key)
{
#ifdef _WIN32
    /* The console driver can consume WINDOW_BUFFER_SIZE_EVENT without issuing
     * KEY_RESIZE. Reuse the native viewport query and curses' resize support. */
    unsigned rows, columns, pixels_x, pixels_y;
    if (stdscr && papo_terminal_size(&rows, &columns, &pixels_x, &pixels_y) && rows <= INT_MAX &&
        columns <= INT_MAX && ((int)rows != LINES || (int)columns != COLS) &&
        resize_term((int)rows, (int)columns) == OK) {
        *key = KEY_RESIZE;
        return KEY_CODE_YES;
    }
#endif
    wint_t native = 0;
    int type = get_wch(&native);
    *key = (uint32_t)native;
#ifdef _WIN32
    static uint32_t high;
    if (type == OK && native >= 0xd800 && native <= 0xdbff) {
        high = native;
        return ERR;
    }
    if (type == OK && high) {
        uint32_t pending = high;
        high = 0;
        if (native >= 0xdc00 && native <= 0xdfff)
            *key = 0x10000 + ((pending - 0xd800) << 10) + native - 0xdc00;
    } else if (type != ERR)
        high = 0;
#endif
    /* The test executable's markers are not keys; papo-tui has none (app/test_sync.h). */
    if (type == OK && test_sync_marker(*key))
        return ERR;
    return type;
}

bool text_key_event(int type, uint32_t key)
{
    if (type == OK)
        return true;
    return type == KEY_CODE_YES && key != KEY_MOUSE && key != KEY_RESIZE && key != TEXT_FOCUS_IN &&
           key != TEXT_FOCUS_OUT && key != TEXT_IGNORED && key != TEXT_KEYBOARD_SUPPORTED &&
           key != TEXT_PASTE_START && key != TEXT_PASTE_END;
}

int text_input_read(uint32_t *key)
{
    if (capture.active)
        return capture_read(key);
    /* Command keys changed in Settings are registered before the next key. */
    shortcut_refresh();
    /* The input loop polls often enough to close a pending keyboard request. */
    ui_mouse_keyboard_poll();
    int type = text_read_raw(key);
    if (type == KEY_CODE_YES && *key == TEXT_KEYBOARD_SUPPORTED) {
        if (input_active && !keyboard_active) {
            /* The event-type variants must exist before the terminal starts
             * sending them, otherwise the release tail reaches the editor. */
            if (keyboard_events_requested)
                define_event_keys();
            bindings_apply();
            ptt_apply();
            /* Disambiguate and request press/repeat/release events. Text keys
             * remain ordinary UTF-8; registered releases are consumed. */
            fputs(keyboard_events_requested ? "\033[>3u" : "\033[>1u", stdout);
            fflush(stdout);
            keyboard_active = true;
            keyboard_events_active = keyboard_events_requested;
        }
        return ERR;
    }
    if (type == KEY_CODE_YES && *key == TEXT_PTT_TOGGLE) {
        int64_t now = g_get_monotonic_time();
        if (ptt_toggle_last && now - ptt_toggle_last < PTT_TOGGLE_REPEAT_US) {
            ptt_toggle_last = now;
            return ERR;
        }
        ptt_toggle_last = now;
    }
    if (type == KEY_CODE_YES && (*key == TEXT_FOCUS_IN || *key == TEXT_FOCUS_OUT)) {
        focus_known = true;
        terminal_focused = *key == TEXT_FOCUS_IN;
    }
#ifdef __APPLE__
    /* Ghostty on macOS sends Command+Backspace as ^U, the shell's kill-line, before any key
     * encoding. With the kitty protocol a real Ctrl+U arrives as CSI 117 ; 5 u, so a bare ^U
     * then comes from that terminal binding; without the protocol it stays Ctrl+U. */
    if (type == OK && *key == 0x15 && keyboard_active) {
        *key = TEXT_SUPER_BACKSPACE;
        return KEY_CODE_YES;
    }
#endif
    if (type == KEY_CODE_YES && *key >= TEXT_CONTROL_BASE && *key < TEXT_CONTROL_BASE + 32) {
        *key -= TEXT_CONTROL_BASE;
        return OK;
    }
    return type;
}
void text_input_terminal_active(bool active)
{
    if (!active && capture.active) {
        capture.active = false;
        capture.have = false;
        if (stdscr)
            keypad(stdscr, TRUE);
        if (capture.pushed) {
            fputs("\033[<u", stdout);
            capture.pushed = false;
        }
    }
    if (active && !input_active)
        fputs("\033[?u", stdout);
    if (!active && keyboard_active) {
        fputs("\033[<u", stdout);
        keyboard_active = false;
        keyboard_events_active = false;
    }
    input_active = active;
    fputs(active ? "\033[?1004h" : "\033[?1004l", stdout);
    fflush(stdout);
    const char *id = getenv("KITTY_WINDOW_ID"), *term = getenv("TERM");
    if ((id && *id) || (term && !strcmp(term, "xterm-kitty"))) {
        fputs(active ? "\033]1337;SetUserVar=papo_tui=MQ==\a" : "\033]1337;SetUserVar=papo_tui\a",
              stdout);
        fflush(stdout);
    }
}
bool text_selection(const text_buffer *buffer, size_t *start, size_t *end)
{
    size_t a = buffer->anchor < buffer->length ? buffer->anchor : buffer->length;
    size_t b = buffer->cursor < buffer->length ? buffer->cursor : buffer->length;
    if (!buffer->selecting || a == b)
        return false;
    if (start)
        *start = a < b ? a : b;
    if (end)
        *end = a > b ? a : b;
    return true;
}
void text_unselect(text_buffer *buffer)
{
    buffer->selecting = false;
    buffer->anchor = buffer->cursor;
}

/* Masked fields measure the typed scalars themselves, never their names. */
static bool console_suppressed;
/* What the projection replaces: symbols without a console glyph (Linux
 * console, Símbolos: Texto) and emoji names (console, Emojis: Nomes). */
static bool project_symbols, project_emoji;

/* Linux console fonts hold a few hundred glyphs: Latin, Greek and Cyrillic
 * letters, punctuation, box drawing, blocks, arrows and a few shapes, but no
 * emoji and almost no dingbats. These symbols have no glyph there and are
 * shown as substitutes from that set; sorted for bsearch. */
typedef struct {
    uint32_t from;
    const char *to;
} console_symbol;
static const console_symbol console_symbols[] = {
    {0x2194, "<>"},   /* ↔ */
    {0x21b0, "┌─"},   /* ↰ reply */
    {0x23f8, "|"},    /* ⏸ pause: one cell, as in its fixed-width slots */
    {0x258e, "│"},    /* ▎ quote bar */
    {0x258f, "_"},    /* ▏ search cursor */
    {0x25a4, "■"},    /* ▤ file */
    {0x25be, "▼"},    /* ▾ */
    {0x266a, "◀"},    /* ♪ sound */
    {0x2691, "!"},    /* ⚑ */
    {0x2699, "*"},    /* ⚙ */
    {0x270e, "*"},    /* ✎ */
    {0x2715, "x"},    /* ✕ */
    {0x2776, "(1)"},  /* ❶ notification counts */
    {0x2777, "(2)"},  /* ❷ */
    {0x2778, "(3)"},  /* ❸ */
    {0x2779, "(4)"},  /* ❹ */
    {0x277a, "(5)"},  /* ❺ */
    {0x277b, "(6)"},  /* ❻ */
    {0x277c, "(7)"},  /* ❼ */
    {0x277d, "(8)"},  /* ❽ */
    {0x277e, "(9)"},  /* ❾ */
    {0x277f, "(10)"}, /* ❿ */
    {0x2981, "•"},    /* ⦁ */
    {0x1f5d9, "x"},   /* 🗙 */
    {0x1f870, "←"},   /* 🡰 */
    {0x1f871, "↑"},   /* 🡱 */
    {0x1f872, "→"},   /* 🡲 */
    {0x1f873, "↓"},   /* 🡳 */
};

static int symbol_order(const void *key, const void *entry)
{
    /* Read through the entry's type: the analyzer of an optimized build sees
     * glibc's inline bsearch, and a cast of the entry to its first field reads
     * as an undefined value there. */
    uint32_t a = *(const uint32_t *)key, b = ((const console_symbol *)entry)->from;
    return a < b ? -1 : a > b;
}

/* Scalars the console fonts draw; they are kept unless an emoji
 * presentation selector follows. */
static bool console_drawable(uint32_t c)
{
    return c <= 0x206f || (c >= 0x20a0 && c <= 0x20cf) || (c >= 0x2190 && c <= 0x2193) ||
           (c >= 0x2500 && c <= 0x259f) || c == 0x2122 || c == 0x2212 || c == 0x2219 ||
           c == 0x221a || c == 0x221e || c == 0x2248 || c == 0x2260 || c == 0x2264 || c == 0x2265 ||
           c == 0x25a0 || c == 0x25b2 || c == 0x25b6 || c == 0x25bc || c == 0x25c0 || c == 0x25cf ||
           c == 0x25c6 || c == 0x2666;
}

static size_t utf8_scalars(const char *utf8, uint32_t *out, size_t room)
{
    size_t count = 0;
    while (*utf8 && count < room) {
        uint32_t value;
        size_t bytes = papo_utf8_next(utf8, &value);
        if (!bytes)
            break;
        out[count++] = value;
        utf8 += bytes;
    }
    return count;
}

#define CONSOLE_LABEL 50
/* On the Linux console, the source scalars at i that need a substitute: the
 * label goes to out (at most CONSOLE_LABEL scalars). An emoji shows as its
 * name between colons, like :slight_smile:, so it stays recognizable. */
static size_t console_label(const text_buffer *source, size_t i, uint32_t *out, size_t *count)
{
    *count = 0;
    uint32_t c = source->data[i];
    bool presentation = i + 1 < source->length && source->data[i + 1] == 0xfe0f;
    if (c < 0x80)
        return 0;
    /* A substitute first: a few symbols in the ranges the fonts draw, as the
     * thin bars of ▎ and ▏, are missing from them. */
    const console_symbol *symbol =
        project_symbols
            ? bsearch(&c, console_symbols, sizeof(console_symbols) / sizeof(*console_symbols),
                      sizeof(*console_symbols), symbol_order)
            : NULL;
    if (symbol) {
        *count = utf8_scalars(symbol->to, out, CONSOLE_LABEL);
        return presentation ? 2 : 1;
    }
    if (console_drawable(c) && !presentation)
        return 0;
    size_t consumed = 0;
    if (!project_emoji)
        return 0;
    const unicode_emoji *emoji =
        emoji_catalog_match(source->data + i, source->length - i, &consumed);
    if (!emoji || !consumed)
        return 0;
    out[(*count)++] = ':';
    /* One scalar more than fits tells a long name apart from one that fits
     * exactly; a long name ends in an ellipsis. */
    size_t name = utf8_scalars(emoji->name, out + 1, CONSOLE_LABEL - 2);
    if (name > CONSOLE_LABEL - 3) {
        name = CONSOLE_LABEL - 3;
        out[name] = 0x2026;
    }
    *count += name;
    out[(*count)++] = ':';
    return consumed;
}

static bool console_projection(void)
{
    project_symbols = !console_suppressed && theme_text_symbols();
    project_emoji = !console_suppressed && theme_emoji_names();
    return project_symbols || project_emoji;
}

/* Build a bounded projection and source-offset map. Mention labels cannot be
 * longer than their canonical token; console labels can, and shrink to one
 * cell once the rest of the text would not fit the layout capacity. */
static void project(const text_buffer *source, text_buffer *display, size_t *starts, size_t *ends,
                    unsigned char *styles, uint32_t *icons)
{
    bool console = console_projection();
    if (!source->mentions && !source->icon_resolver && !console) {
        *display = *source;
        return;
    }
    text_clear(display);
    display->first_row = source->first_row;
    display->goal_column = source->goal_column;
    display->trailing = source->trailing;
    for (size_t i = 0; i < source->length;) {
        char token[50] = {0};
        mention_range range;
        if (source->mentions && source->data[i] == '@' && i + 49 <= source->length) {
            for (size_t k = 0; k < 49; ++k)
                token[k] = source->data[i + k] < 128 ? (char)source->data[i + k] : '?';
        }
        bool atom = *token && mention_next(token, 0, &range) && range.start == 0 && range.end == 49;
        size_t end = atom ? i + 49 : i + 1;
        uint32_t icon = 0;
        size_t icon_length = !atom && source->icon_resolver
                                 ? source->icon_resolver(source->icon_context, source->data,
                                                         source->length, i, &icon)
                                 : 0;
        if (icon_length && icon_length <= source->length - i) {
            size_t at = display->length++;
            display->data[at] = 0x3000;
            if (starts)
                starts[at] = i;
            if (ends)
                ends[at] = i + icon_length;
            if (icons)
                icons[at] = icon;
            if (styles)
                styles[at] = 0;
            if (source->cursor == i)
                display->cursor = at;
            else if (source->cursor > i && source->cursor <= i + icon_length)
                display->cursor = at + 1;
            i += icon_length;
            continue;
        }
        uint32_t substitute[CONSOLE_LABEL];
        size_t substitute_length = 0;
        size_t replaced =
            console && !atom ? console_label(source, i, substitute, &substitute_length) : 0;
        if (replaced) {
            /* Every remaining scalar still needs a cell: past the capacity a
             * label shrinks to one placeholder. */
            if (display->length + substitute_length + (source->length - i - replaced) >
                TEXT_LIMIT) {
                substitute[0] = '?';
                substitute_length = 1;
            }
            size_t begin = display->length;
            for (size_t k = 0; k < substitute_length; ++k) {
                size_t at = display->length++;
                display->data[at] = substitute[k];
                if (starts)
                    starts[at] = i;
                if (ends)
                    ends[at] = i + replaced;
                if (styles)
                    styles[at] = 0;
            }
            if (source->cursor == i)
                display->cursor = begin;
            else if (source->cursor > i && source->cursor <= i + replaced)
                display->cursor = display->length;
            i += replaced;
            continue;
        }
        if (!atom) {
            size_t at = display->length++;
            display->data[at] = source->data[i];
            if (starts)
                starts[at] = i;
            if (ends)
                ends[at] = i + 1;
            if (styles)
                styles[at] = 0;
            if (source->cursor == i)
                display->cursor = at;
            ++i;
            continue;
        }
        text_buffer label = {0};
        {
            const char *name =
                source->resolver ? source->resolver(source->resolver_context, range.id) : NULL;
            if (!text_decode(&label, name && *name ? name : _("usuário indisponível")))
                text_decode(&label, _("usuário indisponível"));
            if (label.length > 47) {
                char breaks[TEXT_LIMIT];
                set_graphemebreaks_utf32(label.data, label.length, NULL, breaks);
                size_t cut = 46;
                while (cut && breaks[cut - 1] != GRAPHEMEBREAK_BREAK)
                    --cut;
                label.length = cut;
                label.data[label.length++] = 0x2026;
            }
            memmove(label.data + 1, label.data, label.length * sizeof(label.data[0]));
            label.data[0] = '@';
            ++label.length;
        }
        size_t begin = display->length;
        for (size_t k = 0; k < label.length; ++k) {
            size_t at = display->length++;
            display->data[at] = label.data[k];
            if (starts)
                starts[at] = i;
            if (ends)
                ends[at] = end;
            if (styles)
                styles[at] = (unsigned char)atom;
        }
        if (source->cursor == i)
            display->cursor = begin;
        else if (source->cursor > i && source->cursor <= end)
            display->cursor = display->length;
        i = end;
    }
    display->data[display->length] = 0;
    if (source->cursor == source->length)
        display->cursor = display->length;
}
void text_mentions(text_buffer *buffer, mention_resolver resolver, void *context)
{
    buffer->mentions = true;
    buffer->resolver = resolver;
    buffer->resolver_context = context;
}
void text_project(const text_buffer *buffer, text_buffer *display)
{
    project(buffer, display, NULL, NULL, NULL, NULL);
}

void text_icons(text_buffer *buffer, text_icon_resolver resolver, text_icon_painter painter,
                void *context)
{
    buffer->icon_resolver = resolver;
    buffer->icon_painter = painter;
    buffer->icon_context = context;
    buffer->icon_map = NULL;
}

static void boundaries(const text_buffer *buffer, char breaks[TEXT_LIMIT])
{
    if (buffer->length)
        set_graphemebreaks_utf32(buffer->data, buffer->length, NULL, breaks);
    if (buffer->icon_resolver)
        for (size_t i = 0; i < buffer->length; ++i) {
            uint32_t icon;
            size_t length =
                buffer->icon_resolver(buffer->icon_context, buffer->data, buffer->length, i, &icon);
            if (!length || length > buffer->length - i)
                continue;
            for (size_t k = i; k + 1 < i + length; ++k)
                breaks[k] = GRAPHEMEBREAK_NOBREAK;
            breaks[i + length - 1] = GRAPHEMEBREAK_BREAK;
            i += length - 1;
        }
    if (buffer->mentions)
        for (size_t i = 0; i + 49 <= buffer->length; ++i) {
            if (buffer->data[i] != '@')
                continue;
            char token[50] = {0};
            mention_range r;
            for (size_t k = 0; k < 49; ++k)
                token[k] = buffer->data[i + k] < 128 ? (char)buffer->data[i + k] : '?';
            if (mention_next(token, 0, &r) && r.start == 0 && r.end == 49) {
                for (size_t k = i; k < i + 48; ++k)
                    breaks[k] = GRAPHEMEBREAK_NOBREAK;
                breaks[i + 48] = GRAPHEMEBREAK_BREAK;
                i += 48;
            }
        }
}

static size_t next(const text_buffer *buffer, size_t from, const char *breaks)
{
    while (from < buffer->length) {
        if (breaks[from++] == GRAPHEMEBREAK_BREAK)
            break;
    }
    return from;
}

static size_t previous(size_t from, const char *breaks)
{
    if (!from)
        return 0;
    --from;
    while (from && breaks[from - 1] != GRAPHEMEBREAK_BREAK)
        --from;
    return from;
}

static void normalize_cursor(text_buffer *buffer)
{
    char breaks[TEXT_LIMIT];
    boundaries(buffer, breaks);
    if (buffer->cursor && buffer->cursor < buffer->length &&
        breaks[buffer->cursor - 1] != GRAPHEMEBREAK_BREAK)
        buffer->cursor = next(buffer, buffer->cursor, breaks);
    buffer->goal_column = -1;
    buffer->trailing = false;
}

static bool allowed(uint32_t value)
{
    if (value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff) || value < 32 ||
        (value >= 0x7f && value <= 0x9f))
        return false;
    return g_unichar_isprint(value) || value == 0x200c || value == 0x200d;
}

bool text_insert(text_buffer *buffer, uint32_t character, bool multiline)
{
    if (character == '\r')
        character = '\n';
    if (character == '\t')
        character = ' ';
    if (character == '\n' ? !multiline : !allowed(character))
        return false;
    size_t from, to;
    if (text_selection(buffer, &from, &to)) {
        memmove(buffer->data + from, buffer->data + to,
                (buffer->length - to + 1) * sizeof(buffer->data[0]));
        buffer->length -= to - from;
        buffer->cursor = from;
    }
    if (buffer->length >= TEXT_LIMIT)
        return false;
    text_unselect(buffer);
    memmove(buffer->data + buffer->cursor + 1, buffer->data + buffer->cursor,
            (buffer->length - buffer->cursor + 1) * sizeof(buffer->data[0]));
    buffer->data[buffer->cursor++] = (utf32_t)character;
    ++buffer->length;
    normalize_cursor(buffer);
    return true;
}

void text_delete(text_buffer *buffer, bool backward)
{
    char breaks[TEXT_LIMIT];
    boundaries(buffer, breaks);
    size_t from = backward ? previous(buffer->cursor, breaks) : buffer->cursor;
    size_t to = backward ? buffer->cursor : next(buffer, buffer->cursor, breaks);
    text_selection(buffer, &from, &to);
    memmove(buffer->data + from, buffer->data + to,
            (buffer->length - to + 1) * sizeof(buffer->data[0]));
    buffer->length -= to - from;
    buffer->cursor = from;
    normalize_cursor(buffer);
    text_unselect(buffer);
}

void text_horizontal(text_buffer *buffer, bool right)
{
    if (right && buffer->trailing) {
        buffer->trailing = false;
        buffer->goal_column = -1;
        return;
    }
    char breaks[TEXT_LIMIT];
    boundaries(buffer, breaks);
    buffer->cursor =
        right ? next(buffer, buffer->cursor, breaks) : previous(buffer->cursor, breaks);
    buffer->goal_column = -1;
    buffer->trailing = false;
}

static text_cell cell(const text_buffer *buffer, size_t start, size_t end)
{
    text_cell result = {.start = start, .end = end};
    if (buffer->icon_map && buffer->icon_map[start]) {
        result.icon = buffer->icon_map[start];
        result.width = 2;
        result.glyph[0] = ' ';
        return result;
    }
    if (end == start + 1 && buffer->data[start] == '\n') {
        result.newline = true;
        return result;
    }
    /* ncurses stores one spacing character and bounded combining marks per
     * cell. A cluster it cannot hold shows its first character alone, without
     * changing the underlying draft; this keeps cursor positions and wrapping
     * exact. */
    bool supported = end - start < CCHARW_MAX;
    size_t used = 0; /* A 16-bit wchar_t needs two units outside the BMP. */
    for (size_t i = start; i < end && supported; ++i) {
        uint32_t character = buffer->data[i];
        int width = papo_unicode_width(character);
        wchar_t units[2];
        size_t count = 0;
        if (!g_unichar_isprint(character) || character == 0x200c || character == 0x200d ||
            (character >= 0xfe00 && character <= 0xfe0f) ||
            (character >= 0xe0100 && character <= 0xe01ef) ||
            (i == start ? width <= 0 : width != 0) ||
            !(count = papo_wchar_encode(character, units)) || used + count >= CCHARW_MAX)
            supported = false;
        else {
            memcpy(result.glyph + used, units, count * sizeof(*units));
            used += count;
            if (i == start)
                result.width = width;
        }
    }
    if (!supported) {
        /* The heart of ❤️, the thumb of 👍🏽, the first person of a family; a
         * flag, two regional indicators, as a flag symbol. The width is the one
         * of what is drawn. Anything else keeps the placeholder. */
        memset(result.glyph, 0, sizeof(result.glyph));
        uint32_t first = buffer->data[start];
        if (first >= 0x1f1e6 && first <= 0x1f1ff)
            first = 0x2691;
        int width = papo_unicode_width(first);
        wchar_t units[2];
        size_t count = 0;
        if (g_unichar_isprint(first) && width > 0 && first != 0x200d &&
            !(first >= 0xfe00 && first <= 0xfe0f) && (count = papo_wchar_encode(first, units)) &&
            count < CCHARW_MAX) {
            memcpy(result.glyph, units, count * sizeof(*units));
            result.width = width;
        } else {
            result.glyph[0] = '?';
            result.width = 1;
        }
    }
    return result;
}

static void measure_plain(const text_buffer *buffer, int width, text_layout *layout)
{
    memset(layout, 0, sizeof(*layout));
    /* Reserve a cell for an end-of-line cursor, without a phantom blank line
     * when an explicit newline follows text filling the available width. */
    if (width < 3)
        width = 3;
    --width;
    char breaks[TEXT_LIMIT];
    boundaries(buffer, breaks);
    int row = 0, column = 0;
    for (size_t start = 0; start < buffer->length;) {
        size_t end = next(buffer, start, breaks);
        text_cell value = cell(buffer, start, end);
        if (column + value.width > width) {
            ++row;
            column = 0;
        }
        value.row = row;
        value.column = column;
        layout->cells[layout->count++] = value;
        if (buffer->cursor == start) {
            layout->cursor_row = row;
            layout->cursor_column = column;
        }
        column += value.width;
        if (value.newline) {
            ++row;
            column = 0;
        }
        start = end;
    }
    layout->cells[layout->count++] =
        (text_cell){.start = buffer->length, .end = buffer->length, .row = row, .column = column};
    if (buffer->cursor == buffer->length) {
        layout->cursor_row = row;
        layout->cursor_column = column;
    }
    layout->rows = row + 1;
    if (buffer->trailing) {
        for (size_t i = 0; i + 1 < layout->count; ++i) {
            const text_cell *point = &layout->cells[i];
            if (!point->newline && point->end == buffer->cursor &&
                point->row < layout->cursor_row) {
                layout->cursor_row = point->row;
                layout->cursor_column = point->column + point->width;
                break;
            }
        }
    }
}

void text_measure(const text_buffer *buffer, int width, text_layout *layout)
{
    if (!buffer->mentions && !buffer->icon_resolver && !console_projection()) {
        measure_plain(buffer, width, layout);
        for (size_t i = 0; i < layout->count; ++i) {
            layout->cells[i].display_start = layout->cells[i].start;
            layout->cells[i].display_end = layout->cells[i].end;
        }
        return;
    }
    text_buffer display;
    size_t starts[TEXT_LIMIT + 1], ends[TEXT_LIMIT + 1];
    unsigned char styles[TEXT_LIMIT + 1] = {0};
    uint32_t icons[TEXT_LIMIT + 1] = {0};
    project(buffer, &display, starts, ends, styles, icons);
    display.icon_map = icons;
    display.icon_resolver = NULL;
    display.mentions = false;
    starts[display.length] = ends[display.length] = buffer->length;
    measure_plain(&display, width, layout);
    for (size_t i = 0; i < layout->count; ++i) {
        text_cell *c = &layout->cells[i];
        size_t a = c->start, b = c->end;
        c->display_start = a;
        c->display_end = b;
        c->mention = styles[a];
        c->start = starts[a];
        c->end = b > a ? ends[b - 1] : starts[a];
    }
}
/* libunibreak chooses word/Unicode line boundaries; the existing text
 * decoder supplies sanitized graphemes and their actual terminal widths. */
void text_measure_words(const text_buffer *buffer, int width, text_layout *layout)
{
    char breaks[TEXT_LIMIT];
    text_buffer visible;
    text_project(buffer, &visible);
    init_linebreak();
    set_linebreaks_utf32(visible.data, visible.length, NULL, breaks);
    text_measure(buffer, TEXT_LIMIT * 2 + 1, layout);
    size_t count = layout->count - 1;
    int row = 0, column = 0;
    for (size_t start = 0; start < count;) {
        size_t end = start, boundary = start;
        column = 0;
        while (end < count && !layout->cells[end].newline &&
               column + layout->cells[end].width <= width) {
            const text_cell *cell = &layout->cells[end++];
            column += cell->width;
            if (breaks[cell->display_end - 1] == LINEBREAK_ALLOWBREAK)
                boundary = end;
        }
        if (end < count && !layout->cells[end].newline && boundary > start)
            end = boundary;
        if (end == start && !layout->cells[end].newline)
            ++end;
        column = 0;
        for (size_t k = start; k < end; ++k) {
            layout->cells[k].row = row;
            layout->cells[k].column = column;
            column += layout->cells[k].width;
        }
        if (end < count && layout->cells[end].newline) {
            layout->cells[end].row = row;
            layout->cells[end].column = column;
            ++end;
            ++row;
            column = 0;
        } else if (end < count) {
            ++row;
            column = 0;
        }
        start = end;
    }
    layout->cells[count].row = row;
    layout->cells[count].column = column;
    layout->rows = row + 1;
}

static size_t offset_at(const text_layout *layout, int row, int column)
{
    size_t result = 0;
    for (size_t i = 0; i < layout->count; ++i) {
        const text_cell *point = &layout->cells[i];
        if (point->row > row || (point->row == row && point->column > column))
            break;
        result =
            !point->newline && column >= point->column + point->width ? point->end : point->start;
    }
    return result;
}

static void position_at(text_buffer *buffer, const text_layout *layout, int row, int column)
{
    buffer->cursor = offset_at(layout, row, column);
    buffer->trailing = false;
    for (size_t i = 0; i + 1 < layout->count; ++i) {
        const text_cell *point = &layout->cells[i];
        if (!point->newline && point->end == buffer->cursor && point->row == row &&
            layout->cells[i + 1].row > row)
            buffer->trailing = true;
    }
}

void text_vertical(text_buffer *buffer, int width, int direction)
{
    text_layout layout;
    text_measure(buffer, width, &layout);
    if (buffer->goal_column < 0)
        buffer->goal_column = layout.cursor_column;
    int row = layout.cursor_row + direction;
    if (row < 0 || row >= layout.rows)
        return;
    position_at(buffer, &layout, row, buffer->goal_column);
}

void text_line_edge(text_buffer *buffer, int width, bool end)
{
    text_layout layout;
    text_measure(buffer, width, &layout);
    position_at(buffer, &layout, layout.cursor_row, end ? INT_MAX : 0);
    buffer->goal_column = -1;
}

void text_click(text_buffer *buffer, int width, int row, int column)
{
    text_layout layout;
    text_measure(buffer, width, &layout);
    position_at(buffer, &layout, row, column);
    buffer->goal_column = -1;
    text_unselect(buffer);
    /* The click reached a text field, where the user types next. */
    ui_mouse_keyboard_request();
}
void text_drag(text_buffer *buffer, int width, int row, int column)
{
    size_t anchor = buffer->selecting ? buffer->anchor : buffer->cursor;
    text_click(buffer, width, row, column);
    buffer->anchor = anchor;
    buffer->selecting = true;
}

static void text_word(text_buffer *buffer, bool right)
{
    char words[TEXT_LIMIT], graphemes[TEXT_LIMIT];
    if (!buffer->length)
        return;
    set_wordbreaks_utf32(buffer->data, buffer->length, NULL, words);
    boundaries(buffer, graphemes);
    for (size_t i = 0; i < buffer->length; ++i)
        if (graphemes[i] != GRAPHEMEBREAK_BREAK)
            words[i] = WORDBREAK_NOBREAK;
    size_t at = buffer->cursor;
    if (right) {
        while (at < buffer->length && g_unichar_isspace(buffer->data[at]))
            at = next(buffer, at, graphemes);
        while (at < buffer->length)
            if (words[at++] == WORDBREAK_BREAK)
                break;
    } else {
        while (at && g_unichar_isspace(buffer->data[previous(at, graphemes)]))
            at = previous(at, graphemes);
        if (at) {
            --at;
            while (at && words[at - 1] != WORDBREAK_BREAK)
                --at;
        }
    }
    buffer->cursor = at;
    buffer->goal_column = -1;
    buffer->trailing = false;
}
bool text_edit(text_buffer *buffer, int type, uint32_t key, int width, bool multiline)
{
    if (type == KEY_CODE_YES && key == TEXT_SHIFT_ENTER) {
        if (multiline)
            text_insert(buffer, '\n', true);
        return multiline;
    }
    if (type == OK) {
        if (key == 1) { /* Ctrl+A selects all the text, as in most programs. */
            buffer->anchor = 0;
            buffer->cursor = buffer->length;
            buffer->selecting = buffer->length > 0;
            buffer->goal_column = -1;
            buffer->trailing = false;
            return true;
        }
        if (key == 3 || key == 21) {
            text_clear(buffer);
            return true;
        }
        if (key == 23) { /* Ctrl+W also deletes the previous word. */
            text_delete_word(buffer, false);
            return true;
        }
        if (key == 8 || key == 127) {
            text_delete(buffer, true);
            return true;
        }
        if (multiline && key == 14) {
            text_insert(buffer, '\n', true);
            return true;
        }
        if (allowed(key)) {
            text_insert(buffer, key, multiline);
            return true;
        }
        return false;
    }
    if (type != KEY_CODE_YES)
        return false;
    if (key == TEXT_CTRL_BACKSPACE || key == TEXT_SUPER_BACKSPACE) {
        text_delete_word(buffer, false);
        return true;
    }
    if (key == KEY_BACKSPACE || key == KEY_DC) {
        text_delete(buffer, key == KEY_BACKSPACE);
        return true;
    }
    int direction = -1;
    bool shift = false, control = false;
    if (key >= TEXT_SHIFT_LEFT && key <= TEXT_CTRL_SHIFT_END) {
        int group = (int)(key - TEXT_SHIFT_LEFT) / 6;
        direction = (int)(key - TEXT_SHIFT_LEFT) % 6;
        shift = group != 1;
        control = group != 0;
    } else {
        if (key == KEY_LEFT || key == KEY_SLEFT)
            direction = 0;
        if (key == KEY_RIGHT || key == KEY_SRIGHT)
            direction = 1;
        if (key == KEY_UP || key == KEY_SR)
            direction = 2;
        if (key == KEY_DOWN || key == KEY_SF)
            direction = 3;
        if (key == KEY_HOME || key == KEY_SHOME)
            direction = 4;
        if (key == KEY_END || key == KEY_SEND)
            direction = 5;
        shift = key == KEY_SLEFT || key == KEY_SRIGHT || key == KEY_SR || key == KEY_SF ||
                key == KEY_SHOME || key == KEY_SEND;
    }
    if (direction < 0)
        return false;
    size_t anchor = buffer->selecting ? buffer->anchor : buffer->cursor, lo, hi;
    bool collapse = !shift && !control && direction < 2 && text_selection(buffer, &lo, &hi);
    if (collapse) {
        buffer->cursor = direction ? hi : lo;
        buffer->goal_column = -1;
        buffer->trailing = false;
    } else if (control && direction < 2)
        text_word(buffer, direction == 1);
    else if (control) {
        buffer->cursor = direction == 3 || direction == 5 ? buffer->length : 0;
        buffer->trailing = false;
        buffer->goal_column = -1;
    } else if (direction < 2)
        text_horizontal(buffer, direction == 1);
    else if (direction < 4)
        text_vertical(buffer, width, direction == 2 ? -1 : 1);
    else
        text_line_edge(buffer, width, direction == 5);
    if (shift) {
        buffer->anchor = anchor;
        buffer->selecting = true;
    } else
        text_unselect(buffer);
    return true;
}

void text_keep_cursor(text_buffer *buffer, const text_layout *layout, int height)
{
    if (layout->cursor_row < buffer->first_row)
        buffer->first_row = layout->cursor_row;
    if (layout->cursor_row >= buffer->first_row + height)
        buffer->first_row = layout->cursor_row - height + 1;
    int last = layout->rows - height;
    if (last < 0)
        last = 0;
    if (buffer->first_row > last)
        buffer->first_row = last;
}

bool text_insert_buffer(text_buffer *buffer, const text_buffer *insertion)
{
    if (!insertion->length)
        return true;
    size_t from = buffer->cursor, to = buffer->cursor;
    text_selection(buffer, &from, &to);
    if (insertion->length > TEXT_LIMIT - (buffer->length - (to - from)))
        return false;
    memmove(buffer->data + from + insertion->length, buffer->data + to,
            (buffer->length - to + 1) * sizeof(buffer->data[0]));
    memcpy(buffer->data + from, insertion->data, insertion->length * sizeof(buffer->data[0]));
    buffer->length = buffer->length - (to - from) + insertion->length;
    buffer->cursor = from + insertion->length;
    normalize_cursor(buffer);
    text_unselect(buffer);
    return true;
}
void text_paste_cancel(text_paste *paste)
{
    volatile unsigned char *p = (volatile unsigned char *)paste;
    for (size_t i = 0; i < sizeof(*paste); ++i)
        p[i] = 0;
}
void text_paste_begin(text_paste *paste)
{
    text_paste_cancel(paste);
    paste->active = true;
}
int text_paste_read(text_paste *paste, uint32_t *key, bool multiline, int (*read_key)(uint32_t *),
                    int timeout_ms)
{
    timeout(0);
    int type = ERR;
    for (int count = 0; count < 256; ++count) {
        if (!count)
            timeout(timeout_ms);
        type = read_key(key);
        timeout(0);
        if (type == ERR)
            break;
        if (type == KEY_CODE_YES) {
            if (*key == TEXT_PASTE_END || *key == KEY_RESIZE)
                break;
            if (*key == KEY_MOUSE) {
                MEVENT ignored;
                while (getmouse(&ignored) == OK) {
                    ui_mouse_keyboard_event(ignored.bstate);
                }
            }
            type = ERR;
            continue;
        }
        uint32_t value = *key;
        if (value == '\n' && paste->cr) {
            paste->cr = false;
            type = ERR;
            continue;
        }
        paste->cr = value == '\r';
        if (value == '\r')
            value = '\n';
        if (value == '\t')
            value = ' ';
        if ((value == '\n' && multiline) || allowed(value)) {
            if (paste->text.length < TEXT_LIMIT)
                paste->text.data[paste->text.length++] = value;
            else
                paste->truncated = true;
        }
        type = ERR;
    }
    timeout(timeout_ms);
    paste->text.data[paste->text.length] = 0;
    return type;
}

void text_delete_word(text_buffer *buffer, bool right)
{
    size_t lo, hi;
    if (text_selection(buffer, &lo, &hi)) {
        text_delete(buffer, true);
        return;
    }
    size_t mark = buffer->cursor;
    text_word(buffer, right); /* Cursor lands on the far edge of the word. */
    size_t from = buffer->cursor, to = mark;
    if (from == to) {
        buffer->cursor = mark;
        return;
    }
    if (from > to) {
        size_t swap = from;
        from = to;
        to = swap;
    }
    memmove(buffer->data + from, buffer->data + to,
            (buffer->length - to + 1) * sizeof(buffer->data[0]));
    buffer->length -= to - from;
    buffer->cursor = from;
    normalize_cursor(buffer);
    text_unselect(buffer);
}

bool text_paste_commit(text_paste *paste, text_buffer *buffer)
{
    bool ok = !paste->truncated && buffer && text_insert_buffer(buffer, &paste->text);
    text_paste_cancel(paste);
    return ok;
}

/* curses adds the window's attributes to each character it writes, so bold
 * that theme_text_attributes drops from black text must leave the window too
 * while the text is drawn. Returns the attributes to restore afterwards. */
static attr_t unbold_window(WINDOW *window)
{
    attr_t attributes = getattrs(window);
    if ((attributes & A_BOLD) && theme_colors() && COLORS < 256)
        wattr_off(window, A_BOLD, NULL);
    return attributes;
}

void text_draw_field(WINDOW *window, const text_buffer *buffer, int *first, int y, int x, int width,
                     bool masked)
{
    text_layout layout;
    console_suppressed = masked;
    text_measure(buffer, TEXT_LIMIT * 2 + 1, &layout);
    console_suppressed = false;
    if (layout.cursor_column < *first)
        *first = layout.cursor_column;
    if (layout.cursor_column >= *first + width)
        *first = layout.cursor_column - width + 1;
    for (size_t i = 0; i + 1 < layout.count; ++i) {
        const text_cell *c = &layout.cells[i];
        if (c->column < *first && c->column + c->width > *first)
            *first = c->column + c->width;
    }
    attr_t attributes = unbold_window(window);
    size_t lo = 0, hi = 0;
    bool selection = text_selection(buffer, &lo, &hi);
    for (size_t i = 0; i + 1 < layout.count; ++i) {
        const text_cell *c = &layout.cells[i];
        if (c->newline || c->column < *first || c->column + c->width > *first + width)
            continue;
        bool selected = selection && c->start < hi && c->end > lo;
        attr_t style = selected ? A_BOLD | (theme_colors() ? 0 : A_REVERSE) : attributes & ~A_COLOR;
        short pair =
            selected ? (theme_colors() ? THEME_TEXT_SELECTION : 0) : PAIR_NUMBER(attributes);
        cchar_t glyph;
        if (setcchar(&glyph, masked ? L"*" : c->glyph, theme_text_attributes(style, pair), pair,
                     NULL) == OK)
            for (int n = 0; n < (masked ? c->width : 1); ++n)
                mvwadd_wch(window, y, x + c->column - *first + n, &glyph);
    }
    wattrset(window, attributes);
    wmove(window, y, x + layout.cursor_column - *first);
}

void text_draw(WINDOW *window, const text_buffer *buffer, const text_layout *layout, int first,
               int height, int y, int x)
{
    attr_t attributes = unbold_window(window);
    size_t lo = 0, hi = 0;
    bool selection = text_selection(buffer, &lo, &hi);
    for (size_t i = 0; i + 1 < layout->count; ++i) {
        const text_cell *point = &layout->cells[i];
        bool selected = selection && point->start < hi && point->end > lo;
        if ((point->newline && !selected) || point->row < first || point->row >= first + height)
            continue;
        cchar_t glyph;
        short pair = selected         ? (theme_colors() ? THEME_TEXT_SELECTION : 0)
                     : point->mention ? THEME_PANEL_ACCENT
                                      : PAIR_NUMBER(attributes);
        attr_t style = selected ? A_BOLD | (theme_colors() ? 0 : A_REVERSE)
                                : (attributes & ~A_COLOR) | (point->mention ? A_BOLD : 0);
        if (point->icon && buffer->icon_painter) {
            wattrset(window, style | COLOR_PAIR(pair));
            mvwhline(window, y + point->row - first, x + point->column, ' ', 2);
            if (!buffer->icon_painter(buffer->icon_context, window, point->icon,
                                      y + point->row - first, x + point->column, pair, selected,
                                      point->start))
                mvwaddstr(window, y + point->row - first, x + point->column, "· ");
            continue;
        }
        if (setcchar(&glyph, point->newline ? L" " : point->glyph,
                     theme_text_attributes(style, pair), pair, NULL) == OK)
            mvwadd_wch(window, y + point->row - first, x + point->column, &glyph);
    }
    wattrset(window, attributes);
}

/* Curses has no strikethrough attribute, so struck text carries a combining
 * long stroke overlay; text-symbol modes and the Linux console, whose fonts
 * lack it, dim the text instead. */
static bool strike_overlay(void)
{
    return !theme_text_symbols();
}

void text_draw_styled(WINDOW *w, const text_buffer *b, const text_layout *l,
                      const unsigned char *mask, size_t length, int first, int height, int y, int x,
                      int normal, int accent, int muted, int code)
{
    (void)b;
    attr_t attributes = unbold_window(w);
    for (size_t i = 0; i + 1 < l->count; ++i) {
        const text_cell *c = &l->cells[i];
        if (c->newline || c->row < first || c->row >= first + height)
            continue;
        unsigned char marks = mask && c->start < length ? mask[c->start] : 0;
        int pair = normal;
        attr_t style = A_NORMAL;
        if (marks & MARKDOWN_MENTION) {
            pair = accent;
            style = A_BOLD;
        } else {
            if (marks & MARKDOWN_CODE) {
                pair = code;
                if (!theme_colors())
                    style |= A_REVERSE;
            } else if (marks & MARKDOWN_LINK)
                pair = accent;
            else if (marks & MARKDOWN_DECOR || (marks & MARKDOWN_STRIKE && !strike_overlay()))
                pair = muted;
            if (marks & MARKDOWN_STRIKE && !strike_overlay())
                style |= A_DIM;
            if (marks & (MARKDOWN_LINK | MARKDOWN_UNDERLINE))
                style |= A_UNDERLINE;
            if (marks & MARKDOWN_BOLD)
                style |= A_BOLD;
            if (marks & MARKDOWN_ITALIC)
                style |= A_ITALIC;
        }
        wchar_t text[CCHARW_MAX + 1] = {0};
        memcpy(text, c->glyph, sizeof(c->glyph));
        if (marks & MARKDOWN_STRIKE && !(marks & MARKDOWN_MENTION) && strike_overlay()) {
            size_t used = wcsnlen(text, CCHARW_MAX);
            if (used && used < CCHARW_MAX)
                text[used] = 0x0336;
        }
        cchar_t glyph;
        if (setcchar(&glyph, text, theme_text_attributes(style, pair), pair, NULL) == OK)
            mvwadd_wch(w, y + c->row - first, x + c->column, &glyph);
    }
    wattrset(w, attributes);
}

void text_clear(text_buffer *buffer)
{
    memset(buffer, 0, sizeof(*buffer));
    buffer->goal_column = -1;
}

bool text_decode(text_buffer *buffer, const char *utf8)
{
    text_clear(buffer);
    while (*utf8) {
        uint32_t character;
        size_t length = papo_utf8_next(utf8, &character);
        if (!length || length == (size_t)-1 || length == (size_t)-2)
            return false;
        utf8 += length;
        if (character == '\t')
            character = ' ';
        if (character == '\r')
            continue;
        if (character != '\n' && !allowed((uint32_t)character))
            continue;
        if (buffer->length == TEXT_LIMIT)
            return false;
        buffer->data[buffer->length++] = (utf32_t)character;
    }
    buffer->cursor = buffer->length;
    return true;
}

char *text_sanitize(const char *utf8)
{
    if (!utf8 || !g_utf8_validate(utf8, -1, NULL))
        return NULL;
    GString *out = g_string_sized_new(strlen(utf8) + 1);
    while (*utf8) {
        uint32_t character;
        size_t length = papo_utf8_next(utf8, &character);
        if (!length || length == (size_t)-1 || length == (size_t)-2) {
            g_string_free(out, TRUE);
            return NULL;
        }
        utf8 += length;
        if (character == '\t')
            character = ' ';
        if (character == '\r' || (character != '\n' && !allowed(character)))
            continue;
        g_string_append_unichar(out, (gunichar)character);
    }
    return g_string_free(out, FALSE);
}

bool text_encode(const text_buffer *buffer, char output[TEXT_UTF8_BYTES])
{
    if (!buffer || !output || buffer->length > TEXT_LIMIT)
        return false;
    size_t length = 0;
    for (size_t i = 0; i < buffer->length; ++i) {
        gunichar scalar = buffer->data[i];
        if (!scalar || !g_unichar_validate(scalar))
            return false;
        char bytes[6];
        size_t count = (size_t)g_unichar_to_utf8(scalar, bytes);
        if (count >= TEXT_UTF8_BYTES - length)
            return false;
        memcpy(output + length, bytes, count);
        length += count;
    }
    output[length] = '\0';
    return true;
}

bool text_decode_chunk(text_buffer *buffer, const char **utf8)
{
    text_clear(buffer);
    const char *positions[TEXT_LIMIT + 1];
    const char *p = *utf8;
    while (*p && buffer->length < TEXT_LIMIT) {
        const char *start = p;
        uint32_t character;
        size_t length = papo_utf8_next(p, &character);
        if (!length || length == (size_t)-1 || length == (size_t)-2)
            return false;
        p += length;
        if (character == '\t')
            character = ' ';
        if (character == '\r')
            continue;
        if (character != '\n' && !allowed((uint32_t)character))
            continue;
        positions[buffer->length] = start;
        buffer->data[buffer->length++] = (utf32_t)character;
    }
    if (*p && buffer->length == TEXT_LIMIT) {
        char breaks[TEXT_LIMIT];
        boundaries(buffer, breaks);
        size_t cut = previous(buffer->length, breaks);
        if (cut) {
            p = positions[cut];
            buffer->length = cut;
        }
        /* A single cluster exceeding the segment capacity uses the existing
         * placeholder rendering; consume it in bounded pieces. */
    }
    buffer->data[buffer->length] = 0;
    buffer->cursor = buffer->length;
    *utf8 = p;
    return true;
}

int text_label_fade(WINDOW *window, int y, int x, int width, const char *utf8,
                    const int *fade_pairs, int fade_count)
{
    if (width <= 0)
        return 0;
    /* The label of the focused item, for the screen reader mode's cursor. */
    theme_focus_take(window, y, x);
    text_buffer buffer;
    text_layout layout;
    if (!text_decode_chunk(&buffer, &utf8))
        return 0;
    text_measure(&buffer, width + 1, &layout);
    /* The cells that fit, and whether the text goes on past them. */
    size_t shown = 0;
    int used = 0;
    bool cut = false;
    for (; shown + 1 < layout.count; ++shown) {
        text_cell *point = &layout.cells[shown];
        if (point->newline)
            break;
        if (point->row || used + point->width > width) {
            cut = true;
            break;
        }
        used += point->width;
    }
    /* Only a cut label fades, and only when it is longer than the fade. */
    int fade_start =
        cut && fade_pairs && fade_count > 0 && used > fade_count ? used - fade_count : used;
    attr_t attributes = window ? unbold_window(window) : 0;
    int column = 0;
    for (size_t i = 0; window && i < shown; ++i) {
        text_cell *point = &layout.cells[i];
        int pair = column >= fade_start ? fade_pairs[column - fade_start] : PAIR_NUMBER(attributes);
        cchar_t glyph;
        if (setcchar(&glyph, point->glyph, theme_text_attributes(attributes & ~A_COLOR, pair), pair,
                     NULL) == OK)
            mvwadd_wch(window, y, x + column, &glyph);
        column += point->width;
    }
    if (window)
        wattrset(window, attributes);
    return used;
}
int text_label(WINDOW *window, int y, int x, int width, const char *utf8)
{
    return text_label_fade(window, y, x, width, utf8, NULL, 0);
}
