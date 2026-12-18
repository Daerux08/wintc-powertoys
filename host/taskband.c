#include <dlfcn.h>
#include <gio/gio.h>
#include <glib.h>
#include <gtk/gtk.h>
#include <wintc/shellext.h>

#include "../lib/context.h"
#include "../lib/manager.h"
#include "../lib/powertoys.h"

//
// Runs toys inside the taskbar. The taskbar loads this like any other shell
// toolbar, we just never add a toolbar (it logs a warning about that, which
// is harmless).
//

#define HOST_PROGRAM "taskband"

typedef const WinTCPtToy* (*GetToyFunc) (void);

//
// PRIVATE STRUCTURES
//
typedef struct _LoadedToy
{
    const WinTCPtToy* toy;
    WinTCPtContext*   ctx;    // NULL when turned off
    gboolean          failed; // Don't retry until it is turned off
} LoadedToy;

//
// STATIC DATA
//
static GtkWindow*    s_window   = NULL;
static GFileMonitor* s_monitor  = NULL;
static GHashTable*   s_toys     = NULL; // Toy ID -> LoadedToy
static guint         s_id_apply = 0;

//
// FORWARD DECLARATIONS
//
static gboolean apply_settings(
    gpointer user_data
);
static void disable_toy(
    LoadedToy* loaded
);
static void enable_toy(
    WinTCPtToyInfo* info
);
static const WinTCPtToy* load_toy(
    WinTCPtToyInfo* info,
    GError**        error
);

static void on_settings_changed(
    GFileMonitor*     self,
    GFile*            file,
    GFile*            other_file,
    GFileMonitorEvent event_type,
    gpointer          user_data
);
static void on_window_destroy(
    GtkWidget* self,
    gpointer   user_data
);
static gboolean on_window_map_event(
    GtkWidget* self,
    GdkEvent*  event,
    gpointer   user_data
);
static gboolean start(
    gpointer user_data
);

//
// PUBLIC FUNCTIONS
//
gboolean wintc_shext_init(
    WinTCIShextShellWindow* shwnd,
    GError**                error
);

gboolean wintc_shext_init(
    WinTCIShextShellWindow* shwnd,
    G_GNUC_UNUSED GError**  error
)
{
    if (s_window || !GTK_IS_WINDOW(shwnd))
    {
        return TRUE;
    }

    s_window = GTK_WINDOW(shwnd);
    s_toys   = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);

    // The taskbar is still being made, and creates its contents when it maps
    //
    g_signal_connect(
        s_window,
        "map-event",
        G_CALLBACK(on_window_map_event),
        NULL
    );
    g_signal_connect(
        s_window,
        "destroy",
        G_CALLBACK(on_window_destroy),
        NULL
    );

    return TRUE;
}

//
// PRIVATE FUNCTIONS
//
static gboolean start(
    G_GNUC_UNUSED gpointer user_data
)
{
    GError* error = NULL;

    s_id_apply = 0;

    wintc_pt_manager_check_crashed(HOST_PROGRAM);
    wintc_pt_manager_update_installed();

    s_monitor = wintc_pt_manager_monitor(&error);

    if (s_monitor)
    {
        g_signal_connect(
            s_monitor,
            "changed",
            G_CALLBACK(on_settings_changed),
            NULL
        );
    }
    else
    {
        g_warning("powertoys: can't follow settings: %s", error->message);
        g_clear_error(&error);
    }

    return apply_settings(NULL);
}

static gboolean apply_settings(
    G_GNUC_UNUSED gpointer user_data
)
{
    GPtrArray*     toys    = wintc_pt_manager_list();
    GHashTable*    enabled = g_hash_table_new(g_str_hash, g_str_equal);
    GHashTableIter iter;
    gpointer       key;
    gpointer       value;

    s_id_apply = 0;

    for (guint i = 0; i < toys->len; i++)
    {
        WinTCPtToyInfo* info = g_ptr_array_index(toys, i);

        if (
            info->enabled &&
            g_strcmp0(info->program, HOST_PROGRAM) == 0
        )
        {
            g_hash_table_add(enabled, info->id);
        }
    }

    // Turn off first, includes toys that have been removed
    //
    g_hash_table_iter_init(&iter, s_toys);

    while (g_hash_table_iter_next(&iter, &key, &value))
    {
        if (!g_hash_table_contains(enabled, key))
        {
            disable_toy((LoadedToy*) value);
        }
    }

    for (guint i = 0; i < toys->len; i++)
    {
        WinTCPtToyInfo* info = g_ptr_array_index(toys, i);

        if (g_hash_table_contains(enabled, info->id))
        {
            enable_toy(info);
        }
    }

    g_hash_table_unref(enabled);
    g_ptr_array_unref(toys);

    return G_SOURCE_REMOVE;
}

static void disable_toy(
    LoadedToy* loaded
)
{
    loaded->failed = FALSE;

    if (!loaded->ctx)
    {
        return;
    }

    loaded->toy->disable(loaded->ctx);

    g_clear_pointer(&(loaded->ctx), wintc_pt_context_free);
}

static void enable_toy(
    WinTCPtToyInfo* info
)
{
    LoadedToy* loaded = g_hash_table_lookup(s_toys, info->id);
    GError*    error  = NULL;

    if (!loaded)
    {
        loaded = g_new0(LoadedToy, 1);

        g_hash_table_insert(s_toys, g_strdup(info->id), loaded);
    }

    if (loaded->ctx || loaded->failed)
    {
        return;
    }

    wintc_pt_manager_begin_load(HOST_PROGRAM, info->id);

    // Toys are never unloaded, as GLib can't let go of types they registered
    //
    if (!loaded->toy)
    {
        loaded->toy = load_toy(info, &error);
    }

    if (loaded->toy)
    {
        loaded->ctx = wintc_pt_context_new(s_window, info->dir);

        if (!loaded->toy->enable(loaded->ctx, &error))
        {
            g_clear_pointer(&(loaded->ctx), wintc_pt_context_free);
        }
    }

    wintc_pt_manager_end_load(HOST_PROGRAM);

    if (!loaded->ctx)
    {
        loaded->failed = TRUE;

        g_warning(
            "powertoys: can't turn on %s: %s",
            info->id,
            error ? error->message : "unknown error"
        );
        g_clear_error(&error);
    }
}

static const WinTCPtToy* load_toy(
    WinTCPtToyInfo* info,
    GError**        error
)
{
    if (info->api_version != WINTC_PT_API_VERSION)
    {
        g_set_error(
            error,
            G_IO_ERROR,
            G_IO_ERROR_NOT_SUPPORTED,
            "made for version %d of the PowerToys API, this is version %d",
            info->api_version,
            WINTC_PT_API_VERSION
        );
        return NULL;
    }

    gchar*            path    = g_build_filename(info->dir, "toy.so", NULL);
    void*             dl      = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    GetToyFunc        get_toy = NULL;
    const WinTCPtToy* toy     = NULL;

    if (dl)
    {
        *((void**) &get_toy) = dlsym(dl, "wintc_powertoy_get");
    }

    if (get_toy)
    {
        toy = get_toy();
    }

    if (!toy || toy->api_version != WINTC_PT_API_VERSION)
    {
        const gchar* dl_error = dlerror();

        g_set_error(
            error,
            G_IO_ERROR,
            G_IO_ERROR_FAILED,
            "can't load %s: %s",
            path,
            dl_error ? dl_error : "not a toy for this version"
        );
        toy = NULL;
    }

    g_free(path);

    return toy;
}

//
// CALLBACKS
//
static void on_settings_changed(
    G_GNUC_UNUSED GFileMonitor*     self,
    G_GNUC_UNUSED GFile*            file,
    G_GNUC_UNUSED GFile*            other_file,
    G_GNUC_UNUSED GFileMonitorEvent event_type,
    G_GNUC_UNUSED gpointer          user_data
)
{
    // One save is several events
    //
    if (!s_id_apply)
    {
        s_id_apply = g_timeout_add(50, apply_settings, NULL);
    }
}

static void on_window_destroy(
    G_GNUC_UNUSED GtkWidget* self,
    G_GNUC_UNUSED gpointer   user_data
)
{
    GHashTableIter iter;
    gpointer       value;

    g_clear_handle_id(&s_id_apply, g_source_remove);
    g_clear_object(&s_monitor);

    g_hash_table_iter_init(&iter, s_toys);

    while (g_hash_table_iter_next(&iter, NULL, &value))
    {
        disable_toy((LoadedToy*) value);
    }

    g_clear_pointer(&s_toys, g_hash_table_unref);
    s_window = NULL;
}

static gboolean on_window_map_event(
    GtkWidget*               self,
    G_GNUC_UNUSED GdkEvent*  event,
    G_GNUC_UNUSED gpointer   user_data
)
{
    g_signal_handlers_disconnect_by_func(
        self,
        G_CALLBACK(on_window_map_event),
        NULL
    );

    // The taskbar's own handler, which fills it, runs after this one
    //
    s_id_apply = g_idle_add(start, NULL);

    return GDK_EVENT_PROPAGATE;
}
