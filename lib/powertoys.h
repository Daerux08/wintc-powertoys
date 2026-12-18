#ifndef __WINTC_POWERTOYS_H__
#define __WINTC_POWERTOYS_H__

#include <glib.h>
#include <gtk/gtk.h>

G_BEGIN_DECLS

//
// The API for writing a toy - see API.md
//

// Raised whenever a change here would break toys that are already built
//
#define WINTC_PT_API_VERSION 1

// What a toy gets to work with, it belongs to the host and is valid from
// enable() until disable() returns
//
typedef struct _WinTCPtContext WinTCPtContext;

typedef void (*WinTCPtCallback) (
    WinTCPtContext* ctx,
    gpointer        user_data
);

typedef struct _WinTCPtToy
{
    guint api_version; // Always WINTC_PT_API_VERSION

    gboolean (*enable) (
        WinTCPtContext* ctx,
        GError**        error
    );

    // Must undo everything enable() did - the toy can be enabled again
    // afterwards, without being loaded again
    //
    void (*disable) (
        WinTCPtContext* ctx
    );
} WinTCPtToy;

/**
 * The one function every toy exports.
 */
const WinTCPtToy* wintc_powertoy_get(void);

//
// PUBLIC FUNCTIONS
//

/**
 * Gets the path to one of the files installed with the toy.
 *
 * @return The path, free with g_free().
 */
gchar* wintc_pt_context_get_file(
    WinTCPtContext* ctx,
    const gchar*    name
);

/**
 * Gets the taskbar window.
 */
GtkWindow* wintc_pt_context_get_window(
    WinTCPtContext* ctx
);

/**
 * Gets the taskbar clock, or NULL if this taskbar doesn't have one.
 */
GtkWidget* wintc_pt_context_get_clock(
    WinTCPtContext* ctx
);

/**
 * Calls back on every left click on the taskbar clock. This is undone
 * automatically when the toy is disabled.
 *
 * @return FALSE if this taskbar doesn't have a clock.
 */
gboolean wintc_pt_context_on_clock_clicked(
    WinTCPtContext* ctx,
    WinTCPtCallback callback,
    gpointer        user_data
);

/**
 * Adds a widget at the start of the notification area, before the programs'
 * icons. It is destroyed when the toy is disabled.
 *
 * @return FALSE if this taskbar doesn't have a notification area.
 */
gboolean wintc_pt_context_add_tray_widget(
    WinTCPtContext* ctx,
    GtkWidget*      widget
);

/**
 * Adds an action to the taskbar window, which can then be activated over
 * D-Bus (org.gtk.Actions on the taskbar's window/1). It is removed when the
 * toy is disabled. If the taskbar already had an action with that name (eg.
 * "taskmgr" for its menu's Task Manager item), it's put back then.
 */
void wintc_pt_context_add_action(
    WinTCPtContext* ctx,
    GAction*        action
);

/**
 * Shows a popup made with wintc_dpa_create_popup() in the corner of the
 * screen, above the notification area.
 */
void wintc_pt_context_show_popup(
    WinTCPtContext* ctx,
    GtkWidget*      popup
);

G_END_DECLS

#endif
