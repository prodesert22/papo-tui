#ifndef PAPO_APP_TEST_SYNC_H
#define PAPO_APP_TEST_SYNC_H

/* Only stdbool.h: any file may include this first without fixing libc's feature macros. */
#include <stdbool.h>

/* Synchronization with the pseudo-terminal test harness (tests/support/terminal_sync.py).
 *
 * Only papo-tui-test, which is never installed, links test_sync.c. papo-tui and every other
 * target get test_sync_none.c from papo_platform: each call there does nothing, no variable is
 * read and no input is reserved. With PAPO_TEST_SYNC=1 and a terminal on standard input and
 * output, the test executable tells the harness, in private OSC 7777 messages made of numbers
 * only, when the input sent before a marker was handled and drawn, when each frame begins and
 * ends, and how much work it still runs. All calls are made on the main thread. */

/* How many network requests (queued for the request budget or running) or how much local work
 * (worker tasks, background operations) object has at this moment. */
typedef unsigned (*test_sync_count)(const void *object);

/* Reads PAPO_TEST_SYNC once and removes it. First thing in main, before threads or processes. */
void test_sync_init(void);
/* Whether a key the terminal sent was a marker; the reader then returns ERR as if no key came. */
bool test_sync_marker(unsigned long key);
/* Before every read of the event loops, after their drawing: reports changes in the work still
 * running and acknowledges the markers read since the previous read. */
void test_sync_flush(void);
/* Around each frame; nested calls count as one frame. */
void test_sync_frame_begin(void);
void test_sync_frame_end(void);
/* Counts the work of object at every flush, from now until test_sync_forget(object). Either
 * counter may be NULL. */
void test_sync_watch(const void *object, test_sync_count network, test_sync_count local);
void test_sync_forget(const void *object);

#endif
