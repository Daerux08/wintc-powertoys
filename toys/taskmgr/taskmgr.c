#include <errno.h>
#include <gdk/gdkx.h>
#include <gio/gdesktopappinfo.h>
#include <glib.h>
#include <gtk/gtk.h>
#include <signal.h>
#include <string.h>
#include <unistd.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

#include "procs.h"

//
// A simple task manager: processes grouped into Apps, Background processes
// and System, and within those by program
//

#define APP_ID         "io.github.daerux08.wintc-powertoys.taskmgr"
#define REFRESH_MS     1000
#define MAX_TREE_DEPTH 64

//
// PRIVATE ENUMS
//
enum
{
    CATEGORY_APPS,
    CATEGORY_BACKGROUND,
    CATEGORY_SYSTEM,
    N_CATEGORIES
};

enum
{
    COL_KEY,
    COL_ICON,
    COL_NAME,
    COL_CPU_TEXT,
    COL_MEM_TEXT,
    COL_GPU_TEXT,
    COL_ORDER,   // Categories keep their order whatever the sorting
    COL_CPU,
    COL_MEM,
    COL_GPU,
    COL_PID,     // 0 for categories and groups
    COL_WEIGHT,
    N_COLS
};

enum
{
    SORT_NAME,
    SORT_CPU,
    SORT_MEM,
    SORT_GPU
};

//
// PRIVATE STRUCTURES
//
typedef struct _Group
{
    gint     category;
    gchar*   key;
    gchar*   name;
    GIcon*   icon;
    gdouble  cpu;
    guint64  mem;
    gdouble  gpu;
    guint64  gpu_mem;
    GSList*  procs; // TmProc*, not owned
} Group;

//
// STATIC DATA
//
static const gchar* S_CATEGORY_NAMES[N_CATEGORIES] = {
    "Apps",
    "Background processes",
    "System"
};

// Your own processes that are part of the desktop rather than programs you
// started go under System, like Windows processes in Windows' Task Manager
//
static const gchar* S_DESKTOP_PROCESSES[] = {
    "at-spi", "dbus", "dconf", "gnome-keyring", "gvfs", "ibus", "kwalletd",
    "pipewire", "polkit", "pulseaudio", "systemd", "wireplumber", "wintc-",
    "xdg-", "xfce4-", "xfconfd", "xfsettingsd", "xfwm4", "Xorg", "xrdp",
    "Thunar", "tumblerd", "obexd", "evolution-", "goa-", NULL
};

static GtkWidget*    s_window      = NULL;
static GtkWidget*    s_tree        = NULL;
static GtkTreeStore* s_store       = NULL;
static GtkWidget*    s_button_end  = NULL;
static GtkWidget*    s_label_status = NULL;
static GtkWidget*    s_header[4]   = { NULL };
static GHashTable*   s_rows        = NULL; // Key -> GtkTreeRowReference
static GHashTable*   s_app_infos   = NULL; // Lower case name -> GDesktopAppInfo
static TmSampler*    s_sampler     = NULL;
static guint         s_id_refresh  = 0;
static guint         s_id_first    = 0;

//
// FORMATTING
//
static gchar* format_size(
    guint64 bytes
)
{
    return g_format_size_full(bytes, G_FORMAT_SIZE_IEC_UNITS);
}

static gchar* format_percent_size(
    gdouble percent,
    guint64 bytes
)
{
    gchar* size = format_size(bytes);
    gchar* text = g_strdup_printf("%.1f%% / %s", percent, size);

    g_free(size);

    return text;
}

static void set_header(
    gint         i,
    const gchar* title,
    const gchar* value
)
{
    gchar* markup =
        g_markup_printf_escaped(
            "<b>%s</b>\n%s",
            value,
            title
        );

    gtk_label_set_markup(GTK_LABEL(s_header[i]), markup);
    g_free(markup);
}

//
// APP NAMES
//
static void add_app_info_key(
    const gchar*     key,
    GDesktopAppInfo* info
)
{
    if (!key || !*key)
    {
        return;
    }

    gchar* lower = g_utf8_strdown(key, -1);

    if (!g_hash_table_contains(s_app_infos, lower))
    {
        g_hash_table_insert(s_app_infos, lower, g_object_ref(info));
    }
    else
    {
        g_free(lower);
    }
}

static void load_app_infos(void)
{
    GList* apps = g_app_info_get_all();

    s_app_infos =
        g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);

    // Window classes first, they are the most exact
    //
    for (GList* iter = apps; iter; iter = iter->next)
    {
        if (G_IS_DESKTOP_APP_INFO(iter->data))
        {
            GDesktopAppInfo* info = G_DESKTOP_APP_INFO(iter->data);

            add_app_info_key(g_desktop_app_info_get_startup_wm_class(info), info);
        }
    }

    for (GList* iter = apps; iter; iter = iter->next)
    {
        if (!G_IS_DESKTOP_APP_INFO(iter->data))
        {
            continue;
        }

        GDesktopAppInfo* info = G_DESKTOP_APP_INFO(iter->data);
        const gchar*     id   = g_app_info_get_id(G_APP_INFO(info));

        if (id)
        {
            gchar* base = g_strndup(id, strlen(id) - (g_str_has_suffix(id, ".desktop") ? 8 : 0));
            const gchar* last = strrchr(base, '.');

            add_app_info_key(base, info);
            add_app_info_key(last ? last + 1 : NULL, info);

            g_free(base);
        }
    }

    // Programs last, as one can have several entries (PowerToys and Mail Alert)
    //
    for (GList* iter = apps; iter; iter = iter->next)
    {
        if (!G_IS_DESKTOP_APP_INFO(iter->data))
        {
            continue;
        }

        GDesktopAppInfo* info = G_DESKTOP_APP_INFO(iter->data);
        const gchar*     exe  = g_app_info_get_executable(G_APP_INFO(info));

        if (exe)
        {
            gchar* base = g_path_get_basename(exe);

            add_app_info_key(base, info);
            g_free(base);
        }
    }

    g_list_free_full(apps, g_object_unref);
}

static GDesktopAppInfo* find_app_info(
    const gchar* name
)
{
    if (!name)
    {
        return NULL;
    }

    gchar*           valid = g_utf8_make_valid(name, -1);
    gchar*           lower = g_utf8_strdown(valid, -1);
    GDesktopAppInfo* info  = g_hash_table_lookup(s_app_infos, lower);

    g_free(valid);
    g_free(lower);

    return info;
}

//
// WINDOWS
//
static gpointer get_property(
    Display* xdisplay,
    Window   xwnd,
    Atom     atom,
    Atom     type,
    gulong*  count
)
{
    Atom    ret_type;
    gint    ret_format;
    gulong  ret_after;
    guchar* data = NULL;

    *count = 0;

    if (
        XGetWindowProperty(
            xdisplay, xwnd, atom, 0, G_MAXINT32 / 4, False, type,
            &ret_type, &ret_format, count, &ret_after, &data
        ) != Success || ret_type != type
    )
    {
        if (data)
        {
            XFree(data);
        }

        *count = 0;
        return NULL;
    }

    return data;
}

/**
 * Finds the processes that have windows on the taskbar.
 *
 * @return Table of PID -> app name (owned)
 */
static GHashTable* find_windowed_pids(void)
{
    GHashTable* ret     =
        g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    GdkDisplay* display = gdk_display_get_default();

    if (!GDK_IS_X11_DISPLAY(display))
    {
        return ret;
    }

    Display* xdisplay = GDK_DISPLAY_XDISPLAY(display);
    Window   root     = DefaultRootWindow(xdisplay);
    Atom     a_list   = XInternAtom(xdisplay, "_NET_CLIENT_LIST",         False);
    Atom     a_pid    = XInternAtom(xdisplay, "_NET_WM_PID",              False);
    Atom     a_type   = XInternAtom(xdisplay, "_NET_WM_WINDOW_TYPE",      False);
    Atom     a_normal = XInternAtom(xdisplay, "_NET_WM_WINDOW_TYPE_NORMAL", False);
    Atom     a_dialog = XInternAtom(xdisplay, "_NET_WM_WINDOW_TYPE_DIALOG", False);
    Atom     a_state  = XInternAtom(xdisplay, "_NET_WM_STATE",            False);
    Atom     a_skip   = XInternAtom(xdisplay, "_NET_WM_STATE_SKIP_TASKBAR", False);
    gulong   n_wnds   = 0;

    gdk_x11_display_error_trap_push(display);

    Window* wnds = get_property(xdisplay, root, a_list, XA_WINDOW, &n_wnds);

    for (gulong i = 0; i < n_wnds; i++)
    {
        gulong   count;
        gboolean shown = TRUE;

        // Only windows that would have a taskbar button
        //
        Atom* types = get_property(xdisplay, wnds[i], a_type, XA_ATOM, &count);

        for (gulong t = 0; t < count; t++)
        {
            shown = types[t] == a_normal || types[t] == a_dialog;

            if (shown)
            {
                break;
            }
        }

        if (types)
        {
            XFree(types);
        }

        Atom* states = get_property(xdisplay, wnds[i], a_state, XA_ATOM, &count);

        for (gulong s = 0; s < count; s++)
        {
            if (states[s] == a_skip)
            {
                shown = FALSE;
            }
        }

        if (states)
        {
            XFree(states);
        }

        gulong* pid = get_property(xdisplay, wnds[i], a_pid, XA_CARDINAL, &count);

        if (shown && pid && count == 1)
        {
            XClassHint hint  = { NULL, NULL };
            gchar*     name  = NULL;

            if ((pid_t) *pid == getpid())
            {
                name = g_strdup("Task Manager");
            }
            else if (XGetClassHint(xdisplay, wnds[i], &hint))
            {
                GDesktopAppInfo* info = find_app_info(hint.res_class);

                if (!info)
                {
                    info = find_app_info(hint.res_name);
                }

                name = info ?
                    g_strdup(g_app_info_get_name(G_APP_INFO(info))) :
                    g_utf8_make_valid(hint.res_class, -1);

                XFree(hint.res_name);
                XFree(hint.res_class);
            }

            if (name)
            {
                g_hash_table_replace(ret, GINT_TO_POINTER((gint) *pid), name);
            }
        }

        if (pid)
        {
            XFree(pid);
        }
    }

    if (wnds)
    {
        XFree(wnds);
    }

    gdk_x11_display_error_trap_pop_ignored(display);

    return ret;
}

//
// GROUPING
//
static gboolean is_desktop_process(
    const gchar* name
)
{
    for (gint i = 0; S_DESKTOP_PROCESSES[i]; i++)
    {
        if (g_str_has_prefix(name, S_DESKTOP_PROCESSES[i]))
        {
            return TRUE;
        }
    }

    return FALSE;
}

static void group_free(
    Group* group
)
{
    g_free(group->key);
    g_free(group->name);
    g_clear_object(&(group->icon));
    g_slist_free(group->procs);
    g_free(group);
}

static void add_to_group(
    GHashTable*  groups,
    gint         category,
    const gchar* name,
    TmProc*      proc
)
{
    gchar* key   = g_strdup_printf("g%d:%s", category, name);
    Group* group = g_hash_table_lookup(groups, key);

    if (!group)
    {
        GDesktopAppInfo* info = find_app_info(name);

        group           = g_new0(Group, 1);
        group->category = category;
        group->key      = key;
        group->name     = g_strdup(name);

        if (info && g_app_info_get_icon(G_APP_INFO(info)))
        {
            group->icon = g_object_ref(g_app_info_get_icon(G_APP_INFO(info)));
        }

        g_hash_table_insert(groups, group->key, group);
    }
    else
    {
        g_free(key);
    }

    group->cpu     += proc->cpu;
    group->mem     += proc->mem;
    group->gpu     += proc->gpu;
    group->gpu_mem += proc->gpu_mem;
    group->procs    = g_slist_prepend(group->procs, proc);
}

/**
 * @return Table of group key -> Group
 */
static GHashTable* make_groups(
    GHashTable* procs
)
{
    GHashTable*    groups   =
        g_hash_table_new_full(
            g_str_hash, g_str_equal, NULL, (GDestroyNotify) group_free
        );
    GHashTable*    windowed = find_windowed_pids();
    guint          my_uid   = getuid();
    GHashTableIter iter;
    gpointer       value;

    g_hash_table_iter_init(&iter, procs);

    while (g_hash_table_iter_next(&iter, NULL, &value))
    {
        TmProc* proc = (TmProc*) value;

        if (proc->kthread || proc->pid == 2)
        {
            add_to_group(groups, CATEGORY_SYSTEM, "Kernel", proc);
            continue;
        }

        if (proc->uid != my_uid)
        {
            add_to_group(groups, CATEGORY_SYSTEM, proc->name, proc);
            continue;
        }

        // A program's helper processes (eg. a browser's tabs) go with it
        //
        const gchar* app = NULL;
        TmProc*      up  = proc;

        for (gint depth = 0; up && depth < MAX_TREE_DEPTH; depth++)
        {
            app = g_hash_table_lookup(windowed, GINT_TO_POINTER(up->pid));

            if (app || up->ppid <= 1)
            {
                break;
            }

            up = g_hash_table_lookup(procs, GINT_TO_POINTER(up->ppid));
        }

        if (app)
        {
            add_to_group(groups, CATEGORY_APPS, app, proc);
        }
        else if (is_desktop_process(proc->name))
        {
            add_to_group(groups, CATEGORY_SYSTEM, proc->name, proc);
        }
        else
        {
            add_to_group(groups, CATEGORY_BACKGROUND, proc->name, proc);
        }
    }

    g_hash_table_unref(windowed);

    return groups;
}

//
// TREE
//
static gboolean get_row(
    const gchar* key,
    GtkTreeIter* iter
)
{
    GtkTreeRowReference* ref = g_hash_table_lookup(s_rows, key);
    GtkTreePath*         path;

    if (!ref || !(path = gtk_tree_row_reference_get_path(ref)))
    {
        return FALSE;
    }

    gboolean found =
        gtk_tree_model_get_iter(GTK_TREE_MODEL(s_store), iter, path);

    gtk_tree_path_free(path);

    return found;
}

static void set_row(
    GtkTreeIter* parent,
    const gchar* key,
    GHashTable*  seen,
    GtkTreeIter* iter,
    const gchar* name,
    GIcon*       icon,
    gdouble      cpu,
    guint64      mem,
    gdouble      gpu,
    guint64      gpu_mem,
    gint         pid,
    gint         order
)
{
    gboolean exists = get_row(key, iter);

    // Moved somewhere else (eg. a process opened its first window)
    //
    if (exists)
    {
        GtkTreeIter parent_now;
        gboolean    has_parent =
            gtk_tree_model_iter_parent(
                GTK_TREE_MODEL(s_store), &parent_now, iter
            );
        gchar*      key_parent = NULL;

        if (has_parent)
        {
            gtk_tree_model_get(
                GTK_TREE_MODEL(s_store), &parent_now, COL_KEY, &key_parent, -1
            );
        }

        gchar* key_wanted = NULL;

        if (parent)
        {
            gtk_tree_model_get(
                GTK_TREE_MODEL(s_store), parent, COL_KEY, &key_wanted, -1
            );
        }

        if (g_strcmp0(key_parent, key_wanted) != 0)
        {
            gtk_tree_store_remove(s_store, iter);
            g_hash_table_remove(s_rows, key);
            exists = FALSE;
        }

        g_free(key_parent);
        g_free(key_wanted);
    }

    if (!exists)
    {
        GtkTreePath* path;

        gtk_tree_store_append(s_store, iter, parent);

        path = gtk_tree_model_get_path(GTK_TREE_MODEL(s_store), iter);

        g_hash_table_insert(
            s_rows,
            g_strdup(key),
            gtk_tree_row_reference_new(GTK_TREE_MODEL(s_store), path)
        );

        gtk_tree_path_free(path);
    }

    gchar* text_cpu = g_strdup_printf("%.1f%%", cpu);
    gchar* text_mem = format_size(mem);
    gchar* text_gpu = NULL;

    if (gpu > 0 || gpu_mem > 0)
    {
        gchar* size = format_size(gpu_mem);

        text_gpu = gpu_mem ?
            g_strdup_printf("%.0f%% / %s", gpu, size) :
            g_strdup_printf("%.0f%%", gpu);

        g_free(size);
    }

    gtk_tree_store_set(
        s_store,
        iter,
        COL_KEY,      key,
        COL_ICON,     icon,
        COL_NAME,     name,
        COL_CPU_TEXT, text_cpu,
        COL_MEM_TEXT, text_mem,
        COL_GPU_TEXT, text_gpu ? text_gpu : "",
        COL_ORDER,    order,
        COL_CPU,      cpu,
        COL_MEM,      mem,
        COL_GPU,      gpu,
        COL_PID,      pid,
        COL_WEIGHT,   parent ? PANGO_WEIGHT_NORMAL : PANGO_WEIGHT_BOLD,
        -1
    );

    g_hash_table_add(seen, g_strdup(key));

    g_free(text_cpu);
    g_free(text_mem);
    g_free(text_gpu);
}

static void update_tree(
    GHashTable* groups
)
{
    GHashTable* seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    GtkTreeIter iter_cat[N_CATEGORIES];
    GtkTreeIter iter_selected;
    gchar*      key_selected = NULL;

    // GTK selects a neighbour when the selected row goes, which shouldn't
    // happen here - End task would then end something else
    //
    if (
        gtk_tree_selection_get_selected(
            gtk_tree_view_get_selection(GTK_TREE_VIEW(s_tree)),
            NULL,
            &iter_selected
        )
    )
    {
        gtk_tree_model_get(
            GTK_TREE_MODEL(s_store), &iter_selected, COL_KEY, &key_selected, -1
        );
    }
    gint        n_groups[N_CATEGORIES] = { 0 };
    gboolean    is_new[N_CATEGORIES]   = { FALSE };
    gdouble     cpu[N_CATEGORIES]      = { 0 };
    guint64     mem[N_CATEGORIES]      = { 0 };
    gdouble     gpu[N_CATEGORIES]      = { 0 };
    guint64     gpu_mem[N_CATEGORIES]  = { 0 };

    GHashTableIter iter;
    gpointer       value;

    g_hash_table_iter_init(&iter, groups);

    while (g_hash_table_iter_next(&iter, NULL, &value))
    {
        Group* group = (Group*) value;

        n_groups[group->category]++;
        cpu[group->category]     += group->cpu;
        mem[group->category]     += group->mem;
        gpu[group->category]     += group->gpu;
        gpu_mem[group->category] += group->gpu_mem;
    }

    for (gint c = 0; c < N_CATEGORIES; c++)
    {
        gchar*   key     = g_strdup_printf("c%d", c);
        gchar*   name    = g_strdup_printf("%s (%d)", S_CATEGORY_NAMES[c], n_groups[c]);

        is_new[c] = !g_hash_table_contains(s_rows, key);

        set_row(
            NULL, key, seen, &iter_cat[c], name, NULL,
            cpu[c], mem[c], gpu[c], gpu_mem[c], 0, c
        );

        g_free(name);
        g_free(key);
    }

    g_hash_table_iter_init(&iter, groups);

    while (g_hash_table_iter_next(&iter, NULL, &value))
    {
        Group*      group = (Group*) value;
        GtkTreeIter iter_group;
        guint       count = g_slist_length(group->procs);
        gchar*      name  =
            count > 1 ?
                g_strdup_printf("%s (%u)", group->name, count) :
                g_strdup(group->name);

        // Need the category iter again, rows may have moved when sorted
        //
        gchar* key_cat = g_strdup_printf("c%d", group->category);

        get_row(key_cat, &iter_cat[group->category]);

        set_row(
            &iter_cat[group->category], group->key, seen, &iter_group,
            name, group->icon, group->cpu, group->mem, group->gpu,
            group->gpu_mem, count == 1 ? ((TmProc*) group->procs->data)->pid : 0,
            0
        );

        // A program with more than one process can be opened up
        //
        if (count > 1)
        {
            for (GSList* li = group->procs; li; li = li->next)
            {
                TmProc*     proc  = (TmProc*) li->data;
                GtkTreeIter iter_proc;
                gchar*      key   = g_strdup_printf("p%d", proc->pid);
                gchar*      pname = g_strdup_printf("%s (%d)", proc->name, proc->pid);

                get_row(group->key, &iter_group);

                set_row(
                    &iter_group, key, seen, &iter_proc, pname, NULL,
                    proc->cpu, proc->mem, proc->gpu, proc->gpu_mem,
                    proc->pid, 0
                );

                g_free(pname);
                g_free(key);
            }
        }

        g_free(key_cat);
        g_free(name);
    }

    // Take away what's gone - processes before programs
    //
    GList* keys = g_hash_table_get_keys(s_rows);

    keys = g_list_sort(keys, (GCompareFunc) g_strcmp0);

    for (GList* li = g_list_last(keys); li; li = li->prev)
    {
        const gchar* key = (const gchar*) li->data;
        GtkTreeIter  row;

        if (g_hash_table_contains(seen, key))
        {
            continue;
        }

        if (get_row(key, &row))
        {
            gtk_tree_store_remove(s_store, &row);
        }

        g_hash_table_remove(s_rows, key);
    }

    g_list_free(keys);
    g_hash_table_unref(seen);

    // (also when nothing was selected, GTK's cursor may have been on it)
    //
    if (!key_selected || !g_hash_table_contains(s_rows, key_selected))
    {
        gtk_tree_selection_unselect_all(
            gtk_tree_view_get_selection(GTK_TREE_VIEW(s_tree))
        );
    }

    g_free(key_selected);

    // Categories start open, programs start closed - a row can only be
    // opened once it has something in it
    //
    for (gint c = 0; c < N_CATEGORIES; c++)
    {
        gchar*      key = g_strdup_printf("c%d", c);
        GtkTreeIter row;

        if (is_new[c] && get_row(key, &row))
        {
            GtkTreePath* path =
                gtk_tree_model_get_path(GTK_TREE_MODEL(s_store), &row);

            gtk_tree_view_expand_row(GTK_TREE_VIEW(s_tree), path, FALSE);
            gtk_tree_path_free(path);
        }

        g_free(key);
    }
}

static gboolean refresh(
    G_GNUC_UNUSED gpointer user_data
)
{
    TmTotals    totals;
    GHashTable* procs  = tm_sampler_sample(s_sampler, &totals);
    GHashTable* groups = make_groups(procs);
    gchar*      text;

    update_tree(groups);

    // Totals in the column headers, like Windows 10
    //
    text = g_strdup_printf("%.0f%% / %.2f GHz", totals.cpu, totals.cpu_ghz);
    set_header(0, "CPU", text);
    g_free(text);

    text =
        format_percent_size(
            totals.mem_total ? 100.0 * totals.mem_used / totals.mem_total : 0,
            totals.mem_used
        );
    set_header(1, "Memory", text);
    g_free(text);

    if (totals.gpu_available)
    {
        text = format_percent_size(totals.gpu, totals.gpu_mem_used);
        set_header(2, "GPU", text);
        g_free(text);
    }
    else
    {
        set_header(2, "GPU", "-");
    }

    gchar* rate = format_size((guint64) totals.net_bytes_per_sec);

    text = totals.net_link_bytes_per_sec > 0 ?
        g_strdup_printf(
            "%.1f%% / %s/s",
            100.0 * totals.net_bytes_per_sec / totals.net_link_bytes_per_sec,
            rate
        ) :
        g_strdup_printf("%s/s", rate);

    set_header(3, "Network", text);

    g_free(text);
    g_free(rate);

    text = g_strdup_printf("Processes: %u", totals.n_procs);
    gtk_label_set_text(GTK_LABEL(s_label_status), text);
    g_free(text);

    g_hash_table_unref(groups);
    g_hash_table_unref(procs);

    return G_SOURCE_CONTINUE;
}

static void refresh_once(
    G_GNUC_UNUSED gpointer user_data
)
{
    s_id_first = 0;
    refresh(NULL);
}

static void on_window_destroy(void)
{
    g_clear_handle_id(&s_id_first,   g_source_remove);
    g_clear_handle_id(&s_id_refresh, g_source_remove);
}

//
// SORTING
//
static gint compare_rows(
    GtkTreeModel* model,
    GtkTreeIter*  a,
    GtkTreeIter*  b,
    gpointer      user_data
)
{
    gint sort = GPOINTER_TO_INT(user_data);

    // Categories stay in their order
    //
    if (gtk_tree_store_iter_depth(GTK_TREE_STORE(model), a) == 0)
    {
        gint order_a;
        gint order_b;

        gint        sort_id;
        GtkSortType sort_type;

        gtk_tree_model_get(model, a, COL_ORDER, &order_a, -1);
        gtk_tree_model_get(model, b, COL_ORDER, &order_b, -1);

        // The store flips the result for largest first, so flip it back
        //
        gtk_tree_sortable_get_sort_column_id(
            GTK_TREE_SORTABLE(model), &sort_id, &sort_type
        );

        return sort_type == GTK_SORT_DESCENDING ?
            order_b - order_a :
            order_a - order_b;
    }

    if (sort == SORT_NAME)
    {
        gchar* name_a;
        gchar* name_b;

        gtk_tree_model_get(model, a, COL_NAME, &name_a, -1);
        gtk_tree_model_get(model, b, COL_NAME, &name_b, -1);

        gint ret = g_utf8_collate(name_a ? name_a : "", name_b ? name_b : "");

        g_free(name_a);
        g_free(name_b);

        return ret;
    }

    if (sort == SORT_MEM)
    {
        guint64 mem_a;
        guint64 mem_b;

        gtk_tree_model_get(model, a, COL_MEM, &mem_a, -1);
        gtk_tree_model_get(model, b, COL_MEM, &mem_b, -1);

        return mem_a < mem_b ? -1 : mem_a > mem_b;
    }

    gint    col = sort == SORT_CPU ? COL_CPU : COL_GPU;
    gdouble val_a;
    gdouble val_b;

    gtk_tree_model_get(model, a, col, &val_a, -1);
    gtk_tree_model_get(model, b, col, &val_b, -1);

    return val_a < val_b ? -1 : val_a > val_b;
}

//
// ENDING TASKS
//
static void collect_pids(
    GtkTreeIter* iter,
    GArray*      pids
)
{
    gint        pid;
    GtkTreeIter child;

    gtk_tree_model_get(GTK_TREE_MODEL(s_store), iter, COL_PID, &pid, -1);

    if (pid > 0)
    {
        g_array_append_val(pids, pid);
    }

    if (gtk_tree_model_iter_children(GTK_TREE_MODEL(s_store), &child, iter))
    {
        do
        {
            collect_pids(&child, pids);
        }
        while (gtk_tree_model_iter_next(GTK_TREE_MODEL(s_store), &child));
    }
}

static gboolean get_selected(
    GtkTreeIter* iter
)
{
    GtkTreeSelection* selection =
        gtk_tree_view_get_selection(GTK_TREE_VIEW(s_tree));

    return gtk_tree_selection_get_selected(selection, NULL, iter) &&
           gtk_tree_store_iter_depth(s_store, iter) > 0;
}

static void end_task(void)
{
    GtkTreeIter iter;
    GArray*     pids   = g_array_new(FALSE, FALSE, sizeof(gint));
    gint        failed = 0;
    gchar*      name   = NULL;

    if (!get_selected(&iter))
    {
        g_array_unref(pids);
        return;
    }

    gtk_tree_model_get(GTK_TREE_MODEL(s_store), &iter, COL_NAME, &name, -1);

    // Ending part of the desktop can make it stop working, so ask first
    //
    GtkTreeIter top = iter;
    GtkTreeIter up;
    gint        category;

    while (gtk_tree_model_iter_parent(GTK_TREE_MODEL(s_store), &up, &top))
    {
        top = up;
    }

    gtk_tree_model_get(GTK_TREE_MODEL(s_store), &top, COL_ORDER, &category, -1);

    if (category == CATEGORY_SYSTEM)
    {
        GtkWidget* dialog =
            gtk_message_dialog_new(
                GTK_WINDOW(s_window),
                GTK_DIALOG_MODAL,
                GTK_MESSAGE_WARNING,
                GTK_BUTTONS_NONE,
                "Do you want to end %s?",
                name
            );

        gtk_message_dialog_format_secondary_text(
            GTK_MESSAGE_DIALOG(dialog),
            "This is part of the system or the desktop. Ending it can make "
            "the desktop stop working until you log off."
        );
        gtk_dialog_add_buttons(
            GTK_DIALOG(dialog),
            "_Cancel",   GTK_RESPONSE_CANCEL,
            "_End task", GTK_RESPONSE_ACCEPT,
            NULL
        );
        gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_CANCEL);
        gtk_window_set_title(GTK_WINDOW(dialog), "Task Manager");

        gint response = gtk_dialog_run(GTK_DIALOG(dialog));

        gtk_widget_destroy(dialog);

        if (response != GTK_RESPONSE_ACCEPT)
        {
            g_free(name);
            g_array_unref(pids);
            return;
        }
    }

    collect_pids(&iter, pids);

    for (guint i = 0; i < pids->len; i++)
    {
        gint pid = g_array_index(pids, gint, i);

        if (pid != getpid() && kill(pid, SIGTERM) != 0)
        {
            failed++;
        }
    }

    if (failed)
    {
        GtkWidget* dialog =
            gtk_message_dialog_new(
                GTK_WINDOW(s_window),
                GTK_DIALOG_MODAL,
                GTK_MESSAGE_WARNING,
                GTK_BUTTONS_OK,
                "%d of the processes of %s could not be ended. Processes that "
                "belong to the system or other users can't be ended from "
                "here.",
                failed,
                name
            );

        gtk_window_set_title(GTK_WINDOW(dialog), "Task Manager");
        gtk_dialog_run(GTK_DIALOG(dialog));
        gtk_widget_destroy(dialog);
    }

    g_free(name);
    g_array_unref(pids);

    // So a second click doesn't end whatever moved up into its place
    //
    gtk_tree_selection_unselect_all(
        gtk_tree_view_get_selection(GTK_TREE_VIEW(s_tree))
    );

    refresh(NULL);
}

static void on_selection_changed(void)
{
    GtkTreeIter iter;

    gtk_widget_set_sensitive(s_button_end, get_selected(&iter));
}

static gboolean on_tree_button_press_event(
    GtkWidget*             self,
    GdkEventButton*        event,
    G_GNUC_UNUSED gpointer user_data
)
{
    GtkTreePath* path = NULL;
    GtkTreeIter  iter;

    if (event->type != GDK_BUTTON_PRESS || event->button != GDK_BUTTON_SECONDARY)
    {
        return GDK_EVENT_PROPAGATE;
    }

    if (
        !gtk_tree_view_get_path_at_pos(
            GTK_TREE_VIEW(self), event->x, event->y, &path, NULL, NULL, NULL
        )
    )
    {
        return GDK_EVENT_PROPAGATE;
    }

    gtk_tree_selection_select_path(
        gtk_tree_view_get_selection(GTK_TREE_VIEW(self)), path
    );
    gtk_tree_path_free(path);

    if (!get_selected(&iter))
    {
        return GDK_EVENT_STOP;
    }

    GtkWidget* menu = gtk_menu_new();
    GtkWidget* item = gtk_menu_item_new_with_mnemonic("_End task");

    g_signal_connect(item, "activate", G_CALLBACK(end_task), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    gtk_widget_show_all(menu);

    g_signal_connect(menu, "deactivate", G_CALLBACK(gtk_widget_destroy), NULL);
    gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent*) event);

    return GDK_EVENT_STOP;
}

//
// WINDOW
//
static GtkTreeViewColumn* add_column(
    const gchar* title,
    gint         text_col,
    gint         sort_id,
    gint         header
)
{
    GtkCellRenderer*   render = gtk_cell_renderer_text_new();
    GtkTreeViewColumn* column =
        gtk_tree_view_column_new_with_attributes(
            title, render, "text", text_col, "weight", COL_WEIGHT, NULL
        );

    g_object_set(render, "xalign", 1.0f, NULL);
    gtk_tree_view_column_set_alignment(column, 1.0f);
    gtk_tree_view_column_set_sort_column_id(column, sort_id);
    gtk_tree_view_column_set_min_width(column, 110);

    s_header[header] = gtk_label_new(title);

    gtk_label_set_justify(GTK_LABEL(s_header[header]), GTK_JUSTIFY_RIGHT);
    gtk_widget_show(s_header[header]);
    gtk_tree_view_column_set_widget(column, s_header[header]);

    gtk_tree_view_append_column(GTK_TREE_VIEW(s_tree), column);

    return column;
}

static void on_activate(
    GtkApplication*        app,
    G_GNUC_UNUSED gpointer user_data
)
{
    if (s_window)
    {
        gtk_window_present(GTK_WINDOW(s_window));
        return;
    }

    load_app_infos();

    s_sampler = tm_sampler_new();
    s_rows    =
        g_hash_table_new_full(
            g_str_hash,
            g_str_equal,
            g_free,
            (GDestroyNotify) gtk_tree_row_reference_free
        );
    s_store   =
        gtk_tree_store_new(
            N_COLS,
            G_TYPE_STRING, G_TYPE_ICON, G_TYPE_STRING, G_TYPE_STRING,
            G_TYPE_STRING, G_TYPE_STRING, G_TYPE_INT, G_TYPE_DOUBLE,
            G_TYPE_UINT64, G_TYPE_DOUBLE, G_TYPE_INT, G_TYPE_INT
        );

    for (gint sort = SORT_NAME; sort <= SORT_GPU; sort++)
    {
        gtk_tree_sortable_set_sort_func(
            GTK_TREE_SORTABLE(s_store), sort, compare_rows,
            GINT_TO_POINTER(sort), NULL
        );
    }

    gtk_tree_sortable_set_sort_column_id(
        GTK_TREE_SORTABLE(s_store), SORT_NAME, GTK_SORT_ASCENDING
    );

    s_window = gtk_application_window_new(app);

    gtk_window_set_title(GTK_WINDOW(s_window), "Task Manager");
    gtk_window_set_icon_name(GTK_WINDOW(s_window), "utilities-system-monitor");
    gtk_window_set_default_size(GTK_WINDOW(s_window), 900, 560);

    // Process tree
    //
    s_tree = gtk_tree_view_new_with_model(GTK_TREE_MODEL(s_store));

    GtkTreeViewColumn* column      = gtk_tree_view_column_new();
    GtkCellRenderer*   render_icon = gtk_cell_renderer_pixbuf_new();
    GtkCellRenderer*   render_name = gtk_cell_renderer_text_new();

    g_object_set(render_name, "ellipsize", PANGO_ELLIPSIZE_END, NULL);

    gtk_tree_view_column_set_title(column, "Name");
    gtk_tree_view_column_set_expand(column, TRUE);
    gtk_tree_view_column_set_min_width(column, 220);
    gtk_tree_view_column_set_sort_column_id(column, SORT_NAME);
    gtk_tree_view_column_pack_start(column, render_icon, FALSE);
    gtk_tree_view_column_pack_start(column, render_name, TRUE);
    gtk_tree_view_column_add_attribute(column, render_icon, "gicon", COL_ICON);
    gtk_tree_view_column_add_attribute(column, render_name, "text", COL_NAME);
    gtk_tree_view_column_add_attribute(column, render_name, "weight", COL_WEIGHT);
    gtk_tree_view_append_column(GTK_TREE_VIEW(s_tree), column);

    add_column("CPU",     COL_CPU_TEXT, SORT_CPU, 0);
    add_column("Memory",  COL_MEM_TEXT, SORT_MEM, 1);
    add_column("GPU",     COL_GPU_TEXT, SORT_GPU, 2);

    // Linux doesn't say which process uses the network (without root), so
    // this column only has the total
    //
    GtkTreeViewColumn* column_net = gtk_tree_view_column_new();

    s_header[3] = gtk_label_new("Network");

    gtk_label_set_justify(GTK_LABEL(s_header[3]), GTK_JUSTIFY_RIGHT);
    gtk_widget_show(s_header[3]);
    gtk_tree_view_column_set_widget(column_net, s_header[3]);
    gtk_tree_view_column_set_alignment(column_net, 1.0f);
    gtk_tree_view_column_set_min_width(column_net, 110);
    gtk_tree_view_append_column(GTK_TREE_VIEW(s_tree), column_net);

    GtkWidget* scroll = gtk_scrolled_window_new(NULL, NULL);

    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(scroll), GTK_SHADOW_IN);
    gtk_container_add(GTK_CONTAINER(scroll), s_tree);

    // Bottom bar
    //
    GtkWidget* box_bottom = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);

    s_label_status = gtk_label_new("");
    s_button_end   = gtk_button_new_with_mnemonic("_End task");

    gtk_widget_set_sensitive(s_button_end, FALSE);

    gtk_box_pack_start(GTK_BOX(box_bottom), s_label_status, FALSE, FALSE, 0);
    gtk_box_pack_end(GTK_BOX(box_bottom), s_button_end, FALSE, FALSE, 0);

    GtkWidget* box_main = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);

    gtk_container_set_border_width(GTK_CONTAINER(box_main), 8);
    gtk_box_pack_start(GTK_BOX(box_main), scroll, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(box_main), box_bottom, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(s_window), box_main);

    g_signal_connect(s_button_end, "clicked", G_CALLBACK(end_task), NULL);
    g_signal_connect(
        gtk_tree_view_get_selection(GTK_TREE_VIEW(s_tree)),
        "changed",
        G_CALLBACK(on_selection_changed),
        NULL
    );
    g_signal_connect(
        s_tree,
        "button-press-event",
        G_CALLBACK(on_tree_button_press_event),
        NULL
    );

    // The first sample has no CPU use yet, take a second one soon after
    //
    refresh(NULL);
    s_id_first   = g_timeout_add_once(250, refresh_once, NULL);
    s_id_refresh = g_timeout_add(REFRESH_MS, refresh, NULL);

    g_signal_connect(s_window, "destroy", G_CALLBACK(on_window_destroy), NULL);

    gtk_widget_show_all(s_window);
}

int main(
    int   argc,
    char* argv[]
)
{
    GtkApplication* app =
        gtk_application_new(APP_ID, G_APPLICATION_DEFAULT_FLAGS);

    g_set_application_name("Task Manager");

    g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);

    int status = g_application_run(G_APPLICATION(app), argc, argv);

    g_object_unref(app);

    return status;
}
