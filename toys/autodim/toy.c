#include <gdk/gdkx.h>
#include <glib.h>
#include <gtk/gtk.h>
#include <math.h>
#include <string.h>
#include <unistd.h>
#include <wintc/shelldpa.h>

#include "../../lib/powertoys.h"
#include "ddc.h"
#include "gamma.h"
#include "sun.h"

//
// Auto Dim: dims the screen as it gets dark outside, going by where the sun
// is for the time zone's city. It sets the monitor's own brightness when
// the monitor allows (DDC/CI), otherwise it dims the picture.
//

#define TICK_SECONDS       60
#define MIN_LEVEL          10
#define DEFAULT_DAY        100
#define DEFAULT_NIGHT      40

// Monitors keep their brightness in memory that wears with writes, so it's
// only written when it changes enough, and not too often
//
#define DDC_MIN_STEP       2
#define DDC_MIN_INTERVAL   (2 * 60 * G_USEC_PER_SEC)

// After the brightness is changed with the monitor's buttons, leave it until
// the target moves this far (ie. the next dusk or dawn)
//
#define MANUAL_HOLD_POINTS 10

#define ZONE_TABLE         "/usr/share/zoneinfo/zone1970.tab"
#define SETTINGS_GROUP     "AutoDim"
#define REOPEN_GUARD_US    (250 * 1000)

//
// PRIVATE ENUMS
//
typedef enum
{
    METHOD_STARTING,
    METHOD_MONITOR,
    METHOD_PICTURE,
    METHOD_NONE
} Method;

typedef enum
{
    JOB_OPEN,    // Find the monitor and read its brightness
    JOB_READ,    // Read the brightness
    JOB_WRITE,   // Set the brightness
    JOB_RESTORE  // Set the brightness and close, when turned off
} JobKind;

//
// PRIVATE STRUCTURES
//
typedef struct _Job
{
    JobKind  kind;
    guint    value;

    // Result
    //
    gboolean success;
    guint    current;
    guint    maximum;
    GError*  error;
} Job;

//
// STATIC DATA
//
static WinTCPtContext* s_ctx            = NULL;
static GtkWidget*      s_tray           = NULL;
static GtkWidget*      s_popup          = NULL;
static GtkWidget*      s_label_status   = NULL;
static GtkWidget*      s_label_method   = NULL;
static GtkCssProvider* s_css            = NULL;

static Method          s_method         = METHOD_STARTING;
static gchar*          s_method_problem = NULL;
static guint           s_id_tick        = 0;
static guint           s_id_settle      = 0;
static gint64          s_time_hidden    = 0;

static gdouble         s_latitude       = 0;
static gdouble         s_longitude      = 0;
static gchar*          s_place          = NULL;
static gboolean        s_have_place     = FALSE;
static gint            s_day            = DEFAULT_DAY;
static gint            s_night          = DEFAULT_NIGHT;
static gdouble         s_elevation      = 90;
static gdouble         s_target         = DEFAULT_DAY;

static AutodimGamma*   s_gamma          = NULL;

static GThreadPool*    s_pool           = NULL;
static gint            s_fd             = -1; // Only touched by the pool
static gboolean        s_ddc_busy       = FALSE;
static guint           s_ddc_max        = 0;
static guint           s_ddc_original   = 0;
static guint           s_ddc_last_set   = G_MAXUINT;
static gint64          s_ddc_last_write = 0;
static gboolean        s_force_write    = FALSE;
static gboolean        s_manual_hold    = FALSE;
static gdouble         s_manual_target  = 0;

//
// FORWARD DECLARATIONS
//
static void     update_status(void);
static gboolean on_job_done(gpointer user_data);

//
// SETTINGS
//
static gchar* get_settings_path(void)
{
    return g_build_filename(
        g_get_user_config_dir(), "wintc", "autodim.ini", NULL
    );
}

static gboolean get_int(
    GKeyFile*    keyfile,
    const gchar* key,
    gint*        value
)
{
    GError* error = NULL;
    gint    read  = g_key_file_get_integer(keyfile, SETTINGS_GROUP, key, &error);

    if (error)
    {
        g_error_free(error);
        return FALSE;
    }

    *value = read;
    return TRUE;
}

static gboolean get_double(
    GKeyFile*    keyfile,
    const gchar* key,
    gdouble*     value
)
{
    GError* error = NULL;
    gdouble read  = g_key_file_get_double(keyfile, SETTINGS_GROUP, key, &error);

    if (error)
    {
        g_error_free(error);
        return FALSE;
    }

    *value = read;
    return TRUE;
}

static void load_settings(void)
{
    GKeyFile* keyfile = g_key_file_new();
    gchar*    path    = get_settings_path();
    gdouble   lat;
    gdouble   lon;
    gint      value;

    s_have_place = FALSE;
    g_clear_pointer(&s_place, g_free);

    if (g_key_file_load_from_file(keyfile, path, G_KEY_FILE_NONE, NULL))
    {
        if (get_int(keyfile, "DayBrightness", &value))
        {
            s_day = CLAMP(value, MIN_LEVEL, 100);
        }

        if (get_int(keyfile, "NightBrightness", &value))
        {
            s_night = CLAMP(value, MIN_LEVEL, 100);
        }

        // A place can be set by hand, in place of the time zone's city
        //
        if (
            get_double(keyfile, "Latitude",  &lat) &&
            get_double(keyfile, "Longitude", &lon)
        )
        {
            s_latitude   = CLAMP(lat, -90.0, 90.0);
            s_longitude  = CLAMP(lon, -180.0, 180.0);
            s_have_place = TRUE;
            s_place      = g_strdup("the place you set");
        }
    }

    if (!s_have_place)
    {
        GTimeZone*   tz = g_time_zone_new_local();
        const gchar* id = g_time_zone_get_identifier(tz);

        s_have_place =
            autodim_location_for_timezone(
                id, ZONE_TABLE, &s_latitude, &s_longitude
            );

        if (s_have_place)
        {
            const gchar* city = strrchr(id, '/');

            s_place = g_strdelimit(g_strdup(city ? city + 1 : id), "_", ' ');
        }

        g_time_zone_unref(tz);
    }

    g_key_file_free(keyfile);
    g_free(path);
}

static void save_settings(void)
{
    GKeyFile* keyfile = g_key_file_new();
    gchar*    path    = get_settings_path();
    gchar*    dir     = g_path_get_dirname(path);

    // Keep what else is there (eg. a place set by hand)
    //
    g_key_file_load_from_file(keyfile, path, G_KEY_FILE_KEEP_COMMENTS, NULL);
    g_key_file_set_integer(keyfile, SETTINGS_GROUP, "DayBrightness",   s_day);
    g_key_file_set_integer(keyfile, SETTINGS_GROUP, "NightBrightness", s_night);

    g_mkdir_with_parents(dir, 0700);
    g_key_file_save_to_file(keyfile, path, NULL);

    g_key_file_free(keyfile);
    g_free(dir);
    g_free(path);
}

static GDateTime* get_now(void)
{
    // For testing, eg. AUTODIM_NOW=2026-12-24T17:30:00+02:00
    //
    const gchar* fake = g_getenv("AUTODIM_NOW");
    GDateTime*   time = fake ? g_date_time_new_from_iso8601(fake, NULL) : NULL;

    return time ? time : g_date_time_new_now_local();
}

//
// MONITOR (DDC/CI) - jobs run one at a time on the pool's thread
//
static void run_job(
    gpointer               data,
    G_GNUC_UNUSED gpointer user_data
)
{
    Job* job = (Job*) data;

    switch (job->kind)
    {
        case JOB_OPEN:
            s_fd = autodim_ddc_open_monitor(&(job->error));

            if (s_fd >= 0)
            {
                job->success =
                    autodim_ddc_get(
                        s_fd, AUTODIM_VCP_BRIGHTNESS,
                        &(job->current), &(job->maximum), &(job->error)
                    );

                if (!job->success)
                {
                    close(s_fd);
                    s_fd = -1;
                }
            }
            break;

        case JOB_READ:
            job->success =
                s_fd >= 0 &&
                autodim_ddc_get(
                    s_fd, AUTODIM_VCP_BRIGHTNESS,
                    &(job->current), &(job->maximum), &(job->error)
                );
            break;

        case JOB_WRITE:
            job->success =
                s_fd >= 0 &&
                autodim_ddc_set(
                    s_fd, AUTODIM_VCP_BRIGHTNESS, job->value, &(job->error)
                );
            break;

        case JOB_RESTORE:
            if (s_fd >= 0)
            {
                autodim_ddc_set(s_fd, AUTODIM_VCP_BRIGHTNESS, job->value, NULL);
                close(s_fd);
                s_fd = -1;
            }

            g_free(job);
            return;
    }

    g_idle_add(on_job_done, job);
}

static void queue_job(
    JobKind kind,
    guint   value
)
{
    Job* job = g_new0(Job, 1);

    job->kind  = kind;
    job->value = value;

    if (kind != JOB_RESTORE)
    {
        s_ddc_busy = TRUE;
    }

    g_thread_pool_push(s_pool, job, NULL);
}

static void on_brightness_read(
    guint current
)
{
    guint  wanted = (guint) lround(s_target / 100.0 * s_ddc_max);
    gint64 now    = g_get_monotonic_time();

    // Changed with the monitor's buttons since we last set it?
    //
    if (
        !s_force_write &&
        s_ddc_last_set != G_MAXUINT &&
        (gint) current != (gint) s_ddc_last_set
    )
    {
        s_manual_hold   = TRUE;
        s_manual_target = s_target;
        s_ddc_last_set  = current;
    }

    if (
        s_manual_hold &&
        (s_force_write || fabs(s_target - s_manual_target) >= MANUAL_HOLD_POINTS)
    )
    {
        s_manual_hold = FALSE;
    }

    gboolean differs =
        s_force_write ?
            wanted != current :
            ABS((gint) wanted - (gint) current) >= DDC_MIN_STEP;
    gboolean may_write =
        s_force_write || now - s_ddc_last_write >= DDC_MIN_INTERVAL;

    if (!s_manual_hold && differs && may_write)
    {
        s_ddc_last_set   = wanted;
        s_ddc_last_write = now;
        queue_job(JOB_WRITE, wanted);
    }
    else if (s_ddc_last_set == G_MAXUINT)
    {
        s_ddc_last_set = current;
    }

    s_force_write = FALSE;
}

static void tick_now(void);

static gboolean on_job_done(
    gpointer user_data
)
{
    Job* job = (Job*) user_data;

    // Turned off meanwhile
    //
    if (!s_ctx)
    {
        g_clear_error(&(job->error));
        g_free(job);
        return G_SOURCE_REMOVE;
    }

    s_ddc_busy = FALSE;

    switch (job->kind)
    {
        case JOB_OPEN:
            if (job->success)
            {
                s_method       = METHOD_MONITOR;
                s_ddc_max      = job->maximum;
                s_ddc_original = job->current;
                s_ddc_last_set = G_MAXUINT;
                s_force_write  = TRUE;
            }
            else
            {
                s_method = METHOD_PICTURE;

                g_free(s_method_problem);
                s_method_problem =
                    g_strdup_printf(
                        "The monitor's own brightness can't be used: %s",
                        job->error ? job->error->message : "no answer."
                    );
            }

            tick_now();
            break;

        case JOB_READ:
            // No answer (eg. the monitor is off): try again next time
            //
            if (job->success)
            {
                on_brightness_read(job->current);
            }
            break;

        default:
            break;
    }

    g_clear_error(&(job->error));
    g_free(job);

    update_status();

    return G_SOURCE_REMOVE;
}

//
// STATUS
//
static void update_status(void)
{
    const gchar* sky;
    gchar*       status;
    gchar*       method = NULL;

    if (s_elevation >= 8)
    {
        sky = "Daylight";
    }
    else if (s_elevation > 0)
    {
        sky = "The sun is low";
    }
    else if (s_elevation > -6)
    {
        sky = "Dusk";
    }
    else
    {
        sky = "Dark outside";
    }

    if (s_have_place)
    {
        status =
            g_strdup_printf(
                "%s: brightness %.0f%%\nThe sun is %.0f° %s the horizon in %s.",
                sky,
                s_target,
                fabs(s_elevation),
                s_elevation >= 0 ? "above" : "below",
                s_place
            );
    }
    else
    {
        status =
            g_strdup(
                "Can't tell where you are from your time zone. Set Latitude "
                "and Longitude in ~/.config/wintc/autodim.ini."
            );
    }

    switch (s_method)
    {
        case METHOD_STARTING:
            method = g_strdup("Looking for the monitor...");
            break;

        case METHOD_MONITOR:
            method =
                g_strdup(
                    s_manual_hold ?
                        "Using the monitor's own brightness. You changed it "
                        "on the monitor, so it's left alone until the next "
                        "dusk or dawn." :
                        "Using the monitor's own brightness."
                );
            break;

        case METHOD_PICTURE:
            method =
                g_strdup_printf(
                    "Dimming the picture. %s",
                    s_method_problem ? s_method_problem : ""
                );
            break;

        case METHOD_NONE:
            method = g_strdup("Nothing to dim in a remote session.");
            break;
    }

    if (s_label_status)
    {
        gtk_label_set_text(GTK_LABEL(s_label_status), status);
        gtk_label_set_text(GTK_LABEL(s_label_method), method);
    }

    if (s_tray)
    {
        gchar* tooltip = g_strdup_printf("Auto Dim\n%s", status);

        gtk_widget_set_tooltip_text(s_tray, tooltip);
        g_free(tooltip);
    }

    g_free(method);
    g_free(status);
}

//
// APPLYING
//
static void tick_now(void)
{
    GDateTime* now = get_now();

    if (s_have_place)
    {
        s_elevation = autodim_sun_elevation(s_latitude, s_longitude, now);
        s_target    =
            autodim_level_for_elevation(s_elevation, s_day, s_night);
    }
    else
    {
        s_target = s_day;
    }

    g_date_time_unref(now);

    switch (s_method)
    {
        case METHOD_PICTURE:
            autodim_gamma_apply(s_gamma, s_target / 100.0);
            break;

        case METHOD_MONITOR:
            if (!s_ddc_busy)
            {
                queue_job(JOB_READ, 0);
            }
            break;

        default:
            break;
    }

    update_status();
}

static gboolean on_tick(
    G_GNUC_UNUSED gpointer user_data
)
{
    tick_now();
    return G_SOURCE_CONTINUE;
}

//
// POPUP
//
static gboolean on_scale_settled(
    G_GNUC_UNUSED gpointer user_data
)
{
    s_id_settle = 0;

    save_settings();

    // The user wants to see it now, so don't wait out the write limit
    //
    s_force_write = TRUE;
    tick_now();

    return G_SOURCE_REMOVE;
}

static void on_scale_changed(
    GtkRange* range,
    gpointer  user_data
)
{
    gint* level = (gint*) user_data;

    *level = (gint) lround(gtk_range_get_value(range));

    // Only once the slider stops, not on every step of a drag - the
    // monitor's memory wears with writes
    //
    g_clear_handle_id(&s_id_settle, g_source_remove);
    s_id_settle = g_timeout_add(400, on_scale_settled, NULL);
}

static GtkWidget* add_scale(
    GtkGrid*     grid,
    gint         row,
    const gchar* label,
    gint*        level
)
{
    GtkWidget* label_widget = gtk_label_new(label);
    GtkWidget* scale        =
        gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, MIN_LEVEL, 100, 5);

    gtk_widget_set_halign(label_widget, GTK_ALIGN_START);
    gtk_widget_set_hexpand(scale, TRUE);
    gtk_scale_set_value_pos(GTK_SCALE(scale), GTK_POS_RIGHT);
    gtk_scale_set_digits(GTK_SCALE(scale), 0);
    gtk_range_set_value(GTK_RANGE(scale), *level);

    gtk_grid_attach(grid, label_widget, 0, row, 1, 1);
    gtk_grid_attach(grid, scale,        1, row, 1, 1);

    g_signal_connect(scale, "value-changed", G_CALLBACK(on_scale_changed), level);

    return scale;
}

static void on_popup_hide(void)
{
    s_time_hidden = g_get_monotonic_time();
}

static gboolean on_popup_key_press_event(
    GtkWidget*             self,
    GdkEventKey*           event,
    G_GNUC_UNUSED gpointer user_data
)
{
    if (event->keyval == GDK_KEY_Escape)
    {
        gtk_widget_hide(self);
        return GDK_EVENT_STOP;
    }

    return GDK_EVENT_PROPAGATE;
}

static void make_popup(void)
{
    GtkWidget* box   = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget* title = gtk_label_new(NULL);
    GtkWidget* grid  = gtk_grid_new();

    s_popup        = wintc_dpa_create_popup(s_tray, FALSE);
    s_label_status = gtk_label_new("");
    s_label_method = gtk_label_new("");

    gtk_style_context_add_class(
        gtk_widget_get_style_context(s_popup), "wintc-autodim"
    );

    gtk_label_set_markup(GTK_LABEL(title), "<b>Auto Dim</b>");
    gtk_widget_set_halign(title, GTK_ALIGN_START);

    for (GtkWidget** l = (GtkWidget*[]) { s_label_status, s_label_method, NULL }; *l; l++)
    {
        gtk_label_set_xalign(GTK_LABEL(*l), 0.0f);
        gtk_label_set_line_wrap(GTK_LABEL(*l), TRUE);
        gtk_label_set_max_width_chars(GTK_LABEL(*l), 44);
    }

    gtk_style_context_add_class(
        gtk_widget_get_style_context(s_label_method), "dim-label"
    );

    gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);

    add_scale(GTK_GRID(grid), 0, "In daylight", &s_day);
    add_scale(GTK_GRID(grid), 1, "When dark",   &s_night);

    gtk_container_set_border_width(GTK_CONTAINER(box), 10);
    gtk_widget_set_size_request(box, 320, -1);
    gtk_box_pack_start(GTK_BOX(box), title,          FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), s_label_status, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), grid,           FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), s_label_method, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(s_popup), box);
    gtk_widget_show_all(box);

    g_signal_connect(s_popup, "hide", G_CALLBACK(on_popup_hide), NULL);
    g_signal_connect(
        s_popup, "key-press-event", G_CALLBACK(on_popup_key_press_event), NULL
    );
}

static gboolean on_tray_button_press_event(
    G_GNUC_UNUSED GtkWidget* self,
    GdkEventButton*          event,
    G_GNUC_UNUSED gpointer   user_data
)
{
    if (event->type != GDK_BUTTON_PRESS || event->button != GDK_BUTTON_PRIMARY)
    {
        return GDK_EVENT_PROPAGATE;
    }

    if (gtk_widget_get_visible(s_popup))
    {
        gtk_widget_hide(s_popup);
    }
    else if (g_get_monotonic_time() - s_time_hidden > REOPEN_GUARD_US)
    {
        update_status();
        wintc_pt_context_show_popup(s_ctx, s_popup);
    }

    return GDK_EVENT_STOP;
}

//
// TOY
//
static gboolean autodim_enable(
    WinTCPtContext* ctx,
    GError**        error
)
{
    GdkDisplay* display = gdk_display_get_default();

    if (!GDK_IS_X11_DISPLAY(display))
    {
        g_set_error_literal(
            error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
            "Auto Dim needs X11"
        );
        return FALSE;
    }

    s_tray = gtk_event_box_new();

    GtkWidget* icon =
        gtk_image_new_from_icon_name("display-brightness", GTK_ICON_SIZE_MENU);

    gtk_event_box_set_visible_window(GTK_EVENT_BOX(s_tray), FALSE);
    gtk_widget_set_margin_start(icon, 2);
    gtk_widget_set_margin_end(icon, 4);
    gtk_container_add(GTK_CONTAINER(s_tray), icon);
    gtk_widget_show_all(s_tray);

    if (!wintc_pt_context_add_tray_widget(ctx, s_tray))
    {
        gtk_widget_destroy(s_tray);
        s_tray = NULL;

        g_set_error_literal(
            error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
            "the taskbar has no notification area"
        );
        return FALSE;
    }

    s_ctx = ctx;

    gchar* path_css = wintc_pt_context_get_file(ctx, "autodim.css");

    s_css = gtk_css_provider_new();

    gtk_css_provider_load_from_path(s_css, path_css, NULL);
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(),
        GTK_STYLE_PROVIDER(s_css),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION
    );

    g_free(path_css);

    load_settings();
    make_popup();

    g_signal_connect(
        s_tray,
        "button-press-event",
        G_CALLBACK(on_tray_button_press_event),
        NULL
    );

    // A remote session (xrdp) has no monitor of its own - the one at the
    // computer belongs to the session there
    //
    Display* xdisplay = GDK_DISPLAY_XDISPLAY(display);

    if (
        autodim_display_is_remote(xdisplay) &&
        !g_getenv("AUTODIM_ALLOW_REMOTE")
    )
    {
        s_method = METHOD_NONE;
    }
    else
    {
        s_gamma  = autodim_gamma_new(xdisplay);
        s_pool   = g_thread_pool_new(run_job, NULL, 1, TRUE, NULL);
        s_method = METHOD_STARTING;

        if (g_getenv("AUTODIM_NO_DDC"))
        {
            s_method = METHOD_PICTURE;
            s_method_problem = g_strdup("(AUTODIM_NO_DDC is set.)");
        }
        else
        {
            queue_job(JOB_OPEN, 0);
        }
    }

    tick_now();
    s_id_tick = g_timeout_add_seconds(TICK_SECONDS, on_tick, NULL);

    return TRUE;
}

static void autodim_disable(
    G_GNUC_UNUSED WinTCPtContext* ctx
)
{
    g_clear_handle_id(&s_id_tick, g_source_remove);

    if (s_id_settle)
    {
        g_clear_handle_id(&s_id_settle, g_source_remove);
        save_settings();
    }

    // Put back what was there before
    //
    if (s_pool)
    {
        if (s_method == METHOD_MONITOR)
        {
            queue_job(JOB_RESTORE, s_ddc_original);
        }

        g_thread_pool_free(s_pool, FALSE, TRUE);
        s_pool = NULL;
    }

    g_clear_pointer(&s_gamma, autodim_gamma_free);

    if (s_css)
    {
        gtk_style_context_remove_provider_for_screen(
            gdk_screen_get_default(), GTK_STYLE_PROVIDER(s_css)
        );
        g_clear_object(&s_css);
    }

    g_clear_pointer(&s_popup, gtk_widget_destroy);
    g_clear_pointer(&s_method_problem, g_free);
    g_clear_pointer(&s_place, g_free);

    // The host destroys the tray widget
    //
    s_tray           = NULL;
    s_label_status   = NULL;
    s_label_method   = NULL;
    s_ctx            = NULL;
    s_method         = METHOD_STARTING;
    s_ddc_busy       = FALSE;
    s_ddc_last_set   = G_MAXUINT;
    s_ddc_last_write = 0;
    s_manual_hold    = FALSE;
}

const WinTCPtToy* wintc_powertoy_get(void)
{
    static const WinTCPtToy s_toy = {
        WINTC_PT_API_VERSION,
        autodim_enable,
        autodim_disable
    };

    return &s_toy;
}
