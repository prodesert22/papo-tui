#include "platform/linux/terminal_focus.h"
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* macOS tells a program started by an application which one it was: __CFBundleIdentifier, such
 * as com.apple.Terminal or com.mitchellh.ghostty. LaunchServices then brings that application to
 * the front with its last window; the tab stays the one it shows. Over SSH, or from a launcher
 * that sets none, nothing is raised. */
static bool bundle_identifier(const char *value)
{
    size_t length = value ? strlen(value) : 0;
    if (!length || length > 255)
        return false;
    for (const char *c = value; *c; ++c)
        if (!g_ascii_isalnum(*c) && *c != '.' && *c != '-')
            return false;
    return true;
}

void terminal_focus_request(GDBusConnection *bus, const char *title)
{
    (void)bus;
    (void)title;
    const char *identifier = getenv("__CFBundleIdentifier");
    if (!bundle_identifier(identifier))
        return;
    const char *argv[] = {"/usr/bin/open", "-b", identifier, NULL};
    /* Not waited for: GLib reaps the child on its own worker thread. */
    GSubprocess *process = g_subprocess_newv(
        argv, G_SUBPROCESS_FLAGS_STDOUT_SILENCE | G_SUBPROCESS_FLAGS_STDERR_SILENCE, NULL);
    g_clear_object(&process);
}
