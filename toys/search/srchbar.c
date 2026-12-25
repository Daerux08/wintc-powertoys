#include <gdk/gdk.h>
#include <gdk/gdkkeysyms.h>
#include <gio/gdesktopappinfo.h>
#include <glib.h>
#include <gtk/gtk.h>
#include <string.h>
#include <wintc/comgtk.h>
#include <wintc/exec.h>
#include <wintc/registry.h>
#include <wintc/shelldpa.h>
#include <wintc/shlang.h>

#include "apps.h"
#include "files.h"
#include "srchbar.h"

//
// PRIVATE CONSTANTS
//
#define MAX_RESULTS_APPS     8
#define MAX_RESULTS_SETTINGS 6
#define MAX_RESULTS_FILES    8

// Files are searched once the search has been going for a few seconds (the
// app results are instant), then again shortly after each change
//
#define FILE_SEARCH_DELAY_MS    3000
#define FILE_SEARCH_DEBOUNCE_MS 300

// Where the Start menu pins are, in the registry (Service Pack 1 only, other
// taskbars have no pins) - PinnedItems, one .desktop path per line
//
#define WINTC_CFG_REGKEY_STARTPAGE \
    "HKCU\\Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartPage"

// Where Quick Launch pins go - must match the taskband's Quick Launch toolbar
// (Start menu pins are in the registry, see WINTC_CFG_REGKEY_STARTPAGE)
//
#define WINTC_COMPONENT_QUICK_ACCESS "quick-launch"

#define ICON_SIZE_BEST_MATCH 32
#define ICON_SIZE_RESULT     24

// Same as the Start menu - stops the popup instantly re-opening when the
// toggle (button or Win+S) is what made it lose focus and close
//
#define TOGGLE_RATE_LIMIT_US 150000

#define KEY_ROW_APP_INFO "srchbar-app-info"
#define KEY_ROW_SECTION  "srchbar-section"
#define KEY_ROW_FILE     "srchbar-file-path"
#define KEY_MENU_ROW     "srchbar-menu-row"

// FIXME: These strings should be translated (see the plan, step 6)
//
#define STR_SECTION_BEST     "Best match"
#define STR_SECTION_APPS     "Apps"
#define STR_SECTION_SETTINGS "Settings"
#define STR_SECTION_FILES    "Files"
#define STR_KIND_APP         "App"
#define STR_KIND_SETTING     "Settings"

//
// STATIC DATA
//
// Results can be dragged out as the app's .desktop file, eg. onto the desktop
// to make a shortcut - copy only, the original must stay where it is
//
static GtkTargetEntry S_DRAG_SOURCES[] = {
    { "text/uri-list", 0, 0 }
};

//
// FORWARD DECLARATIONS
//
static void wintc_toolbar_search_constructed(
    GObject* object
);
static void wintc_toolbar_search_dispose(
    GObject* object
);

static void wintc_toolbar_search_toggle_popup(
    WinTCToolbarSearch* ctl_srch
);
static void wintc_toolbar_search_update_results(
    WinTCToolbarSearch* ctl_srch
);
static void wintc_toolbar_search_add_result(
    WinTCToolbarSearch* ctl_srch,
    GDesktopAppInfo*    app_info,
    const gchar*        section,
    gboolean            is_best_match,
    gboolean            is_setting
);
static void wintc_toolbar_search_move_selection(
    WinTCToolbarSearch* ctl_srch,
    gint                delta
);
static void wintc_toolbar_search_launch_row(
    WinTCToolbarSearch* ctl_srch,
    GtkListBoxRow*      row
);

static void wintc_toolbar_search_add_file_result(
    WinTCToolbarSearch* ctl_srch,
    const gchar*        path
);
static void wintc_toolbar_search_reset_file_search(
    WinTCToolbarSearch* ctl_srch
);
static void wintc_toolbar_search_start_file_search(
    WinTCToolbarSearch* ctl_srch
);
static void wintc_toolbar_search_show_row_menu(
    WinTCToolbarSearch* ctl_srch,
    GtkListBoxRow*      row,
    GdkEvent*           event
);

static gchar* get_row_target_path(
    GtkListBoxRow* row
);
static gchar* get_quick_launch_path_for(
    const gchar* target
);
static gboolean is_pinned_to_quick_launch(
    const gchar* target
);
static WinTCRegistry* get_registry(void);
static GPtrArray* load_start_pins(void);
static void save_start_pins(
    GPtrArray* pins
);
static gint find_start_pin(
    GPtrArray*   pins,
    const gchar* target
);
static gchar* make_unique_path(
    const gchar* dir,
    const gchar* name
);

static gboolean cb_file_search_delay(
    gpointer user_data
);
static void on_file_search_done(
    GObject*      source_object,
    GAsyncResult* result,
    gpointer      user_data
);
static gboolean on_row_button_press_event(
    GtkWidget*      self,
    GdkEventButton* event,
    gpointer        user_data
);
static void on_menu_open_activate(
    GtkMenuItem* self,
    gpointer     user_data
);
static void on_menu_open_location_activate(
    GtkMenuItem* self,
    gpointer     user_data
);
static void on_menu_pin_quick_launch_activate(
    GtkMenuItem* self,
    gpointer     user_data
);
static void on_menu_pin_start_activate(
    GtkMenuItem* self,
    gpointer     user_data
);
static void on_menu_desktop_shortcut_activate(
    GtkMenuItem* self,
    gpointer     user_data
);
static void on_row_menu_deactivate(
    GtkMenuShell* self,
    gpointer      user_data
);
static gboolean cb_idle_destroy_menu(
    gpointer user_data
);
static gboolean cb_check_popup_focus(
    gpointer user_data
);
static void set_popup_focus_out_blocked(
    WinTCToolbarSearch* ctl_srch,
    gboolean            blocked
);

static void cb_list_box_header(
    GtkListBoxRow* row,
    GtkListBoxRow* before,
    gpointer       user_data
);

static void action_toggle_search(
    GSimpleAction* action,
    GVariant*      parameter,
    gpointer       user_data
);

static void on_button_search_clicked(
    GtkButton* self,
    gpointer   user_data
);
static void on_entry_search_activate(
    GtkEntry* self,
    gpointer  user_data
);
static void on_entry_search_changed(
    GtkEditable* self,
    gpointer     user_data
);
static gboolean on_entry_search_key_press_event(
    GtkWidget*   self,
    GdkEventKey* event,
    gpointer     user_data
);
static void on_list_results_row_activated(
    GtkListBox*    self,
    GtkListBoxRow* row,
    gpointer       user_data
);
static void on_popup_hide(
    GtkWidget* self,
    gpointer   user_data
);
static void on_row_drag_begin(
    GtkWidget*      self,
    GdkDragContext* context,
    gpointer        user_data
);
static void on_row_drag_data_get(
    GtkWidget*        self,
    GdkDragContext*   context,
    GtkSelectionData* selection_data,
    guint             info,
    guint             time,
    gpointer          user_data
);
static gboolean cb_idle_hide_popup(
    gpointer user_data
);

//
// GTK OOP CLASS/INSTANCE DEFINITIONS
//
enum
{
    PROP_WINDOW = 1
};

struct _WinTCToolbarSearch
{
    GObject __parent__;

    GtkWidget*     shwnd_widget; // Weak pointer, the host window
    GSimpleAction* action_toggle;

    gint64 time_popup_closed;

    // UI
    //
    GtkWidget* toolbar;
    GtkWidget* button_search;

    GtkWidget* popup;
    GtkWidget* entry_search;
    GtkWidget* label_no_results;
    GtkWidget* list_results;
    GtkWidget* scrolled_results;
    GtkWidget* stack_results;

    // File search
    //
    GCancellable* file_cancel;
    guint         file_timer_id;
    gboolean      file_search_live; // Initial delay is over
};

//
// GTK TYPE DEFINITION & CTORS
//
G_DEFINE_TYPE(
    WinTCToolbarSearch,
    wintc_toolbar_search,
    G_TYPE_OBJECT
)

static void wintc_toolbar_search_set_property(
    GObject*      object,
    guint         prop_id,
    const GValue* value,
    GParamSpec*   pspec
)
{
    WinTCToolbarSearch* ctl_srch = WINTC_TOOLBAR_SEARCH(object);

    switch (prop_id)
    {
        case PROP_WINDOW:
            ctl_srch->shwnd_widget = GTK_WIDGET(g_value_get_object(value));
            break;

        default:
            G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
            break;
    }
}

static void wintc_toolbar_search_class_init(
    WinTCToolbarSearchClass* klass
)
{
    GObjectClass* object_class = G_OBJECT_CLASS(klass);

    object_class->constructed  = wintc_toolbar_search_constructed;
    object_class->dispose      = wintc_toolbar_search_dispose;
    object_class->set_property = wintc_toolbar_search_set_property;

    // The window the popup belongs to, and where the toggle action goes
    //
    g_object_class_install_property(
        object_class,
        PROP_WINDOW,
        g_param_spec_object(
            "window",
            "Window",
            "The taskbar window.",
            GTK_TYPE_WINDOW,
            G_PARAM_WRITABLE | G_PARAM_CONSTRUCT_ONLY
        )
    );

    // Styles are added by the toy while it is on
}

static void wintc_toolbar_search_init(
    WINTC_UNUSED(WinTCToolbarSearch* self)
) {}

//
// CLASS VIRTUAL METHODS
//
static void wintc_toolbar_search_constructed(
    GObject* object
)
{
    (G_OBJECT_CLASS(wintc_toolbar_search_parent_class))
        ->constructed(object);

    WinTCToolbarSearch* ctl_srch = WINTC_TOOLBAR_SEARCH(object);

    // Create the toolbar and popup contents from builder
    //
    GtkBuilder* builder =
        gtk_builder_new_from_resource(
            "/io/github/daerux08/wintc-powertoys/search/srchbar.ui"
        );

    wintc_lc_builder_preprocess_widget_text(builder);

    GtkWidget* popup_box = NULL;

    wintc_builder_get_objects(
        builder,
        "toolbar",          &(ctl_srch->toolbar),
        "button-search",    &(ctl_srch->button_search),
        "popup-box",        &popup_box,
        "entry-search",     &(ctl_srch->entry_search),
        "label-no-results", &(ctl_srch->label_no_results),
        "list-results",     &(ctl_srch->list_results),
        "stack-results",    &(ctl_srch->stack_results),
        NULL
    );

    ctl_srch->scrolled_results =
        gtk_widget_get_ancestor(
            ctl_srch->list_results,
            GTK_TYPE_SCROLLED_WINDOW
        );

    gtk_list_box_set_header_func(
        GTK_LIST_BOX(ctl_srch->list_results),
        cb_list_box_header,
        NULL,
        NULL
    );

    // Transfer the results + search box into a popup
    //
    ctl_srch->popup =
        wintc_dpa_create_popup(
            ctl_srch->button_search,
            TRUE
        );

    wintc_widget_add_style_class(
        ctl_srch->popup,
        "wintc-srchbar-popup-wnd"
    );

    gtk_container_add(
        GTK_CONTAINER(ctl_srch->popup),
        popup_box
    );

    // The toolbar isn't put on the taskbar as a toy, so the popup opens from
    // the taskbar itself - keep hold of it, as the button is still the
    // popup's owner
    //
    g_object_ref_sink(ctl_srch->toolbar);
    g_object_unref(builder);

    // Register the toggle action on the taskbar window, so that it can be
    // opened with Win+S and from the Start menu
    //
    g_object_add_weak_pointer(
        G_OBJECT(ctl_srch->shwnd_widget),
        (gpointer*) &(ctl_srch->shwnd_widget)
    );

    if (G_IS_ACTION_MAP(ctl_srch->shwnd_widget))
    {
        ctl_srch->action_toggle =
            g_simple_action_new(WINTC_SRCHBAR_ACTION_TOGGLE, NULL);

        g_signal_connect(
            ctl_srch->action_toggle,
            "activate",
            G_CALLBACK(action_toggle_search),
            ctl_srch
        );

        g_action_map_add_action(
            G_ACTION_MAP(ctl_srch->shwnd_widget),
            G_ACTION(ctl_srch->action_toggle)
        );
    }

    // Connect signals
    //
    g_signal_connect(
        ctl_srch->button_search,
        "clicked",
        G_CALLBACK(on_button_search_clicked),
        ctl_srch
    );
    g_signal_connect(
        ctl_srch->entry_search,
        "activate",
        G_CALLBACK(on_entry_search_activate),
        ctl_srch
    );
    g_signal_connect(
        ctl_srch->entry_search,
        "changed",
        G_CALLBACK(on_entry_search_changed),
        ctl_srch
    );
    g_signal_connect(
        ctl_srch->entry_search,
        "key-press-event",
        G_CALLBACK(on_entry_search_key_press_event),
        ctl_srch
    );
    g_signal_connect(
        ctl_srch->list_results,
        "row-activated",
        G_CALLBACK(on_list_results_row_activated),
        ctl_srch
    );
    g_signal_connect(
        ctl_srch->popup,
        "hide",
        G_CALLBACK(on_popup_hide),
        ctl_srch
    );
}

static void wintc_toolbar_search_dispose(
    GObject* object
)
{
    WinTCToolbarSearch* ctl_srch = WINTC_TOOLBAR_SEARCH(object);

    wintc_toolbar_search_reset_file_search(ctl_srch);

    if (ctl_srch->action_toggle)
    {
        g_signal_handlers_disconnect_by_data(
            ctl_srch->action_toggle,
            ctl_srch
        );

        if (ctl_srch->shwnd_widget)
        {
            g_action_map_remove_action(
                G_ACTION_MAP(ctl_srch->shwnd_widget),
                WINTC_SRCHBAR_ACTION_TOGGLE
            );
        }

        g_clear_object(&(ctl_srch->action_toggle));
    }

    if (ctl_srch->shwnd_widget)
    {
        g_object_remove_weak_pointer(
            G_OBJECT(ctl_srch->shwnd_widget),
            (gpointer*) &(ctl_srch->shwnd_widget)
        );

        ctl_srch->shwnd_widget = NULL;
    }

    if (ctl_srch->popup)
    {
        g_signal_handlers_disconnect_by_data(ctl_srch->popup, ctl_srch);
        gtk_widget_destroy(g_steal_pointer(&(ctl_srch->popup)));
    }

    if (ctl_srch->toolbar)
    {
        gtk_widget_destroy(ctl_srch->toolbar);
        g_clear_object(&(ctl_srch->toolbar));
    }

    (G_OBJECT_CLASS(wintc_toolbar_search_parent_class))->dispose(object);
}

//
// PRIVATE FUNCTIONS
//
static void wintc_toolbar_search_toggle_popup(
    WinTCToolbarSearch* ctl_srch
)
{
    if (gtk_widget_get_visible(ctl_srch->popup))
    {
        gtk_widget_hide(ctl_srch->popup);
        return;
    }

    if (
        g_get_monotonic_time() - ctl_srch->time_popup_closed <
            TOGGLE_RATE_LIMIT_US
    )
    {
        return;
    }

    // Start from a clean slate each time, like Windows does
    //
    gtk_entry_set_text(GTK_ENTRY(ctl_srch->entry_search), "");
    wintc_toolbar_search_update_results(ctl_srch);

    // Anchor to the toolbar button if it's on the taskband, otherwise anchor
    // to the taskband itself (Win+S still works with the toolbar turned off)
    //
    GtkWidget* owner = ctl_srch->button_search;

    if (!gtk_widget_get_mapped(owner) && ctl_srch->shwnd_widget)
    {
        owner = ctl_srch->shwnd_widget;
    }

    if (!gtk_widget_get_mapped(owner))
    {
        g_warning("%s", "srchbar: nowhere to show the search popup");
        return;
    }

    wintc_dpa_show_popup(ctl_srch->popup, owner);

    gtk_widget_grab_focus(ctl_srch->entry_search);
}

static void wintc_toolbar_search_update_results(
    WinTCToolbarSearch* ctl_srch
)
{
    wintc_container_clear(GTK_CONTAINER(ctl_srch->list_results), TRUE);

    gchar* query =
        g_strstrip(
            g_strdup(
                gtk_entry_get_text(GTK_ENTRY(ctl_srch->entry_search))
            )
        );

    if (!(*query))
    {
        wintc_toolbar_search_reset_file_search(ctl_srch);

        gtk_stack_set_visible_child_name(
            GTK_STACK(ctl_srch->stack_results),
            "hint"
        );

        g_free(query);
        return;
    }

    // Files: wait for the initial delay, after that search again (shortly)
    // after every change - stale results from an older query are dropped
    //
    if (ctl_srch->file_cancel)
    {
        g_cancellable_cancel(ctl_srch->file_cancel);
        g_clear_object(&(ctl_srch->file_cancel));
    }

    if (ctl_srch->file_search_live)
    {
        if (ctl_srch->file_timer_id)
        {
            g_source_remove(ctl_srch->file_timer_id);
        }

        ctl_srch->file_timer_id =
            g_timeout_add(
                FILE_SEARCH_DEBOUNCE_MS,
                cb_file_search_delay,
                ctl_srch
            );
    }
    else if (!(ctl_srch->file_timer_id))
    {
        ctl_srch->file_timer_id =
            g_timeout_add(
                FILE_SEARCH_DELAY_MS,
                cb_file_search_delay,
                ctl_srch
            );
    }

    WinTCSrchAppResults results;

    wintc_srch_search_apps(
        query,
        MAX_RESULTS_APPS,
        MAX_RESULTS_SETTINGS,
        &results
    );

    if (!results.best_match)
    {
        gchar* msg =
            g_strdup_printf("Searching for files matching \"%s\"...", query);

        gtk_label_set_text(GTK_LABEL(ctl_srch->label_no_results), msg);

        gtk_stack_set_visible_child_name(
            GTK_STACK(ctl_srch->stack_results),
            "none"
        );

        g_free(msg);
        g_free(query);
        return;
    }

    // Best match first, then the groups - like Windows 11
    //
    wintc_toolbar_search_add_result(
        ctl_srch,
        results.best_match,
        STR_SECTION_BEST,
        TRUE,
        results.best_is_setting
    );

    for (GList* iter = results.apps; iter; iter = iter->next)
    {
        wintc_toolbar_search_add_result(
            ctl_srch,
            iter->data,
            STR_SECTION_APPS,
            FALSE,
            FALSE
        );
    }

    for (GList* iter = results.settings; iter; iter = iter->next)
    {
        wintc_toolbar_search_add_result(
            ctl_srch,
            iter->data,
            STR_SECTION_SETTINGS,
            FALSE,
            TRUE
        );
    }

    wintc_srch_app_results_clear(&results);
    g_free(query);

    // Select the best match so Enter launches it, and scroll back to the top
    //
    gtk_list_box_select_row(
        GTK_LIST_BOX(ctl_srch->list_results),
        gtk_list_box_get_row_at_index(
            GTK_LIST_BOX(ctl_srch->list_results),
            0
        )
    );

    gtk_adjustment_set_value(
        gtk_scrolled_window_get_vadjustment(
            GTK_SCROLLED_WINDOW(ctl_srch->scrolled_results)
        ),
        0
    );

    gtk_stack_set_visible_child_name(
        GTK_STACK(ctl_srch->stack_results),
        "results"
    );
}

static void wintc_toolbar_search_add_result(
    WinTCToolbarSearch* ctl_srch,
    GDesktopAppInfo*    app_info,
    const gchar*        section,
    gboolean            is_best_match,
    gboolean            is_setting
)
{
    GtkWidget* row = gtk_list_box_row_new();
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);

    // Icon
    //
    GIcon*     icon  = g_app_info_get_icon(G_APP_INFO(app_info));
    GtkWidget* image;

    if (icon)
    {
        image = gtk_image_new_from_gicon(icon, GTK_ICON_SIZE_BUTTON);
    }
    else
    {
        image =
            gtk_image_new_from_icon_name(
                "application-x-executable",
                GTK_ICON_SIZE_BUTTON
            );
    }

    gtk_image_set_pixel_size(
        GTK_IMAGE(image),
        is_best_match ? ICON_SIZE_BEST_MATCH : ICON_SIZE_RESULT
    );

    gtk_box_pack_start(GTK_BOX(box), image, FALSE, FALSE, 0);

    // Name, plus what kind of result it is for the best match
    //
    GtkWidget* label_name =
        gtk_label_new(
            g_app_info_get_display_name(G_APP_INFO(app_info))
        );

    gtk_label_set_ellipsize(GTK_LABEL(label_name), PANGO_ELLIPSIZE_END);
    gtk_label_set_xalign(GTK_LABEL(label_name), 0.0f);

    if (is_best_match)
    {
        GtkWidget* box_text  = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
        GtkWidget* label_kind =
            gtk_label_new(is_setting ? STR_KIND_SETTING : STR_KIND_APP);

        gtk_label_set_xalign(GTK_LABEL(label_kind), 0.0f);

        wintc_widget_add_style_class(label_name, "wintc-srchbar-best-name");
        wintc_widget_add_style_class(label_kind, "wintc-srchbar-kind");

        gtk_widget_set_valign(box_text, GTK_ALIGN_CENTER);

        gtk_box_pack_start(GTK_BOX(box_text), label_name, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(box_text), label_kind, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(box),      box_text,   TRUE,  TRUE,  0);
    }
    else
    {
        gtk_box_pack_start(GTK_BOX(box), label_name, TRUE, TRUE, 0);
    }

    gtk_widget_set_tooltip_text(
        row,
        g_app_info_get_description(G_APP_INFO(app_info))
    );

    // Attach the data we need when the row is activated / grouped
    //
    g_object_set_data_full(
        G_OBJECT(row),
        KEY_ROW_APP_INFO,
        g_object_ref(app_info),
        g_object_unref
    );
    g_object_set_data(
        G_OBJECT(row),
        KEY_ROW_SECTION,
        (gpointer) section
    );

    // Allow dragging the result out, eg. onto the desktop to make a shortcut
    //
    // The row has no input window of its own, so presses go to the list box
    // and never reach it - put the contents in an event box and drag that
    //
    GtkWidget* event_box = gtk_event_box_new();

    gtk_event_box_set_visible_window(GTK_EVENT_BOX(event_box), FALSE);
    gtk_container_add(GTK_CONTAINER(event_box), box);

    if (g_desktop_app_info_get_filename(app_info))
    {
        gtk_drag_source_set(
            event_box,
            GDK_BUTTON1_MASK,
            S_DRAG_SOURCES,
            G_N_ELEMENTS(S_DRAG_SOURCES),
            GDK_ACTION_COPY
        );

        if (icon)
        {
            gtk_drag_source_set_icon_gicon(event_box, icon);
        }
        else
        {
            gtk_drag_source_set_icon_name(
                event_box,
                "application-x-executable"
            );
        }

        g_signal_connect(
            event_box,
            "drag-begin",
            G_CALLBACK(on_row_drag_begin),
            ctl_srch
        );
        g_signal_connect(
            event_box,
            "drag-data-get",
            G_CALLBACK(on_row_drag_data_get),
            row
        );
    }

    g_signal_connect(
        event_box,
        "button-press-event",
        G_CALLBACK(on_row_button_press_event),
        ctl_srch
    );

    gtk_container_add(GTK_CONTAINER(row), event_box);
    gtk_widget_show_all(row);

    gtk_container_add(GTK_CONTAINER(ctl_srch->list_results), row);
}

static void wintc_toolbar_search_add_file_result(
    WinTCToolbarSearch* ctl_srch,
    const gchar*        path
)
{
    GtkWidget* row = gtk_list_box_row_new();
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);

    // Icon from the file type
    //
    GIcon* icon = NULL;

    if (g_file_test(path, G_FILE_TEST_IS_DIR))
    {
        icon = g_themed_icon_new("folder");
    }
    else
    {
        gchar* content_type = g_content_type_guess(path, NULL, 0, NULL);

        icon = g_content_type_get_icon(content_type);

        g_free(content_type);
    }

    GtkWidget* image = gtk_image_new_from_gicon(icon, GTK_ICON_SIZE_BUTTON);

    gtk_image_set_pixel_size(GTK_IMAGE(image), ICON_SIZE_RESULT);
    gtk_box_pack_start(GTK_BOX(box), image, FALSE, FALSE, 0);

    g_object_unref(icon);

    // Name, then the folder it's in (shortened to ~ for the home folder)
    //
    gchar* basename = g_path_get_basename(path);
    gchar* name     = g_filename_display_name(basename);
    gchar* dirname  = g_path_get_dirname(path);
    gchar* where    = g_filename_display_name(dirname);

    // File names can have line breaks in them, but a row has one line for it
    //
    g_strdelimit(name,  "\r\n\t", ' ');
    g_strdelimit(where, "\r\n\t", ' ');

    if (g_str_has_prefix(where, g_get_home_dir()))
    {
        gchar* shortened =
            g_strconcat("~", where + strlen(g_get_home_dir()), NULL);

        g_free(where);
        where = shortened;
    }

    GtkWidget* box_text    = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget* label_name  = gtk_label_new(name);
    GtkWidget* label_where = gtk_label_new(where);

    // The end of a file name matters too (v12-final.pdf)
    //
    gtk_label_set_ellipsize(GTK_LABEL(label_name),  PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_ellipsize(GTK_LABEL(label_where), PANGO_ELLIPSIZE_START);
    gtk_label_set_xalign(GTK_LABEL(label_name),  0.0f);
    gtk_label_set_xalign(GTK_LABEL(label_where), 0.0f);

    wintc_widget_add_style_class(label_where, "wintc-srchbar-kind");

    gtk_box_pack_start(GTK_BOX(box_text), label_name,  FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box_text), label_where, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box),      box_text,    TRUE,  TRUE,  0);

    gtk_widget_set_tooltip_text(row, path);

    g_free(basename);
    g_free(name);
    g_free(dirname);
    g_free(where);

    g_object_set_data_full(
        G_OBJECT(row),
        KEY_ROW_FILE,
        g_strdup(path),
        g_free
    );
    g_object_set_data(
        G_OBJECT(row),
        KEY_ROW_SECTION,
        (gpointer) STR_SECTION_FILES
    );

    // Right-click menu (no dragging for files, a drop on the desktop would
    // copy the file itself rather than make a shortcut)
    //
    GtkWidget* event_box = gtk_event_box_new();

    gtk_event_box_set_visible_window(GTK_EVENT_BOX(event_box), FALSE);
    gtk_container_add(GTK_CONTAINER(event_box), box);

    g_signal_connect(
        event_box,
        "button-press-event",
        G_CALLBACK(on_row_button_press_event),
        ctl_srch
    );

    gtk_container_add(GTK_CONTAINER(row), event_box);
    gtk_widget_show_all(row);

    gtk_container_add(GTK_CONTAINER(ctl_srch->list_results), row);
}

static void wintc_toolbar_search_reset_file_search(
    WinTCToolbarSearch* ctl_srch
)
{
    if (ctl_srch->file_timer_id)
    {
        g_source_remove(ctl_srch->file_timer_id);
        ctl_srch->file_timer_id = 0;
    }

    if (ctl_srch->file_cancel)
    {
        g_cancellable_cancel(ctl_srch->file_cancel);
        g_clear_object(&(ctl_srch->file_cancel));
    }

    ctl_srch->file_search_live = FALSE;
}

static void wintc_toolbar_search_start_file_search(
    WinTCToolbarSearch* ctl_srch
)
{
    if (ctl_srch->file_cancel)
    {
        g_cancellable_cancel(ctl_srch->file_cancel);
        g_clear_object(&(ctl_srch->file_cancel));
    }

    gchar* query =
        g_strstrip(
            g_strdup(
                gtk_entry_get_text(GTK_ENTRY(ctl_srch->entry_search))
            )
        );

    if (*query)
    {
        ctl_srch->file_cancel = g_cancellable_new();

        wintc_srch_search_files_async(
            query,
            MAX_RESULTS_FILES,
            ctl_srch->file_cancel,
            on_file_search_done,
            g_object_ref(ctl_srch)
        );
    }

    g_free(query);
}

static void wintc_toolbar_search_show_row_menu(
    WinTCToolbarSearch* ctl_srch,
    GtkListBoxRow*      row,
    GdkEvent*           event
)
{
    gchar* target = get_row_target_path(row);

    if (!target)
    {
        return;
    }

    gboolean   is_app   =
        g_object_get_data(G_OBJECT(row), KEY_ROW_APP_INFO) != NULL;
    gboolean   in_ql    = is_pinned_to_quick_launch(target);
    GPtrArray* pins     = load_start_pins();
    gboolean   in_start = find_start_pin(pins, target) >= 0;

    g_ptr_array_unref(pins);
    g_free(target);

    GtkWidget* menu = gtk_menu_new();

    struct
    {
        const gchar* label;
        GCallback    callback;
        gboolean     sensitive;
    } items[] = {
        {
            "Open",
            G_CALLBACK(on_menu_open_activate),
            TRUE
        },
        {
            "Open file location",
            G_CALLBACK(on_menu_open_location_activate),
            TRUE
        },
        { NULL, NULL, TRUE },
        {
            in_ql ? "Unpin from Quick Launch" : "Pin to Quick Launch",
            G_CALLBACK(on_menu_pin_quick_launch_activate),
            TRUE
        },
        {
            in_start ? "Unpin from Start menu" : "Pin to Start menu",
            G_CALLBACK(on_menu_pin_start_activate),
            is_app // The Start menu only lists programs
        },
        { NULL, NULL, TRUE },
        {
            "Create desktop shortcut",
            G_CALLBACK(on_menu_desktop_shortcut_activate),
            TRUE
        }
    };

    for (gsize i = 0; i < G_N_ELEMENTS(items); i++)
    {
        GtkWidget* item;

        if (!items[i].label)
        {
            item = gtk_separator_menu_item_new();
        }
        else
        {
            item = gtk_menu_item_new_with_label(items[i].label);

            gtk_widget_set_sensitive(item, items[i].sensitive);

            g_object_set_data_full(
                G_OBJECT(item),
                KEY_MENU_ROW,
                g_object_ref(row),
                g_object_unref
            );

            g_signal_connect(
                item,
                "activate",
                items[i].callback,
                ctl_srch
            );
        }

        gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
    }

    gtk_widget_show_all(menu);

    gtk_menu_attach_to_widget(GTK_MENU(menu), GTK_WIDGET(row), NULL);

    g_signal_connect(
        menu,
        "deactivate",
        G_CALLBACK(on_row_menu_deactivate),
        ctl_srch
    );

    // The popup closes when it loses focus, which the menu taking the
    // keyboard counts as - hold that off while the menu is open
    //
    set_popup_focus_out_blocked(ctl_srch, TRUE);

    gtk_menu_popup_at_pointer(GTK_MENU(menu), event);
}

static void set_popup_focus_out_blocked(
    WinTCToolbarSearch* ctl_srch,
    gboolean            blocked
)
{
    // The display layer's handler is the only one connected to the popup's
    // focus-out-event
    //
    guint signal_id = g_signal_lookup("focus-out-event", GTK_TYPE_WIDGET);

    if (blocked)
    {
        g_signal_handlers_block_matched(
            ctl_srch->popup,
            G_SIGNAL_MATCH_ID,
            signal_id,
            0,
            NULL,
            NULL,
            NULL
        );
    }
    else
    {
        g_signal_handlers_unblock_matched(
            ctl_srch->popup,
            G_SIGNAL_MATCH_ID,
            signal_id,
            0,
            NULL,
            NULL,
            NULL
        );
    }
}

//
// PIN / SHORTCUT HELPERS
//
static gchar* get_row_target_path(
    GtkListBoxRow* row
)
{
    // Apps are their .desktop file, files are themselves
    //
    GDesktopAppInfo* app_info =
        g_object_get_data(G_OBJECT(row), KEY_ROW_APP_INFO);

    if (app_info)
    {
        return g_strdup(g_desktop_app_info_get_filename(app_info));
    }

    return g_strdup(g_object_get_data(G_OBJECT(row), KEY_ROW_FILE));
}

static gchar* get_quick_launch_path_for(
    const gchar* target
)
{
    gchar* name = g_path_get_basename(target);
    gchar* ret  = wintc_profile_get_path(WINTC_COMPONENT_QUICK_ACCESS, name);

    g_free(name);

    return ret;
}

static gboolean is_pinned_to_quick_launch(
    const gchar* target
)
{
    // Launchers are copied in under the same name, anything else is a link
    // to the original under the same name
    //
    gchar*   ql_path = get_quick_launch_path_for(target);
    gboolean ret     = FALSE;

    if (g_file_test(ql_path, G_FILE_TEST_IS_SYMLINK))
    {
        gchar* link = g_file_read_link(ql_path, NULL);

        ret = g_strcmp0(link, target) == 0;

        g_free(link);
    }
    else if (g_str_has_suffix(target, ".desktop"))
    {
        ret = g_file_test(ql_path, G_FILE_TEST_IS_REGULAR);
    }

    g_free(ql_path);

    return ret;
}

static WinTCRegistry* get_registry(void)
{
    static WinTCRegistry* s_registry = NULL;

    if (!s_registry)
    {
        s_registry = wintc_registry_new();
    }

    return s_registry;
}

static GPtrArray* load_start_pins(void)
{
    // Same value the Start menu reads: PinnedItems, one .desktop path per
    // line (the registry has no list type)
    //
    GError*    error     = NULL;
    GPtrArray* ret       = g_ptr_array_new_with_free_func(g_free);
    gchar*     sz_pinned = NULL;

    if (
        !wintc_registry_create_key(
            get_registry(),
            WINTC_CFG_REGKEY_STARTPAGE,
            &error
        ) ||
        !wintc_registry_get_key_value(
            get_registry(),
            WINTC_CFG_REGKEY_STARTPAGE,
            "PinnedItems",
            WINTC_REG_SZ,
            &sz_pinned,
            &error
        )
    )
    {
        wintc_log_error_and_clear(&error);
        return ret;
    }

    if (sz_pinned)
    {
        gchar** paths = g_strsplit(sz_pinned, "\n", -1);

        for (gchar** path = paths; *path; path++)
        {
            if (**path)
            {
                g_ptr_array_add(ret, g_strdup(*path));
            }
        }

        g_strfreev(paths);
        g_free(sz_pinned);
    }

    return ret;
}

static void save_start_pins(
    GPtrArray* pins
)
{
    GError*  error  = NULL;
    GString* pinned = g_string_new(NULL);

    for (guint i = 0; i < pins->len; i++)
    {
        const gchar* path = g_ptr_array_index(pins, i);

        if (strchr(path, '\n')) // Can't be stored one per line
        {
            continue;
        }

        if (pinned->len)
        {
            g_string_append_c(pinned, '\n');
        }

        g_string_append(pinned, path);
    }

    // The registry takes the address of the string for SZ values
    //
    const gchar* sz_pinned = pinned->str;

    if (
        !wintc_registry_set_key_value(
            get_registry(),
            WINTC_CFG_REGKEY_STARTPAGE,
            "PinnedItems",
            WINTC_REG_SZ,
            &sz_pinned,
            FALSE,
            &error
        )
    )
    {
        wintc_display_error_and_clear(&error, NULL);
    }

    g_string_free(pinned, TRUE);
}

static gint find_start_pin(
    GPtrArray*   pins,
    const gchar* target
)
{
    for (guint i = 0; i < pins->len; i++)
    {
        if (g_strcmp0(g_ptr_array_index(pins, i), target) == 0)
        {
            return (gint) i;
        }
    }

    return -1;
}

static gchar* make_unique_path(
    const gchar* dir,
    const gchar* name
)
{
    // name, then "name (2)", "name (3)"... keeping a .desktop extension last
    //
    gboolean is_desktop = g_str_has_suffix(name, ".desktop");
    gchar*   base       =
        is_desktop ?
            g_strndup(name, strlen(name) - strlen(".desktop")) :
            g_strdup(name);
    gchar*   ret        = NULL;

    for (gint i = 1; i < 1000; i++)
    {
        gchar* try_name =
            i == 1 ?
                g_strdup(name) :
                g_strdup_printf(
                    is_desktop ? "%s (%d).desktop" : "%s (%d)",
                    base,
                    i
                );

        g_free(ret);
        ret = g_build_filename(dir, try_name, NULL);

        g_free(try_name);

        if (!g_file_test(ret, G_FILE_TEST_EXISTS | G_FILE_TEST_IS_SYMLINK))
        {
            break;
        }
    }

    g_free(base);

    return ret;
}

static void wintc_toolbar_search_move_selection(
    WinTCToolbarSearch* ctl_srch,
    gint                delta
)
{
    GtkListBox*    list_box = GTK_LIST_BOX(ctl_srch->list_results);
    GtkListBoxRow* selected = gtk_list_box_get_selected_row(list_box);

    gint idx = selected ? gtk_list_box_row_get_index(selected) : -1;

    GtkListBoxRow* target =
        gtk_list_box_get_row_at_index(list_box, MAX(0, idx + delta));

    if (!target)
    {
        return;
    }

    gtk_list_box_select_row(list_box, target);

    // Keep the selection in view without moving focus out of the search box
    //
    GtkAllocation alloc;

    gtk_widget_get_allocation(GTK_WIDGET(target), &alloc);

    gtk_adjustment_clamp_page(
        gtk_scrolled_window_get_vadjustment(
            GTK_SCROLLED_WINDOW(ctl_srch->scrolled_results)
        ),
        alloc.y,
        alloc.y + alloc.height
    );
}

static void wintc_toolbar_search_launch_row(
    WinTCToolbarSearch* ctl_srch,
    GtkListBoxRow*      row
)
{
    GDesktopAppInfo* app_info =
        g_object_get_data(G_OBJECT(row), KEY_ROW_APP_INFO);

    if (!app_info)
    {
        // A file or folder - open it with whatever handles it
        //
        const gchar* path = g_object_get_data(G_OBJECT(row), KEY_ROW_FILE);

        if (path)
        {
            gchar*  copy  = g_strdup(path);
            GError* error = NULL;

            gtk_widget_hide(ctl_srch->popup);

            if (!wintc_launch_command(copy, &error))
            {
                wintc_nice_error_and_clear(&error, NULL);
            }

            g_free(copy);
        }

        return;
    }

    g_object_ref(app_info);

    gtk_widget_hide(ctl_srch->popup);

    GError*              error = NULL;
    GdkAppLaunchContext* ctx   =
        gdk_display_get_app_launch_context(
            gtk_widget_get_display(ctl_srch->popup)
        );

    gdk_app_launch_context_set_timestamp(
        ctx,
        gtk_get_current_event_time()
    );

    if (
        !g_app_info_launch(
            G_APP_INFO(app_info),
            NULL,
            G_APP_LAUNCH_CONTEXT(ctx),
            &error
        )
    )
    {
        wintc_nice_error_and_clear(&error, NULL);
    }

    g_object_unref(ctx);
    g_object_unref(app_info);
}

//
// CALLBACKS
//
static void cb_list_box_header(
    GtkListBoxRow* row,
    GtkListBoxRow* before,
    WINTC_UNUSED(gpointer user_data)
)
{
    const gchar* section =
        g_object_get_data(G_OBJECT(row), KEY_ROW_SECTION);
    const gchar* section_before =
        before ? g_object_get_data(G_OBJECT(before), KEY_ROW_SECTION) : NULL;

    if (g_strcmp0(section, section_before) == 0)
    {
        if (gtk_list_box_row_get_header(row))
        {
            gtk_list_box_row_set_header(row, NULL);
        }

        return;
    }

    if (gtk_list_box_row_get_header(row))
    {
        return;
    }

    GtkWidget* label = gtk_label_new(section);

    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    wintc_widget_add_style_class(label, "wintc-srchbar-section");

    gtk_widget_show(label);
    gtk_list_box_row_set_header(row, label);
}

static void action_toggle_search(
    WINTC_UNUSED(GSimpleAction* action),
    WINTC_UNUSED(GVariant* parameter),
    gpointer user_data
)
{
    wintc_toolbar_search_toggle_popup(WINTC_TOOLBAR_SEARCH(user_data));
}

static void on_button_search_clicked(
    WINTC_UNUSED(GtkButton* self),
    gpointer user_data
)
{
    wintc_toolbar_search_toggle_popup(WINTC_TOOLBAR_SEARCH(user_data));
}

static void on_entry_search_activate(
    WINTC_UNUSED(GtkEntry* self),
    gpointer user_data
)
{
    WinTCToolbarSearch* ctl_srch = WINTC_TOOLBAR_SEARCH(user_data);

    GtkListBoxRow* row =
        gtk_list_box_get_selected_row(GTK_LIST_BOX(ctl_srch->list_results));

    if (!row)
    {
        row =
            gtk_list_box_get_row_at_index(
                GTK_LIST_BOX(ctl_srch->list_results),
                0
            );
    }

    if (row)
    {
        wintc_toolbar_search_launch_row(ctl_srch, row);
    }
}

static void on_entry_search_changed(
    WINTC_UNUSED(GtkEditable* self),
    gpointer user_data
)
{
    wintc_toolbar_search_update_results(WINTC_TOOLBAR_SEARCH(user_data));
}

static gboolean on_entry_search_key_press_event(
    WINTC_UNUSED(GtkWidget* self),
    GdkEventKey* event,
    gpointer     user_data
)
{
    WinTCToolbarSearch* ctl_srch = WINTC_TOOLBAR_SEARCH(user_data);

    switch (event->keyval)
    {
        case GDK_KEY_Escape:
            gtk_widget_hide(ctl_srch->popup);
            return TRUE;

        case GDK_KEY_Down:
        case GDK_KEY_KP_Down:
            wintc_toolbar_search_move_selection(ctl_srch, 1);
            return TRUE;

        case GDK_KEY_Up:
        case GDK_KEY_KP_Up:
            wintc_toolbar_search_move_selection(ctl_srch, -1);
            return TRUE;

        default:
            return FALSE;
    }
}

static void on_list_results_row_activated(
    WINTC_UNUSED(GtkListBox* self),
    GtkListBoxRow* row,
    gpointer       user_data
)
{
    wintc_toolbar_search_launch_row(WINTC_TOOLBAR_SEARCH(user_data), row);
}

static void on_row_drag_begin(
    WINTC_UNUSED(GtkWidget*      self),
    WINTC_UNUSED(GdkDragContext* context),
    gpointer user_data
)
{
    // Get out of the way so the result can be dropped on whatever is
    // underneath, like the Start menu does - hide once the drag is under way
    // rather than from inside the handler
    //
    g_idle_add_full(
        G_PRIORITY_DEFAULT_IDLE,
        cb_idle_hide_popup,
        g_object_ref(user_data),
        g_object_unref
    );
}

static void on_row_drag_data_get(
    WINTC_UNUSED(GtkWidget* self),
    WINTC_UNUSED(GdkDragContext* context),
    GtkSelectionData* selection_data,
    WINTC_UNUSED(guint info),
    WINTC_UNUSED(guint time),
    gpointer          user_data
)
{
    // user_data is the result row, which holds the app info
    //
    GDesktopAppInfo* app_info =
        g_object_get_data(G_OBJECT(user_data), KEY_ROW_APP_INFO);

    if (!app_info)
    {
        return;
    }

    const gchar* filename = g_desktop_app_info_get_filename(app_info);
    gchar*       uri      =
        filename ? g_filename_to_uri(filename, NULL, NULL) : NULL;

    if (uri)
    {
        gchar* uris[] = { uri, NULL };

        gtk_selection_data_set_uris(selection_data, uris);
    }

    g_free(uri);
}

static gboolean cb_idle_hide_popup(
    gpointer user_data
)
{
    gtk_widget_hide(WINTC_TOOLBAR_SEARCH(user_data)->popup);

    return G_SOURCE_REMOVE;
}

static void on_popup_hide(
    WINTC_UNUSED(GtkWidget* self),
    gpointer user_data
)
{
    WINTC_TOOLBAR_SEARCH(user_data)->time_popup_closed =
        g_get_monotonic_time();

    wintc_toolbar_search_reset_file_search(WINTC_TOOLBAR_SEARCH(user_data));
}

static gboolean cb_file_search_delay(
    gpointer user_data
)
{
    WinTCToolbarSearch* ctl_srch = WINTC_TOOLBAR_SEARCH(user_data);

    ctl_srch->file_timer_id    = 0;
    ctl_srch->file_search_live = TRUE;

    wintc_toolbar_search_start_file_search(ctl_srch);

    return G_SOURCE_REMOVE;
}

static void on_file_search_done(
    WINTC_UNUSED(GObject* source_object),
    GAsyncResult* result,
    gpointer      user_data
)
{
    WinTCToolbarSearch* ctl_srch = WINTC_TOOLBAR_SEARCH(user_data);
    GError*             error    = NULL;
    GPtrArray*          paths    =
        wintc_srch_search_files_finish(result, &error);

    // Ignore anything but the latest search (the query has moved on, or the
    // popup was closed)
    //
    if (
        !paths ||
        !(ctl_srch->popup) ||
        !(ctl_srch->file_cancel) ||
        g_task_get_cancellable(G_TASK(result)) != ctl_srch->file_cancel
    )
    {
        g_clear_error(&error);

        if (paths)
        {
            g_ptr_array_unref(paths);
        }

        g_object_unref(ctl_srch);
        return;
    }

    g_clear_object(&(ctl_srch->file_cancel));

    for (guint i = 0; i < paths->len; i++)
    {
        wintc_toolbar_search_add_file_result(
            ctl_srch,
            g_ptr_array_index(paths, i)
        );
    }

    const gchar* showing =
        gtk_stack_get_visible_child_name(GTK_STACK(ctl_srch->stack_results));

    if (g_strcmp0(showing, "none") == 0)
    {
        if (paths->len)
        {
            // Only files matched - show them, ready for Enter
            //
            gtk_list_box_select_row(
                GTK_LIST_BOX(ctl_srch->list_results),
                gtk_list_box_get_row_at_index(
                    GTK_LIST_BOX(ctl_srch->list_results),
                    0
                )
            );

            gtk_stack_set_visible_child_name(
                GTK_STACK(ctl_srch->stack_results),
                "results"
            );
        }
        else
        {
            gchar* query =
                g_strstrip(
                    g_strdup(
                        gtk_entry_get_text(GTK_ENTRY(ctl_srch->entry_search))
                    )
                );
            gchar* msg = g_strdup_printf("No results for \"%s\"", query);

            gtk_label_set_text(GTK_LABEL(ctl_srch->label_no_results), msg);

            g_free(msg);
            g_free(query);
        }
    }

    g_ptr_array_unref(paths);
    g_object_unref(ctl_srch);
}

static gboolean on_row_button_press_event(
    GtkWidget*      self,
    GdkEventButton* event,
    gpointer        user_data
)
{
    if (
        event->type   != GDK_BUTTON_PRESS ||
        event->button != GDK_BUTTON_SECONDARY
    )
    {
        return GDK_EVENT_PROPAGATE;
    }

    WinTCToolbarSearch* ctl_srch = WINTC_TOOLBAR_SEARCH(user_data);
    GtkWidget*          row      =
        gtk_widget_get_ancestor(self, GTK_TYPE_LIST_BOX_ROW);

    if (!row)
    {
        return GDK_EVENT_PROPAGATE;
    }

    gtk_list_box_select_row(
        GTK_LIST_BOX(ctl_srch->list_results),
        GTK_LIST_BOX_ROW(row)
    );

    wintc_toolbar_search_show_row_menu(
        ctl_srch,
        GTK_LIST_BOX_ROW(row),
        (GdkEvent*) event
    );

    return GDK_EVENT_STOP;
}

static void on_menu_open_activate(
    GtkMenuItem* self,
    gpointer     user_data
)
{
    wintc_toolbar_search_launch_row(
        WINTC_TOOLBAR_SEARCH(user_data),
        g_object_get_data(G_OBJECT(self), KEY_MENU_ROW)
    );
}

static void on_menu_open_location_activate(
    GtkMenuItem* self,
    gpointer     user_data
)
{
    WinTCToolbarSearch* ctl_srch = WINTC_TOOLBAR_SEARCH(user_data);
    gchar*              target   =
        get_row_target_path(g_object_get_data(G_OBJECT(self), KEY_MENU_ROW));

    if (!target)
    {
        return;
    }

    gchar*  dir     = g_path_get_dirname(target);
    gchar*  quoted  = g_shell_quote(dir);
    gchar*  cmdline = g_strdup_printf("explorer %s", quoted);
    GError* error   = NULL;

    gtk_widget_hide(ctl_srch->popup);

    if (!wintc_launch_command(cmdline, &error))
    {
        wintc_nice_error_and_clear(&error, NULL);
    }

    g_free(cmdline);
    g_free(quoted);
    g_free(dir);
    g_free(target);
}

static void on_menu_pin_quick_launch_activate(
    GtkMenuItem* self,
    WINTC_UNUSED(gpointer user_data)
)
{
    gchar* target =
        get_row_target_path(g_object_get_data(G_OBJECT(self), KEY_MENU_ROW));

    if (!target)
    {
        return;
    }

    GError* error   = NULL;
    gchar*  ql_path = get_quick_launch_path_for(target);

    if (is_pinned_to_quick_launch(target))
    {
        // Unpin - only our copy/link goes, the Quick Launch toolbar notices
        //
        GFile* file = g_file_new_for_path(ql_path);

        if (!g_file_delete(file, NULL, &error))
        {
            wintc_display_error_and_clear(&error, NULL);
        }

        g_object_unref(file);
    }
    else if (
        g_file_test(ql_path, G_FILE_TEST_EXISTS | G_FILE_TEST_IS_SYMLINK)
    )
    {
        g_set_error(
            &error,
            G_IO_ERROR,
            G_IO_ERROR_EXISTS,
            "Something else called \"%s\" is already in Quick Launch.",
            ql_path
        );

        wintc_display_error_and_clear(&error, NULL);
    }
    else if (
        wintc_profile_ensure_exists(WINTC_COMPONENT_QUICK_ACCESS, &error)
    )
    {
        GFile*   src  = g_file_new_for_path(target);
        GFile*   dest = g_file_new_for_path(ql_path);
        gboolean ok;

        if (g_str_has_suffix(target, ".desktop"))
        {
            ok =
                g_file_copy(
                    src,
                    dest,
                    G_FILE_COPY_NONE,
                    NULL,
                    NULL,
                    NULL,
                    &error
                );
        }
        else
        {
            ok = g_file_make_symbolic_link(dest, target, NULL, &error);
        }

        if (!ok)
        {
            wintc_display_error_and_clear(&error, NULL);
        }

        g_object_unref(src);
        g_object_unref(dest);
    }
    else
    {
        wintc_display_error_and_clear(&error, NULL);
    }

    g_free(ql_path);
    g_free(target);
}

static void on_menu_pin_start_activate(
    GtkMenuItem* self,
    WINTC_UNUSED(gpointer user_data)
)
{
    gchar* target =
        get_row_target_path(g_object_get_data(G_OBJECT(self), KEY_MENU_ROW));

    if (!target)
    {
        return;
    }

    // Toggle - the Start menu rebuilds itself when the file changes
    //
    GPtrArray* pins  = load_start_pins();
    gint       index = find_start_pin(pins, target);

    if (index >= 0)
    {
        g_ptr_array_remove_index(pins, index);
    }
    else
    {
        g_ptr_array_add(pins, g_strdup(target));
    }

    save_start_pins(pins);

    g_ptr_array_unref(pins);
    g_free(target);
}

static void on_menu_desktop_shortcut_activate(
    GtkMenuItem* self,
    WINTC_UNUSED(gpointer user_data)
)
{
    gchar* target =
        get_row_target_path(g_object_get_data(G_OBJECT(self), KEY_MENU_ROW));

    if (!target)
    {
        return;
    }

    const gchar* desktop_dir =
        g_get_user_special_dir(G_USER_DIRECTORY_DESKTOP);
    gchar*       fallback    = NULL;

    if (!desktop_dir)
    {
        fallback    = g_build_filename(g_get_home_dir(), "Desktop", NULL);
        desktop_dir = fallback;
    }

    GError* error = NULL;
    gchar*  name  = g_path_get_basename(target);

    if (g_str_has_suffix(target, ".desktop"))
    {
        // Same as dragging the app onto the desktop - a copy of its launcher
        //
        gchar* dest_path = make_unique_path(desktop_dir, name);
        GFile* src       = g_file_new_for_path(target);
        GFile* dest      = g_file_new_for_path(dest_path);

        if (
            !g_file_copy(
                src,
                dest,
                G_FILE_COPY_NONE,
                NULL,
                NULL,
                NULL,
                &error
            )
        )
        {
            wintc_display_error_and_clear(&error, NULL);
        }

        g_object_unref(src);
        g_object_unref(dest);
        g_free(dest_path);
    }
    else
    {
        // Same as Create Shortcut in Explorer - a link called "Shortcut to X"
        //
        gchar* link_name = g_strdup_printf("Shortcut to %s", name);
        gchar* dest_path = make_unique_path(desktop_dir, link_name);
        GFile* dest      = g_file_new_for_path(dest_path);

        if (!g_file_make_symbolic_link(dest, target, NULL, &error))
        {
            wintc_display_error_and_clear(&error, NULL);
        }

        g_object_unref(dest);
        g_free(dest_path);
        g_free(link_name);
    }

    g_free(name);
    g_free(fallback);
    g_free(target);
}

static void on_row_menu_deactivate(
    GtkMenuShell* self,
    gpointer      user_data
)
{
    WinTCToolbarSearch* ctl_srch = WINTC_TOOLBAR_SEARCH(user_data);

    // The chosen item is activated after this, so destroy the menu later -
    // and give the search box its focus back if the popup is still open
    //
    g_idle_add(cb_idle_destroy_menu, self);

    if (!(ctl_srch->popup))
    {
        return;
    }

    set_popup_focus_out_blocked(ctl_srch, FALSE);

    if (gtk_widget_get_visible(ctl_srch->popup))
    {
        gtk_widget_grab_focus(ctl_srch->entry_search);

        // If the menu was dismissed by clicking somewhere else, the popup
        // never gets its focus back - close it then, once things settle
        //
        g_timeout_add_full(
            G_PRIORITY_DEFAULT,
            200,
            cb_check_popup_focus,
            g_object_ref(ctl_srch),
            g_object_unref
        );
    }
}

static gboolean cb_check_popup_focus(
    gpointer user_data
)
{
    WinTCToolbarSearch* ctl_srch = WINTC_TOOLBAR_SEARCH(user_data);

    if (
        ctl_srch->popup                          &&
        gtk_widget_get_visible(ctl_srch->popup) &&
        !gtk_window_is_active(GTK_WINDOW(ctl_srch->popup))
    )
    {
        gtk_widget_hide(ctl_srch->popup);
    }

    return G_SOURCE_REMOVE;
}

static gboolean cb_idle_destroy_menu(
    gpointer user_data
)
{
    gtk_widget_destroy(GTK_WIDGET(user_data));

    return G_SOURCE_REMOVE;
}

//
// PUBLIC FUNCTIONS
//
WinTCToolbarSearch* wintc_toolbar_search_new(
    GtkWindow* window
)
{
    return WINTC_TOOLBAR_SEARCH(
        g_object_new(
            WINTC_TYPE_TOOLBAR_SEARCH,
            "window", window,
            NULL
        )
    );
}
