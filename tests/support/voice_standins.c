#include "voice_standins.h"
#include <gst/gst.h>
#include <string.h>

/* Each stand-in is a bin of software elements behind ghost pads named like the real
 * element's. Its mode is read for every buffer, from any streaming thread, so a test can
 * change how an element in use behaves. */
enum {
    PROP_NONE,
    PROP_RATE_CONTROL,
    PROP_BITRATE,
    PROP_KEY_INT_MAX,
    PROP_REF_FRAMES,
    PROP_ADD_BORDERS,
    PROP_COUNT
};
/* The real encoder's enum, with its numbers. */
enum { RATE_CBR = 2, RATE_VBR = 4, RATE_CQP = 16 };

typedef struct {
    const char *factory;
    const char *chain[2]; /* What it wraps, in order; the last does the work and is "core". */
    const char *sink_caps, *src_caps;
    /* Decoders: the pictures held back before the first comes out, as a card's decoder holds
     * the ones it may still have to put in order. */
    guint held;
    guint properties[PROP_COUNT]; /* Those it has, ended by PROP_NONE. */
    GType type;
    voice_standin_mode mode;
    guint count;
    /* A new mode starts the count of FAIL_AFTER again; instances notice by epoch. */
    guint epoch;
    guint instances, buffers;
    GHashTable *recorded; /* Property name to the text of its last value. */
} entry;

typedef struct {
    GstBinClass parent;
    entry *entry;
} StandinClass;

typedef struct {
    GstBin parent;
    entry *entry;
    GstElement *core; /* Owned by the bin. */
    GValue values[PROP_COUNT];
    guint epoch, passed;
    gboolean reported;
} Standin;

G_LOCK_DEFINE_STATIC(standins);
static entry entries[] = {
    {.factory = "vah264dec",
     .chain = {"openh264dec"},
     .sink_caps = "video/x-h264",
     .src_caps = "video/x-raw",
     .held = 2},
    {.factory = "vavp9dec",
     .chain = {"vp9dec"},
     .sink_caps = "video/x-vp9",
     .src_caps = "video/x-raw"},
    {.factory = "vah264enc",
     .chain = {"videoconvert", "openh264enc"},
     .sink_caps = "video/x-raw",
     .src_caps = "video/x-h264",
     .properties = {PROP_RATE_CONTROL, PROP_BITRATE, PROP_KEY_INT_MAX, PROP_REF_FRAMES}},
    {.factory = "vapostproc",
     .chain = {"videoconvertscale"},
     .sink_caps = "video/x-raw",
     .src_caps = "video/x-raw",
     .properties = {PROP_ADD_BORDERS}},
};
static bool registered;
static gpointer parent_class;

/* Callers hold the lock. */
static GHashTable *recorded_of(entry *e)
{
    if (!e->recorded)
        e->recorded = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    return e->recorded;
}
static entry *find(const char *factory)
{
    for (size_t i = 0; factory && i < G_N_ELEMENTS(entries); ++i)
        if (!strcmp(entries[i].factory, factory))
            return &entries[i];
    return NULL;
}
static GType rate_control_type(void)
{
    static GType type;
    if (g_once_init_enter(&type)) {
        static const GEnumValue values[] = {{RATE_CBR, "Constant Bitrate", "cbr"},
                                            {RATE_VBR, "Variable Bitrate", "vbr"},
                                            {RATE_CQP, "Constant Quantizer", "cqp"},
                                            {0, NULL, NULL}};
        g_once_init_leave(&type, g_enum_register_static("PapoStandinRateControl", values));
    }
    return type;
}
static GParamSpec *spec_of(guint id)
{
    const GParamFlags flags = G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS;
    switch (id) {
    case PROP_RATE_CONTROL:
        return g_param_spec_enum("rate-control", "Rate control", "How the bitrate is held",
                                 rate_control_type(), RATE_CBR, flags);
    case PROP_BITRATE:
        return g_param_spec_uint("bitrate", "Bitrate", "In kbit/s", 0, 2048000, 0, flags);
    case PROP_KEY_INT_MAX:
        return g_param_spec_uint("key-int-max", "Key interval", "Frames between keyframes", 0, 1024,
                                 0, flags);
    case PROP_REF_FRAMES:
        return g_param_spec_uint("ref-frames", "Reference frames", "Only recorded", 0, 16, 3,
                                 flags);
    }
    return g_param_spec_boolean("add-borders", "Add borders", "Keep the display aspect ratio",
                                FALSE, flags);
}
static void record(entry *e, const char *name, const GValue *value)
{
    char *text = gst_value_serialize(value);
    G_LOCK(standins);
    g_hash_table_insert(recorded_of(e), g_strdup(name), text);
    G_UNLOCK(standins);
}
static void set_property(GObject *object, guint id, const GValue *value, GParamSpec *spec)
{
    Standin *self = (Standin *)object;
    record(self->entry, spec->name, value);
    GST_OBJECT_LOCK(self);
    if (!G_IS_VALUE(&self->values[id]))
        g_value_init(&self->values[id], spec->value_type);
    g_value_copy(value, &self->values[id]);
    GST_OBJECT_UNLOCK(self);
    switch (id) {
    case PROP_RATE_CONTROL: /* The software encoder holds a bitrate only in its "bitrate" mode. */
        gst_util_set_object_arg(G_OBJECT(self->core), "rate-control",
                                g_value_get_enum(value) == RATE_CQP ? "quality" : "bitrate");
        break;
    case PROP_BITRATE: /* kbit/s here, bit/s there. */
        g_object_set(self->core, "bitrate", g_value_get_uint(value) * 1000u, NULL);
        break;
    case PROP_KEY_INT_MAX:
        g_object_set(self->core, "gop-size", g_value_get_uint(value), NULL);
        break;
    case PROP_ADD_BORDERS:
        g_object_set(self->core, "add-borders", g_value_get_boolean(value), NULL);
        break;
    case PROP_REF_FRAMES:
        break;
    }
}
static void get_property(GObject *object, guint id, GValue *value, GParamSpec *spec)
{
    Standin *self = (Standin *)object;
    GST_OBJECT_LOCK(self);
    if (G_IS_VALUE(&self->values[id]))
        g_value_copy(&self->values[id], value);
    else
        g_param_value_set_default(spec, value);
    GST_OBJECT_UNLOCK(self);
}
static void finalize(GObject *object)
{
    Standin *self = (Standin *)object;
    for (guint id = 0; id < PROP_COUNT; ++id)
        if (G_IS_VALUE(&self->values[id]))
            g_value_unset(&self->values[id]);
    G_OBJECT_CLASS(parent_class)->finalize(object);
}
/* A driver that does not open: the error is posted before the change fails, as the real
 * elements do. */
static GstStateChangeReturn change_state(GstElement *element, GstStateChange transition)
{
    Standin *self = (Standin *)element;
    G_LOCK(standins);
    bool refuse = self->entry->mode == STANDIN_REFUSE_START;
    G_UNLOCK(standins);
    if (refuse && transition == GST_STATE_CHANGE_NULL_TO_READY) {
        GST_ELEMENT_ERROR(self, RESOURCE, OPEN_READ_WRITE,
                          ("%s stand-in refuses to start", self->entry->factory), (NULL));
        return GST_STATE_CHANGE_FAILURE;
    }
    return GST_ELEMENT_CLASS(parent_class)->change_state(element, transition);
}
static GstPadProbeReturn on_input(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    Standin *self = data;
    entry *e = self->entry;
    guint units = info->type & GST_PAD_PROBE_TYPE_BUFFER_LIST
                      ? gst_buffer_list_length(GST_PAD_PROBE_INFO_BUFFER_LIST(info))
                      : 1;
    gboolean fail = FALSE, silent = FALSE, report = FALSE;
    guint count;
    G_LOCK(standins);
    e->buffers += units;
    count = e->count;
    if (self->epoch != e->epoch) {
        self->epoch = e->epoch;
        self->passed = 0;
        self->reported = FALSE;
    }
    switch (e->mode) {
    case STANDIN_FAIL_AFTER:
        fail = self->passed + units > count; /* A list that crosses the limit fails whole. */
        if (!fail)
            self->passed += units;
        report = fail && !self->reported;
        self->reported = self->reported || fail;
        break;
    case STANDIN_SILENT:
        silent = TRUE;
        break;
    case STANDIN_WORK:
    case STANDIN_REFUSE_START:
        break;
    }
    G_UNLOCK(standins);
    if (report)
        GST_ELEMENT_ERROR(self, STREAM, FAILED,
                          ("%s stand-in fails after %u buffers", e->factory, count), (NULL));
    if (!fail && !silent)
        return GST_PAD_PROBE_OK;
    /* DROP would hand the pushing pad OK whatever is set here; HANDLED hands it this flow and
     * leaves the data to us. */
    GST_PAD_PROBE_INFO_FLOW_RETURN(info) = fail ? GST_FLOW_ERROR : GST_FLOW_OK;
    gst_mini_object_unref(GST_PAD_PROBE_INFO_DATA(info));
    return GST_PAD_PROBE_HANDLED;
}
static GstElement *make(const char *factory)
{
    GstElement *element = gst_element_factory_make(factory, NULL);
    g_assert_nonnull(element); /* register() found it installed. */
    return element;
}
static void add_ghost(Standin *self, GstElement *inner, const char *name)
{
    GstPad *target = gst_element_get_static_pad(inner, name);
    GstPadTemplate *templ = gst_element_class_get_pad_template(GST_ELEMENT_GET_CLASS(self), name);
    GstPad *ghost = gst_ghost_pad_new_from_template(name, target, templ);
    gst_object_unref(target);
    gboolean added = gst_element_add_pad(GST_ELEMENT(self), ghost);
    g_assert_true(added);
    if (!strcmp(name, "sink"))
        gst_pad_add_probe(ghost, GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_BUFFER_LIST,
                          on_input, self, NULL);
}
static void instance_init(GTypeInstance *instance, gpointer klass)
{
    Standin *self = (Standin *)instance;
    entry *e = ((StandinClass *)klass)->entry;
    self->entry = e;
    GstElement *first = make(e->chain[0]);
    self->core = e->chain[1] ? make(e->chain[1]) : first;
    gst_object_set_name(GST_OBJECT(self->core), "core");
    gst_bin_add(GST_BIN(self), first);
    if (self->core != first) {
        gst_bin_add(GST_BIN(self), self->core);
        gboolean linked = gst_element_link(first, self->core);
        g_assert_true(linked);
    }
    GstElement *last = self->core;
    if (e->held) {
        last = make("queue");
        g_object_set(last, "min-threshold-buffers", e->held, "max-size-buffers", 0U,
                     "max-size-bytes", 0U, "max-size-time", (guint64)0, NULL);
        gst_bin_add(GST_BIN(self), last);
        gboolean linked = gst_element_link(self->core, last);
        g_assert_true(linked);
    }
    add_ghost(self, first, "sink");
    add_ghost(self, last, "src");
    /* The real post-processor adds no borders until told to; the software one does. */
    if (e == find("vapostproc"))
        g_object_set(self->core, "add-borders", FALSE, NULL);
    G_LOCK(standins);
    ++e->instances;
    self->epoch = e->epoch;
    G_UNLOCK(standins);
}
static void add_template(GstElementClass *klass, const char *name, GstPadDirection direction,
                         const char *caps)
{
    GstCaps *parsed = gst_caps_from_string(caps);
    gst_element_class_add_pad_template(
        klass, gst_pad_template_new(name, direction, GST_PAD_ALWAYS, parsed));
    gst_caps_unref(parsed);
}
static void class_init(gpointer klass, gpointer data)
{
    entry *e = data;
    GObjectClass *object_class = klass;
    GstElementClass *element_class = klass;
    parent_class = g_type_class_peek_parent(klass);
    ((StandinClass *)klass)->entry = e;
    object_class->set_property = set_property;
    object_class->get_property = get_property;
    object_class->finalize = finalize;
    element_class->change_state = change_state;
    for (const guint *id = e->properties; *id; ++id)
        g_object_class_install_property(object_class, *id, spec_of(*id));
    gst_element_class_set_static_metadata(element_class, e->factory, "Generic",
                                          "Software stand-in for a VA-API element in tests",
                                          "Papo");
    add_template(element_class, "sink", GST_PAD_SINK, e->sink_caps);
    add_template(element_class, "src", GST_PAD_SRC, e->src_caps);
}
static bool installed(const char *factory)
{
    GstElementFactory *found = gst_element_factory_find(factory);
    if (found)
        gst_object_unref(found);
    return found != NULL;
}
/* A real VA plugin in the registry would take back a name the moment it loads, and register
 * its elements over these. Without the plugin there is nothing to load, and no card is
 * opened by a test. */
static void evict_real(const entry *e)
{
    GstRegistry *registry = gst_registry_get();
    GstPluginFeature *real = gst_registry_lookup_feature(registry, e->factory);
    GstPlugin *plugin = real ? gst_plugin_feature_get_plugin(real) : NULL;
    if (plugin) {
        gst_registry_remove_plugin(registry, plugin);
        gst_object_unref(plugin);
    }
    if (real)
        gst_object_unref(real);
}
static bool register_all(void)
{
    for (size_t i = 0; i < G_N_ELEMENTS(entries); ++i)
        for (size_t k = 0; k < G_N_ELEMENTS(entries[i].chain); ++k)
            if (entries[i].chain[k] && !installed(entries[i].chain[k]))
                return false;
    if (!installed("queue"))
        return false;
    /* The plugin goes by its name as well: where it found no card it registered none of these
     * elements, and would stay in the registry to be loaded later. */
    GstPlugin *va = gst_registry_find_plugin(gst_registry_get(), "va");
    if (va) {
        gst_registry_remove_plugin(gst_registry_get(), va);
        gst_object_unref(va);
    }
    for (size_t i = 0; i < G_N_ELEMENTS(entries); ++i) {
        entry *e = &entries[i];
        evict_real(e);
        char *name = g_strdup_printf("PapoStandin_%s", e->factory);
        GTypeInfo info = {sizeof(StandinClass), NULL, NULL,          class_init, NULL, e,
                          sizeof(Standin),      0,    instance_init, NULL};
        e->type = g_type_register_static(GST_TYPE_BIN, name, &info, 0);
        g_free(name);
        gboolean added = gst_element_register(NULL, e->factory, GST_RANK_NONE, e->type);
        g_assert_true(added);
    }
    return true;
}
bool voice_standins_register(void)
{
    G_LOCK(standins);
    if (!registered)
        registered = register_all();
    bool result = registered;
    G_UNLOCK(standins);
    return result;
}
void voice_standin_mode_set(const char *factory, voice_standin_mode mode, unsigned count)
{
    entry *e = find(factory);
    if (!e)
        return;
    G_LOCK(standins);
    e->mode = mode;
    e->count = count;
    ++e->epoch;
    G_UNLOCK(standins);
}
unsigned voice_standin_instances(const char *factory)
{
    entry *e = find(factory);
    G_LOCK(standins);
    unsigned count = e ? e->instances : 0;
    G_UNLOCK(standins);
    return count;
}
unsigned voice_standin_buffers(const char *factory)
{
    entry *e = find(factory);
    G_LOCK(standins);
    unsigned count = e ? e->buffers : 0;
    G_UNLOCK(standins);
    return count;
}
char *voice_standin_property(const char *factory, const char *property)
{
    entry *e = find(factory);
    char *text = NULL;
    G_LOCK(standins);
    if (e && property)
        text = g_strdup(g_hash_table_lookup(recorded_of(e), property));
    G_UNLOCK(standins);
    return text;
}
void voice_standins_reset(void)
{
    G_LOCK(standins);
    for (size_t i = 0; i < G_N_ELEMENTS(entries); ++i) {
        entry *e = &entries[i];
        e->mode = STANDIN_WORK;
        e->count = e->instances = e->buffers = 0;
        ++e->epoch;
        g_hash_table_remove_all(recorded_of(e));
    }
    G_UNLOCK(standins);
}
