/* The test executable's synchronization with the pseudo-terminal harness. See test_sync.h and
 * tests/support/terminal_sync.py, which reads these messages. Linked into papo-tui-test only. */
#include "app/test_sync.h"
#include <ncurses.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <io.h>
#define isatty _isatty
#define STDIN_FILENO 0
#define STDOUT_FILENO 1
#else
#include <unistd.h>
#endif

/* The private characters a marker may be: U+F5A0 + id, id below MARKERS. */
enum { FIRST_MARKER = 0xF5A0, MARKERS = 64, WATCHED = 256 };

typedef struct {
    const void *object;
    test_sync_count network, local;
} watched;

static struct {
    bool enabled, ready;
    unsigned long long frame;
    int depth;
    int markers[MARKERS];
    int marker_count;
    unsigned network, local; /* This pass's work and the previous pass's. */
    unsigned previous_network, previous_local;
    bool reported;
    unsigned reported_network, reported_local;
    watched watching[WATCHED];
    int watch_count;
} state;

static void emit(const char *format, ...)
{
    char text[128];
    va_list arguments;
    va_start(arguments, format);
    int size = vsnprintf(text, sizeof(text), format, arguments);
    va_end(arguments);
    if (size <= 0 || (size_t)size >= sizeof(text))
        abort(); /* A message the harness could not read: the test must not go on. */
    /* What the program wrote before the message reaches the terminal before it. */
    fflush(stdout);
    for (int written = 0; written < size;) {
        int result = (int)write(STDOUT_FILENO, text + written, (size_t)(size - written));
        if (result <= 0)
            abort();
        written += result;
    }
}

void test_sync_init(void)
{
    const char *value = getenv("PAPO_TEST_SYNC");
    state.enabled =
        value && strcmp(value, "1") == 0 && isatty(STDIN_FILENO) && isatty(STDOUT_FILENO);
    /* Helpers and other programs the test executable starts never see it. */
#ifdef _WIN32
    _putenv("PAPO_TEST_SYNC=");
#else
    unsetenv("PAPO_TEST_SYNC");
#endif
}

bool test_sync_marker(unsigned long key)
{
    if (!state.enabled || key < FIRST_MARKER || key >= FIRST_MARKER + MARKERS)
        return false;
    if (state.marker_count == MARKERS)
        abort(); /* The harness never sends more than it can tell apart. */
    state.markers[state.marker_count++] = (int)(key - FIRST_MARKER);
    return true;
}

static void count(unsigned *network, unsigned *local)
{
    *network = *local = 0;
    for (int i = 0; i < state.watch_count; ++i) {
        const watched *w = &state.watching[i];
        if (w->network)
            *network += w->network(w->object);
        if (w->local)
            *local += w->local(w->object);
    }
}

void test_sync_flush(void)
{
    if (!state.enabled || state.depth)
        return;
    state.previous_network = state.network;
    state.previous_local = state.local;
    count(&state.network, &state.local);
    /* What finishes in one pass may start the next request in the following pass, so work is
     * reported as done only after a whole pass without any. */
    unsigned network =
        state.network > state.previous_network ? state.network : state.previous_network;
    unsigned local = state.local > state.previous_local ? state.local : state.previous_local;
    if (!state.ready) {
        state.ready = true;
        emit("\033]7777;r;%d;%d\007", LINES, COLS);
    }
    if (!state.reported || network != state.reported_network || local != state.reported_local) {
        state.reported = true;
        state.reported_network = network;
        state.reported_local = local;
        emit("\033]7777;p;%u;%u\007", network, local);
    }
    /* A marker is the last character the harness writes, so when it was read every key before
     * it had been read too. Those keys were handled before this read, and this pass drew what
     * they changed. */
    if (state.marker_count) {
        for (int i = 0; i < state.marker_count; ++i)
            emit("\033]7777;a;%d;%llu;%u;%u\007", state.markers[i], state.frame, network, local);
        state.marker_count = 0;
    }
}

void test_sync_frame_begin(void)
{
    if (!state.enabled || state.depth++)
        return;
    emit("\033]7777;b;%llu\007", ++state.frame);
}

void test_sync_frame_end(void)
{
    if (!state.enabled || --state.depth)
        return;
    emit("\033]7777;e;%llu;%d;%d\007", state.frame, LINES, COLS);
}

void test_sync_watch(const void *object, test_sync_count network, test_sync_count local)
{
    if (!state.enabled || !object)
        return;
    if (state.watch_count == WATCHED)
        abort(); /* Unwatched work would let a test go on too early. */
    state.watching[state.watch_count++] = (watched){object, network, local};
}

void test_sync_forget(const void *object)
{
    for (int i = 0; i < state.watch_count; ++i)
        if (state.watching[i].object == object) {
            state.watching[i] = state.watching[--state.watch_count];
            return;
        }
}
