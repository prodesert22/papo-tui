#include "platform/screen_capture.h"
#include <glib.h>
#include <gmodule.h>
#ifdef HAVE_GIO_UNIX
#include <gio/gio.h>
#include <gio/gunixfdlist.h>
#include <unistd.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* PAPO_SCREEN_CAPTURE_TEST=N: N synthetic monitors side by side, for tests. */
static bool test_sources(screen_capture_sources *s)
{
    const char *value = g_getenv("PAPO_SCREEN_CAPTURE_TEST");
    if (!value)
        return false;
    int monitors = CLAMP(atoi(value), 1, SCREEN_CAPTURE_LIMIT - 1);
    s->system = SCREEN_CAPTURE_TEST;
    if (monitors > 1)
        s->areas[s->count++] =
            (screen_capture_area){.width = 1280 * monitors, .height = 720, .whole = true};
    for (int i = 0; i < monitors; ++i) {
        screen_capture_area *area = &s->areas[s->count++];
        *area = (screen_capture_area){
            .x = 1280 * i, .width = 1280, .height = 720, .primary = i == 0, .whole = monitors == 1};
        if (monitors > 1)
            snprintf(area->name, sizeof(area->name), "TEST-%d", i + 1);
    }
    return true;
}

/* Xlib and XRandR are opened only here, at run time: a system without X11
 * runs the program all the same. The layout below is XRandR 1.5's public
 * XRRMonitorInfo. */
typedef struct {
    unsigned long name;
    int primary, automatic, noutput, x, y, width, height, mwidth, mheight;
    unsigned long *outputs;
} monitor_info;
typedef struct {
    GModule *xlib, *randr;
    void *(*open)(const char *);
    int (*close)(void *);
    int (*screen)(void *);
    unsigned long (*root)(void *, int);
    int (*width)(void *, int);
    int (*height)(void *, int);
    char *(*atom_name)(void *, unsigned long);
    int (*release)(void *);
    monitor_info *(*monitors)(void *, unsigned long, int, int *);
    void (*free_monitors)(monitor_info *);
} x11;
static bool symbol(GModule *module, const char *name, gpointer target)
{
    return module && g_module_symbol(module, name, target);
}
static bool x11_open(x11 *x)
{
    memset(x, 0, sizeof(*x));
    x->xlib = g_module_open("libX11.so.6", G_MODULE_BIND_LAZY | G_MODULE_BIND_LOCAL);
    /* Without XRandR the whole screen can still be shared. */
    x->randr = g_module_open("libXrandr.so.2", G_MODULE_BIND_LAZY | G_MODULE_BIND_LOCAL);
    if (!symbol(x->xlib, "XOpenDisplay", &x->open) ||
        !symbol(x->xlib, "XCloseDisplay", &x->close) ||
        !symbol(x->xlib, "XDefaultScreen", &x->screen) ||
        !symbol(x->xlib, "XRootWindow", &x->root) || !symbol(x->xlib, "XDisplayWidth", &x->width) ||
        !symbol(x->xlib, "XDisplayHeight", &x->height) ||
        !symbol(x->xlib, "XGetAtomName", &x->atom_name) || !symbol(x->xlib, "XFree", &x->release))
        return false;
    if (!symbol(x->randr, "XRRGetMonitors", &x->monitors) ||
        !symbol(x->randr, "XRRFreeMonitors", &x->free_monitors))
        x->monitors = NULL;
    return true;
}
static void x11_close(x11 *x)
{
    if (x->randr)
        g_module_close(x->randr);
    if (x->xlib)
        g_module_close(x->xlib);
}
/* A monitor's name is shown in the interface: printable ASCII only. */
static void monitor_name(char *out, size_t size, const char *name)
{
    size_t used = 0;
    for (const char *c = name ? name : ""; *c && used + 1 < size; ++c)
        if (g_ascii_isgraph(*c))
            out[used++] = *c;
    out[used] = 0;
}
static bool x11_sources(screen_capture_sources *s, const char *display_name)
{
    x11 x;
    void *display = x11_open(&x) ? x.open(NULL) : NULL;
    if (!display) {
        x11_close(&x);
        return false;
    }
    int screen = x.screen(display), width = x.width(display, screen),
        height = x.height(display, screen), found = 0;
    monitor_info *monitors =
        x.monitors ? x.monitors(display, x.root(display, screen), 1, &found) : NULL;
    snprintf(s->display, sizeof(s->display), "%s", display_name);
    s->system = SCREEN_CAPTURE_X11;
    s->areas[s->count++] = (screen_capture_area){
        .width = width, .height = height, .whole = true, .primary = found <= 1};
    for (int i = 0; monitors && found > 1 && i < found && s->count < SCREEN_CAPTURE_LIMIT; ++i) {
        const monitor_info *m = &monitors[i];
        if (m->width < 1 || m->height < 1 || m->x < 0 || m->y < 0)
            continue;
        screen_capture_area *area = &s->areas[s->count++];
        *area = (screen_capture_area){.x = m->x,
                                      .y = m->y,
                                      .width = m->width,
                                      .height = m->height,
                                      .primary = m->primary != 0};
        char *name = m->name ? x.atom_name(display, m->name) : NULL;
        monitor_name(area->name, sizeof(area->name), name);
        if (name)
            x.release(name);
        if (!*area->name)
            snprintf(area->name, sizeof(area->name), "%d", i + 1);
    }
    if (monitors)
        x.free_monitors(monitors);
    x.close(display);
    x11_close(&x);
    return width > 0 && height > 0;
}
void screen_capture_list(screen_capture_sources *s)
{
    memset(s, 0, sizeof(*s));
    if (test_sources(s))
        return;
    const char *wayland = g_getenv("WAYLAND_DISPLAY"), *display = g_getenv("DISPLAY");
    /* Under Wayland, X11 capture sees only X11 windows, on a black screen:
     * the desktop's chooser is the way. */
    if (wayland && *wayland) {
#ifdef HAVE_GIO_UNIX
        s->system = SCREEN_CAPTURE_PORTAL;
#else
        s->reason = SCREEN_CAPTURE_WAYLAND;
#endif
    } else if (!display || !*display || strlen(display) >= sizeof(s->display))
        s->reason = SCREEN_CAPTURE_NO_DISPLAY;
    else if (!x11_sources(s, display)) {
        memset(s, 0, sizeof(*s));
        s->reason = SCREEN_CAPTURE_NO_X11;
    }
}

#ifdef HAVE_GIO_UNIX
#define PORTAL "org.freedesktop.portal.Desktop"
#define PORTAL_PATH "/org/freedesktop/portal/desktop"
#define SCREENCAST "org.freedesktop.portal.ScreenCast"
struct screen_capture_session {
    GThread *thread;
    GCancellable *cancel;
    GMutex lock; /* answer and stream, between the thread and its owner. */
    screen_capture_answer answer;
    screen_capture_stream stream;
    GDBusConnection *bus;
    char *handle; /* The portal's session object, once created. */
    bool cursor;
};
typedef struct {
    char *path;
    GVariant *parameters;
} portal_response;
static void responded(GDBusConnection *bus, const char *sender, const char *path,
                      const char *interface, const char *signal, GVariant *parameters,
                      gpointer context)
{
    (void)bus;
    (void)sender;
    (void)interface;
    (void)signal;
    /* A response may come before its request's path is known: keep them all. */
    portal_response *response = g_new0(portal_response, 1);
    response->path = g_strdup(path);
    response->parameters = g_variant_ref(parameters);
    g_ptr_array_add(context, response);
}
static void response_free(gpointer data)
{
    portal_response *response = data;
    g_free(response->path);
    g_variant_unref(response->parameters);
    g_free(response);
}
/* One portal request: calls method, waits for the Response of the request it
 * names and returns its results when the desktop agreed. options is the
 * method's last argument, still open, and takes the handle token here. */
static GVariant *portal_request(screen_capture_session *s, GMainContext *context,
                                GPtrArray *responses, const char *method, const char *format,
                                const char *session, bool window, GVariantBuilder *options,
                                GError **error)
{
    char token[32];
    g_snprintf(token, sizeof(token), "papo%u", g_random_int());
    g_variant_builder_add(options, "{sv}", "handle_token", g_variant_new_string(token));
    GVariant *parameters = !session ? g_variant_new(format, options)
                           : window ? g_variant_new(format, session, "", options)
                                    : g_variant_new(format, session, options);
    GVariant *reply = g_dbus_connection_call_sync(s->bus, PORTAL, PORTAL_PATH, SCREENCAST, method,
                                                  parameters, G_VARIANT_TYPE("(o)"),
                                                  G_DBUS_CALL_FLAGS_NONE, 5000, s->cancel, error);
    if (!reply)
        return NULL;
    const char *handle;
    g_variant_get(reply, "(&o)", &handle);
    GVariant *results = NULL;
    guint status = 2;
    bool answered = false;
    while (!answered && !g_cancellable_is_cancelled(s->cancel)) {
        for (int i = 0; i < 16 && g_main_context_iteration(context, false); ++i) {
        }
        for (guint i = 0; i < responses->len && !answered; ++i) {
            portal_response *response = g_ptr_array_index(responses, i);
            if (!strcmp(response->path, handle)) {
                g_variant_get(response->parameters, "(u@a{sv})", &status, &results);
                answered = true;
            }
        }
        if (!answered)
            g_usleep(10000);
    }
    if (!answered) {
        /* Given up while the desktop still asks: its question closes too. */
        g_dbus_connection_call(s->bus, PORTAL, handle, "org.freedesktop.portal.Request", "Close",
                               NULL, NULL, G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL, NULL);
        g_cancellable_set_error_if_cancelled(s->cancel, error);
    } else if (status) {
        g_clear_pointer(&results, g_variant_unref);
        g_set_error_literal(error, G_IO_ERROR,
                            status == 1 ? G_IO_ERROR_CANCELLED : G_IO_ERROR_FAILED, method);
    }
    g_variant_unref(reply);
    g_ptr_array_set_size(responses, 0);
    return results;
}
static guint portal_property(screen_capture_session *s, const char *name)
{
    GVariant *reply = g_dbus_connection_call_sync(
        s->bus, PORTAL, PORTAL_PATH, "org.freedesktop.DBus.Properties", "Get",
        g_variant_new("(ss)", SCREENCAST, name), G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE,
        2000, s->cancel, NULL);
    guint value = 0;
    if (reply) {
        GVariant *inner = NULL;
        g_variant_get(reply, "(v)", &inner);
        if (g_variant_is_of_type(inner, G_VARIANT_TYPE_UINT32))
            value = g_variant_get_uint32(inner);
        g_variant_unref(inner);
        g_variant_unref(reply);
    }
    return value;
}
static gpointer portal_thread(gpointer data)
{
    screen_capture_session *s = data;
    GMainContext *context = g_main_context_new();
    g_main_context_push_thread_default(context);
    GError *error = NULL;
    GPtrArray *responses = g_ptr_array_new_with_free_func(response_free);
    screen_capture_stream stream = {.fd = -1};
    s->bus = g_bus_get_sync(G_BUS_TYPE_SESSION, s->cancel, &error);
    guint subscription = s->bus
                             ? g_dbus_connection_signal_subscribe(
                                   s->bus, PORTAL, "org.freedesktop.portal.Request", "Response",
                                   NULL, NULL, G_DBUS_SIGNAL_FLAGS_NONE, responded, responses, NULL)
                             : 0;
    bool granted = false;
    if (s->bus) {
        guint version = portal_property(s, "version");
        guint cursors = version >= 2 ? portal_property(s, "AvailableCursorModes") : 0;
        GVariantBuilder options;
        char token[32];
        g_snprintf(token, sizeof(token), "papo%u", g_random_int());
        g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_add(&options, "{sv}", "session_handle_token",
                              g_variant_new_string(token));
        GVariant *results = portal_request(s, context, responses, "CreateSession", "(a{sv})", NULL,
                                           false, &options, &error);
        if (results) {
            const char *handle = NULL;
            if (g_variant_lookup(results, "session_handle", "&s", &handle) &&
                g_variant_is_object_path(handle)) {
                g_mutex_lock(&s->lock);
                s->handle = g_strdup(handle);
                g_mutex_unlock(&s->lock);
            }
            g_variant_unref(results);
        }
        if (s->handle) {
            /* A monitor or a window, one of them, asked for every time. */
            g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
            g_variant_builder_add(&options, "{sv}", "types", g_variant_new_uint32(3));
            g_variant_builder_add(&options, "{sv}", "multiple", g_variant_new_boolean(false));
            /* 1 hides the pointer, 2 draws it into the picture. */
            guint mode = s->cursor ? 2 : 1;
            if (cursors & mode)
                g_variant_builder_add(&options, "{sv}", "cursor_mode", g_variant_new_uint32(mode));
            if (version >= 4)
                g_variant_builder_add(&options, "{sv}", "persist_mode", g_variant_new_uint32(0));
            results = portal_request(s, context, responses, "SelectSources", "(oa{sv})", s->handle,
                                     false, &options, &error);
            g_clear_pointer(&results, g_variant_unref);
        }
        if (s->handle && !error) {
            g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
            results = portal_request(s, context, responses, "Start", "(osa{sv})", s->handle, true,
                                     &options, &error);
            GVariant *streams =
                results ? g_variant_lookup_value(results, "streams", G_VARIANT_TYPE("a(ua{sv})"))
                        : NULL;
            if (streams && g_variant_n_children(streams)) {
                GVariant *properties = NULL;
                g_variant_get_child(streams, 0, "(u@a{sv})", &stream.node, &properties);
                gint32 width = 0, height = 0;
                if (g_variant_lookup(properties, "size", "(ii)", &width, &height) && width > 0 &&
                    height > 0 && width <= 16384 && height <= 16384) {
                    stream.width = width;
                    stream.height = height;
                }
                g_variant_unref(properties);
                GUnixFDList *descriptors = NULL;
                g_variant_builder_init(&options, G_VARIANT_TYPE_VARDICT);
                GVariant *remote = g_dbus_connection_call_with_unix_fd_list_sync(
                    s->bus, PORTAL, PORTAL_PATH, SCREENCAST, "OpenPipeWireRemote",
                    g_variant_new("(oa{sv})", s->handle, &options), G_VARIANT_TYPE("(h)"),
                    G_DBUS_CALL_FLAGS_NONE, 5000, NULL, &descriptors, s->cancel, &error);
                if (remote) {
                    gint32 index = -1;
                    g_variant_get(remote, "(h)", &index);
                    stream.fd = descriptors ? g_unix_fd_list_get(descriptors, index, &error) : -1;
                    granted = stream.fd >= 0;
                    g_variant_unref(remote);
                }
                g_clear_object(&descriptors);
            } else if (results && !error)
                g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_FAILED, "streams");
            g_clear_pointer(&streams, g_variant_unref);
            g_clear_pointer(&results, g_variant_unref);
        }
    }
    if (subscription)
        g_dbus_connection_signal_unsubscribe(s->bus, subscription);
    g_ptr_array_unref(responses);
    g_mutex_lock(&s->lock);
    if (granted)
        s->stream = stream;
    s->answer = granted ? SCREEN_CAPTURE_GRANTED
                : error && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)
                    ? SCREEN_CAPTURE_DECLINED
                    : SCREEN_CAPTURE_FAILED;
    g_mutex_unlock(&s->lock);
    g_clear_error(&error);
    g_main_context_pop_thread_default(context);
    g_main_context_unref(context);
    return NULL;
}
screen_capture_session *screen_capture_ask(bool cursor)
{
    screen_capture_session *s = g_new0(screen_capture_session, 1);
    g_mutex_init(&s->lock);
    s->cancel = g_cancellable_new();
    s->cursor = cursor;
    s->stream.fd = -1;
    s->thread = g_thread_try_new("papo-screencast", portal_thread, s, NULL);
    if (!s->thread) {
        g_object_unref(s->cancel);
        g_mutex_clear(&s->lock);
        g_free(s);
        return NULL;
    }
    return s;
}
screen_capture_answer screen_capture_answered(screen_capture_session *s,
                                              screen_capture_stream *stream)
{
    if (!s)
        return SCREEN_CAPTURE_FAILED;
    g_mutex_lock(&s->lock);
    screen_capture_answer answer = s->answer;
    if (answer == SCREEN_CAPTURE_GRANTED && stream)
        *stream = s->stream;
    g_mutex_unlock(&s->lock);
    return answer;
}
void screen_capture_end(screen_capture_session *s)
{
    if (!s)
        return;
    g_cancellable_cancel(s->cancel);
    g_thread_join(s->thread);
    /* The desktop stops capturing, and its own indicator goes away. */
    if (s->bus && s->handle)
        g_dbus_connection_call(s->bus, PORTAL, s->handle, "org.freedesktop.portal.Session", "Close",
                               NULL, NULL, G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL, NULL);
    if (s->bus)
        g_dbus_connection_flush_sync(s->bus, NULL, NULL);
    if (s->stream.fd >= 0)
        close(s->stream.fd);
    g_clear_object(&s->bus);
    g_free(s->handle);
    g_object_unref(s->cancel);
    g_mutex_clear(&s->lock);
    g_free(s);
}
#else
screen_capture_session *screen_capture_ask(bool cursor)
{
    (void)cursor;
    return NULL;
}
screen_capture_answer screen_capture_answered(screen_capture_session *session,
                                              screen_capture_stream *stream)
{
    (void)session;
    (void)stream;
    return SCREEN_CAPTURE_FAILED;
}
void screen_capture_end(screen_capture_session *session)
{
    (void)session;
}
#endif
