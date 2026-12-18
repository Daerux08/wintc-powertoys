#include <glib.h>
#include <gtk/gtk.h>
#include <wintc/shelldpa.h>

#include "context.h"

//
// PRIVATE STRUCTURES
//
struct _WinTCPtContext
{
    GtkWindow* window;
    gchar*     dir;
    GSList*    list_clock_hooks;
    GSList*    list_widgets;
    GSList*    list_actions;
    GSList*    list_replaced; // Taskbar actions ours replaced
};

typedef struct _ClockHook
{
    WinTCPtContext* ctx;
    GtkGesture*     gesture;
    WinTCPtCallback callback;
    gpointer        user_data;
} ClockHook;

typedef struct _FindData
{
    const gchar* style_class;
    GtkWidget*   found;
} FindData;

//
// FORWARD DECLARATIONS
//
static void clock_hook_free(
    ClockHook* hook
);
static GtkWidget* find_by_style_class(
    GtkWidget*   root,
    const gchar* style_class
);
static void find_by_style_class_cb(
    GtkWidget* widget,
    gpointer   user_data
);

static void on_gesture_pressed(
    GtkGestureMultiPress* self,
    gint                  n_press,
    gdouble               x,
    gdouble               y,
    gpointer              user_data
);

//
// PUBLIC FUNCTIONS
//
WinTCPtContext* wintc_pt_context_new(
    GtkWindow*   window,
    const gchar* dir
)
{
    WinTCPtContext* ctx = g_new0(WinTCPtContext, 1);

    ctx->window = window;
    ctx->dir    = g_strdup(dir);

    return ctx;
}

void wintc_pt_context_free(
    WinTCPtContext* ctx
)
{
    if (!ctx)
    {
        return;
    }

    g_slist_free_full(
        ctx->list_clock_hooks,
        (GDestroyNotify) clock_hook_free
    );

    for (GSList* iter = ctx->list_widgets; iter; iter = iter->next)
    {
        gtk_widget_destroy(GTK_WIDGET(iter->data));
    }

    g_slist_free_full(ctx->list_widgets, g_object_unref);

    for (GSList* iter = ctx->list_actions; iter; iter = iter->next)
    {
        g_action_map_remove_action(
            G_ACTION_MAP(ctx->window),
            g_action_get_name(G_ACTION(iter->data))
        );
    }

    g_slist_free_full(ctx->list_actions, g_object_unref);

    for (GSList* iter = ctx->list_replaced; iter; iter = iter->next)
    {
        g_action_map_add_action(
            G_ACTION_MAP(ctx->window),
            G_ACTION(iter->data)
        );
    }

    g_slist_free_full(ctx->list_replaced, g_object_unref);

    g_free(ctx->dir);
    g_free(ctx);
}

gchar* wintc_pt_context_get_file(
    WinTCPtContext* ctx,
    const gchar*    name
)
{
    return g_build_filename(ctx->dir, name, NULL);
}

GtkWindow* wintc_pt_context_get_window(
    WinTCPtContext* ctx
)
{
    return ctx->window;
}

GtkWidget* wintc_pt_context_get_clock(
    WinTCPtContext* ctx
)
{
    // wintc has no function for this, but the theme relies on these style
    // classes, so they are as stable as it gets
    //
    GtkWidget* systray =
        find_by_style_class(GTK_WIDGET(ctx->window), "wintc-systray");

    return systray ? find_by_style_class(systray, "clock") : NULL;
}

gboolean wintc_pt_context_on_clock_clicked(
    WinTCPtContext* ctx,
    WinTCPtCallback callback,
    gpointer        user_data
)
{
    if (!wintc_pt_context_get_clock(ctx))
    {
        return FALSE;
    }

    // The clock is only a label and gets no clicks of its own, so look for
    // them on the taskbar. The capture phase sees them before anything inside
    // the taskbar does.
    //
    ClockHook* hook = g_new0(ClockHook, 1);

    gtk_widget_add_events(
        GTK_WIDGET(ctx->window),
        GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK
    );

    hook->ctx       = ctx;
    hook->callback  = callback;
    hook->user_data = user_data;
    hook->gesture   =
        gtk_gesture_multi_press_new(GTK_WIDGET(ctx->window));

    gtk_gesture_single_set_button(
        GTK_GESTURE_SINGLE(hook->gesture),
        GDK_BUTTON_PRIMARY
    );
    gtk_event_controller_set_propagation_phase(
        GTK_EVENT_CONTROLLER(hook->gesture),
        GTK_PHASE_CAPTURE
    );

    g_signal_connect(
        hook->gesture,
        "pressed",
        G_CALLBACK(on_gesture_pressed),
        hook
    );

    ctx->list_clock_hooks = g_slist_prepend(ctx->list_clock_hooks, hook);

    return TRUE;
}

gboolean wintc_pt_context_add_tray_widget(
    WinTCPtContext* ctx,
    GtkWidget*      widget
)
{
    GtkWidget* systray =
        find_by_style_class(GTK_WIDGET(ctx->window), "wintc-systray");

    if (!GTK_IS_BOX(systray))
    {
        return FALSE;
    }

    ctx->list_widgets =
        g_slist_prepend(ctx->list_widgets, g_object_ref_sink(widget));

    gtk_box_pack_start(GTK_BOX(systray), widget, FALSE, FALSE, 0);
    gtk_box_reorder_child(GTK_BOX(systray), widget, 0);

    return TRUE;
}

void wintc_pt_context_add_action(
    WinTCPtContext* ctx,
    GAction*        action
)
{
    GAction* existing =
        g_action_map_lookup_action(
            G_ACTION_MAP(ctx->window),
            g_action_get_name(action)
        );

    if (existing)
    {
        ctx->list_replaced =
            g_slist_prepend(ctx->list_replaced, g_object_ref(existing));
    }

    ctx->list_actions =
        g_slist_prepend(ctx->list_actions, g_object_ref(action));

    g_action_map_add_action(G_ACTION_MAP(ctx->window), action);
}

void wintc_pt_context_show_popup(
    WinTCPtContext* ctx,
    GtkWidget*      popup
)
{
    if (wintc_get_display_protocol_in_use() != WINTC_DISPPROTO_X11)
    {
        wintc_dpa_show_popup(popup, wintc_pt_context_get_clock(ctx));
        return;
    }

    GdkWindow*     wnd_taskbar =
        gtk_widget_get_window(GTK_WIDGET(ctx->window));
    GdkMonitor*    monitor     =
        gdk_display_get_monitor_at_window(
            gtk_widget_get_display(GTK_WIDGET(ctx->window)),
            wnd_taskbar
        );
    GtkWidget*     child       = gtk_bin_get_child(GTK_BIN(popup));
    GdkRectangle   geo;
    GtkRequisition size;
    gint           taskbar_y   = 0;

    gdk_monitor_get_geometry(monitor, &geo);
    gdk_window_get_origin(wnd_taskbar, NULL, &taskbar_y);

    if (child)
    {
        gtk_widget_show_all(child);
    }

    gtk_widget_get_preferred_size(popup, NULL, &size);

    gtk_window_move(
        GTK_WINDOW(popup),
        geo.x + geo.width - size.width,
        taskbar_y - size.height
    );
    gtk_window_present_with_time(
        GTK_WINDOW(popup),
        gtk_get_current_event_time()
    );
}

//
// PRIVATE FUNCTIONS
//
static void clock_hook_free(
    ClockHook* hook
)
{
    g_signal_handlers_disconnect_by_data(hook->gesture, hook);
    g_object_unref(hook->gesture);
    g_free(hook);
}

static GtkWidget* find_by_style_class(
    GtkWidget*   root,
    const gchar* style_class
)
{
    FindData data = { style_class, NULL };

    find_by_style_class_cb(root, &data);

    return data.found;
}

static void find_by_style_class_cb(
    GtkWidget* widget,
    gpointer   user_data
)
{
    FindData* data = (FindData*) user_data;

    if (data->found)
    {
        return;
    }

    if (
        gtk_style_context_has_class(
            gtk_widget_get_style_context(widget),
            data->style_class
        )
    )
    {
        data->found = widget;
    }
    else if (GTK_IS_CONTAINER(widget))
    {
        gtk_container_forall(
            GTK_CONTAINER(widget),
            find_by_style_class_cb,
            data
        );
    }
}

//
// CALLBACKS
//
static void on_gesture_pressed(
    GtkGestureMultiPress* self,
    G_GNUC_UNUSED gint    n_press,
    gdouble               x,
    gdouble               y,
    gpointer              user_data
)
{
    ClockHook* hook  = (ClockHook*) user_data;
    GtkWidget* clock = wintc_pt_context_get_clock(hook->ctx);
    gint       clock_x;
    gint       clock_y;

    if (
        !clock ||
        !gtk_widget_translate_coordinates(
            GTK_WIDGET(hook->ctx->window),
            clock,
            (gint) x,
            (gint) y,
            &clock_x,
            &clock_y
        ) ||
        clock_x < 0 || clock_x >= gtk_widget_get_allocated_width(clock)  ||
        clock_y < 0 || clock_y >= gtk_widget_get_allocated_height(clock)
    )
    {
        gtk_gesture_set_state(GTK_GESTURE(self), GTK_EVENT_SEQUENCE_DENIED);
        return;
    }

    gtk_gesture_set_state(GTK_GESTURE(self), GTK_EVENT_SEQUENCE_CLAIMED);

    hook->callback(hook->ctx, hook->user_data);
}
