#ifndef __SRCHBAR_H__
#define __SRCHBAR_H__

#include <glib.h>
#include <gtk/gtk.h>

//
// PUBLIC DEFINES
//

// The action registered on the taskbar window - `wintc-taskband --search`
// (Service Pack 1) and `wintc-powertoys --search` activate it
//
#define WINTC_SRCHBAR_ACTION_TOGGLE "toggle-search"

//
// GTK OOP BOILERPLATE
//
#define WINTC_TYPE_TOOLBAR_SEARCH (wintc_toolbar_search_get_type())

G_DECLARE_FINAL_TYPE(
    WinTCToolbarSearch,
    wintc_toolbar_search,
    WINTC,
    TOOLBAR_SEARCH,
    GObject
)

//
// PUBLIC FUNCTIONS
//
WinTCToolbarSearch* wintc_toolbar_search_new(
    GtkWindow* window
);

#endif
