/* papo-tui-test's synchronization (src/app/test_sync.c) on a pseudo-terminal of its own: the
 * messages tests/support/terminal_sync.py reads, in the order it relies on. */
#ifndef _XOPEN_SOURCE
#define _XOPEN_SOURCE 700
#endif
#include "app/test_sync.h"

#include <fcntl.h>
#include <ncurses.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(value)                                                                               \
    do {                                                                                           \
        if (!(value)) {                                                                            \
            fprintf(stderr, "check failed at line %d\n", __LINE__);                                \
            return 1;                                                                              \
        }                                                                                          \
    } while (0)

enum { MARKER = 0xF5A0 };

static int terminal_master = -1;
static unsigned network_work, local_work;

static unsigned network(const void *object)
{
    (void)object;
    return network_work;
}

static unsigned local(const void *object)
{
    (void)object;
    return local_work;
}

/* Standard input and output on a new pseudo-terminal, read back through its master. */
static int open_terminal(void)
{
    terminal_master = posix_openpt(O_RDWR | O_NOCTTY);
    if (terminal_master < 0 || grantpt(terminal_master) || unlockpt(terminal_master))
        return -1;
    const char *name = ptsname(terminal_master);
    int slave = name ? open(name, O_RDWR | O_NOCTTY) : -1;
    if (slave < 0 || dup2(slave, STDIN_FILENO) < 0 || dup2(slave, STDOUT_FILENO) < 0)
        return -1;
    close(slave);
    return 0;
}

/* Everything written so far, as a string. */
static const char *written(void)
{
    static char text[4096];
    size_t used = 0;
    struct pollfd ready = {.fd = terminal_master, .events = POLLIN};
    while (used < sizeof(text) - 1 && poll(&ready, 1, 100) > 0) {
        ssize_t got = read(terminal_master, text + used, sizeof(text) - 1 - used);
        if (got <= 0)
            break;
        used += (size_t)got;
    }
    text[used] = 0;
    return text;
}

static bool says(const char *expected)
{
    const char *got = written();
    if (strcmp(got, expected)) {
        fprintf(stderr, "expected %s\n     got %s\n", expected, got);
        return false;
    }
    return true;
}

/* Without PAPO_TEST_SYNC=1 nothing is written and the reserved characters are keys. */
static int silent(const char *value)
{
    if (value)
        setenv("PAPO_TEST_SYNC", value, 1);
    else
        unsetenv("PAPO_TEST_SYNC");
    CHECK(open_terminal() == 0);
    test_sync_init();
    CHECK(!test_sync_marker(MARKER));
    test_sync_watch(&network_work, network, local);
    network_work = 3;
    test_sync_flush();
    test_sync_frame_begin();
    test_sync_frame_end();
    test_sync_flush();
    CHECK(says(""));
    CHECK(!getenv("PAPO_TEST_SYNC"));
    return 0;
}

static int separately(int (*check)(const char *), const char *value)
{
    pid_t child = fork();
    if (child == 0)
        _exit(check(value));
    int status = 0;
    return child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status) &&
                   WEXITSTATUS(status) == 0
               ? 0
               : 1;
}

int main(void)
{
    CHECK(separately(silent, NULL) == 0);
    CHECK(separately(silent, "0") == 0);

    setenv("PAPO_TEST_SYNC", "1", 1);
    CHECK(open_terminal() == 0);
    test_sync_init();
    CHECK(!getenv("PAPO_TEST_SYNC")); /* Helpers the program starts never see it. */
    char expected[512];

    /* The first read: ready, then the work running. Nothing more until something changes. */
    test_sync_flush();
    snprintf(expected, sizeof(expected), "\033]7777;r;%d;%d\a\033]7777;p;0;0\a", LINES, COLS);
    CHECK(says(expected));
    test_sync_flush();
    CHECK(says(""));

    /* Work is reported at once and as finished only after a whole pass without it. */
    test_sync_watch(&network_work, network, NULL);
    test_sync_watch(&local_work, NULL, local);
    network_work = 2;
    local_work = 1;
    test_sync_flush();
    CHECK(says("\033]7777;p;2;1\a"));
    network_work = local_work = 0;
    test_sync_flush();
    CHECK(says(""));
    test_sync_flush();
    CHECK(says("\033]7777;p;0;0\a"));
    test_sync_forget(&network_work);
    network_work = 7;
    test_sync_flush();
    CHECK(says(""));

    /* Frames: nested drawing is one frame, and nothing is reported inside one. */
    test_sync_frame_begin();
    test_sync_frame_begin();
    test_sync_frame_end();
    test_sync_flush();
    test_sync_frame_end();
    snprintf(expected, sizeof(expected), "\033]7777;b;1\a\033]7777;e;1;%d;%d\a", LINES, COLS);
    CHECK(says(expected));

    /* Markers: only the 64 reserved characters, acknowledged in order at the next read with the
     * last frame and the work still running. */
    CHECK(!test_sync_marker('a'));
    CHECK(!test_sync_marker(MARKER - 1));
    CHECK(!test_sync_marker(MARKER + 64));
    CHECK(test_sync_marker(MARKER + 3));
    CHECK(test_sync_marker(MARKER + 63));
    local_work = 1;
    test_sync_frame_begin();
    test_sync_flush(); /* Inside a frame: not yet. */
    test_sync_frame_end();
    snprintf(expected, sizeof(expected), "\033]7777;b;2\a\033]7777;e;2;%d;%d\a", LINES, COLS);
    CHECK(says(expected));
    test_sync_flush();
    CHECK(says("\033]7777;p;0;1\a\033]7777;a;3;2;0;1\a\033]7777;a;63;2;0;1\a"));
    test_sync_flush();
    CHECK(says("")); /* Each marker is acknowledged once. */
    return 0;
}
