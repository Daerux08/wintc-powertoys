#include <gio/gio.h>
#include <glib/gstdio.h>
#include <string.h>

#include "../toys/mailalert/mailwatch.h"
#include "../toys/mailalert/goa.h"

//
// Runs the mail watcher against a small pretend Gmail server
//

static GMainLoop*   s_loop;
static GPtrArray*   s_got;
static GString*     s_log;      // Everything the client sent
static gint         s_signins;
static MailWatchState s_last_state;

static const gchar* s_token;
static gint         s_arrived;
static gint         s_read;     // The mail was read on a "phone"
static gint         s_second;   // Another arrived, just as that was noticed
static gint         s_read_second;
static guint32      s_read_uid;

// Keep the tests away from the real accounts
//
gchar* mail_account_token(
    G_GNUC_UNUSED const gchar*  path,
    G_GNUC_UNUSED GCancellable* cancel,
    GError**                    error
)
{
    if (!s_token)
    {
        g_set_error_literal(
            error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED, "sign in"
        );
    }

    return g_strdup(s_token);
}

static gboolean serve(
    G_GNUC_UNUSED GThreadedSocketService* service,
    GSocketConnection*                    conn,
    G_GNUC_UNUSED GObject*                source,
    G_GNUC_UNUSED gpointer                user_data
)
{
    GOutputStream* out = g_io_stream_get_output_stream(G_IO_STREAM(conn));
    g_autoptr(GDataInputStream) in =
        g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(conn)));
    gchar*   idle    = NULL;

    g_data_input_stream_set_newline_type(in, G_DATA_STREAM_NEWLINE_TYPE_CR_LF);

#define SAY(...) \
    g_output_stream_printf(out, NULL, NULL, NULL, __VA_ARGS__)

    SAY("* OK hello\r\n");

    while (TRUE)
    {
        g_autofree gchar* line =
            g_data_input_stream_read_line(in, NULL, NULL, NULL);

        if (!line)
        {
            break;
        }

        g_string_append_printf(s_log, "%s\n", line);

        if (g_str_equal(line, "DONE"))
        {
            SAY("%s OK done\r\n", idle);
            g_clear_pointer(&idle, g_free);
            continue;
        }

        g_auto(GStrv) w = g_strsplit(line, " ", 3);

        if (strstr(line, "AUTHENTICATE XOAUTH2 "))
        {
            gsize             len;
            g_autofree gchar* auth =
                (gchar*) g_base64_decode(strrchr(line, ' ') + 1, &len);

            if (
                (len == strlen("user=me@example.com.auth=Bearer good..") &&
                 memcmp(
                    auth, "user=me@example.com\001auth=Bearer good\001\001", len
                 ) == 0) ||
                (len == strlen("user=you@example.com.auth=Bearer good..") &&
                 memcmp(
                    auth, "user=you@example.com\001auth=Bearer good\001\001", len
                 ) == 0)
            )
            {
                SAY("%s OK in\r\n", w[0]);
            }
            else
            {
                // Like Gmail: explain, and wait for an empty line
                //
                SAY("+ eyJzdGF0dXMiOiI0MDAifQ==\r\n");

                g_autofree gchar* empty =
                    g_data_input_stream_read_line(in, NULL, NULL, NULL);

                g_assert_cmpstr(empty, ==, "");
                SAY("%s NO [AUTHENTICATIONFAILED] Invalid credentials\r\n", w[0]);
            }
        }
        else if (strstr(line, "CAPABILITY"))
        {
            SAY("* CAPABILITY IMAP4rev1 IDLE X-GM-EXT-1\r\n%s OK\r\n", w[0]);
        }
        else if (strstr(line, "EXAMINE"))
        {
            SAY("* 7 EXISTS\r\n* OK [UIDVALIDITY 5] ok\r\n"
                "* OK [UIDNEXT %d] ok\r\n%s OK [READ-ONLY]\r\n",
                g_atomic_int_get(&s_second)  ? 104 :
                g_atomic_int_get(&s_arrived) ? 103 : 101, w[0]);
        }
        else if (strstr(line, "IDLE"))
        {
            idle = g_strdup(w[0]);
            SAY("+ idling\r\n");

            if (!g_atomic_int_get(&s_arrived))
            {
                g_atomic_int_set(&s_arrived, TRUE);
                g_usleep(200000);
                SAY("* 9 EXISTS\r\n");
            }
        }
        else if (strstr(line, "SEARCH UID 102 UNSEEN"))
        {
            gboolean read = g_atomic_int_get(&s_read);

            if (read && !g_atomic_int_get(&s_second))
            {
                g_atomic_int_set(&s_second, TRUE);
                SAY("* 10 EXISTS\r\n");
            }

            SAY("* SEARCH%s\r\n%s OK\r\n", read ? "" : " 102", w[0]);
        }
        else if (strstr(line, "SEARCH UID 103 UNSEEN"))
        {
            SAY("* SEARCH%s\r\n%s OK\r\n",
                g_atomic_int_get(&s_read_second) ? "" : " 103", w[0]);
        }
        else if (strstr(line, "X-GM-RAW"))
        {
            // 101 is a promotion, so only 102 matches
            //
            SAY("* SEARCH%s\r\n%s OK\r\n",
                g_atomic_int_get(&s_read_second) ? "" :
                g_atomic_int_get(&s_second)      ? " 103" :
                g_atomic_int_get(&s_arrived)     ? " 102" : " 100", w[0]);
        }
        else if (strstr(line, "SEARCH"))
        {
            SAY("* SEARCH%s\r\n%s OK\r\n",
                g_atomic_int_get(&s_second)  ? " 101 102 103" :
                g_atomic_int_get(&s_arrived) ? " 101 102" : " 100", w[0]);
        }
        else if (strstr(line, "FETCH 102"))
        {
            const gchar* head =
                "Subject: =?UTF-8?B?0JfQtNGA0LDQstC10Lk=?=\r\n"
                " =?UTF-8?Q?=2C_Alex?=\r\n"
                "From: \"Maria \\\"M\\\" Ivanova\" <m@example.com>\r\n\r\n";

            SAY("* 9 FETCH (X-GM-MSGID 1278455344230334865 UID 102 "
                "BODY[HEADER.FIELDS (FROM SUBJECT)] {%d}\r\n%s)\r\n%s OK\r\n",
                (int) strlen(head), head, w[0]);
        }
        else if (strstr(line, "FETCH 103"))
        {
            const gchar* head = "Subject: Second\r\nFrom: b@example.com\r\n\r\n";

            SAY("* 10 FETCH (X-GM-MSGID 1 UID 103 "
                "BODY[HEADER.FIELDS (FROM SUBJECT)] {%d}\r\n%s)\r\n%s OK\r\n",
                (int) strlen(head), head, w[0]);
        }
        else
        {
            SAY("%s BAD what\r\n", w[0]);
        }
    }

    g_free(idle);

    return TRUE;
}

static void on_new(
    const MailItem*        item,
    G_GNUC_UNUSED gpointer user_data
)
{
    g_ptr_array_add(
        s_got,
        g_strjoin("|", item->from, item->subject, item->link, NULL)
    );
    g_main_loop_quit(s_loop);
}

static void on_read(
    guint32                uid,
    G_GNUC_UNUSED gpointer user_data
)
{
    s_read_uid = uid;
    g_main_loop_quit(s_loop);
}

static void on_state(
    MailWatchState         state,
    G_GNUC_UNUSED const gchar* text,
    G_GNUC_UNUSED gpointer user_data
)
{
    s_last_state = state;

    if (state == MAIL_WATCH_SIGN_IN)
    {
        s_signins++;
        g_main_loop_quit(s_loop);
    }
}

static gboolean on_timeout(
    G_GNUC_UNUSED gpointer user_data
)
{
    g_main_loop_quit(s_loop);
    return G_SOURCE_REMOVE;
}

static void run_for(
    guint ms
)
{
    guint id = g_timeout_add(ms, on_timeout, NULL);

    g_main_loop_run(s_loop);

    if (g_main_context_find_source_by_id(NULL, id))
    {
        g_source_remove(id);
    }
}

int main(void)
{
    // Headers
    //
    const gchar* headers[][2] = {
        { " Plain  text ", "Plain text" },
        { "=?utf-8?q?caf=C3=A9?= bar", "café bar" },
        { "=?UTF-8?B?0Jc=?= =?UTF-8?B?0LQ=?=", "Зд" },
        { "=?UTF-8?Q?=D0?= =?UTF-8?Q?=97?=", "З" },   // Split character
        { "=?windows-1251?Q?=C7=E4?=", "Зд" },
        { "a =?broken", "a =?broken" },
        { "=?UTF-8?X", "=?UTF-8?X" },
        { "", "" }
    };

    for (guint i = 0; i < G_N_ELEMENTS(headers); i++)
    {
        g_autofree gchar* got = mail_decode_header(headers[i][0]);

        g_assert_cmpstr(got, ==, headers[i][1]);
    }

    // Server
    //
    s_loop = g_main_loop_new(NULL, FALSE);
    s_got  = g_ptr_array_new_with_free_func(g_free);
    s_log  = g_string_new(NULL);

    GSocketService* service = g_threaded_socket_service_new(4);
    guint16         port    =
        g_socket_listener_add_any_inet_port(
            G_SOCKET_LISTENER(service), NULL, NULL
        );

    g_assert_cmpint(port, !=, 0);
    g_signal_connect(service, "run", G_CALLBACK(serve), NULL);

    g_autofree gchar* dir   = g_dir_make_tmp("mailalert-XXXXXX", NULL);
    g_autofree gchar* state = g_build_filename(dir, "state.ini", NULL);
    MailConfig        config = {
        "127.0.0.1", port, FALSE, "me@example.com", "/test",
        "category:primary OR from:\"x\"", state
    };

    // Not signed in
    //
    MailWatch* watch = mail_watch_start(&config, on_state, on_new, on_read, NULL);

    run_for(5000);
    g_assert_cmpint(s_signins, ==, 1);
    g_assert_cmpuint(s_log->len, ==, 0);
    mail_watch_stop(watch);

    // A refused key stops it, with one try only
    //
    s_token = "bad";
    watch   = mail_watch_start(&config, on_state, on_new, on_read, NULL);

    run_for(5000);
    g_assert_cmpint(s_signins, ==, 2);
    run_for(300);
    g_assert_null(strstr(strstr(s_log->str, "AUTHENTICATE") + 1, "AUTHENTICATE"));
    mail_watch_stop(watch);

    // New mail is told about once, decoded, and only if it matches
    //
    g_string_truncate(s_log, 0);
    s_token = "good";
    watch   = mail_watch_start(&config, on_state, on_new, on_read, NULL);

    run_for(5000);
    g_assert_cmpint(s_last_state, ==, MAIL_WATCH_OK);
    g_assert_cmpint(s_got->len, ==, 1);
    g_assert_cmpstr(
        g_ptr_array_index(s_got, 0), ==,
        "Maria \"M\" Ivanova|Здравей, Alex|"
        "https://mail.google.com/mail/?authuser=me%40example.com"
        "#all/11bdfc5cae0c8191"
    );

    // Long enough for it to look again until it's done
    //
    run_for(3000);
    g_assert_cmpint(s_got->len, ==, 1);

    g_assert_cmpuint(s_read_uid, ==, 0);
    mail_watch_stop(watch);
    run_for(300);

    // Still unread after a restart, so it's told about again
    //
    watch = mail_watch_start(&config, on_state, on_new, on_read, NULL);
    run_for(5000);
    g_assert_cmpint(s_got->len, ==, 2);
    g_assert_cmpstr(s_got->pdata[0], ==, s_got->pdata[1]);

    // Reading it anywhere is noticed. Mail that arrives at that very moment
    // isn't missed, even once it's done looking for the first one.
    //
    run_for(3000);
    g_atomic_int_set(&s_read, TRUE);
    run_for(5000);
    g_assert_cmpuint(s_read_uid, ==, 102);
    run_for(5000);
    g_assert_cmpint(s_got->len, ==, 3);
    g_assert_true(g_str_has_prefix(s_got->pdata[2], "b@example.com|Second|"));
    g_atomic_int_set(&s_read_second, TRUE);
    run_for(5000);
    g_assert_cmpuint(s_read_uid, ==, 103);
    run_for(2500);
    mail_watch_stop(watch);

    // And then it's over
    //
    watch = mail_watch_start(&config, on_state, on_new, on_read, NULL);
    run_for(1500);
    g_assert_cmpint(s_got->len, ==, 3);
    mail_watch_stop(watch);
    run_for(200);

    // A second account doesn't disturb what's remembered of the first
    //
    g_autoptr(GKeyFile) file = g_key_file_new();

    config.account = "you@example.com";
    watch = mail_watch_start(&config, on_state, on_new, on_read, NULL);
    run_for(500);
    mail_watch_stop(watch);
    run_for(200);
    g_assert_true(g_key_file_load_from_file(file, state, 0, NULL));
    g_assert_cmpint(
        g_key_file_get_integer(file, "me@example.com",  "LastUid", NULL), ==, 103
    );
    g_assert_cmpint(
        g_key_file_get_integer(file, "you@example.com", "LastUid", NULL), ==, 103
    );

    // It must never change the mailbox
    //
    g_assert_nonnull(strstr(s_log->str, "EXAMINE INBOX"));
    g_assert_nonnull(strstr(s_log->str, "X-GM-RAW \"category:primary OR from:\\\"x\\\"\""));
    g_assert_nonnull(strstr(s_log->str, "BODY.PEEK["));
    g_assert_null(strstr(s_log->str, "STORE"));
    g_assert_null(strstr(s_log->str, "SELECT"));

    g_socket_service_stop(service);
    g_unlink(state);
    g_rmdir(dir);

    g_print("mailwatch: ok\n");

    return 0;
}
