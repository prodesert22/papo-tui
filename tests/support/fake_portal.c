/* Plays xdg-desktop-portal's ScreenCast on the session bus of a test, and
 * prints one JSON line for each thing the client asks of it.
 * PAPO_PORTAL_TEST chooses the desktop's answer: "grant" (default), "decline"
 * (the question is closed), "fail" (the portal refuses the sources) or "wait"
 * (the question is never answered). */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include <jansson.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static const char xml[] =
    "<node><interface name='org.freedesktop.portal.ScreenCast'>"
    "<method name='CreateSession'><arg type='a{sv}' direction='in'/>"
    "<arg type='o' direction='out'/></method>"
    "<method name='SelectSources'><arg type='o' direction='in'/><arg type='a{sv}' direction='in'/>"
    "<arg type='o' direction='out'/></method>"
    "<method name='Start'><arg type='o' direction='in'/><arg type='s' direction='in'/>"
    "<arg type='a{sv}' direction='in'/><arg type='o' direction='out'/></method>"
    "<method name='OpenPipeWireRemote'><arg type='o' direction='in'/>"
    "<arg type='a{sv}' direction='in'/><arg type='h' direction='out'/></method>"
    "<property name='AvailableCursorModes' type='u' access='read'/>"
    "<property name='version' type='u' access='read'/>"
    "</interface>"
    "<interface name='org.freedesktop.portal.Request'><method name='Close'/></interface>"
    "<interface name='org.freedesktop.portal.Session'><method name='Close'/></interface></node>";
static GDBusNodeInfo *node;
static const char *mode;
typedef struct {
    GDBusConnection *bus;
    char *path;
    guint status;
    GVariant *results;
} response;
static void say(json_t *line)
{
    char *text = json_dumps(line, JSON_COMPACT | JSON_SORT_KEYS);
    puts(text);
    fflush(stdout);
    free(text);
    json_decref(line);
}
static gboolean respond(gpointer data)
{
    response *r = data;
    g_dbus_connection_emit_signal(r->bus, NULL, r->path, "org.freedesktop.portal.Request",
                                  "Response", g_variant_new("(u@a{sv})", r->status, r->results),
                                  NULL);
    g_free(r->path);
    g_free(r);
    return G_SOURCE_REMOVE;
}
/* org.freedesktop.portal.Request and .Session objects only take Close. */
static void closed(GDBusConnection *bus, const char *sender, const char *path,
                   const char *interface, const char *method, GVariant *parameters,
                   GDBusMethodInvocation *invocation, gpointer data)
{
    (void)bus;
    (void)sender;
    (void)method;
    (void)parameters;
    (void)data;
    say(json_pack("{s:s,s:s}", "call",
                  strstr(interface, "Session") ? "session-close" : "request-close", "path", path));
    g_dbus_method_invocation_return_value(invocation, NULL);
}
static const GDBusInterfaceVTable closing = {.method_call = closed};
/* The path the portal gives a request or session of sender with token. */
static char *object_path(const char *kind, const char *sender, const char *token)
{
    char *name = g_strdup(sender + 1);
    g_strdelimit(name, ".", '_');
    char *path = g_strdup_printf("/org/freedesktop/portal/desktop/%s/%s/%s", kind, name, token);
    g_free(name);
    return path;
}
static void called(GDBusConnection *bus, const char *sender, const char *path,
                   const char *interface, const char *method, GVariant *parameters,
                   GDBusMethodInvocation *invocation, gpointer data)
{
    (void)path;
    (void)interface;
    (void)data;
    if (!strcmp(method, "OpenPipeWireRemote")) {
        say(json_pack("{s:s}", "call", method));
        int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
        GUnixFDList *descriptors = g_unix_fd_list_new();
        int index = g_unix_fd_list_append(descriptors, fd, NULL);
        close(fd);
        g_dbus_method_invocation_return_value_with_unix_fd_list(
            invocation, g_variant_new("(h)", index), descriptors);
        g_object_unref(descriptors);
        return;
    }
    GVariant *options = g_variant_get_child_value(parameters, g_variant_n_children(parameters) - 1);
    const char *token = "t";
    g_variant_lookup(options, "handle_token", "&s", &token);
    response *r = g_new0(response, 1);
    r->bus = bus;
    r->path = object_path("request", sender, token);
    g_dbus_connection_register_object(bus, r->path, node->interfaces[1], &closing, NULL, NULL,
                                      NULL);
    json_t *line = json_pack("{s:s}", "call", method);
    GVariantBuilder results;
    g_variant_builder_init(&results, G_VARIANT_TYPE_VARDICT);
    bool silent = false;
    if (!strcmp(method, "CreateSession")) {
        const char *session = "s";
        g_variant_lookup(options, "session_handle_token", "&s", &session);
        char *handle = object_path("session", sender, session);
        g_dbus_connection_register_object(bus, handle, node->interfaces[2], &closing, NULL, NULL,
                                          NULL);
        g_variant_builder_add(&results, "{sv}", "session_handle", g_variant_new_string(handle));
        g_free(handle);
    } else if (!strcmp(method, "SelectSources")) {
        guint32 types = 0, cursor = 0, persist = 99;
        gboolean multiple = TRUE;
        g_variant_lookup(options, "types", "u", &types);
        g_variant_lookup(options, "cursor_mode", "u", &cursor);
        g_variant_lookup(options, "persist_mode", "u", &persist);
        g_variant_lookup(options, "multiple", "b", &multiple);
        json_object_set_new(line, "types", json_integer(types));
        json_object_set_new(line, "cursor_mode", json_integer(cursor));
        json_object_set_new(line, "persist_mode", json_integer(persist));
        json_object_set_new(line, "multiple", json_boolean(multiple));
        if (!strcmp(mode, "fail"))
            r->status = 2;
    } else { /* Start */
        if (!strcmp(mode, "decline"))
            r->status = 1;
        else if (!strcmp(mode, "wait"))
            silent = true;
        else {
            GVariantBuilder streams, properties;
            g_variant_builder_init(&properties, G_VARIANT_TYPE_VARDICT);
            g_variant_builder_add(&properties, "{sv}", "size", g_variant_new("(ii)", 2560, 1440));
            g_variant_builder_init(&streams, G_VARIANT_TYPE("a(ua{sv})"));
            g_variant_builder_add(&streams, "(u@a{sv})", 42U, g_variant_builder_end(&properties));
            g_variant_builder_add(&results, "{sv}", "streams", g_variant_builder_end(&streams));
        }
    }
    say(line);
    r->results = g_variant_builder_end(&results);
    g_dbus_method_invocation_return_value(invocation, g_variant_new("(o)", r->path));
    if (silent) {
        g_variant_unref(g_variant_ref_sink(r->results));
        g_free(r->path);
        g_free(r);
    } else
        g_timeout_add(30, respond, r);
    g_variant_unref(options);
}
static GVariant *property(GDBusConnection *bus, const char *sender, const char *path,
                          const char *interface, const char *name, GError **error, gpointer data)
{
    (void)bus;
    (void)sender;
    (void)path;
    (void)interface;
    (void)error;
    (void)data;
    /* Hidden, embedded and metadata pointers; ScreenCast version 4. */
    return g_variant_new_uint32(!strcmp(name, "version") ? 4 : 7);
}
static const GDBusInterfaceVTable screencast = {.method_call = called, .get_property = property};
static void acquired(GDBusConnection *bus, const char *name, gpointer data)
{
    (void)name;
    (void)data;
    g_dbus_connection_register_object(bus, "/org/freedesktop/portal/desktop", node->interfaces[0],
                                      &screencast, NULL, NULL, NULL);
}
static void named(GDBusConnection *bus, const char *name, gpointer data)
{
    (void)bus;
    (void)name;
    (void)data;
    say(json_pack("{s:s}", "call", "ready"));
}
int main(void)
{
    mode = g_getenv("PAPO_PORTAL_TEST");
    if (!mode)
        mode = "grant";
    node = g_dbus_node_info_new_for_xml(xml, NULL);
    g_bus_own_name(G_BUS_TYPE_SESSION, "org.freedesktop.portal.Desktop",
                   G_BUS_NAME_OWNER_FLAGS_NONE, acquired, named, NULL, NULL, NULL);
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    g_main_loop_run(loop);
    return 0;
}
