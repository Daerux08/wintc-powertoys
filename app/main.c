#include <gio/gio.h>
#include <glib.h>
#include <gtk/gtk.h>

#include "../lib/manager.h"

#define APP_ID "io.github.daerux08.wintc-powertoys"

//
// PRIVATE ENUMS
//
enum
{
    COLUMN_ID,
    COLUMN_ICON,
    COLUMN_NAME,
    COLUMN_STATUS,
    N_COLUMNS
};

//
// STATIC DATA
//
static GtkWidget*    s_window             = NULL;
static GtkWidget*    s_tree               = NULL;
static GtkListStore* s_store              = NULL;
static GtkWidget*    s_label_description  = NULL;
static GtkWidget*    s_button_add         = NULL;
static GtkWidget*    s_button_disable     = NULL;
static GtkWidget*    s_button_remove      = NULL;
static GPtrArray*    s_toys               = NULL;
static GFileMonitor* s_monitor            = NULL;
static gboolean      s_refreshing         = FALSE;

//
// PRIVATE FUNCTIONS
//
static WinTCPtToyInfo* get_selected_toy(void)
{
    GtkTreeSelection* selection =
        gtk_tree_view_get_selection(GTK_TREE_VIEW(s_tree));
    GtkTreeIter       iter;
    gchar*            id  = NULL;
    WinTCPtToyInfo*   ret = NULL;

    if (!gtk_tree_selection_get_selected(selection, NULL, &iter))
    {
        return NULL;
    }

    gtk_tree_model_get(GTK_TREE_MODEL(s_store), &iter, COLUMN_ID, &id, -1);

    for (guint i = 0; i < s_toys->len && !ret; i++)
    {
        WinTCPtToyInfo* info = g_ptr_array_index(s_toys, i);

        if (g_strcmp0(info->id, id) == 0)
        {
            ret = info;
        }
    }

    g_free(id);

    return ret;
}

static const gchar* get_status_text(
    WinTCPtToyInfo* info
)
{
    if (info->crashed)
    {
        return "Off (crashed)";
    }
    if (!info->installed)
    {
        return "Not added";
    }

    return info->enabled ? "On" : "Off";
}

static void update_details(void)
{
    WinTCPtToyInfo* info = get_selected_toy();
    const gchar*    text = "Select a toy to see what it does.";

    if (info)
    {
        text = info->crashed ?
            "This toy was turned off because it crashed the taskbar the last "
            "time it started. You can try turning it on again." :
            info->description;
    }

    gtk_label_set_text(GTK_LABEL(s_label_description), text ? text : "");

    gtk_button_set_label(
        GTK_BUTTON(s_button_add),
        info && info->installed ? "_Enable" : "_Add"
    );

    gtk_widget_set_sensitive(s_button_add,     info && !info->enabled);
    gtk_widget_set_sensitive(s_button_disable, info && info->enabled);
    gtk_widget_set_sensitive(s_button_remove,  info && info->installed);
}

static void refresh(void)
{
    WinTCPtToyInfo* selected    = get_selected_toy();
    gchar*          id_selected = selected ? g_strdup(selected->id) : NULL;

    s_refreshing = TRUE;

    g_ptr_array_unref(s_toys);
    s_toys = wintc_pt_manager_list();

    gtk_list_store_clear(s_store);

    for (guint i = 0; i < s_toys->len; i++)
    {
        WinTCPtToyInfo* info = g_ptr_array_index(s_toys, i);
        GtkTreeIter     iter;

        gtk_list_store_insert_with_values(
            s_store,
            &iter,
            -1,
            COLUMN_ID,     info->id,
            COLUMN_ICON,   info->icon ? info->icon : "preferences-other",
            COLUMN_NAME,   info->name,
            COLUMN_STATUS, get_status_text(info),
            -1
        );

        if (i == 0 || g_strcmp0(info->id, id_selected) == 0)
        {
            gtk_tree_selection_select_iter(
                gtk_tree_view_get_selection(GTK_TREE_VIEW(s_tree)),
                &iter
            );
        }
    }

    s_refreshing = FALSE;

    update_details();

    g_free(id_selected);
}

static void finish_action(
    GError* error
)
{
    if (error)
    {
        GtkWidget* dialog =
            gtk_message_dialog_new(
                GTK_WINDOW(s_window),
                GTK_DIALOG_MODAL,
                GTK_MESSAGE_ERROR,
                GTK_BUTTONS_OK,
                "%s",
                error->message
            );

        gtk_window_set_title(GTK_WINDOW(dialog), "PowerToys");
        gtk_dialog_run(GTK_DIALOG(dialog));
        gtk_widget_destroy(dialog);

        g_error_free(error);
    }

    refresh();
}

//
// CALLBACKS
//
static void on_button_add_clicked(void)
{
    WinTCPtToyInfo* info  = get_selected_toy();
    GError*         error = NULL;

    if (info)
    {
        wintc_pt_manager_add(info->id, &error);
        finish_action(error);
    }
}

static void on_button_disable_clicked(void)
{
    WinTCPtToyInfo* info  = get_selected_toy();
    GError*         error = NULL;

    if (info)
    {
        wintc_pt_manager_set_enabled(info->id, FALSE, &error);
        finish_action(error);
    }
}

static void on_button_remove_clicked(void)
{
    WinTCPtToyInfo* info  = get_selected_toy();
    GError*         error = NULL;

    if (!info)
    {
        return;
    }

    // Bundled toys can be added back with a click, others are gone for good
    //
    if (!info->bundled)
    {
        GtkWidget* dialog =
            gtk_message_dialog_new(
                GTK_WINDOW(s_window),
                GTK_DIALOG_MODAL,
                GTK_MESSAGE_WARNING,
                GTK_BUTTONS_YES_NO,
                "%s didn't come with PowerToys, so you can't add it back from "
                "here. Remove it anyway?",
                info->name
            );

        gtk_window_set_title(GTK_WINDOW(dialog), "PowerToys");

        gint response = gtk_dialog_run(GTK_DIALOG(dialog));

        gtk_widget_destroy(dialog);

        if (response != GTK_RESPONSE_YES)
        {
            return;
        }

        // The list may have been refreshed while the question was open
        //
        if (!(info = get_selected_toy()))
        {
            return;
        }
    }

    wintc_pt_manager_remove(info->id, &error);
    finish_action(error);
}

static void on_selection_changed(void)
{
    if (!s_refreshing)
    {
        update_details();
    }
}

static GtkWidget* create_button(
    GtkWidget*  box,
    const char* label,
    GCallback   callback
)
{
    GtkWidget* button = gtk_button_new_with_mnemonic(label);

    gtk_box_pack_start(GTK_BOX(box), button, FALSE, FALSE, 0);
    g_signal_connect(button, "clicked", callback, NULL);

    return button;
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

    s_toys   = wintc_pt_manager_list();
    s_window = gtk_application_window_new(app);

    gtk_window_set_title(GTK_WINDOW(s_window), "PowerToys");
    gtk_window_set_icon_name(GTK_WINDOW(s_window), "applications-other");
    gtk_window_set_default_size(GTK_WINDOW(s_window), 460, 340);
    gtk_window_set_position(GTK_WINDOW(s_window), GTK_WIN_POS_CENTER);

    GtkWidget* box_main    = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget* box_buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget* label_intro =
        gtk_label_new("Add-ons for your desktop. Changes apply straight away.");
    GtkWidget* scroll      = gtk_scrolled_window_new(NULL, NULL);

    gtk_container_set_border_width(GTK_CONTAINER(box_main), 11);
    gtk_label_set_xalign(GTK_LABEL(label_intro), 0.0f);

    // Toy list
    //
    s_store =
        gtk_list_store_new(
            N_COLUMNS,
            G_TYPE_STRING,
            G_TYPE_STRING,
            G_TYPE_STRING,
            G_TYPE_STRING
        );
    s_tree  = gtk_tree_view_new_with_model(GTK_TREE_MODEL(s_store));

    GtkTreeViewColumn* column      = gtk_tree_view_column_new();
    GtkCellRenderer*   render_icon = gtk_cell_renderer_pixbuf_new();
    GtkCellRenderer*   render_name = gtk_cell_renderer_text_new();

    g_object_set(render_name, "ellipsize", PANGO_ELLIPSIZE_END, NULL);
    g_object_set(render_icon, "stock-size", GTK_ICON_SIZE_LARGE_TOOLBAR, NULL);

    gtk_tree_view_column_set_title(column, "Toy");
    gtk_tree_view_column_set_expand(column, TRUE);
    gtk_tree_view_column_pack_start(column, render_icon, FALSE);
    gtk_tree_view_column_pack_start(column, render_name, TRUE);
    gtk_tree_view_column_add_attribute(
        column, render_icon, "icon-name", COLUMN_ICON
    );
    gtk_tree_view_column_add_attribute(
        column, render_name, "text", COLUMN_NAME
    );
    gtk_tree_view_append_column(GTK_TREE_VIEW(s_tree), column);
    gtk_tree_view_append_column(
        GTK_TREE_VIEW(s_tree),
        gtk_tree_view_column_new_with_attributes(
            "Status",
            gtk_cell_renderer_text_new(),
            "text", COLUMN_STATUS,
            NULL
        )
    );

    gtk_scrolled_window_set_shadow_type(
        GTK_SCROLLED_WINDOW(scroll), GTK_SHADOW_IN
    );
    gtk_container_add(GTK_CONTAINER(scroll), s_tree);

    // Description of the selected toy
    //
    s_label_description = gtk_label_new("");

    gtk_label_set_line_wrap(GTK_LABEL(s_label_description), TRUE);
    gtk_label_set_xalign(GTK_LABEL(s_label_description), 0.0f);
    gtk_label_set_yalign(GTK_LABEL(s_label_description), 0.0f);
    gtk_label_set_lines(GTK_LABEL(s_label_description), 3);
    gtk_widget_set_size_request(s_label_description, -1, 48);

    // Buttons
    //
    s_button_add     =
        create_button(box_buttons, "_Add", on_button_add_clicked);
    s_button_disable =
        create_button(box_buttons, "_Disable", on_button_disable_clicked);
    s_button_remove  =
        create_button(box_buttons, "_Remove", on_button_remove_clicked);

    GtkWidget* button_close = gtk_button_new_with_mnemonic("_Close");

    gtk_box_pack_end(GTK_BOX(box_buttons), button_close, FALSE, FALSE, 0);
    g_signal_connect_swapped(
        button_close, "clicked", G_CALLBACK(gtk_window_close), s_window
    );

    // Put it together
    //
    gtk_box_pack_start(GTK_BOX(box_main), label_intro, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box_main), scroll, TRUE, TRUE, 0);
    gtk_box_pack_start(
        GTK_BOX(box_main), s_label_description, FALSE, FALSE, 0
    );
    gtk_box_pack_start(GTK_BOX(box_main), box_buttons, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(s_window), box_main);

    g_signal_connect(
        gtk_tree_view_get_selection(GTK_TREE_VIEW(s_tree)),
        "changed",
        G_CALLBACK(on_selection_changed),
        NULL
    );

    // Show it if the taskbar turns off a toy that crashed it
    //
    s_monitor = wintc_pt_manager_monitor(NULL);

    if (s_monitor)
    {
        g_signal_connect(s_monitor, "changed", G_CALLBACK(refresh), NULL);
    }

    refresh();
    gtk_widget_show_all(s_window);
}

// Activates one of the running taskbar's window actions
//
static gboolean activate_taskband_action(
    const gchar* name
)
{
    GError*          error = NULL;
    GDBusConnection* bus   = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &error);
    GVariant*        ret   = NULL;

    if (bus)
    {
        ret =
            g_dbus_connection_call_sync(
                bus,
                "uk.co.oddmatics.wintc.taskband",
                "/uk/co/oddmatics/wintc/taskband/window/1",
                "org.gtk.Actions",
                "Activate",
                g_variant_new("(sava{sv})", name, NULL, NULL),
                NULL,
                G_DBUS_CALL_FLAGS_NONE,
                -1,
                NULL,
                &error
            );
    }

    g_clear_object(&bus);

    if (ret)
    {
        g_variant_unref(ret);
        return TRUE;
    }

    g_message(
        "powertoys: taskbar action %s isn't available: %s",
        name,
        error->message
    );
    g_clear_error(&error);

    return FALSE;
}

static gboolean run_first_found(
    const gchar** programs
)
{
    for (gint i = 0; programs[i]; i++)
    {
        gchar* path =
            g_path_is_absolute(programs[i]) ?
                g_strdup(programs[i]) :
                g_find_program_in_path(programs[i]);

        if (
            path &&
            g_file_test(path, G_FILE_TEST_IS_EXECUTABLE) &&
            g_spawn_command_line_async(path, NULL)
        )
        {
            g_free(path);
            return TRUE;
        }

        g_free(path);
    }

    return FALSE;
}

// Opens the Search toy's popup in the running taskbar - for the Win+S
// shortcut and the Start menu. If the toy isn't on, fall back to another
// search program.
//
static int open_search(void)
{
    if (activate_taskband_action("toggle-search"))
    {
        return 0;
    }

    const gchar* fallbacks[] = { "catfish", "xfce4-appfinder", NULL };

    return run_first_found(fallbacks) ? 0 : 1;
}

// Opens the same Task Manager as the taskbar's menu - for Ctrl+Shift+Esc.
// The taskbar decides (the toy's when it's on), and if the taskbar isn't
// running, we decide the same way here.
//
static int open_taskmgr(void)
{
    if (activate_taskband_action("taskmgr"))
    {
        return 0;
    }

    GPtrArray* toys    = wintc_pt_manager_list();
    gchar*     toy_exe = NULL;

    for (guint i = 0; i < toys->len; i++)
    {
        WinTCPtToyInfo* info = g_ptr_array_index(toys, i);

        if (
            g_strcmp0(info->id, "taskmgr") == 0 &&
            info->installed && info->enabled && !info->crashed
        )
        {
            toy_exe = g_build_filename(info->dir, "wintc-pt-taskmgr", NULL);
        }
    }

    g_ptr_array_unref(toys);

    const gchar* fallbacks[] = {
        toy_exe ? toy_exe : "taskmgr",
        "taskmgr",
        "xfce4-taskmanager",
        NULL
    };
    gboolean     success   = run_first_found(fallbacks);

    g_free(toy_exe);

    return success ? 0 : 1;
}

int main(
    int   argc,
    char* argv[]
)
{
    if (argc == 2 && g_strcmp0(argv[1], "--search") == 0)
    {
        return open_search();
    }

    if (argc == 2 && g_strcmp0(argv[1], "--taskmgr") == 0)
    {
        return open_taskmgr();
    }

    // With the toy turned off, open PowerToys instead, to turn it on there
    //
    if (argc == 2 && g_strcmp0(argv[1], "--mailalert") == 0)
    {
        if (activate_taskband_action("mailalert"))
        {
            return 0;
        }

        argc = 1;
    }

    GtkApplication* app =
        gtk_application_new(APP_ID, G_APPLICATION_DEFAULT_FLAGS);

    g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);

    int status = g_application_run(G_APPLICATION(app), argc, argv);

    g_clear_object(&s_monitor);
    g_object_unref(app);

    return status;
}
