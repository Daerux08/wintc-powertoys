#ifndef __WINTC_PT_MANAGER_H__
#define __WINTC_PT_MANAGER_H__

#include <gio/gio.h>
#include <glib.h>

G_BEGIN_DECLS

//
// Keeps track of which toys exist, are installed and are turned on - used by
// the PowerToys window and the hosts, not by toys
//
// Toys ship in the bundle directory, and installing one copies it into the
// user's home folder. Hosts follow the settings file, so changes here apply
// to the running taskbar.
//

typedef struct _WinTCPtToyInfo
{
    gchar*   id;
    gchar*   name;
    gchar*   description;
    gchar*   version;
    gchar*   icon;
    gchar*   program;     // Which host runs it, eg. "taskband"
    gint     api_version;

    gchar*   dir;         // Where it's installed, or would be

    gboolean bundled;
    gboolean installed;
    gboolean enabled;
    gboolean crashed;     // Turned off because it crashed its host
} WinTCPtToyInfo;

void wintc_pt_toy_info_free(
    WinTCPtToyInfo* info
);

/**
 * Lists every bundled or installed toy, by name.
 *
 * @return Array of WinTCPtToyInfo, free with g_ptr_array_unref().
 */
GPtrArray* wintc_pt_manager_list(void);

/**
 * Installs a toy if it isn't already, and turns it on.
 */
gboolean wintc_pt_manager_add(
    const gchar* id,
    GError**     error
);

/**
 * Turns a toy off, and deletes its files.
 */
gboolean wintc_pt_manager_remove(
    const gchar* id,
    GError**     error
);

gboolean wintc_pt_manager_set_enabled(
    const gchar* id,
    gboolean     enabled,
    GError**     error
);

/**
 * Updates installed toys that differ from the bundled version. Only for hosts
 * starting up, before any toys are loaded.
 */
void wintc_pt_manager_update_installed(void);

/**
 * Watches for toys being turned on and off.
 */
GFileMonitor* wintc_pt_manager_monitor(
    GError** error
);

/**
 * Wrap loading a toy in these, so that if it takes the host down with it,
 * wintc_pt_manager_check_crashed() turns it off at the next start.
 */
void wintc_pt_manager_begin_load(
    const gchar* program,
    const gchar* id
);
void wintc_pt_manager_end_load(
    const gchar* program
);
void wintc_pt_manager_check_crashed(
    const gchar* program
);

G_END_DECLS

#endif
