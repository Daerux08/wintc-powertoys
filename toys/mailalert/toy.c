#include <gdk/gdkx.h>
#include <gtk/gtk.h>
#include <string.h>

#include "../../lib/powertoys.h"
#include "goa.h"
#include "mailwatch.h"

//
// An envelope in the notification area, and a balloon above it for new mail.
// The balloon is our own window rather than a desktop notification, because
// those disappear by themselves.
//

#define MAX_ROWS     4
#define FLASH_MS     600

// A click this soon after the balloon appears or changes was meant for
// something else
//
#define SETTLE_MS    600

// While the mouse is moving over the balloon, it doesn't change
//
#define STILL_MS     2000

// Opening a mail from here brings up Gmail too, within this time
//
#define OWN_LINK_MS  30000

// Not being able to connect for this long is worth an alert
//
#ifndef STUCK_MS
#define STUCK_MS     (15 * 60 * 1000)
#endif

// Mail keeps pinging this often until it's read, or the user goes to it. It's
// the same whether the balloon is ignored or put away.
//
#ifndef REMIND_SECS
#define REMIND_SECS  (5 * 60)
#define GMAIL_MS     2000         // How often to see if Gmail is in front
#endif

#define LINKEDIN \
    "from:(messaging-digest-noreply@linkedin.com OR " \
    "inmail-hit-reply@linkedin.com OR hit-reply@linkedin.com)"

static const struct
{
    const gchar* id;
    const gchar* label;
    const gchar* filter;
} S_FILTERS[] = {
    {
        "main",
        "Main mail and LinkedIn messages",
        "category:primary OR " LINKEDIN
    },
    { "linkedin", "LinkedIn messages only", LINKEDIN },
    { "all",      "Everything in the inbox", "" }
};

static const gchar* S_CSS =
    ".mailalert-balloon"
    "{"
    "    background-color: #ffffe1;"
    "    background-image: none;"
    "    border: 1px solid #000000;"
    "    color: #000000;"
    "}"
    ".mailalert-balloon label { color: #000000; }"
    ".mailalert-row"
    "{"
    "    background: none;"
    "    border: 1px solid transparent;"
    "    box-shadow: none;"
    "    padding: 4px 6px;"
    "}"
    ".mailalert-row:hover, .mailalert-row:focus"
    "{"
    "    background-color: #fff3b0;"
    "    border-color: #c9b458;"
    "}";

typedef struct _Account
{
    gchar*         address;
    gchar*         path;
    MailWatch*     watch;
    MailWatchState state;
    gchar*         text;     // What's wrong, or NULL
    gboolean       in_front; // Its Gmail is the window in use
    gint64         offline_since; // 0 if it isn't
    gboolean       stuck;         // Offline for long, though the PC is online
    gint64         own_link;      // When we last opened a mail of it
} Account;

typedef struct _Mail
{
    guint    id;
    Account* account;        // NULL for a test alert
    guint32  uid;
    gchar*   from;
    gchar*   subject;
    gchar*   link;
} Mail;

static WinTCPtContext* s_ctx;
static GPtrArray*      s_accounts;
static gboolean        s_listed;      // We know which accounts there are
static GtkWidget*      s_tray;
static GtkWidget*      s_icon;
static GtkWidget*      s_menu;
static GtkWidget*      s_balloon;
static GPtrArray*      s_mail;        // Mail, newest first
static guint           s_flash_id;
static guint           s_remind_id;
static guint           s_gmail_id;
static guint           s_stale_id;    // Waiting for the mouse to change it
static gint64          s_built;       // When the balloon last changed
static gboolean        s_expanded;    // Showing all the mail, not just a few
static const gchar*    s_note;        // Something to say in the next balloon
static gboolean        s_snoozed;     // No balloon until the next ping

static GtkWidget*      s_dialog;
static GtkWidget*      s_window;
static GtkWidget*      s_window_list;
static GtkWidget*      s_window_sign_in;
static GDBusConnection* s_bus;
static GCancellable*   s_cancel;
static guint           s_goa_ids[2];
static guint           s_restart_id;

static void update(void);
static void remind(void);
static void sign_in(void);
static void show_window(void);
static void list_accounts(void);
static gboolean on_restart(gpointer user_data);
static void update_window(void);

//
// SETTINGS
//
static gchar* settings_path(
    const gchar* name
)
{
    g_autofree gchar* dir =
        g_build_filename(g_get_user_config_dir(), "wintc", NULL);

    g_mkdir_with_parents(dir, 0700);

    return g_build_filename(dir, name, NULL);
}

static GKeyFile* settings_load(void)
{
    g_autofree gchar* path = settings_path("mailalert.ini");
    GKeyFile*         file = g_key_file_new();

    g_key_file_load_from_file(file, path, G_KEY_FILE_KEEP_COMMENTS, NULL);

    return file;
}

static gchar* settings_get(
    GKeyFile*    file,
    const gchar* key,
    const gchar* fallback
)
{
    gchar* value = g_key_file_get_string(file, "Mail", key, NULL);

    if (value && *g_strstrip(value))
    {
        return value;
    }

    g_free(value);
    return g_strdup(fallback);
}

static void mail_free(
    Mail* mail
)
{
    g_free(mail->from);
    g_free(mail->subject);
    g_free(mail->link);
    g_free(mail);
}

static void account_free(
    Account* account
)
{
    g_clear_pointer(&(account->watch), mail_watch_stop);
    g_free(account->address);
    g_free(account->path);
    g_free(account->text);
    g_free(account);
}

// Takes away the mail of one account, or with NULL, of all of them. With
// `seen`, the user has been to it, so it won't be told about again either.
//
static void drop_mail(
    Account* account,
    gboolean seen
)
{
    for (guint i = s_mail->len; i > 0; i--)
    {
        Mail* mail = g_ptr_array_index(s_mail, i - 1);

        if (account && mail->account != account)
        {
            continue;
        }

        if (seen && mail->account && mail->account->watch)
        {
            mail_watch_forget(mail->account->watch, mail->uid);
        }

        g_ptr_array_remove_index(s_mail, i - 1);
    }
}

//
// OPENING THINGS
//
static gboolean open_link(
    const gchar* link
)
{
    g_autoptr(GError) error = NULL;

    if (!g_app_info_launch_default_for_uri(link, NULL, &error))
    {
        g_warning("mailalert: %s", error->message);
        s_note = "Couldn't open your browser.";
        return FALSE;
    }

    return TRUE;
}

static void play_sound(void)
{
    const gchar* argv[] = {
        "canberra-gtk-play", "-i", "message-new-email",
        "-d", "New mail", NULL
    };

    // Even with "Enable event sounds" off, as this is all about being noticed
    //
    g_auto(GStrv) env =
        g_environ_setenv(
            g_get_environ(), "CANBERRA_FORCE_EVENT_SOUNDS", "1", TRUE
        );

    g_spawn_async(
        NULL, (gchar**) argv, env,
        G_SPAWN_SEARCH_PATH | G_SPAWN_STDOUT_TO_DEV_NULL |
            G_SPAWN_STDERR_TO_DEV_NULL,
        NULL, NULL, NULL, NULL
    );
}

//
// BALLOON
//
static void add_css(
    GtkWidget* widget,
    gpointer   user_data
)
{
    gtk_style_context_add_provider(
        gtk_widget_get_style_context(widget),
        user_data,
        GTK_STYLE_PROVIDER_PRIORITY_USER
    );

    if (GTK_IS_CONTAINER(widget))
    {
        gtk_container_forall(GTK_CONTAINER(widget), add_css, user_data);
    }
}

static GtkWidget* text_label(
    const gchar* text,
    gboolean     bold
)
{
    GtkWidget* label = gtk_label_new(text);

    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_label_set_width_chars(GTK_LABEL(label), 60);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 60);

    // Bigger than normal text, the point is to be noticed
    //
    PangoAttrList* attrs = pango_attr_list_new();

    pango_attr_list_insert(attrs, pango_attr_scale_new(1.4));

    if (bold)
    {
        pango_attr_list_insert(
            attrs, pango_attr_weight_new(PANGO_WEIGHT_BOLD)
        );
    }

    gtk_label_set_attributes(GTK_LABEL(label), attrs);
    pango_attr_list_unref(attrs);

    return label;
}

static gint64 now_ms(void)
{
    return g_get_monotonic_time() / 1000;
}

static gboolean has_problem(
    Account* account
)
{
    return account->state == MAIL_WATCH_SIGN_IN || account->stuck;
}

static guint count_problems(void)
{
    guint count = 0;

    for (guint i = 0; i < s_accounts->len; i++)
    {
        count += has_problem(g_ptr_array_index(s_accounts, i));
    }

    return count;
}

static gboolean only_test(void)
{
    return
        s_mail->len == 1 && !count_problems() &&
        !((Mail*) g_ptr_array_index(s_mail, 0))->account;
}

// Clicks in the balloon only count once it has been there for a moment
//
static gboolean too_soon(void)
{
    return now_ms() - s_built < SETTLE_MS;
}

static void close_balloon(void)
{
    g_clear_handle_id(&s_stale_id, g_source_remove);
    g_clear_pointer(&s_balloon, gtk_widget_destroy);
}

static void on_row_clicked(
    GtkWidget*             row,
    G_GNUC_UNUSED gpointer user_data
)
{
    guint id = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(row), "id"));

    if (too_soon())
    {
        return;
    }

    for (guint i = 0; i < s_mail->len; i++)
    {
        Mail* mail = g_ptr_array_index(s_mail, i);

        if (mail->id != id)
        {
            continue;
        }

        if (!mail->link || open_link(mail->link))
        {
            if (mail->account)
            {
                mail->account->own_link = now_ms();
            }
            if (mail->account && mail->account->watch)
            {
                mail_watch_forget(mail->account->watch, mail->uid);
            }

            g_ptr_array_remove_index(s_mail, i);
        }
        break;
    }

    close_balloon();
    update();
}

// Opens the inbox of every account that has new mail, or just Gmail
//
static void on_open_mail(void)
{
    gboolean any = FALSE;

    for (guint i = 0; i < s_accounts->len; i++)
    {
        Account* account = g_ptr_array_index(s_accounts, i);
        gboolean has     = FALSE;

        for (guint j = 0; j < s_mail->len; j++)
        {
            has |= ((Mail*) g_ptr_array_index(s_mail, j))->account == account;
        }

        if (has)
        {
            g_autofree gchar* user =
                g_uri_escape_string(account->address, NULL, FALSE);
            g_autofree gchar* link =
                g_strdup_printf(
                    "https://mail.google.com/mail/?authuser=%s", user
                );

            if (open_link(link))
            {
                drop_mail(account, TRUE);
            }
            any = TRUE;
        }
    }

    if (!any)
    {
        open_link("https://mail.google.com/");
    }

    close_balloon();
    update();
}

static void on_balloon_open_mail(void)
{
    if (!too_soon())
    {
        on_open_mail();
    }
}

static void end_test(void)
{
    for (guint i = s_mail->len; i > 0; i--)
    {
        if (!((Mail*) g_ptr_array_index(s_mail, i - 1))->account)
        {
            g_ptr_array_remove_index(s_mail, i - 1);
        }
    }

    close_balloon();
    update();
}

static void on_end_test(void)
{
    if (!too_soon())
    {
        end_test();
    }
}

static gboolean on_test_press(void)
{
    on_end_test();

    return GDK_EVENT_STOP;
}

static void on_show_all(void)
{
    if (!too_soon())
    {
        s_expanded = TRUE;
        close_balloon();
        update();
    }
}

static void on_remind_me(void)
{
    if (too_soon())
    {
        return;
    }

    s_snoozed = TRUE;
    remind();
    update();
}

static void on_problem_clicked(
    GtkWidget*             row,
    G_GNUC_UNUSED gpointer user_data
)
{
    if (too_soon())
    {
        return;
    }

    // Out of the way of the window that opens. It's back in a while if the
    // problem is still there.
    //
    gboolean signing_in =
        GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "sign-in"));

    on_remind_me();

    if (signing_in)
    {
        sign_in();
    }
    else
    {
        show_window();
    }
}

static void on_balloon_size_allocate(
    GtkWidget*             balloon,
    GtkAllocation*         size,
    G_GNUC_UNUSED gpointer user_data
)
{
    GdkWindow*   taskbar =
        gtk_widget_get_window(GTK_WIDGET(wintc_pt_context_get_window(s_ctx)));
    GdkDisplay*  display = gdk_display_get_default();
    GdkMonitor*  monitor =
        taskbar ? gdk_display_get_monitor_at_window(display, taskbar)
                : gdk_display_get_primary_monitor(display);
    GdkRectangle area;

    gdk_monitor_get_workarea(monitor, &area);
    gtk_window_move(
        GTK_WINDOW(balloon),
        area.x + area.width  - size->width  - 8,
        area.y + area.height - size->height - 8
    );
}

// If the mouse is on the balloon, and in use
//
static gboolean mouse_busy(void)
{
    static gint   s_x, s_y;
    static gint64 s_moved;

    GdkWindow*      window = gtk_widget_get_window(s_balloon);
    GdkSeat*        seat   =
        gdk_display_get_default_seat(gdk_display_get_default());
    GdkModifierType mask   = 0;
    gint            x      = -1;
    gint            y      = -1;

    if (!window || !seat)
    {
        return FALSE;
    }

    gdk_window_get_device_position(
        window, gdk_seat_get_pointer(seat), &x, &y, &mask
    );

    if (x != s_x || y != s_y)
    {
        s_x     = x;
        s_y     = y;
        s_moved = now_ms();
    }

    return
        x >= 0 && x < gdk_window_get_width(window) &&
        y >= 0 && y < gdk_window_get_height(window) &&
        ((mask & GDK_BUTTON1_MASK) || now_ms() - s_moved < STILL_MS);
}

static gboolean on_stale(
    G_GNUC_UNUSED gpointer user_data
)
{
    if (mouse_busy())
    {
        return G_SOURCE_CONTINUE;
    }

    s_stale_id = 0;
    close_balloon();
    update();

    return G_SOURCE_REMOVE;
}

static GtkWidget* add_row(
    GtkWidget*   box,
    const gchar* first,
    const gchar* second,
    const gchar* third
)
{
    GtkWidget* row   = gtk_button_new();
    GtkWidget* lines = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);

    gtk_box_pack_start(GTK_BOX(lines), text_label(first,  TRUE),  FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(lines), text_label(second, FALSE), FALSE, FALSE, 0);

    if (third)
    {
        GtkWidget* label = gtk_label_new(third);

        gtk_label_set_xalign(GTK_LABEL(label), 0);
        gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_MIDDLE);
        gtk_box_pack_start(GTK_BOX(lines), label, FALSE, FALSE, 0);
    }

    gtk_container_add(GTK_CONTAINER(row), lines);
    gtk_style_context_add_class(
        gtk_widget_get_style_context(row), "mailalert-row"
    );
    gtk_widget_set_tooltip_text(row, second);
    gtk_box_pack_start(GTK_BOX(box), row, FALSE, FALSE, 0);

    return row;
}

static void add_button(
    GtkWidget*   box,
    const gchar* label,
    GCallback    callback
)
{
    GtkWidget* button = gtk_button_new_with_label(label);

    g_signal_connect(button, "clicked", callback, NULL);
    gtk_box_pack_start(GTK_BOX(box), button, FALSE, FALSE, 0);
}

static gchar* balloon_title(
    guint problems
)
{
    guint count = 0;

    for (guint i = 0; i < s_mail->len; i++)
    {
        count += ((Mail*) g_ptr_array_index(s_mail, i))->account != NULL;
    }

    if (count)
    {
        return
            count == 1 ? g_strdup("You have new mail")
                       : g_strdup_printf("You have %u new mails", count);
    }

    return g_strdup(problems ? "Mail Alert isn't working" : "Test alert");
}

static void show_balloon(void)
{
    guint problems = count_problems();

    if ((!s_mail->len && !problems) || s_snoozed)
    {
        close_balloon();
        s_expanded = FALSE;
        return;
    }

    // Don't swap what's under the mouse just as it's about to click
    //
    if (s_balloon && mouse_busy())
    {
        if (!s_stale_id)
        {
            s_stale_id = g_timeout_add(200, on_stale, NULL);
        }
        return;
    }

    close_balloon();

    GtkWidget* window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    GtkWidget* box    = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    GtkWidget* head   = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWindow* win    = GTK_WINDOW(window);
    gboolean   test   = only_test();

    gtk_window_set_title(win, "New mail");
    gtk_window_set_type_hint(win, GDK_WINDOW_TYPE_HINT_NOTIFICATION);
    gtk_window_set_decorated(win, FALSE);
    gtk_window_set_resizable(win, FALSE);
    gtk_window_set_keep_above(win, TRUE);
    gtk_window_set_accept_focus(win, FALSE);
    gtk_window_set_focus_on_map(win, FALSE);
    gtk_window_set_skip_taskbar_hint(win, TRUE);
    gtk_window_set_skip_pager_hint(win, TRUE);
    gtk_window_stick(win);
    gtk_style_context_add_class(
        gtk_widget_get_style_context(window), "mailalert-balloon"
    );
    gtk_container_set_border_width(GTK_CONTAINER(box), 16);

    g_autofree gchar* title = balloon_title(problems);

    gtk_box_pack_start(
        GTK_BOX(head),
        gtk_image_new_from_icon_name(
            s_mail->len ? "mail-unread" : "dialog-warning",
            GTK_ICON_SIZE_DIALOG
        ),
        FALSE, FALSE, 0
    );
    gtk_box_pack_start(GTK_BOX(head), text_label(title, TRUE), TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(box), head, FALSE, FALSE, 0);

    if (s_note)
    {
        gtk_box_pack_start(
            GTK_BOX(box), text_label(s_note, FALSE), FALSE, FALSE, 0
        );
        s_note = NULL;
    }

    for (guint i = 0; i < s_accounts->len; i++)
    {
        Account* account = g_ptr_array_index(s_accounts, i);

        if (!has_problem(account))
        {
            continue;
        }

        gboolean          signed_out = account->state == MAIL_WATCH_SIGN_IN;
        g_autofree gchar* what       =
            g_strdup_printf("No alerts for %s", account->address);
        GtkWidget*        row        =
            add_row(
                box, what,
                signed_out ?
                    "You were signed out of Google. Click to sign in again." :
                    "It can't connect to Gmail. It keeps trying.",
                NULL
            );

        g_object_set_data(
            G_OBJECT(row), "sign-in", GINT_TO_POINTER(signed_out)
        );
        g_signal_connect(row, "clicked", G_CALLBACK(on_problem_clicked), NULL);
    }

    // All of it can be too tall for the screen, so that scrolls
    //
    GtkWidget* list = box;

    if (s_expanded && s_mail->len > MAX_ROWS)
    {
        GtkWidget* scroll = gtk_scrolled_window_new(NULL, NULL);

        list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_scrolled_window_set_policy(
            GTK_SCROLLED_WINDOW(scroll),
            GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC
        );
        gtk_scrolled_window_set_overlay_scrolling(
            GTK_SCROLLED_WINDOW(scroll), FALSE
        );
        gtk_scrolled_window_set_propagate_natural_height(
            GTK_SCROLLED_WINDOW(scroll), TRUE
        );
        gtk_scrolled_window_set_max_content_height(
            GTK_SCROLLED_WINDOW(scroll), 400
        );
        gtk_container_add(GTK_CONTAINER(scroll), list);
        gtk_box_pack_start(GTK_BOX(box), scroll, FALSE, FALSE, 0);
    }

    for (
        guint i = 0;
        i < s_mail->len && (i < MAX_ROWS || s_expanded);
        i++
    )
    {
        Mail*             item = g_ptr_array_index(s_mail, i);
        g_autofree gchar* to   =
            s_accounts->len > 1 && item->account ?
                g_strdup_printf("to %s", item->account->address) : NULL;
        GtkWidget*        row  = add_row(list, item->from, item->subject, to);

        g_object_set_data(G_OBJECT(row), "id", GUINT_TO_POINTER(item->id));
        g_signal_connect(row, "clicked", G_CALLBACK(on_row_clicked), NULL);
    }

    GtkWidget* buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);

    gtk_widget_set_halign(buttons, GTK_ALIGN_END);

    if (s_mail->len > MAX_ROWS && !s_expanded)
    {
        g_autofree gchar* more =
            g_strdup_printf("Show %u more", s_mail->len - MAX_ROWS);

        add_button(buttons, more, G_CALLBACK(on_show_all));
    }
    if (test)
    {
        add_button(buttons, "End test", G_CALLBACK(on_end_test));
        gtk_widget_add_events(window, GDK_BUTTON_PRESS_MASK);
        g_signal_connect(
            window, "button-press-event", G_CALLBACK(on_test_press), NULL
        );
    }
    else if (s_mail->len)
    {
        add_button(buttons, "Open Gmail", G_CALLBACK(on_balloon_open_mail));
    }

    add_button(buttons, "Remind me in 5 min", G_CALLBACK(on_remind_me));
    gtk_box_pack_start(GTK_BOX(box), buttons, FALSE, FALSE, 0);

    gtk_container_add(GTK_CONTAINER(window), box);

    GtkCssProvider* css = gtk_css_provider_new();

    gtk_css_provider_load_from_data(css, S_CSS, -1, NULL);
    add_css(window, css);
    g_object_unref(css);

    g_signal_connect(
        window, "size-allocate", G_CALLBACK(on_balloon_size_allocate), NULL
    );
    g_signal_connect(
        window, "delete-event", G_CALLBACK(gtk_true), NULL
    );

    s_balloon = window;
    s_built   = now_ms();
    gtk_widget_show_all(window);
}

//
// ENVELOPE
//
static gboolean on_flash(
    G_GNUC_UNUSED gpointer user_data
)
{
    gtk_widget_set_opacity(
        s_icon, gtk_widget_get_opacity(s_icon) < 1.0 ? 1.0 : 0.25
    );

    return G_SOURCE_CONTINUE;
}

static gboolean on_remind(
    G_GNUC_UNUSED gpointer user_data
)
{
    s_remind_id = 0;
    s_snoozed   = FALSE;

    remind();
    update();
    play_sound();

    return G_SOURCE_REMOVE;
}

// Pings again in REMIND_SECS from now
//
static void remind(void)
{
    g_clear_handle_id(&s_remind_id, g_source_remove);
    s_remind_id = g_timeout_add_seconds(REMIND_SECS, on_remind, NULL);
}

// The title of the window in use. For a browser that has the page's title in
// it: "Inbox (2) - me@gmail.com - Gmail - Microsoft Edge".
//
static gchar* front_title(void)
{
    GdkDisplay*   display = gdk_display_get_default();
    GdkAtom       utf8    = gdk_atom_intern_static_string("UTF8_STRING");
    GdkAtom       type;
    gint          format;
    gint          len     = 0;
    guchar*       title   = NULL;
    gchar*        text    = NULL;

    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    GdkWindow* window =
        gdk_screen_get_active_window(gdk_display_get_default_screen(display));
    G_GNUC_END_IGNORE_DEPRECATIONS

    if (!window)
    {
        return NULL;
    }

    // The window may close at any moment
    //
    gdk_x11_display_error_trap_push(display);

    if (
        gdk_property_get(
            window, gdk_atom_intern_static_string("_NET_WM_NAME"), utf8,
            0, 4096, FALSE, &type, &format, &len, &title
        ) && title
    )
    {
        text = g_strndup((const gchar*) title, len);
    }

    gdk_x11_display_error_trap_pop_ignored(display);
    g_free(title);
    g_object_unref(window);

    return text;
}

// Work and school accounts have the company's name and "Mail" instead of
// "Gmail"
//
static gboolean is_gmail_of(
    const gchar* title,
    Account*     account
)
{
    const gchar* at = title ? strstr(title, account->address) : NULL;

    // Not the end of a longer address, like x@gmail.com in alex@gmail.com
    //
    while (
        at && at != title &&
        (g_ascii_isalnum(at[-1]) || strchr("._%+-", at[-1]))
    )
    {
        at = strstr(at + 1, account->address);
    }

    return at && (strstr(title, "Gmail") || strstr(title, " Mail"));
}

// Only switching to Gmail counts. If it was in front all along, the user may
// not even be at the PC.
//
static gboolean on_check_gmail(
    G_GNUC_UNUSED gpointer user_data
)
{
    g_autofree gchar* title = front_title();
    guint             count = s_mail->len;

    for (guint i = 0; i < s_accounts->len; i++)
    {
        Account* account = g_ptr_array_index(s_accounts, i);
        gboolean before  = account->in_front;

        account->in_front = is_gmail_of(title, account);

        if (!account->in_front || before)
        {
            continue;
        }

        // The mail that was just opened from the balloon isn't a visit to the
        // inbox, the rest still hasn't been seen
        //
        if (account->own_link && now_ms() - account->own_link < OWN_LINK_MS)
        {
            account->own_link = 0;
        }
        else
        {
            drop_mail(account, TRUE);
        }
    }

    if (s_mail->len != count)
    {
        update();
    }

    return G_SOURCE_CONTINUE;
}

static gchar* account_status(
    Account* account
)
{
    switch (account->state)
    {
        case MAIL_WATCH_OK:
            return g_strdup("Working");

        case MAIL_WATCH_OFFLINE:
            return g_strdup("No connection, trying again");

        case MAIL_WATCH_SIGN_IN:
            return g_strdup("Off. You need to sign in to Google again.");

        default:
            return g_strdup("Connecting...");
    }
}

// Brings the envelope and balloon in line with the mail and the connection
//
static void update(void)
{
    g_autoptr(GString) tip      = g_string_new(NULL);
    const gchar*       icon     = "internet-mail";
    guint              problems = count_problems();
    gboolean           alert    = s_mail->len || problems;

    if (s_listed && !s_accounts->len)
    {
        icon = "dialog-warning";
        g_string_append(
            tip,
            "Mail Alert is off: you're not signed in to Google.\n"
            "Click to set it up."
        );
    }
    else
    {
        if (s_mail->len)
        {
            g_string_append_printf(tip, "New mail: %u", s_mail->len);
        }
        else
        {
            g_string_append(tip, "Mail Alert");
        }

        for (guint i = 0; i < s_accounts->len; i++)
        {
            Account*          account = g_ptr_array_index(s_accounts, i);
            g_autofree gchar* status  = account_status(account);

            g_string_append_printf(tip, "\n%s: %s", account->address, status);

            if (
                account->state == MAIL_WATCH_SIGN_IN ||
                account->state == MAIL_WATCH_OFFLINE
            )
            {
                icon = "dialog-warning";
            }
        }
    }

    if (s_mail->len)
    {
        icon = "mail-unread";
    }

    gtk_image_set_from_icon_name(GTK_IMAGE(s_icon), icon, GTK_ICON_SIZE_MENU);

    if (alert && !s_flash_id)
    {
        s_flash_id = g_timeout_add(FLASH_MS, on_flash, NULL);
    }
    else if (!alert)
    {
        g_clear_handle_id(&s_flash_id,  g_source_remove);
        g_clear_handle_id(&s_remind_id, g_source_remove);
        s_snoozed = FALSE;
        gtk_widget_set_opacity(s_icon, 1.0);
    }

    if (s_mail->len && !s_gmail_id)
    {
        g_autofree gchar* title = front_title();

        for (guint i = 0; i < s_accounts->len; i++)
        {
            Account* account = g_ptr_array_index(s_accounts, i);

            account->in_front = is_gmail_of(title, account);
        }

        s_gmail_id = g_timeout_add(GMAIL_MS, on_check_gmail, NULL);
    }
    else if (!s_mail->len)
    {
        g_clear_handle_id(&s_gmail_id, g_source_remove);
    }

    show_balloon();

    // It would cover the balloon's buttons
    //
    gtk_widget_set_tooltip_text(s_tray, s_balloon ? NULL : tip->str);
}

// Something new to tell about
//
static void ping(void)
{
    s_snoozed = FALSE;
    remind();
    update();
    play_sound();
}

static void add_mail(
    Account*     account,
    guint32      uid,
    const gchar* from,
    const gchar* subject,
    const gchar* link
)
{
    static guint s_last_id;
    Mail*        mail = g_new0(Mail, 1);

    mail->id      = ++s_last_id;
    mail->account = account;
    mail->uid     = uid;
    mail->from    = g_strdup(from);
    mail->subject = g_strdup(subject);
    mail->link    = g_strdup(link);

    g_ptr_array_insert(s_mail, 0, mail);
    ping();
}

static Mail* find_mail(
    Account* account,
    guint32  uid
)
{
    for (guint i = 0; i < s_mail->len; i++)
    {
        Mail* mail = g_ptr_array_index(s_mail, i);

        if (mail->account == account && mail->uid == uid)
        {
            return mail;
        }
    }

    return NULL;
}

static void on_new_mail(
    const MailItem* item,
    gpointer        user_data
)
{
    // Unread mail is told about again when the connection is set up anew
    //
    if (!find_mail(user_data, item->uid))
    {
        add_mail(user_data, item->uid, item->from, item->subject, item->link);
    }
}

static void on_read_mail(
    guint32  uid,
    gpointer user_data
)
{
    Mail* mail = find_mail(user_data, uid);

    if (mail)
    {
        g_ptr_array_remove(s_mail, mail);
        update();
    }
}

static void on_state(
    MailWatchState state,
    const gchar*   text,
    gpointer       user_data
)
{
    Account* account = user_data;
    gboolean changed = account->state != state;
    gboolean problem = has_problem(account);

    account->state = state;
    g_free(account->text);
    account->text = g_strdup(text);

    // This is called again after every try. If the PC itself is offline, the
    // user knows.
    //
    if (state != MAIL_WATCH_OFFLINE)
    {
        account->offline_since = 0;
        account->stuck         = FALSE;
    }
    else if (!account->offline_since)
    {
        account->offline_since = now_ms();
    }
    else
    {
        account->stuck =
            now_ms() - account->offline_since >= STUCK_MS &&
            g_network_monitor_get_network_available(
                g_network_monitor_get_default()
            );
    }

    update_window();

    // Nothing else would tell that there are no alerts any more
    //
    if (has_problem(account) && !problem)
    {
        ping();
    }
    else if (changed || has_problem(account) != problem)
    {
        update();
    }
}

static void start_watch(
    Account* account
)
{
    g_autoptr(GKeyFile) file    = settings_load();
    g_autofree gchar*   which   = settings_get(file, "Show", "main");
    g_autofree gchar*   port    = settings_get(file, "Port", "993");
    MailConfig*         config  = g_new0(MailConfig, 1);

    g_clear_pointer(&(account->watch), mail_watch_stop);

    config->host       = settings_get(file, "Host", "imap.gmail.com");
    config->port       = (guint16) g_ascii_strtoull(port, NULL, 10);
    config->tls        = TRUE;
    config->account    = g_strdup(account->address);
    config->path       = g_strdup(account->path);
    config->filter     = settings_get(file, "Filter", NULL);
    config->state_file = settings_path("mailalert-state.ini");

    for (guint i = 0; !config->filter && i < G_N_ELEMENTS(S_FILTERS); i++)
    {
        if (g_str_equal(which, S_FILTERS[i].id))
        {
            config->filter = g_strdup(S_FILTERS[i].filter);
        }
    }

    account->watch =
        mail_watch_start(
            config, on_state, on_new_mail, on_read_mail, account
        );

    mail_config_free(config);
}

//
// SIGNING IN
//
// Starts watching accounts that are new, and stops for those that are gone
//
static void on_accounts_listed(
    GObject*               bus,
    GAsyncResult*          result,
    G_GNUC_UNUSED gpointer user_data
)
{
    g_autoptr(GError)    error = NULL;
    g_autoptr(GVariant)  reply =
        g_dbus_connection_call_finish(G_DBUS_CONNECTION(bus), result, &error);
    g_autoptr(GPtrArray) found = NULL;

    if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
    {
        return;
    }

    if (reply)
    {
        found = mail_accounts_parse(reply);
    }
    else if (
        g_error_matches(error, G_DBUS_ERROR, G_DBUS_ERROR_SERVICE_UNKNOWN)
    )
    {
        // Not installed is the same as not signed in
        //
        found = g_ptr_array_new();
    }
    else
    {
        g_warning("mailalert: %s", error->message);
        g_clear_handle_id(&s_restart_id, g_source_remove);
        s_restart_id = g_timeout_add_seconds(30, on_restart, NULL);
        return;
    }

    s_listed = TRUE;

    for (guint i = s_accounts->len; i > 0; i--)
    {
        Account* account = g_ptr_array_index(s_accounts, i - 1);
        gboolean still   = FALSE;

        for (guint j = 0; j < found->len; j++)
        {
            MailAccount* f = g_ptr_array_index(found, j);

            still |=
                g_str_equal(f->path,    account->path) &&
                g_str_equal(f->address, account->address);
        }

        if (!still)
        {
            drop_mail(account, FALSE);
            g_ptr_array_remove_index(s_accounts, i - 1);
        }
        else if (account->state == MAIL_WATCH_SIGN_IN)
        {
            start_watch(account);
        }
    }

    for (guint j = 0; j < found->len; j++)
    {
        MailAccount* f     = g_ptr_array_index(found, j);
        gboolean     known = FALSE;

        for (guint i = 0; i < s_accounts->len; i++)
        {
            Account* account = g_ptr_array_index(s_accounts, i);

            known |= g_str_equal(f->address, account->address);
        }

        if (!known)
        {
            Account* account = g_new0(Account, 1);

            account->address = g_strdup(f->address);
            account->path    = g_strdup(f->path);
            g_ptr_array_add(s_accounts, account);
            start_watch(account);
        }
    }

    update_window();
    update();
}

static void list_accounts(void)
{
    if (!s_bus)
    {
        return;
    }

    g_dbus_connection_call(
        s_bus, GOA_NAME, GOA_PATH,
        "org.freedesktop.DBus.ObjectManager", "GetManagedObjects",
        NULL, G_VARIANT_TYPE("(a{oa{sa{sv}}})"),
        G_DBUS_CALL_FLAGS_NONE, -1, s_cancel, on_accounts_listed, NULL
    );
}

static gboolean on_restart(
    G_GNUC_UNUSED gpointer user_data
)
{
    s_restart_id = 0;
    list_accounts();

    return G_SOURCE_REMOVE;
}

// An account was added, removed or signed in to again. Those come in bursts.
//
static void on_accounts_changed(
    G_GNUC_UNUSED GDBusConnection* bus,
    G_GNUC_UNUSED const gchar*     sender,
    G_GNUC_UNUSED const gchar*     path,
    G_GNUC_UNUSED const gchar*     iface,
    const gchar*                   signal,
    GVariant*                      params,
    G_GNUC_UNUSED gpointer         user_data
)
{
    if (g_str_equal(signal, "PropertiesChanged"))
    {
        g_autoptr(GVariant) changed   = g_variant_get_child_value(params, 1);
        gboolean            attention = TRUE;

        g_variant_lookup(changed, "AttentionNeeded", "b", &attention);

        if (attention)
        {
            return;
        }
    }

    g_clear_handle_id(&s_restart_id, g_source_remove);
    s_restart_id = g_timeout_add_seconds(2, on_restart, NULL);
}

static void watch_accounts(void)
{
    s_bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);

    if (!s_bus)
    {
        return;
    }

    const gchar* ifaces[] = {
        "org.freedesktop.DBus.ObjectManager",
        "org.freedesktop.DBus.Properties"
    };

    for (guint i = 0; i < G_N_ELEMENTS(ifaces); i++)
    {
        s_goa_ids[i] =
            g_dbus_connection_signal_subscribe(
                s_bus, GOA_NAME, ifaces[i], NULL, NULL, NULL,
                G_DBUS_SIGNAL_FLAGS_NONE, on_accounts_changed, NULL, NULL
            );
    }
}

static void sign_in(void)
{
    const gchar*      argv[] = { "gnome-online-accounts-gtk", NULL };
    g_autoptr(GError) error  = NULL;

    if (
        g_spawn_async(
            NULL, (gchar**) argv, NULL, G_SPAWN_SEARCH_PATH,
            NULL, NULL, NULL, &error
        ) || s_dialog
    )
    {
        return;
    }

    s_dialog =
        gtk_message_dialog_new(
            NULL, 0, GTK_MESSAGE_WARNING, GTK_BUTTONS_OK,
            "Online Accounts is not installed, and Mail Alert needs it to "
            "sign in to Google.\n\nInstall it with:\n"
            "sudo apt install gnome-online-accounts-gtk"
        );
    gtk_window_set_title(GTK_WINDOW(s_dialog), "Mail Alert");
    gtk_window_set_position(GTK_WINDOW(s_dialog), GTK_WIN_POS_CENTER);
    g_signal_connect(
        s_dialog, "response", G_CALLBACK(gtk_widget_destroy), NULL
    );
    g_signal_connect(
        s_dialog, "destroy", G_CALLBACK(gtk_widget_destroyed), &s_dialog
    );
    gtk_widget_show_all(s_dialog);
}

//
// MENU AND CLICKS
//
static void on_test(void)
{
    end_test();
    add_mail(
        NULL, 0, "This is a test",
        "It comes back every 5 minutes until you click it.", NULL
    );
}

//
// WINDOW
//
static void destroy_child(
    GtkWidget*             child,
    G_GNUC_UNUSED gpointer user_data
)
{
    gtk_widget_destroy(child);
}

static void update_window(void)
{
    if (!s_window)
    {
        return;
    }

    gboolean signed_out = FALSE;

    gtk_container_foreach(
        GTK_CONTAINER(s_window_list), destroy_child, NULL
    );

    for (guint i = 0; i < s_accounts->len; i++)
    {
        Account*          account = g_ptr_array_index(s_accounts, i);
        g_autofree gchar* status  = account_status(account);
        gboolean          bad     =
            account->state == MAIL_WATCH_SIGN_IN ||
            account->state == MAIL_WATCH_OFFLINE;
        GtkWidget*        name    = gtk_label_new(account->address);
        GtkWidget*        label   = gtk_label_new(status);

        signed_out |= account->state == MAIL_WATCH_SIGN_IN;
        gtk_widget_set_tooltip_text(label, account->text);
        gtk_label_set_xalign(GTK_LABEL(name),  0);
        gtk_label_set_xalign(GTK_LABEL(label), 0);
        gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
        gtk_label_set_max_width_chars(GTK_LABEL(label), 36);
        gtk_grid_attach(
            GTK_GRID(s_window_list),
            gtk_image_new_from_icon_name(
                bad ? "dialog-warning" : "internet-mail", GTK_ICON_SIZE_MENU
            ),
            0, i, 1, 1
        );
        gtk_grid_attach(GTK_GRID(s_window_list), name,  1, i, 1, 1);
        gtk_grid_attach(GTK_GRID(s_window_list), label, 2, i, 1, 1);
    }

    if (!s_accounts->len)
    {
        gtk_grid_attach(
            GTK_GRID(s_window_list),
            gtk_label_new(
                s_listed ? "Off. You're not signed in to Google."
                         : "Looking for your Google accounts..."
            ),
            0, 0, 1, 1
        );
    }

    gtk_widget_show_all(s_window_list);
    gtk_button_set_label(
        GTK_BUTTON(s_window_sign_in),
        signed_out ? "_Sign in again..." :
        s_accounts->len ? "_Add or remove accounts..."
                        : "_Sign in to Google..."
    );
}

static void on_filter_changed(
    GtkComboBox*           combo,
    G_GNUC_UNUSED gpointer user_data
)
{
    g_autoptr(GKeyFile) file  = settings_load();
    g_autoptr(GError)   error = NULL;
    g_autofree gchar*   path  = settings_path("mailalert.ini");

    g_key_file_set_string(
        file, "Mail", "Show", gtk_combo_box_get_active_id(combo)
    );

    if (!g_key_file_save_to_file(file, path, &error))
    {
        g_warning("mailalert: %s", error->message);
    }

    for (guint i = 0; i < s_accounts->len; i++)
    {
        start_watch(g_ptr_array_index(s_accounts, i));
    }
}

static gboolean on_window_key(
    GtkWidget*             window,
    GdkEventKey*           event,
    G_GNUC_UNUSED gpointer user_data
)
{
    if (event->keyval != GDK_KEY_Escape)
    {
        return GDK_EVENT_PROPAGATE;
    }

    gtk_widget_destroy(window);

    return GDK_EVENT_STOP;
}

static void show_window(void)
{
    if (s_window)
    {
        gtk_window_present_with_time(
            GTK_WINDOW(s_window), gtk_get_current_event_time()
        );
        return;
    }

    g_autoptr(GKeyFile) file  = settings_load();
    g_autofree gchar*   which = settings_get(file, "Show", "main");
    GtkWidget*          grid  = gtk_grid_new();
    GtkWidget*          label = gtk_label_new("Tell me about:");
    GtkWidget*          combo = gtk_combo_box_text_new();
    GtkWidget*          row   = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    GtkWidget*          test  = gtk_button_new_with_mnemonic("Show a _test alert");
    GtkWidget*          open  = gtk_button_new_with_mnemonic("_Open Gmail");

    s_window         = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    s_window_list    = gtk_grid_new();
    s_window_sign_in = gtk_button_new_with_mnemonic("");

    gtk_window_set_title(GTK_WINDOW(s_window), "Mail Alert");
    gtk_window_set_icon_name(GTK_WINDOW(s_window), "internet-mail");
    gtk_window_set_position(GTK_WINDOW(s_window), GTK_WIN_POS_CENTER);
    gtk_window_set_resizable(GTK_WINDOW(s_window), FALSE);

    for (guint i = 0; i < G_N_ELEMENTS(S_FILTERS); i++)
    {
        gtk_combo_box_text_append(
            GTK_COMBO_BOX_TEXT(combo), S_FILTERS[i].id, S_FILTERS[i].label
        );
    }
    gtk_combo_box_set_active_id(GTK_COMBO_BOX(combo), which);

    gtk_grid_set_row_spacing(GTK_GRID(s_window_list), 6);
    gtk_grid_set_column_spacing(GTK_GRID(s_window_list), 10);
    gtk_label_set_xalign(GTK_LABEL(label), 0);
    gtk_widget_set_hexpand(combo, TRUE);

    gtk_box_pack_start(GTK_BOX(row), s_window_sign_in, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), test,             FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(row), open,             FALSE, FALSE, 0);

    gtk_container_set_border_width(GTK_CONTAINER(grid), 16);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 14);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_grid_attach(GTK_GRID(grid), s_window_list,   0, 0, 2, 1);
    gtk_grid_attach(GTK_GRID(grid), label,           0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), combo,           1, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), row,             0, 2, 2, 1);
    gtk_container_add(GTK_CONTAINER(s_window), grid);

    // Scrolling past it shouldn't quietly change what there are alerts for
    //
    g_signal_connect(combo, "scroll-event", G_CALLBACK(gtk_true), NULL);
    g_signal_connect(
        s_window, "key-press-event", G_CALLBACK(on_window_key), NULL
    );
    g_signal_connect(combo, "changed", G_CALLBACK(on_filter_changed), NULL);
    g_signal_connect(s_window_sign_in, "clicked", G_CALLBACK(sign_in), NULL);
    g_signal_connect(test, "clicked", G_CALLBACK(on_test), NULL);
    g_signal_connect(open, "clicked", G_CALLBACK(on_open_mail), NULL);
    g_signal_connect(
        s_window, "destroy", G_CALLBACK(gtk_widget_destroyed), &s_window
    );

    update_window();
    gtk_widget_show_all(s_window);
}

static gboolean on_tray_press(
    G_GNUC_UNUSED GtkWidget* tray,
    GdkEventButton*          event,
    G_GNUC_UNUSED gpointer   user_data
)
{
    if (event->type != GDK_BUTTON_PRESS)
    {
        return GDK_EVENT_PROPAGATE;
    }

    if (event->button == GDK_BUTTON_SECONDARY)
    {
        gtk_menu_popup_at_widget(
            GTK_MENU(s_menu), s_tray,
            GDK_GRAVITY_NORTH_WEST, GDK_GRAVITY_SOUTH_WEST,
            (GdkEvent*) event
        );
        return GDK_EVENT_STOP;
    }

    if (event->button != GDK_BUTTON_PRIMARY)
    {
        return GDK_EVENT_PROPAGATE;
    }

    if (s_mail->len || count_problems())
    {
        s_snoozed = FALSE;
        remind();
        update();
    }
    else
    {
        show_window();
    }

    return GDK_EVENT_STOP;
}

static void add_menu_item(
    const gchar* label,
    GCallback    callback
)
{
    GtkWidget* item = gtk_menu_item_new_with_mnemonic(label);

    g_signal_connect(item, "activate", callback, NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(s_menu), item);
    gtk_widget_show(item);
}

//
// TOY
//
static void mailalert_disable(
    G_GNUC_UNUSED WinTCPtContext* ctx
)
{
    g_clear_handle_id(&s_flash_id,   g_source_remove);
    g_clear_handle_id(&s_remind_id,  g_source_remove);
    g_clear_handle_id(&s_restart_id, g_source_remove);
    g_clear_handle_id(&s_gmail_id,   g_source_remove);
    s_snoozed = FALSE;

    for (guint i = 0; s_bus && i < G_N_ELEMENTS(s_goa_ids); i++)
    {
        g_dbus_connection_signal_unsubscribe(s_bus, s_goa_ids[i]);
    }

    g_cancellable_cancel(s_cancel);
    g_clear_object(&s_cancel);
    g_clear_object(&s_bus);

    if (s_dialog)
    {
        gtk_widget_destroy(s_dialog);
    }
    if (s_window)
    {
        gtk_widget_destroy(s_window);
    }

    close_balloon();
    s_expanded = FALSE;
    g_clear_pointer(&s_mail,       g_ptr_array_unref);
    g_clear_pointer(&s_accounts,   g_ptr_array_unref);
    s_listed = FALSE;

    // The host destroys the envelope, and the menu attached to it
    //
    s_tray = NULL;
    s_icon = NULL;
    s_menu = NULL;
    s_ctx  = NULL;
}

static gboolean mailalert_enable(
    WinTCPtContext* ctx,
    GError**        error
)
{
    s_tray = gtk_event_box_new();
    s_icon = gtk_image_new_from_icon_name("internet-mail", GTK_ICON_SIZE_MENU);

    gtk_event_box_set_visible_window(GTK_EVENT_BOX(s_tray), FALSE);
    gtk_widget_set_margin_start(s_icon, 2);
    gtk_widget_set_margin_end(s_icon, 4);
    gtk_container_add(GTK_CONTAINER(s_tray), s_icon);
    gtk_widget_show_all(s_tray);

    if (!wintc_pt_context_add_tray_widget(ctx, s_tray))
    {
        gtk_widget_destroy(s_tray);
        s_tray = NULL;
        s_icon = NULL;

        g_set_error_literal(
            error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
            "the taskbar has no notification area"
        );
        return FALSE;
    }

    s_ctx   = ctx;
    s_mail  = g_ptr_array_new_with_free_func((GDestroyNotify) mail_free);

    s_accounts = g_ptr_array_new_with_free_func((GDestroyNotify) account_free);
    s_cancel   = g_cancellable_new();

    s_menu  = gtk_menu_new();

    gtk_menu_attach_to_widget(GTK_MENU(s_menu), s_tray, NULL);
    add_menu_item("Open _Mail Alert",    G_CALLBACK(show_window));
    add_menu_item("_Open Gmail",         G_CALLBACK(on_open_mail));
    add_menu_item("Show a _test alert",  G_CALLBACK(on_test));

    g_signal_connect(
        s_tray, "button-press-event", G_CALLBACK(on_tray_press), NULL
    );

    // Opens the window from All Programs, see app/wintc-mailalert.desktop
    //
    GSimpleAction* action = g_simple_action_new("mailalert", NULL);

    g_signal_connect(action, "activate", G_CALLBACK(show_window), NULL);
    wintc_pt_context_add_action(ctx, G_ACTION(action));
    g_object_unref(action);

    watch_accounts();
    list_accounts();

    return TRUE;
}

const WinTCPtToy* wintc_powertoy_get(void)
{
    static const WinTCPtToy s_toy = {
        WINTC_PT_API_VERSION,
        mailalert_enable,
        mailalert_disable
    };

    return &s_toy;
}
