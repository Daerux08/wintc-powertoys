#ifndef __APPS_H__
#define __APPS_H__

#include <gio/gdesktopappinfo.h>
#include <glib.h>

//
// PUBLIC STRUCTURES
//
typedef struct _WinTCSrchAppResults
{
    GDesktopAppInfo* best_match;
    gboolean         best_is_setting;

    GList* apps;     // GDesktopAppInfo*
    GList* settings; // GDesktopAppInfo*
} WinTCSrchAppResults;

//
// PUBLIC FUNCTIONS
//

/**
 * Searches installed applications, splitting them into apps and settings
 * panels, and picking a best match.
 *
 * @param query        The text to search for.
 * @param max_apps     The maximum number of results in the apps list.
 * @param max_settings The maximum number of results in the settings list.
 * @param results      Storage for the results, free with
 *                     wintc_srch_app_results_clear().
 */
void wintc_srch_search_apps(
    const gchar*         query,
    guint                max_apps,
    guint                max_settings,
    WinTCSrchAppResults* results
);

/**
 * Releases the data held by app search results.
 *
 * @param results The results.
 */
void wintc_srch_app_results_clear(
    WinTCSrchAppResults* results
);

#endif
