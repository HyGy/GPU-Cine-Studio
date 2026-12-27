#include "DesktopPortal.h"

#include <gio/gio.h>

bool portalHasFileDialogs()
{
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
    if (!bus) return false;
    GVariant *v = g_dbus_connection_call_sync(bus, "org.freedesktop.portal.Desktop", "/org/freedesktop/portal/desktop", "org.freedesktop.DBus.Properties", "Get",
                                              g_variant_new("(ss)", "org.freedesktop.portal.FileChooser", "version"), G_VARIANT_TYPE("(v)"),
                                              G_DBUS_CALL_FLAGS_NONE, 4000, nullptr, nullptr);
    if (v) g_variant_unref(v);
    g_object_unref(bus);
    return v != nullptr;
}
