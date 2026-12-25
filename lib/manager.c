#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>

#include "manager.h"

//
// PRIVATE DEFINES
//
#define TOY_INI     "toy.ini"
#define TOY_GROUP   "PowerToy"
#define TOY_LIB     "toy.so"

#define GROUP_TOYS    "Toys"
#define GROUP_CRASHED "Crashed"

//
// FORWARD DECLARATIONS
//
static const gchar* get_bundle_dir(void);
static gchar* get_installed_dir(
    const gchar* id
);
static gchar* get_settings_path(void);
static gchar* get_loading_path(
    const gchar* program
);

static gboolean check_id(
    const gchar* id,
    GError**     error
);
static gint compare_info(
    gconstpointer a,
    gconstpointer b
);
static gboolean install_files(
    const gchar* id,
    GError**     error
);
static void list_dir(
    const gchar* parent,
    GHashTable*  toys,
    gboolean     bundled
);
static GKeyFile* load_settings(void);
static WinTCPtToyInfo* load_toy_info(
    const gchar* parent,
    const gchar* id
);
static gboolean save_settings(
    GKeyFile* settings,
    GError**  error
);

//
// PUBLIC FUNCTIONS
//
void wintc_pt_toy_info_free(
    WinTCPtToyInfo* info
)
{
    if (!info)
    {
        return;
    }

    g_free(info->id);
    g_free(info->name);
    g_free(info->description);
    g_free(info->version);
    g_free(info->icon);
    g_free(info->program);
    g_free(info->dir);
    g_free(info);
}

GPtrArray* wintc_pt_manager_list(void)
{
    GHashTable*    toys     = g_hash_table_new(g_str_hash, g_str_equal);
    GKeyFile*      settings = load_settings();
    GPtrArray*     ret      =
        g_ptr_array_new_with_free_func(
            (GDestroyNotify) wintc_pt_toy_info_free
        );
    gchar*         user_dir = get_installed_dir(NULL);
    GHashTableIter iter;
    gpointer       value;

    list_dir(user_dir,         toys, FALSE);
    list_dir(get_bundle_dir(), toys, TRUE);

    g_hash_table_iter_init(&iter, toys);

    while (g_hash_table_iter_next(&iter, NULL, &value))
    {
        WinTCPtToyInfo* info = (WinTCPtToyInfo*) value;

        info->enabled =
            info->installed &&
            g_key_file_get_boolean(settings, GROUP_TOYS, info->id, NULL);
        info->crashed =
            g_key_file_get_boolean(settings, GROUP_CRASHED, info->id, NULL);

        g_ptr_array_add(ret, info);
    }

    g_ptr_array_sort(ret, compare_info);

    g_free(user_dir);
    g_key_file_unref(settings);
    g_hash_table_unref(toys);

    return ret;
}

gboolean wintc_pt_manager_add(
    const gchar* id,
    GError**     error
)
{
    if (!check_id(id, error))
    {
        return FALSE;
    }

    gchar*   dir       = get_installed_dir(id);
    gchar*   lib       = g_build_filename(dir, TOY_LIB, NULL);
    gboolean installed = g_file_test(lib, G_FILE_TEST_IS_REGULAR);

    g_free(lib);
    g_free(dir);

    if (!installed && !install_files(id, error))
    {
        return FALSE;
    }

    return wintc_pt_manager_set_enabled(id, TRUE, error);
}

gboolean wintc_pt_manager_remove(
    const gchar* id,
    GError**     error
)
{
    // Turned off first, so that the host lets go of it
    //
    if (!wintc_pt_manager_set_enabled(id, FALSE, error))
    {
        return FALSE;
    }

    gchar*       path    = get_installed_dir(id);
    GDir*        dir     = g_dir_open(path, 0, NULL);
    gboolean     success = TRUE;
    const gchar* name;

    // Toys are flat directories - anything deeper isn't ours to delete, and
    // makes the rmdir fail
    //
    while (dir && (name = g_dir_read_name(dir)))
    {
        gchar* file = g_build_filename(path, name, NULL);

        g_unlink(file);
        g_free(file);
    }

    if (dir)
    {
        g_dir_close(dir);

        if (g_rmdir(path) != 0)
        {
            g_set_error(
                error,
                G_FILE_ERROR,
                G_FILE_ERROR_FAILED,
                "Some files could not be deleted from %s",
                path
            );
            success = FALSE;
        }
    }

    g_free(path);

    return success;
}

gboolean wintc_pt_manager_set_enabled(
    const gchar* id,
    gboolean     enabled,
    GError**     error
)
{
    if (!check_id(id, error))
    {
        return FALSE;
    }

    GKeyFile* settings = load_settings();

    g_key_file_set_boolean(settings, GROUP_TOYS, id, enabled);
    g_key_file_remove_key(settings, GROUP_CRASHED, id, NULL);

    gboolean success = save_settings(settings, error);

    g_key_file_unref(settings);

    return success;
}

void wintc_pt_manager_update_installed(void)
{
    GPtrArray* toys = wintc_pt_manager_list();

    for (guint i = 0; i < toys->len; i++)
    {
        WinTCPtToyInfo* info = g_ptr_array_index(toys, i);

        if (!info->bundled || !info->installed)
        {
            continue;
        }

        WinTCPtToyInfo* bundled = load_toy_info(get_bundle_dir(), info->id);
        GError*         error   = NULL;

        if (
            bundled &&
            g_strcmp0(bundled->version, info->version) != 0 &&
            !install_files(info->id, &error)
        )
        {
            g_warning(
                "powertoys: can't update %s: %s",
                info->id,
                error->message
            );
            g_clear_error(&error);
        }

        wintc_pt_toy_info_free(bundled);
    }

    g_ptr_array_unref(toys);
}

GFileMonitor* wintc_pt_manager_monitor(
    GError** error
)
{
    gchar* path = get_settings_path();
    gchar* dir  = g_path_get_dirname(path);

    g_mkdir_with_parents(dir, 0700);

    GFile*        file    = g_file_new_for_path(path);
    GFileMonitor* monitor =
        g_file_monitor_file(file, G_FILE_MONITOR_NONE, NULL, error);

    g_object_unref(file);
    g_free(dir);
    g_free(path);

    return monitor;
}

void wintc_pt_manager_begin_load(
    const gchar* program,
    const gchar* id
)
{
    gchar* path = get_loading_path(program);
    gchar* dir  = g_path_get_dirname(path);

    g_mkdir_with_parents(dir, 0700);
    g_file_set_contents(path, id, -1, NULL);

    g_free(dir);
    g_free(path);
}

void wintc_pt_manager_end_load(
    const gchar* program
)
{
    gchar* path = get_loading_path(program);

    g_unlink(path);
    g_free(path);
}

void wintc_pt_manager_check_crashed(
    const gchar* program
)
{
    gchar* path = get_loading_path(program);
    gchar* id   = NULL;

    if (
        g_file_get_contents(path, &id, NULL, NULL) &&
        check_id(id, NULL)
    )
    {
        GKeyFile* settings = load_settings();

        g_warning("powertoys: %s crashed last time, turning it off", id);

        g_key_file_set_boolean(settings, GROUP_TOYS,    id, FALSE);
        g_key_file_set_boolean(settings, GROUP_CRASHED, id, TRUE);
        save_settings(settings, NULL);

        g_key_file_unref(settings);
    }

    g_unlink(path);
    g_free(id);
    g_free(path);
}

//
// PRIVATE FUNCTIONS
//
static const gchar* get_bundle_dir(void)
{
    const gchar* dir = g_getenv("WINTC_POWERTOYS_BUNDLE_DIR");

    return dir ? dir : WINTC_PT_BUNDLE_DIR;
}

static gchar* get_installed_dir(
    const gchar* id
)
{
    return
        g_build_filename(
            g_get_user_data_dir(),
            "wintc",
            "powertoys",
            id,
            NULL
        );
}

static gchar* get_settings_path(void)
{
    return
        g_build_filename(
            g_get_user_config_dir(),
            "wintc",
            "powertoys.ini",
            NULL
        );
}

static gchar* get_loading_path(
    const gchar* program
)
{
    gchar* name = g_strdup_printf("powertoys-loading-%s", program);
    gchar* path =
        g_build_filename(g_get_user_cache_dir(), "wintc", name, NULL);

    g_free(name);

    return path;
}

// IDs become directory names (including ones we delete), so be strict
//
static gboolean check_id(
    const gchar* id,
    GError**     error
)
{
    gboolean valid = id && *id;

    for (const gchar* c = id; valid && *c; c++)
    {
        valid = g_ascii_islower(*c) || g_ascii_isdigit(*c) || *c == '-';
    }

    if (!valid)
    {
        g_set_error(
            error,
            G_FILE_ERROR,
            G_FILE_ERROR_INVAL,
            "'%s' is not a valid toy ID",
            id ? id : ""
        );
    }

    return valid;
}

static gint compare_info(
    gconstpointer a,
    gconstpointer b
)
{
    const WinTCPtToyInfo* info_a = *((WinTCPtToyInfo* const*) a);
    const WinTCPtToyInfo* info_b = *((WinTCPtToyInfo* const*) b);

    return g_utf8_collate(info_a->name, info_b->name);
}

static gboolean install_files(
    const gchar* id,
    GError**     error
)
{
    gchar*       src     = g_build_filename(get_bundle_dir(), id, NULL);
    gchar*       dest    = get_installed_dir(id);
    GDir*        dir     = g_dir_open(src, 0, error);
    gboolean     success = dir != NULL;
    const gchar* name;

    if (success && g_mkdir_with_parents(dest, 0700) != 0)
    {
        g_set_error(
            error,
            G_FILE_ERROR,
            G_FILE_ERROR_FAILED,
            "Can't create %s",
            dest
        );
        success = FALSE;
    }

    while (success && (name = g_dir_read_name(dir)))
    {
        gchar* path_src  = g_build_filename(src, name, NULL);
        gchar* path_dest = g_build_filename(dest, name, NULL);
        gchar* path_tmp  = g_strconcat(path_dest, ".new", NULL);
        GFile* file_src  = g_file_new_for_path(path_src);
        GFile* file_dest = g_file_new_for_path(path_dest);
        GFile* file_tmp  = g_file_new_for_path(path_tmp);

        // Move into place rather than writing over the old file, a library
        // that's written to while it is loaded crashes the program using it
        //
        success =
            g_file_copy(
                file_src,
                file_tmp,
                G_FILE_COPY_OVERWRITE,
                NULL,
                NULL,
                NULL,
                error
            ) &&
            g_file_move(
                file_tmp,
                file_dest,
                G_FILE_COPY_OVERWRITE,
                NULL,
                NULL,
                NULL,
                error
            );

        g_object_unref(file_src);
        g_object_unref(file_dest);
        g_object_unref(file_tmp);
        g_free(path_src);
        g_free(path_dest);
        g_free(path_tmp);
    }

    if (dir)
    {
        g_dir_close(dir);
    }

    g_free(src);
    g_free(dest);

    return success;
}

static void list_dir(
    const gchar* parent,
    GHashTable*  toys,
    gboolean     bundled
)
{
    GDir*        dir = g_dir_open(parent, 0, NULL);
    const gchar* name;

    while (dir && (name = g_dir_read_name(dir)))
    {
        WinTCPtToyInfo* info = g_hash_table_lookup(toys, name);

        if (!info && (info = load_toy_info(parent, name)))
        {
            info->dir = get_installed_dir(name);

            g_hash_table_insert(toys, info->id, info);
        }

        if (info && bundled)
        {
            info->bundled = TRUE;
        }
        else if (info)
        {
            info->installed = TRUE;
        }
    }

    if (dir)
    {
        g_dir_close(dir);
    }
}

static GKeyFile* load_settings(void)
{
    GKeyFile* settings = g_key_file_new();
    gchar*    path     = get_settings_path();

    g_key_file_load_from_file(
        settings,
        path,
        G_KEY_FILE_KEEP_COMMENTS,
        NULL
    );

    g_free(path);

    return settings;
}

static WinTCPtToyInfo* load_toy_info(
    const gchar* parent,
    const gchar* id
)
{
    if (!check_id(id, NULL))
    {
        return NULL;
    }

    GKeyFile*       ini  = g_key_file_new();
    gchar*          path = g_build_filename(parent, id, TOY_INI, NULL);
    gchar*          lib  = g_build_filename(parent, id, TOY_LIB, NULL);
    WinTCPtToyInfo* info = NULL;

    if (
        g_file_test(lib, G_FILE_TEST_IS_REGULAR) &&
        g_key_file_load_from_file(ini, path, G_KEY_FILE_NONE, NULL)
    )
    {
        info = g_new0(WinTCPtToyInfo, 1);

        info->id          = g_strdup(id);
        info->name        =
            g_key_file_get_locale_string(ini, TOY_GROUP, "Name", NULL, NULL);
        info->description =
            g_key_file_get_locale_string(
                ini, TOY_GROUP, "Description", NULL, NULL
            );
        info->version     =
            g_key_file_get_string(ini, TOY_GROUP, "Version", NULL);
        info->icon        =
            g_key_file_get_string(ini, TOY_GROUP, "Icon", NULL);
        info->program     =
            g_key_file_get_string(ini, TOY_GROUP, "Program", NULL);
        info->api_version =
            g_key_file_get_integer(ini, TOY_GROUP, "ApiVersion", NULL);

        if (!info->name || !*(info->name))
        {
            g_free(info->name);
            info->name = g_strdup(id);
        }
    }

    g_key_file_unref(ini);
    g_free(lib);
    g_free(path);

    return info;
}

static gboolean save_settings(
    GKeyFile* settings,
    GError**  error
)
{
    gchar*   path = get_settings_path();
    gchar*   dir  = g_path_get_dirname(path);
    gboolean success;

    g_mkdir_with_parents(dir, 0700);

    success = g_key_file_save_to_file(settings, path, error);

    g_free(dir);
    g_free(path);

    return success;
}
