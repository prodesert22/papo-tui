#define _POSIX_C_SOURCE 200809L
#include "config/view_state.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *url = "https://example.com/papo";
static const char *elsewhere = "https://other.example.com";
static const char *jose = "00000000-0000-4000-8000-000000000001";
static const char *maria = "00000000-0000-4000-8000-000000000002";
static const char *nobody = "00000000-0000-4000-8000-000000000003";
static const char *general = "00000000-0000-4000-8000-000000000010";
static const char *other = "00000000-0000-4000-8000-000000000011";
static const char *direct = "00000000-0000-4000-8000-000000000012";

static char *file_path(const char *root)
{
    static char path[4096];
    snprintf(path, sizeof(path), "%s/papo-tui/view-state.json", root);
    return path;
}

/* Replaces the state file as another program, or an earlier version, would. */
static void write_file(const char *root, const char *text)
{
    FILE *file = fopen(file_path(root), "w");
    assert(file && fputs(text, file) >= 0 && fclose(file) == 0);
}

static const char *shown(const char *server, const char *account)
{
    static char conversation[37];
    view_state_conversation(server, account, conversation);
    return conversation;
}

int main(void)
{
    char root[] = "/tmp/papo-view-XXXXXX";
    assert(mkdtemp(root));
    assert(setenv("XDG_STATE_HOME", root, 1) == 0);
    /* The same server twice: one tab per account. */
    const char *urls[] = {url, url, elsewhere}, *accounts[] = {jose, maria, jose};

    /* Nothing recorded yet. */
    assert(!*shown(url, jose));
    assert(view_state_latest(urls, accounts, 3) == SIZE_MAX);

    /* Two accounts of one server keep a last conversation each. */
    assert(view_state_save(url, jose, general));
    assert(view_state_save(url, maria, direct));
    struct stat st;
    assert(stat(file_path(root), &st) == 0 && (st.st_mode & 07777) == 0600);
    assert(!strcmp(shown(url, jose), general));
    assert(!strcmp(shown(url, maria), direct));
    assert(!*shown(url, nobody));
    assert(!*shown(elsewhere, jose));

    /* The account used last is the one that opens first. */
    assert(view_state_latest(urls, accounts, 3) == 1);
    assert(view_state_save(url, jose, other));
    assert(view_state_latest(urls, accounts, 3) == 0);
    assert(!strcmp(shown(url, jose), other));
    assert(!strcmp(shown(url, maria), direct));
    /* A server with no conversation open is still the one used last. */
    assert(view_state_save(elsewhere, jose, ""));
    assert(view_state_latest(urls, accounts, 3) == 2);
    assert(!*shown(elsewhere, jose));
    /* No account named: whichever account used that server last. */
    assert(!strcmp(shown(url, ""), other));
    const char *unknown[] = {"", "", ""};
    assert(view_state_latest(urls, unknown, 2) == 0);
    assert(view_state_latest(urls, NULL, 2) == 0);

    /* Invalid input is refused and leaves the file as it was. */
    assert(!view_state_save(url, "", general));
    assert(!view_state_save(url, "not-a-uuid", general));
    assert(!view_state_save("https://Example.com/papo/", jose, general));
    assert(!view_state_save(url, jose, "not-a-uuid"));
    assert(!strcmp(shown(url, jose), other));
    assert(!*shown(url, "not-a-uuid"));

    /* A file from the versions that kept one entry per server: the entry
     * answers for any account until an account records its own. */
    char legacy[1024];
    snprintf(legacy, sizeof(legacy),
             "{\"version\":1,\"contexts\":[{\"url\":\"%s\",\"conversation\":\"%s\"},"
             "{\"url\":\"%s\",\"conversation\":\"%s\"}]}",
             url, general, elsewhere, other);
    write_file(root, legacy);
    assert(!strcmp(shown(url, jose), general));
    assert(!strcmp(shown(url, maria), general));
    assert(view_state_latest(urls, accounts, 3) == 2);
    assert(view_state_save(url, jose, direct));
    assert(!strcmp(shown(url, jose), direct));
    /* The entry without an account was replaced, not kept beside the new one. */
    assert(!*shown(url, maria));
    assert(!strcmp(shown(elsewhere, maria), other));
    assert(view_state_latest(urls, accounts, 3) == 0);
    assert(view_state_save(url, maria, general));
    assert(!strcmp(shown(url, jose), direct));
    assert(!strcmp(shown(url, maria), general));

    /* Shapes no version wrote load as nothing instead of failing the client. */
    char invalid[4][1024];
    /* An account in the version that had none. */
    snprintf(invalid[0], sizeof(invalid[0]),
             "{\"version\":1,\"contexts\":[{\"url\":\"%s\",\"user_id\":\"%s\","
             "\"conversation\":\"%s\"}]}",
             url, jose, general);
    /* The same account of the same server twice. */
    snprintf(invalid[1], sizeof(invalid[1]),
             "{\"version\":2,\"contexts\":[{\"url\":\"%s\",\"user_id\":\"%s\","
             "\"conversation\":\"%s\"},{\"url\":\"%s\",\"user_id\":\"%s\","
             "\"conversation\":\"%s\"}]}",
             url, jose, general, url, jose, other);
    /* An account that is not a user id. */
    snprintf(invalid[2], sizeof(invalid[2]),
             "{\"version\":2,\"contexts\":[{\"url\":\"%s\",\"user_id\":\"\\u001b]52;c\","
             "\"conversation\":\"%s\"}]}",
             url, general);
    snprintf(invalid[3], sizeof(invalid[3]), "{broken");
    for (size_t i = 0; i < sizeof(invalid) / sizeof(*invalid); ++i) {
        write_file(root, invalid[i]);
        assert(!*shown(url, jose));
        assert(view_state_latest(urls, accounts, 3) == SIZE_MAX);
        assert(!view_state_save(url, jose, general));
    }

    unlink(file_path(root));
    char path[4200];
    snprintf(path, sizeof(path), "%s/papo-tui/view-state.lock", root);
    unlink(path);
    snprintf(path, sizeof(path), "%s/papo-tui", root);
    rmdir(path);
    rmdir(root);
    return 0;
}
