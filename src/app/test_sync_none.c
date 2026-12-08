/* The published program's synchronization: none. See test_sync.h. */
#include "app/test_sync.h"

void test_sync_init(void)
{
}

bool test_sync_marker(unsigned long key)
{
    (void)key;
    return false;
}

void test_sync_flush(void)
{
}

void test_sync_frame_begin(void)
{
}

void test_sync_frame_end(void)
{
}

void test_sync_watch(const void *object, test_sync_count network, test_sync_count local)
{
    (void)object;
    (void)network;
    (void)local;
}

void test_sync_forget(const void *object)
{
    (void)object;
}
