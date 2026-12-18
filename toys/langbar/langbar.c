#include <glib.h>
#include <gdk/gdkx.h>
#include <gtk/gtk.h>
#include <string.h>
#include <wintc/comgtk.h>
#include <X11/Xatom.h>
#include <X11/XKBlib.h>

#include "langbar.h"

//
// The keyboard layouts are XKB groups (up to four, eg. us,bg) - the indicator
// follows the active group through XKB events, so it also updates when the
// layout is switched with a keyboard shortcut, and switching from the menu
// locks the chosen group
//

#define LANGBAR_ACTION_GROUP "langbar"
#define LANGBAR_ACTION_NAME  "layout"

//
// PRIVATE STRUCTURES
//
typedef struct _LangBarData
{
    GtkWidget* event_box;
    GtkWidget* label;
    GtkWidget* menu;

    Display* xdisplay;
    gint     xkb_event_base;

    gint   n_groups;
    gchar* codes[XkbNumKbdGroups]; // Short names shown in the taskbar, eg. EN
    gchar* names[XkbNumKbdGroups]; // Full names for the menu, eg. English (US)

    GMenu*         menu_model;
    GSimpleAction* action_layout;
} LangBarData;

//
// FORWARD DECLARATIONS
//
static void lang_bar_data_free(
    LangBarData* data
);
static void lang_bar_load_layouts(
    LangBarData* data
);
static void lang_bar_set_group(
    LangBarData* data,
    gint         group
);

static gchar* code_for_layout(
    const gchar* layout,
    const gchar* name
);

static gboolean on_event_box_button_press_event(
    GtkWidget*      self,
    GdkEventButton* event,
    gpointer        user_data
);
static void on_action_layout_change_state(
    GSimpleAction* action,
    GVariant*      value,
    gpointer       user_data
);
static GdkFilterReturn on_xevent(
    GdkXEvent* xevent,
    GdkEvent*  event,
    gpointer   user_data
);

//
// STATIC DATA
//

// Layouts whose language isn't just their own code in upper case
//
static const gchar* S_LAYOUT_CODES[][2] = {
    { "us", "EN" },
    { "gb", "EN" },
    { "au", "EN" },
    { "nz", "EN" },
    { "ie", "EN" },
    { "za", "EN" },
    { "at", "DE" },
    { "ch", "DE" },
    { "br", "PT" },
    { "latam", "ES" },
    { "ua", "UK" },
    { "se", "SV" },
    { "dk", "DA" },
    { "jp", "JA" },
    { "kr", "KO" },
    { "cn", "ZH" },
    { "tw", "ZH" },
    { "gr", "EL" },
    { "il", "HE" },
    { "cz", "CS" },
    { "si", "SL" },
    { "ee", "ET" },
    { "rs", "SR" },
    { "by", "BE" },
    { "ir", "FA" },
    { "in", "HI" },
    { "vn", "VI" }
};

static const gchar* S_CSS =
    ".wintc-langbar-code"
    "{"
    "    background-color: #1c4fbb;"
    "    border: 1px solid #7aa7f0;"
    "    color: #ffffff;"
    "    font-weight: bold;"
    "    padding: 0 2px;"
    "    margin: 0 4px 0 2px;"
    "}";

//
// PUBLIC FUNCTIONS
//
GtkWidget* wintc_lang_bar_new(void)
{
    GdkDisplay* display = gdk_display_get_default();

    if (!GDK_IS_X11_DISPLAY(display))
    {
        return NULL;
    }

    LangBarData* data = g_new0(LangBarData, 1);

    data->xdisplay = GDK_DISPLAY_XDISPLAY(display);

    // Listen for group (layout) changes and for the list of layouts changing
    //
    // GDK selects XKB events for itself too, so only touch the bits we need
    //
    gint opcode;
    gint error_base;
    gint major = XkbMajorVersion;
    gint minor = XkbMinorVersion;

    if (
        !XkbQueryExtension(
            data->xdisplay,
            &opcode,
            &(data->xkb_event_base),
            &error_base,
            &major,
            &minor
        )
    )
    {
        g_warning("%s", "langbar: XKB is not available");
        g_free(data);
        return NULL;
    }

    XkbSelectEventDetails(
        data->xdisplay,
        XkbUseCoreKbd,
        XkbStateNotify,
        XkbGroupStateMask,
        XkbGroupStateMask
    );
    XkbSelectEventDetails(
        data->xdisplay,
        XkbUseCoreKbd,
        XkbNamesNotify,
        XkbGroupNamesMask,
        XkbGroupNamesMask
    );
    XkbSelectEvents(
        data->xdisplay,
        XkbUseCoreKbd,
        XkbNewKeyboardNotifyMask,
        XkbNewKeyboardNotifyMask
    );

    gdk_window_add_filter(NULL, on_xevent, data);

    // Set up the widget
    //
    data->event_box = gtk_event_box_new();
    data->label     = gtk_label_new(NULL);

    gtk_event_box_set_visible_window(GTK_EVENT_BOX(data->event_box), FALSE);
    gtk_widget_set_valign(data->label, GTK_ALIGN_CENTER);

    wintc_widget_add_style_class(data->event_box, "wintc-langbar");
    wintc_widget_add_style_class(data->label,     "wintc-langbar-code");

    // The theme styles everything in the taskband, so the indicator's look
    // goes on the label itself at application priority
    //
    GtkCssProvider* css = gtk_css_provider_new();

    gtk_css_provider_load_from_data(css, S_CSS, -1, NULL);
    gtk_style_context_add_provider(
        gtk_widget_get_style_context(data->label),
        GTK_STYLE_PROVIDER(css),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION
    );
    g_object_unref(css);

    gtk_container_add(GTK_CONTAINER(data->event_box), data->label);
    gtk_widget_show(data->label);
    gtk_widget_set_no_show_all(data->event_box, TRUE);

    // Menu - one radio item per layout, bound to a stateful action holding
    // the active group
    //
    GSimpleActionGroup* actions = g_simple_action_group_new();

    data->action_layout =
        g_simple_action_new_stateful(
            LANGBAR_ACTION_NAME,
            G_VARIANT_TYPE_INT32,
            g_variant_new_int32(0)
        );

    g_signal_connect(
        data->action_layout,
        "change-state",
        G_CALLBACK(on_action_layout_change_state),
        data
    );

    g_action_map_add_action(
        G_ACTION_MAP(actions),
        G_ACTION(data->action_layout)
    );
    gtk_widget_insert_action_group(
        data->event_box,
        LANGBAR_ACTION_GROUP,
        G_ACTION_GROUP(actions)
    );
    g_object_unref(actions);

    data->menu_model = g_menu_new();
    data->menu       =
        gtk_menu_new_from_model(G_MENU_MODEL(data->menu_model));

    gtk_menu_attach_to_widget(GTK_MENU(data->menu), data->event_box, NULL);

    g_signal_connect(
        data->event_box,
        "button-press-event",
        G_CALLBACK(on_event_box_button_press_event),
        data
    );

    g_object_set_data_full(
        G_OBJECT(data->event_box),
        "wintc-langbar-data",
        data,
        (GDestroyNotify) lang_bar_data_free
    );

    // Load the current layouts and state
    //
    lang_bar_load_layouts(data);

    return data->event_box;
}

//
// PRIVATE FUNCTIONS
//
static void lang_bar_data_free(
    LangBarData* data
)
{
    gdk_window_remove_filter(NULL, on_xevent, data);

    for (gint i = 0; i < XkbNumKbdGroups; i++)
    {
        g_free(data->codes[i]);
        g_free(data->names[i]);
    }

    g_clear_object(&(data->menu_model));
    g_clear_object(&(data->action_layout));

    g_free(data);
}

static void lang_bar_load_layouts(
    LangBarData* data
)
{
    for (gint i = 0; i < XkbNumKbdGroups; i++)
    {
        g_clear_pointer(&(data->codes[i]), g_free);
        g_clear_pointer(&(data->names[i]), g_free);
    }

    data->n_groups = 0;

    // The layout codes (us,bg) come from the rules names on the root window,
    // the display names (English (US)) from the XKB group names
    //
    gchar** layouts = NULL;
    Atom    atom_rules =
        XInternAtom(data->xdisplay, "_XKB_RULES_NAMES", True);

    if (atom_rules != None)
    {
        Atom           type;
        gint           format;
        unsigned long  n_items;
        unsigned long  bytes_after;
        unsigned char* prop = NULL;

        if (
            XGetWindowProperty(
                data->xdisplay,
                DefaultRootWindow(data->xdisplay),
                atom_rules,
                0,
                1024,
                False,
                XA_STRING,
                &type,
                &format,
                &n_items,
                &bytes_after,
                &prop
            ) == Success &&
            prop
        )
        {
            // rules \0 model \0 layout \0 variant \0 options
            //
            const gchar*  p   = (const gchar*) prop;
            const gchar*  end = p + n_items;

            for (gint field = 0; p < end && field < 2; field++)
            {
                p += strlen(p) + 1;
            }

            if (p < end)
            {
                layouts = g_strsplit(p, ",", -1);
            }

            XFree(prop);
        }
    }

    XkbDescPtr kb = XkbAllocKeyboard();

    if (
        kb &&
        XkbGetNames(data->xdisplay, XkbGroupNamesMask, kb) == Success &&
        kb->names
    )
    {
        for (gint i = 0; i < XkbNumKbdGroups; i++)
        {
            if (kb->names->groups[i] == None)
            {
                break;
            }

            gchar* name = XGetAtomName(data->xdisplay, kb->names->groups[i]);
            const gchar* layout =
                layouts && (guint) i < g_strv_length(layouts) ?
                    layouts[i] : NULL;

            data->names[i] = g_strdup(name ? name : "");
            data->codes[i] = code_for_layout(layout, data->names[i]);
            data->n_groups++;

            if (name)
            {
                XFree(name);
            }
        }
    }

    if (kb)
    {
        XkbFreeKeyboard(kb, 0, True);
    }

    g_strfreev(layouts);

    // Rebuild the menu
    //
    g_menu_remove_all(data->menu_model);

    for (gint i = 0; i < data->n_groups; i++)
    {
        GMenuItem* item = g_menu_item_new(data->names[i], NULL);

        g_menu_item_set_action_and_target_value(
            item,
            LANGBAR_ACTION_GROUP "." LANGBAR_ACTION_NAME,
            g_variant_new_int32(i)
        );

        g_menu_append_item(data->menu_model, item);
        g_object_unref(item);
    }

    // Only worth showing with more than one layout to pick from
    //
    gtk_widget_set_visible(data->event_box, data->n_groups > 1);

    // Pick up the active group
    //
    XkbStateRec state;

    if (XkbGetState(data->xdisplay, XkbUseCoreKbd, &state) == Success)
    {
        lang_bar_set_group(data, state.group);
    }
}

static void lang_bar_set_group(
    LangBarData* data,
    gint         group
)
{
    if (group < 0 || group >= data->n_groups)
    {
        return;
    }

    gtk_label_set_text(GTK_LABEL(data->label), data->codes[group]);
    gtk_widget_set_tooltip_text(data->event_box, data->names[group]);

    g_simple_action_set_state(
        data->action_layout,
        g_variant_new_int32(group)
    );
}

static gchar* code_for_layout(
    const gchar* layout,
    const gchar* name
)
{
    if (layout && *layout)
    {
        for (gsize i = 0; i < G_N_ELEMENTS(S_LAYOUT_CODES); i++)
        {
            if (g_strcmp0(layout, S_LAYOUT_CODES[i][0]) == 0)
            {
                return g_strdup(S_LAYOUT_CODES[i][1]);
            }
        }

        gchar* code  = g_ascii_strup(layout, MIN(strlen(layout), 2));

        return code;
    }

    // No layout code - fall back to the start of the group name
    //
    if (name && *name)
    {
        return g_ascii_strup(name, MIN(strlen(name), 2));
    }

    return g_strdup("??");
}

//
// CALLBACKS
//
static gboolean on_event_box_button_press_event(
    WINTC_UNUSED(GtkWidget* self),
    GdkEventButton* event,
    gpointer        user_data
)
{
    LangBarData* data = (LangBarData*) user_data;

    if (
        event->type != GDK_BUTTON_PRESS ||
        (event->button != GDK_BUTTON_PRIMARY &&
         event->button != GDK_BUTTON_SECONDARY)
    )
    {
        return GDK_EVENT_PROPAGATE;
    }

    // The taskbar is at the bottom, so open upwards from the indicator (GTK
    // flips it if there's no room)
    //
    gtk_menu_popup_at_widget(
        GTK_MENU(data->menu),
        data->event_box,
        GDK_GRAVITY_NORTH_WEST,
        GDK_GRAVITY_SOUTH_WEST,
        (GdkEvent*) event
    );

    return GDK_EVENT_STOP;
}

static void on_action_layout_change_state(
    WINTC_UNUSED(GSimpleAction* action),
    GVariant* value,
    gpointer  user_data
)
{
    LangBarData* data  = (LangBarData*) user_data;
    gint         group = g_variant_get_int32(value);

    if (group < 0 || group >= data->n_groups)
    {
        return;
    }

    // The label and state follow from the XKB state notification
    //
    XkbLockGroup(data->xdisplay, XkbUseCoreKbd, group);
    XFlush(data->xdisplay);
}

static GdkFilterReturn on_xevent(
    GdkXEvent* xevent,
    WINTC_UNUSED(GdkEvent* event),
    gpointer   user_data
)
{
    LangBarData* data = (LangBarData*) user_data;
    XEvent*      xev  = (XEvent*) xevent;

    if (xev->type != data->xkb_event_base)
    {
        return GDK_FILTER_CONTINUE;
    }

    XkbEvent* xkb_event = (XkbEvent*) xev;

    switch (xkb_event->any.xkb_type)
    {
        case XkbStateNotify:
            lang_bar_set_group(data, xkb_event->state.group);
            break;

        case XkbNamesNotify:
        case XkbNewKeyboardNotify:
            lang_bar_load_layouts(data);
            break;
    }

    return GDK_FILTER_CONTINUE;
}
