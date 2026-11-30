/* The rules that choose which playback streams of other programs are followed:
 * the numbers read from the server's properties, who started whom, the server
 * that can give one program's sound apart, and the table of followed streams.
 * None of it needs a sound server. */
#include "platform/linux/system_audio_rules.h"
#include <glib.h>
#include <stdio.h>

static void serial_text(void)
{
    uint32_t serial = 7;
    g_assert(system_audio_parse_serial("0", &serial));
    g_assert_cmpuint(serial, ==, 0);
    g_assert(system_audio_parse_serial("4294967295", &serial));
    g_assert_cmpuint(serial, ==, UINT32_MAX);
    g_assert(system_audio_parse_serial("12345", &serial));
    g_assert_cmpuint(serial, ==, 12345);
    /* A rejected text leaves the number as it was. */
    serial = 9;
    g_assert(!system_audio_parse_serial(NULL, &serial));
    g_assert(!system_audio_parse_serial("", &serial));
    g_assert(!system_audio_parse_serial("4294967296", &serial)); /* One past the largest. */
    g_assert(!system_audio_parse_serial("99999999999999999999999", &serial));
    g_assert(!system_audio_parse_serial("-1", &serial));
    g_assert(!system_audio_parse_serial("+1", &serial));
    g_assert(!system_audio_parse_serial(" 1", &serial));
    g_assert(!system_audio_parse_serial("1 ", &serial));
    g_assert(!system_audio_parse_serial("12a", &serial));
    g_assert(!system_audio_parse_serial("0x10", &serial));
    g_assert_cmpuint(serial, ==, 9);
}

static void pid_text(void)
{
    int32_t pid = 7;
    g_assert(system_audio_parse_pid("1", &pid));
    g_assert_cmpint(pid, ==, 1);
    g_assert(system_audio_parse_pid("2147483647", &pid));
    g_assert_cmpint(pid, ==, INT32_MAX);
    pid = 9;
    g_assert(!system_audio_parse_pid(NULL, &pid));
    g_assert(!system_audio_parse_pid("", &pid));
    g_assert(!system_audio_parse_pid("0", &pid)); /* No process has it. */
    g_assert(!system_audio_parse_pid("2147483648", &pid));
    g_assert(!system_audio_parse_pid("-5", &pid));
    g_assert(!system_audio_parse_pid("12 ", &pid));
    g_assert_cmpint(pid, ==, 9);
}

static void stat_parent(void)
{
    g_assert_cmpint(system_audio_stat_parent("1234 (papo-tui) S 567 1234 1234 0 -1 4194560"), ==,
                    567);
    g_assert_cmpint(system_audio_stat_parent("1234 (papo) R 2147483647\n"), ==, INT32_MAX);
    /* A name with spaces and brackets does not shift the fields. */
    g_assert_cmpint(system_audio_stat_parent("42 (a b) (c) S 99 42 42"), ==, 99);
    g_assert_cmpint(system_audio_stat_parent("42 (x) S 0 42 42"), ==, 0);
    g_assert_cmpint(system_audio_stat_parent("42 (x) S 15"), ==, 15); /* Last field. */
    g_assert_cmpint(system_audio_stat_parent(NULL), ==, 0);
    g_assert_cmpint(system_audio_stat_parent(""), ==, 0);
    g_assert_cmpint(system_audio_stat_parent("42 (x"), ==, 0);       /* No closing bracket. */
    g_assert_cmpint(system_audio_stat_parent("42 (x)"), ==, 0);      /* Nothing after it. */
    g_assert_cmpint(system_audio_stat_parent("42 (x)S 7 1"), ==, 0); /* No space after it. */
    g_assert_cmpint(system_audio_stat_parent("42 (x) "), ==, 0);     /* No state field. */
    g_assert_cmpint(system_audio_stat_parent("42 (x) S"), ==, 0);    /* No parent field. */
    g_assert_cmpint(system_audio_stat_parent("42 (x) S  7"), ==, 0); /* Empty field. */
    g_assert_cmpint(system_audio_stat_parent("42 (x) S abc 1"), ==, 0);
    g_assert_cmpint(system_audio_stat_parent("42 (x) S 2147483648 1"), ==, 0);
}

static void server_name(void)
{
    g_assert(system_audio_server_is_pipewire("PulseAudio (on PipeWire 1.6.11)"));
    g_assert(system_audio_server_is_pipewire("PipeWire"));
    g_assert(!system_audio_server_is_pipewire("pulseaudio"));
    g_assert(!system_audio_server_is_pipewire(""));
    g_assert(!system_audio_server_is_pipewire(NULL));
}

typedef struct {
    int32_t pid, parent;
    unsigned lookups;
} family;

static int32_t parent_in(int32_t pid, void *context)
{
    family *known = context;
    ++known->lookups;
    return pid == known->pid ? known->parent : 0;
}

#define SELF 100

static bool wanted(const char *serial, const char *pid, family *known, uint32_t *out)
{
    return system_audio_stream_wanted(serial, pid, SELF, parent_in, known, out);
}

static void stream_rules(void)
{
    family known = {.pid = 300, .parent = SELF};
    uint32_t serial = 0;

    /* Another program, whose parent is another process. */
    known.pid = 200;
    known.parent = 1;
    g_assert(wanted("55", "200", &known, &serial));
    g_assert_cmpuint(serial, ==, 55);
    g_assert_cmpuint(known.lookups, ==, 1);

    /* This process's own stream, which needs no lookup. */
    serial = 0;
    known.lookups = 0;
    g_assert(!wanted("56", "100", &known, &serial));
    g_assert_cmpuint(known.lookups, ==, 0);
    g_assert_cmpuint(serial, ==, 0);

    /* The stream of a process this one started. */
    known.pid = 300;
    known.parent = SELF;
    g_assert(!wanted("57", "300", &known, &serial));
    g_assert_cmpuint(serial, ==, 0);

    /* A grandchild is another program's: only the parent counts. */
    known.parent = 300;
    g_assert(wanted("58", "301", &known, &serial));
    g_assert_cmpuint(serial, ==, 58);

    /* A process whose parent cannot be read is not taken for a child. */
    known.pid = 999;
    g_assert(wanted("59", "400", &known, &serial));
    g_assert_cmpuint(serial, ==, 59);

    /* No usable serial: skipped, whoever plays it and without a lookup. */
    known.lookups = 0;
    serial = 0;
    g_assert(!wanted(NULL, "200", &known, &serial));
    g_assert(!wanted("", "200", &known, &serial));
    g_assert(!wanted("x1", "200", &known, &serial));
    g_assert(!wanted("4294967296", "200", &known, &serial));
    g_assert_cmpuint(known.lookups, ==, 0);
    g_assert_cmpuint(serial, ==, 0);

    /* No usable process id: nothing says whose it is, so it is kept. */
    g_assert(wanted("60", NULL, &known, &serial));
    g_assert_cmpuint(serial, ==, 60);
    g_assert(wanted("61", "", &known, &serial));
    g_assert_cmpuint(serial, ==, 61);
    g_assert(wanted("62", "not-a-number", &known, &serial));
    g_assert_cmpuint(serial, ==, 62);
    g_assert(wanted("63", "0", &known, &serial));
    g_assert_cmpuint(serial, ==, 63);
    g_assert_cmpuint(known.lookups, ==, 0);
}

static void list_is(const system_audio_table *table, size_t count, const uint32_t *expected)
{
    uint32_t serials[SYSTEM_AUDIO_LIMIT + 4];
    g_assert_cmpuint(system_audio_table_serials(table, serials, G_N_ELEMENTS(serials)), ==, count);
    for (size_t i = 0; i < count; ++i)
        g_assert_cmpuint(serials[i], ==, expected[i]);
}

static void table(void)
{
    system_audio_table t = {0};
    list_is(&t, 0, NULL);
    system_audio_table_remove(&t, 1); /* Nothing to remove from an empty table. */
    list_is(&t, 0, NULL);

    g_assert(system_audio_table_set(&t, 10, 110));
    list_is(&t, 1, (uint32_t[]){110});
    g_assert(system_audio_table_set(&t, 11, 111));
    g_assert(system_audio_table_set(&t, 12, 112));
    list_is(&t, 3, (uint32_t[]){110, 111, 112});

    /* A stream seen again keeps its place and takes the new serial. */
    g_assert(system_audio_table_set(&t, 11, 211));
    list_is(&t, 3, (uint32_t[]){110, 211, 112});

    /* Removing from the middle, the end, the start, and a stream not followed. */
    system_audio_table_remove(&t, 11);
    list_is(&t, 2, (uint32_t[]){110, 112});
    system_audio_table_remove(&t, 99);
    list_is(&t, 2, (uint32_t[]){110, 112});
    system_audio_table_remove(&t, 12);
    list_is(&t, 1, (uint32_t[]){110});
    system_audio_table_remove(&t, 10);
    list_is(&t, 0, NULL);

    /* A smaller limit cuts the copy; a limit of zero copies nothing. */
    g_assert(system_audio_table_set(&t, 1, 101));
    g_assert(system_audio_table_set(&t, 2, 102));
    g_assert(system_audio_table_set(&t, 3, 103));
    uint32_t two[2] = {0, 0}, none[1] = {7};
    g_assert_cmpuint(system_audio_table_serials(&t, two, 2), ==, 2);
    g_assert_cmpuint(two[0], ==, 101);
    g_assert_cmpuint(two[1], ==, 102);
    g_assert_cmpuint(system_audio_table_serials(&t, none, 0), ==, 0);
    g_assert_cmpuint(none[0], ==, 7);
}

static void table_limit(void)
{
    system_audio_table t = {0};
    for (uint32_t i = 0; i < SYSTEM_AUDIO_LIMIT; ++i)
        g_assert(system_audio_table_set(&t, i, 1000 + i));
    g_assert_cmpuint(t.count, ==, SYSTEM_AUDIO_LIMIT);

    /* One more is not followed, and nothing already followed is displaced. */
    g_assert(!system_audio_table_set(&t, 500, 1500));
    g_assert_cmpuint(t.count, ==, SYSTEM_AUDIO_LIMIT);
    uint32_t serials[SYSTEM_AUDIO_LIMIT + 4];
    g_assert_cmpuint(system_audio_table_serials(&t, serials, G_N_ELEMENTS(serials)), ==,
                     SYSTEM_AUDIO_LIMIT);
    g_assert_cmpuint(serials[SYSTEM_AUDIO_LIMIT - 1], ==, 1000 + SYSTEM_AUDIO_LIMIT - 1);

    /* A followed stream still updates when full, and a freed place takes a new one. */
    g_assert(system_audio_table_set(&t, 3, 2003));
    system_audio_table_remove(&t, 0);
    g_assert_cmpuint(t.count, ==, SYSTEM_AUDIO_LIMIT - 1);
    g_assert(system_audio_table_set(&t, 500, 1500));
    g_assert_cmpuint(system_audio_table_serials(&t, serials, G_N_ELEMENTS(serials)), ==,
                     SYSTEM_AUDIO_LIMIT);
    g_assert_cmpuint(serials[2], ==, 2003);
    g_assert_cmpuint(serials[SYSTEM_AUDIO_LIMIT - 1], ==, 1500);
}

int main(void)
{
    serial_text();
    pid_text();
    stat_parent();
    server_name();
    stream_rules();
    table();
    table_limit();
    puts("System audio rules verified.");
    return 0;
}
