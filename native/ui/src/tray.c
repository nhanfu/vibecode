/* The tray icon: a StatusNotifierItem on the session bus, registered with the tray's watcher. Its menu is a dbusmenu
 * (com.canonical.dbusmenu) served here with GDBus: one item, "New VIBE CODE". Plain GIO and GLib, no GTK, so it runs
 * beside the GTK 4 shell. */
#define _POSIX_C_SOURCE 200809L /* readlink and getpid under -std=c11 */

#include "tray.h"

#include <gio/gio.h>
#include <glib.h>
#include <stdio.h>
#include <sys/types.h>
#include <unistd.h>

#define ITEM_PATH "/StatusNotifierItem"
#define MENU_PATH "/MenuBar"
#define NEW_WINDOW_ID 1

static const char item_xml[] =
    "<node>"
    " <interface name='org.kde.StatusNotifierItem'>"
    "  <property name='Category' type='s' access='read'/>"
    "  <property name='Id' type='s' access='read'/>"
    "  <property name='Title' type='s' access='read'/>"
    "  <property name='Status' type='s' access='read'/>"
    "  <property name='IconName' type='s' access='read'/>"
    "  <property name='ItemIsMenu' type='b' access='read'/>"
    "  <property name='Menu' type='o' access='read'/>"
    "  <method name='Activate'>"
    "   <arg type='i' name='x' direction='in'/><arg type='i' name='y' direction='in'/>"
    "  </method>"
    "  <method name='SecondaryActivate'>"
    "   <arg type='i' name='x' direction='in'/><arg type='i' name='y' direction='in'/>"
    "  </method>"
    " </interface>"
    "</node>";

static const char menu_xml[] =
    "<node>"
    " <interface name='com.canonical.dbusmenu'>"
    "  <method name='GetLayout'>"
    "   <arg type='i' name='parentId' direction='in'/>"
    "   <arg type='i' name='recursionDepth' direction='in'/>"
    "   <arg type='as' name='propertyNames' direction='in'/>"
    "   <arg type='u' name='revision' direction='out'/>"
    "   <arg type='(ia{sv}av)' name='layout' direction='out'/>"
    "  </method>"
    "  <method name='GetGroupProperties'>"
    "   <arg type='ai' name='ids' direction='in'/>"
    "   <arg type='as' name='propertyNames' direction='in'/>"
    "   <arg type='a(ia{sv})' name='properties' direction='out'/>"
    "  </method>"
    "  <method name='GetProperty'>"
    "   <arg type='i' name='id' direction='in'/>"
    "   <arg type='s' name='name' direction='in'/>"
    "   <arg type='v' name='value' direction='out'/>"
    "  </method>"
    "  <method name='Event'>"
    "   <arg type='i' name='id' direction='in'/>"
    "   <arg type='s' name='eventId' direction='in'/>"
    "   <arg type='v' name='data' direction='in'/>"
    "   <arg type='u' name='timestamp' direction='in'/>"
    "  </method>"
    "  <method name='AboutToShow'>"
    "   <arg type='i' name='id' direction='in'/>"
    "   <arg type='b' name='needUpdate' direction='out'/>"
    "  </method>"
    "  <property name='Version' type='u' access='read'/>"
    "  <property name='TextDirection' type='s' access='read'/>"
    "  <property name='Status' type='s' access='read'/>"
    "  <property name='IconThemePath' type='as' access='read'/>"
    " </interface>"
    "</node>";

static guint g_menu_id;
static guint g_item_id;

/* Starts another window of this app: the same binary, as this process runs it. */
static void on_child_exit(GPid pid, gint status, gpointer data) {
    (void)data;
    if (!g_spawn_check_wait_status(status, NULL)) fprintf(stderr, "tray: the new window ended with an error (pid %d)\n", (int)pid);
    g_spawn_close_pid(pid);
}

static void new_window(void) {
    char exe[4096];
    ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) return;
    exe[n] = 0;
    char *argv[] = { exe, NULL };
    GPid pid = 0;
    GError *err = NULL;
    if (!g_spawn_async(NULL, argv, NULL, G_SPAWN_DO_NOT_REAP_CHILD, NULL, NULL, &pid, &err)) {
        fprintf(stderr, "tray: could not start a new window: %s\n", err->message);
        g_error_free(err);
        return;
    }
    g_child_watch_add(pid, on_child_exit, NULL);
}

/* ---- the item ---- */

static void on_item_method(GDBusConnection *conn, const char *sender, const char *path, const char *iface,
                           const char *method, GVariant *params, GDBusMethodInvocation *invocation, gpointer data) {
    (void)conn; (void)sender; (void)path; (void)iface; (void)method; (void)params; (void)data;
    /* Activate and SecondaryActivate: nothing to do; the menu is the way to act */
    g_dbus_method_invocation_return_value(invocation, NULL);
}

static GVariant *on_item_property(GDBusConnection *conn, const char *sender, const char *path, const char *iface,
                                  const char *name, GError **error, gpointer data) {
    (void)conn; (void)sender; (void)path; (void)iface; (void)error; (void)data;
    if (!g_strcmp0(name, "Category")) return g_variant_new_string("ApplicationStatus");
    if (!g_strcmp0(name, "Id")) return g_variant_new_string("vibe-code");
    if (!g_strcmp0(name, "Title")) return g_variant_new_string("VIBE CODE");
    if (!g_strcmp0(name, "Status")) return g_variant_new_string("Active");
    if (!g_strcmp0(name, "IconName")) return g_variant_new_string("vibe-code");
    if (!g_strcmp0(name, "ItemIsMenu")) return g_variant_new_boolean(FALSE);
    if (!g_strcmp0(name, "Menu")) return g_variant_new_object_path(MENU_PATH);
    return NULL;
}

static const GDBusInterfaceVTable item_vtable = { on_item_method, on_item_property, NULL, { NULL } };

/* ---- the menu (com.canonical.dbusmenu) ---- */

/* The New VIBE CODE item as a layout: (ia{sv}av). */
static GVariant *new_window_item(void) {
    GVariantBuilder props, kids;
    g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&props, "{sv}", "label", g_variant_new_string("New VIBE CODE"));
    g_variant_builder_add(&props, "{sv}", "enabled", g_variant_new_boolean(TRUE));
    g_variant_builder_add(&props, "{sv}", "visible", g_variant_new_boolean(TRUE));
    g_variant_builder_init(&kids, G_VARIANT_TYPE("av"));
    return g_variant_new("(i@a{sv}@av)", NEW_WINDOW_ID, g_variant_builder_end(&props), g_variant_builder_end(&kids));
}

/* The root: (ia{sv}av) with the item as its one child. */
static GVariant *menu_root(void) {
    GVariantBuilder props, kids;
    g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
    g_variant_builder_add(&props, "{sv}", "children-display", g_variant_new_string("submenu"));
    g_variant_builder_init(&kids, G_VARIANT_TYPE("av"));
    g_variant_builder_add(&kids, "v", new_window_item());
    return g_variant_new("(i@a{sv}@av)", 0, g_variant_builder_end(&props), g_variant_builder_end(&kids));
}

static void on_menu_method(GDBusConnection *conn, const char *sender, const char *path, const char *iface,
                           const char *method, GVariant *params, GDBusMethodInvocation *invocation, gpointer data) {
    (void)conn; (void)sender; (void)path; (void)iface; (void)data;
    if (!g_strcmp0(method, "GetLayout")) {
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(u@(ia{sv}av))", 1, menu_root()));
    } else if (!g_strcmp0(method, "GetGroupProperties")) {
        /* the item's properties, if they were asked for (an empty list asks for all of them) */
        GVariantBuilder list;
        g_variant_builder_init(&list, G_VARIANT_TYPE("a(ia{sv})"));
        GVariantBuilder props;
        g_variant_builder_init(&props, G_VARIANT_TYPE("a{sv}"));
        g_variant_builder_add(&props, "{sv}", "label", g_variant_new_string("New VIBE CODE"));
        g_variant_builder_add(&list, "(i@a{sv})", NEW_WINDOW_ID, g_variant_builder_end(&props));
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(@a(ia{sv}))", g_variant_builder_end(&list)));
    } else if (!g_strcmp0(method, "GetProperty")) {
        gint32 id = 0;
        const char *name = NULL;
        g_variant_get(params, "(i&s)", &id, &name);
        GVariant *value = NULL;
        if (!g_strcmp0(name, "label")) value = g_variant_new_string("New VIBE CODE");
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(v)", value ? value : g_variant_new_string("")));
    } else if (!g_strcmp0(method, "Event")) {
        gint32 id = 0;
        const char *event = NULL;
        GVariant *data_value = NULL;
        guint32 timestamp = 0;
        g_variant_get(params, "(i&svu)", &id, &event, &data_value, &timestamp);
        if (id == NEW_WINDOW_ID && !g_strcmp0(event, "clicked")) new_window();
        if (data_value) g_variant_unref(data_value);
        g_dbus_method_invocation_return_value(invocation, NULL);
    } else if (!g_strcmp0(method, "AboutToShow")) {
        g_dbus_method_invocation_return_value(invocation, g_variant_new("(b)", FALSE));
    } else {
        g_dbus_method_invocation_return_dbus_error(invocation, "org.freedesktop.DBus.Error.UnknownMethod", method);
    }
}

static GVariant *on_menu_property(GDBusConnection *conn, const char *sender, const char *path, const char *iface,
                                  const char *name, GError **error, gpointer data) {
    (void)conn; (void)sender; (void)path; (void)iface; (void)error; (void)data;
    if (!g_strcmp0(name, "Version")) return g_variant_new_uint32(3);
    if (!g_strcmp0(name, "TextDirection")) return g_variant_new_string("ltr");
    if (!g_strcmp0(name, "Status")) return g_variant_new_string("normal");
    if (!g_strcmp0(name, "IconThemePath")) return g_variant_new_strv(NULL, 0);
    return NULL;
}

static const GDBusInterfaceVTable menu_vtable = { on_menu_method, on_menu_property, NULL, { NULL } };

/* ---- the bus ---- */

static void on_bus_acquired(GDBusConnection *conn, const char *name, gpointer data) {
    (void)name; (void)data;
    GError *err = NULL;
    GDBusNodeInfo *item = g_dbus_node_info_new_for_xml(item_xml, &err);
    if (!item) goto failed;
    g_item_id = g_dbus_connection_register_object(conn, ITEM_PATH, item->interfaces[0], &item_vtable, NULL, NULL, &err);
    g_dbus_node_info_unref(item);
    if (!g_item_id) goto failed;

    GDBusNodeInfo *menu = g_dbus_node_info_new_for_xml(menu_xml, &err);
    if (!menu) goto failed;
    g_menu_id = g_dbus_connection_register_object(conn, MENU_PATH, menu->interfaces[0], &menu_vtable, NULL, NULL, &err);
    g_dbus_node_info_unref(menu);
    if (!g_menu_id) goto failed;
    return;

failed:
    fprintf(stderr, "tray: %s\n", err ? err->message : "could not export the item");
    g_clear_error(&err);
}

/* The item is on the bus under its own name: the tray's watcher is told where to find it. */
static void on_name_acquired(GDBusConnection *conn, const char *name, gpointer data) {
    (void)data;
    g_dbus_connection_call(conn, "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
                           "org.kde.StatusNotifierWatcher", "RegisterStatusNotifierItem",
                           g_variant_new("(s)", name), NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

static void on_name_lost(GDBusConnection *conn, const char *name, gpointer data) {
    (void)conn; (void)name; (void)data;
}

void tray_start(void) {
    char name[64];
    g_snprintf(name, sizeof name, "org.kde.StatusNotifierItem-%d-1", (int)getpid());
    g_bus_own_name(G_BUS_TYPE_SESSION, name, G_BUS_NAME_OWNER_FLAGS_NONE,
                   on_bus_acquired, on_name_acquired, on_name_lost, NULL, NULL);
}
