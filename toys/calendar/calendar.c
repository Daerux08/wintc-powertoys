#include <glib.h>
#include <gtk/gtk.h>
#include <wintc/shelldpa.h>

#include "../../lib/powertoys.h"

// Clicking the clock while the calendar is open takes the focus off the
// calendar, which closes it before we see the click - a click this soon after
// (in microseconds) is that same click, and must not open it again
//
#define REOPEN_GUARD_US (250 * 1000)

//
// STATIC DATA
//
static GtkCssProvider* s_css          = NULL;
static GtkWidget*      s_popup        = NULL;
static GtkWidget*      s_calendar     = NULL;
static GtkWidget*      s_button_today = NULL;
static gint64          s_time_hidden  = 0;

//
// PRIVATE FUNCTIONS
//
static void mark_today(void)
{
    GDateTime* now   = g_date_time_new_now_local();
    guint      year  = 0;
    guint      month = 0;

    gtk_calendar_get_date(GTK_CALENDAR(s_calendar), &year, &month, NULL);
    gtk_calendar_clear_marks(GTK_CALENDAR(s_calendar));

    // GtkCalendar keeps the same day number selected in every month, so only
    // keep a selection in the month it belongs to (its months start from 0)
    //
    if (
        (gint) year      == g_date_time_get_year(now) &&
        (gint) month + 1 == g_date_time_get_month(now)
    )
    {
        guint day = (guint) g_date_time_get_day_of_month(now);

        gtk_calendar_mark_day(GTK_CALENDAR(s_calendar), day);
        gtk_calendar_select_day(GTK_CALENDAR(s_calendar), day);
    }
    else
    {
        gtk_calendar_select_day(GTK_CALENDAR(s_calendar), 0);
    }

    g_date_time_unref(now);
}

static void go_to_today(void)
{
    GDateTime* now  = g_date_time_new_now_local();
    gchar*     date = g_date_time_format(now, "%x");
    gchar*     text = g_strdup_printf("Today: %s", date);

    gtk_button_set_label(GTK_BUTTON(s_button_today), text);

    gtk_calendar_select_month(
        GTK_CALENDAR(s_calendar),
        (guint) g_date_time_get_month(now) - 1,
        (guint) g_date_time_get_year(now)
    );
    mark_today();

    g_free(text);
    g_free(date);
    g_date_time_unref(now);
}

//
// CALLBACKS
//
static void on_clock_clicked(
    WinTCPtContext*        ctx,
    G_GNUC_UNUSED gpointer user_data
)
{
    if (gtk_widget_get_visible(s_popup))
    {
        gtk_widget_hide(s_popup);
        s_time_hidden = 0;
    }
    else if (g_get_monotonic_time() - s_time_hidden > REOPEN_GUARD_US)
    {
        go_to_today();
        wintc_pt_context_show_popup(ctx, s_popup);
        gtk_widget_grab_focus(s_calendar);
    }
}

static void on_popup_hide(
    G_GNUC_UNUSED GtkWidget* self,
    G_GNUC_UNUSED gpointer   user_data
)
{
    s_time_hidden = g_get_monotonic_time();
}

static gboolean on_popup_key_press_event(
    GtkWidget*             self,
    GdkEventKey*           event,
    G_GNUC_UNUSED gpointer user_data
)
{
    if (event->keyval != GDK_KEY_Escape)
    {
        return GDK_EVENT_PROPAGATE;
    }

    gtk_widget_hide(self);

    return GDK_EVENT_STOP;
}

//
// TOY
//
static gboolean calendar_enable(
    WinTCPtContext* ctx,
    GError**        error
)
{
    if (!wintc_pt_context_on_clock_clicked(ctx, on_clock_clicked, NULL))
    {
        g_set_error_literal(
            error,
            G_IO_ERROR,
            G_IO_ERROR_NOT_SUPPORTED,
            "the taskbar has no clock"
        );
        return FALSE;
    }

    // The theme styles calendars itself, so this has to go above it
    //
    gchar* path_css = wintc_pt_context_get_file(ctx, "calendar.css");

    s_css = gtk_css_provider_new();

    gtk_css_provider_load_from_path(s_css, path_css, NULL);
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(),
        GTK_STYLE_PROVIDER(s_css),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION
    );

    g_free(path_css);

    // Make the popup
    //
    GtkWidget* box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

    s_popup        =
        wintc_dpa_create_popup(wintc_pt_context_get_clock(ctx), FALSE);
    s_calendar     = gtk_calendar_new();
    s_button_today = gtk_button_new_with_label("");
    s_time_hidden  = 0;

    gtk_button_set_relief(GTK_BUTTON(s_button_today), GTK_RELIEF_NONE);
    gtk_widget_set_can_focus(s_button_today, FALSE);
    gtk_style_context_add_class(
        gtk_widget_get_style_context(s_popup),
        "wintc-calendar"
    );

    gtk_box_pack_start(GTK_BOX(box), s_calendar,     TRUE,  TRUE,  0);
    gtk_box_pack_start(GTK_BOX(box), s_button_today, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(s_popup), box);

    g_signal_connect(
        s_button_today, "clicked", G_CALLBACK(go_to_today), NULL
    );
    g_signal_connect(
        s_calendar, "month-changed", G_CALLBACK(mark_today), NULL
    );
    g_signal_connect(
        s_popup, "hide", G_CALLBACK(on_popup_hide), NULL
    );
    g_signal_connect(
        s_popup,
        "key-press-event",
        G_CALLBACK(on_popup_key_press_event),
        NULL
    );

    return TRUE;
}

static void calendar_disable(
    G_GNUC_UNUSED WinTCPtContext* ctx
)
{
    g_clear_pointer(&s_popup, gtk_widget_destroy);

    s_calendar     = NULL;
    s_button_today = NULL;

    gtk_style_context_remove_provider_for_screen(
        gdk_screen_get_default(),
        GTK_STYLE_PROVIDER(s_css)
    );
    g_clear_object(&s_css);
}

const WinTCPtToy* wintc_powertoy_get(void)
{
    static const WinTCPtToy s_toy = {
        WINTC_PT_API_VERSION,
        calendar_enable,
        calendar_disable
    };

    return &s_toy;
}
