/* A GStreamer plugin with one element that does nothing, built into a directory
 * of its own: the test of how a package's plugin directories are loaded needs a
 * plugin no installation has. */
#include <gst/gst.h>

static gboolean plugin_init(GstPlugin *plugin)
{
    return gst_element_register(plugin, "papotestelement", GST_RANK_NONE, GST_TYPE_BIN);
}
#define PACKAGE "papo-tui-tests"
GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, papotest,
                  "An element for the plugin loading test", plugin_init, "1.0", "MIT/X11",
                  "papo-tui", "https://github.com/prodesert22/papo-tui")
