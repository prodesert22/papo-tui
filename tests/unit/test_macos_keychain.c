/* The session store on macOS: a committed marker in the private state folder and
 * a generic password in the login keychain, with the names of one slot, restore
 * that session at the next start; a marker whose credential is gone restores
 * nothing. The fixtures are synthetic and removed at the end. */
#include "app/session_store.h"
#include "config/profiles.h"
#include "net/auth/client.h"
#include <Security/Security.h>
#include <assert.h>
#include <curl/curl.h>
#include <fcntl.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static CFMutableDictionaryRef item(const char *key)
{
    CFMutableDictionaryRef query = CFDictionaryCreateMutable(
        NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFStringRef account = CFStringCreateWithCString(NULL, key, kCFStringEncodingUTF8);
    assert(query && account);
    CFDictionarySetValue(query, kSecClass, kSecClassGenericPassword);
    CFDictionarySetValue(query, kSecAttrService, CFSTR("Papo TUI"));
    CFDictionarySetValue(query, kSecAttrAccount, account);
    CFRelease(account);
    return query;
}
static void store_credential(const char *key, const char *snapshot)
{
    CFMutableDictionaryRef query = item(key);
    SecItemDelete(query);
    CFDataRef data = CFDataCreate(NULL, (const UInt8 *)snapshot, (CFIndex)strlen(snapshot));
    CFDictionarySetValue(query, kSecValueData, data);
    OSStatus status = SecItemAdd(query, NULL);
    if (status != errSecSuccess)
        fprintf(stderr, "SecItemAdd: %d\n", (int)status);
    assert(status == errSecSuccess);
    CFRelease(data);
    CFRelease(query);
}
static bool delete_credential(const char *key)
{
    CFMutableDictionaryRef query = item(key);
    OSStatus status = SecItemDelete(query);
    CFRelease(query);
    return status == errSecSuccess;
}
static char *write_marker(const char *state, const char *scope, const char *url,
                          const char *account)
{
    char *folder = g_build_filename(state, "papo-tui", NULL);
    assert(g_mkdir_with_parents(folder, 0700) == 0 && chmod(folder, 0700) == 0);
    char *name = g_strdup_printf("session-%s.json", scope);
    char *path = g_build_filename(folder, name, NULL);
    /* Provider 4 is the keychain. */
    char *marker = g_strdup_printf("{\"version\":2,\"url\":\"%s\",\"user_id\":\"%s\","
                                   "\"restore_allowed\":true,\"provider\":4,\"revision\":1}",
                                   url, account);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW, 0600);
    assert(fd >= 0 && fchmod(fd, 0600) == 0);
    assert(write(fd, marker, strlen(marker)) == (ssize_t)strlen(marker) && close(fd) == 0);
    g_free(marker);
    g_free(name);
    g_free(folder);
    return path;
}
/* Polls until the store hands a session over or stops restoring. */
static char *restored(session_store *store, const char **url, unsigned *slot)
{
    auth_client *bound = NULL;
    gint64 deadline = g_get_monotonic_time() + 10000000;
    while (g_get_monotonic_time() < deadline) {
        session_store_poll(store, NULL);
        char *resume = session_store_take_resume(store, url, slot, &bound);
        if (resume) {
            assert(!bound);
            return resume;
        }
        if (!session_store_restoring(store))
            return NULL;
        g_usleep(1000);
    }
    assert(!"the keychain lookup did not finish");
    return NULL;
}

int main(void)
{
    assert(curl_global_init(CURL_GLOBAL_DEFAULT) == CURLE_OK);
    char *root = g_build_filename(g_get_tmp_dir(), "papo-keychain-á-XXXXXX", NULL);
    assert(g_mkdtemp(root));
    char *state = g_build_filename(root, "state", NULL);
    g_setenv("XDG_CONFIG_HOME", root, TRUE);
    g_setenv("XDG_STATE_HOME", state, TRUE);
    profile_config *config = profiles_create();
    assert(config && config->writable && config->directory >= 0);
    /* The slot is named after the configuration folder as the kernel names it,
     * as session_slot.c asks: /var is /private/var on macOS. */
    char resolved[PATH_MAX];
    assert(fcntl(config->directory, F_GETPATH, resolved) != -1);
    char *scope = g_compute_checksum_for_string(G_CHECKSUM_SHA256, resolved, -1);
    char snapshot[] = "synthetic-keychain-fixture";
    store_credential(scope, snapshot);
    char *marker = write_marker(state, scope, "https://one.example.test",
                                "00000000-0000-4000-8000-000000000001");

    session_store *store = session_store_create(config, true);
    assert(store && session_store_restoring(store));
    const char *url = NULL;
    unsigned slot = 99;
    char *resume = restored(store, &url, &slot);
    assert(resume && !strcmp(resume, snapshot) && slot == 0);
    assert(!strcmp(url, "https://one.example.test"));
    auth_session_free(&resume);
    session_store_destroy(store);

    /* The credential is gone: the marker alone restores nothing. */
    assert(delete_credential(scope));
    store = session_store_create(config, true);
    assert(store);
    resume = restored(store, &url, &slot);
    assert(!resume);
    session_store_destroy(store);
    puts("Keychain restore and a missing credential verified.");

    delete_credential(scope);
    g_unlink(marker);
    profiles_destroy(config);
    g_free(marker);
    g_free(scope);
    g_free(state);
    g_free(root);
    curl_global_cleanup();
    return 0;
}
