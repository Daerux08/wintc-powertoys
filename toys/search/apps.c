#include <gio/gdesktopappinfo.h>
#include <glib.h>
#include <string.h>

#include "apps.h"

//
// PRIVATE CONSTANTS
//

// Desktop entry categories that mark an app as a settings panel rather than
// a regular app
//
static const gchar* S_SETTINGS_CATEGORIES[] = {
    "Settings",
    "DesktopSettings",
    "HardwareSettings",
    "X-XFCE-SettingsDialog"
};

//
// FORWARD DECLARATIONS
//
static gboolean is_settings_app(
    GDesktopAppInfo* app_info
);
static gboolean name_starts_with_query(
    GDesktopAppInfo* app_info,
    const gchar*     query_folded
);

//
// PUBLIC FUNCTIONS
//
void wintc_srch_search_apps(
    const gchar*         query,
    guint                max_apps,
    guint                max_settings,
    WinTCSrchAppResults* results
)
{
    GList* candidates = NULL;

    memset(results, 0, sizeof(WinTCSrchAppResults));

    if (!query || !(*query))
    {
        return;
    }

    // GLib gives us app IDs grouped in tiers, best tier first - flatten them
    // into one ordered list of apps that should be shown
    //
    gchar*** tiers = g_desktop_app_info_search(query);

    for (gchar*** tier = tiers; *tier; tier++)
    {
        for (gchar** id = *tier; *id; id++)
        {
            GDesktopAppInfo* app_info = g_desktop_app_info_new(*id);

            if (!app_info)
            {
                continue;
            }

            if (!g_app_info_should_show(G_APP_INFO(app_info)))
            {
                g_object_unref(app_info);
                continue;
            }

            candidates = g_list_prepend(candidates, app_info);
        }

        g_strfreev(*tier);
    }

    g_free(tiers);

    candidates = g_list_reverse(candidates);

    if (!candidates)
    {
        return;
    }

    // Pick the best match - prefer the first app whose name begins with what
    // was typed (like typing 'fire' for Firefox), otherwise just take the top
    // result
    //
    gchar* query_folded = g_utf8_casefold(query, -1);
    GList* best_link    = candidates;

    for (GList* iter = candidates; iter; iter = iter->next)
    {
        if (name_starts_with_query(iter->data, query_folded))
        {
            best_link = iter;
            break;
        }
    }

    g_free(query_folded);

    results->best_match      = best_link->data;
    results->best_is_setting = is_settings_app(best_link->data);

    candidates = g_list_delete_link(candidates, best_link);

    // Split the rest into apps and settings
    //
    guint n_apps     = 0;
    guint n_settings = 0;

    for (GList* iter = candidates; iter; iter = iter->next)
    {
        GDesktopAppInfo* app_info = iter->data;

        if (is_settings_app(app_info))
        {
            if (n_settings < max_settings)
            {
                results->settings =
                    g_list_prepend(results->settings, app_info);
                n_settings++;
                continue;
            }
        }
        else if (n_apps < max_apps)
        {
            results->apps = g_list_prepend(results->apps, app_info);
            n_apps++;
            continue;
        }

        g_object_unref(app_info);
    }

    g_list_free(candidates);

    results->apps     = g_list_reverse(results->apps);
    results->settings = g_list_reverse(results->settings);
}

void wintc_srch_app_results_clear(
    WinTCSrchAppResults* results
)
{
    g_clear_object(&(results->best_match));
    g_clear_list(&(results->apps),     g_object_unref);
    g_clear_list(&(results->settings), g_object_unref);
}

//
// PRIVATE FUNCTIONS
//
static gboolean is_settings_app(
    GDesktopAppInfo* app_info
)
{
    const gchar* categories = g_desktop_app_info_get_categories(app_info);

    if (!categories)
    {
        return FALSE;
    }

    gboolean ret    = FALSE;
    gchar**  tokens = g_strsplit(categories, ";", -1);

    for (gchar** token = tokens; *token && !ret; token++)
    {
        for (gsize i = 0; i < G_N_ELEMENTS(S_SETTINGS_CATEGORIES); i++)
        {
            if (g_strcmp0(*token, S_SETTINGS_CATEGORIES[i]) == 0)
            {
                ret = TRUE;
                break;
            }
        }
    }

    g_strfreev(tokens);

    return ret;
}

static gboolean name_starts_with_query(
    GDesktopAppInfo* app_info,
    const gchar*     query_folded
)
{
    const gchar* name = g_app_info_get_display_name(G_APP_INFO(app_info));

    if (!name)
    {
        return FALSE;
    }

    gchar*   name_folded = g_utf8_casefold(name, -1);
    gboolean ret         = g_str_has_prefix(name_folded, query_folded);

    g_free(name_folded);

    return ret;
}
