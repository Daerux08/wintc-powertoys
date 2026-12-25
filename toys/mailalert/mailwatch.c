#include <stdlib.h>
#include <string.h>

#include "mailwatch.h"
#include "goa.h"

#define IO_TIMEOUT    30                      // Seconds for the server to answer
#ifndef IDLE_SLICE                            // The tests use a shorter one
#define IDLE_SLICE    (15 * G_USEC_PER_SEC)
#endif
#ifndef OPEN_CHECK                            // How often to see if it was read
#define OPEN_CHECK    (60 * G_USEC_PER_SEC)
#endif
#define IDLE_MAX      (9 * 60 * G_USEC_PER_SEC)
#define RETRY_MAX     300
#define MAX_LITERAL   (256 * 1024)
#define MAX_LINE      (1024 * 1024)

// Gmail's search can lag a little behind new mail, so look again a few times
//
#define LOOKS         4

struct _MailWatch
{
    gint          refs;
    gboolean      stopped;    // Main thread only
    MailConfig    config;
    GCancellable* cancel;
    MailStateFunc on_state;
    MailNewFunc   on_new;
    MailReadFunc  on_read;
    GAsyncQueue*  forget;     // UIDs the user has been to
    gpointer      user_data;
};

// One connection, used only by the mail thread
//
typedef struct _Imap
{
    MailWatch*         watch;
    GSocketConnection* conn;
    GIOStream*         io;
    GDataInputStream*  in;
    guint              tag;
    gboolean           exists;    // The server said there is new mail
    gboolean           gmail;
    gchar*             literal;   // The last literal in the last line
} Imap;

typedef struct _Message
{
    MailWatch*     watch;
    MailWatchState state;
    gchar*         text;
    MailItem*      item;
    guint32        read_uid;
} Message;

//
// SHARED
//
void mail_item_free(
    MailItem* item
)
{
    g_free(item->from);
    g_free(item->subject);
    g_free(item->link);
    g_free(item);
}

static void config_clear(
    MailConfig* config
)
{
    g_free(config->host);
    g_free(config->account);
    g_free(config->path);
    g_free(config->filter);
    g_free(config->state_file);
}

void mail_config_free(
    MailConfig* config
)
{
    config_clear(config);
    g_free(config);
}

static void secret_free(
    gchar* secret
)
{
    if (secret)
    {
        memset(secret, 0, strlen(secret));
        g_free(secret);
    }
}

static void watch_unref(
    MailWatch* watch
)
{
    if (!g_atomic_int_dec_and_test(&(watch->refs)))
    {
        return;
    }

    config_clear(&(watch->config));
    g_object_unref(watch->cancel);
    g_async_queue_unref(watch->forget);
    g_free(watch);
}

static gboolean deliver(
    gpointer user_data
)
{
    Message*   message = user_data;
    MailWatch* watch   = message->watch;

    if (!watch->stopped)
    {
        if (message->item)
        {
            watch->on_new(message->item, watch->user_data);
        }
        else if (message->read_uid)
        {
            watch->on_read(message->read_uid, watch->user_data);
        }
        else
        {
            watch->on_state(message->state, message->text, watch->user_data);
        }
    }

    g_clear_pointer(&(message->item), mail_item_free);
    g_free(message->text);
    g_free(message);
    watch_unref(watch);

    return G_SOURCE_REMOVE;
}

static void post(
    MailWatch*     watch,
    MailWatchState state,
    const gchar*   text,
    MailItem*      item,
    guint32        read_uid
)
{
    Message* message = g_new0(Message, 1);

    g_atomic_int_inc(&(watch->refs));
    message->watch = watch;
    message->state = state;
    message->text  = g_strdup(text);
    message->item  = item;
    message->read_uid = read_uid;

    g_idle_add(deliver, message);
}

//
// HEADERS
//
static void flush_words(
    GString*    out,
    GByteArray* bytes,
    gchar**     charset
)
{
    if (*charset)
    {
        g_autofree gchar* text =
            g_convert_with_fallback(
                (const gchar*) bytes->data, bytes->len,
                "UTF-8", *charset, "?", NULL, NULL, NULL
            );

        g_string_append(out, text ? text : "?");
    }

    g_byte_array_set_size(bytes, 0);
    g_clear_pointer(charset, g_free);
}

gchar* mail_decode_header(
    const gchar* raw
)
{
    GString*              out     = g_string_new(NULL);
    g_autoptr(GByteArray) bytes   = g_byte_array_new();
    gchar*                charset = NULL;
    const gchar*          p       = raw;

    while (*p)
    {
        // =?charset?B or Q?text?=
        //
        const gchar* cs  = g_str_has_prefix(p, "=?") ? p + 2 : NULL;
        const gchar* enc = cs ? strchr(cs, '?') : NULL;
        const gchar* txt = enc && enc[1] && enc[2] == '?' ? enc + 3 : NULL;
        const gchar* end = txt ? strstr(txt, "?=") : NULL;

        if (!end)
        {
            // Spaces between two encoded words don't count
            //
            const gchar* next = p + strspn(p, " \t\r\n");

            if (charset && next != p && g_str_has_prefix(next, "=?"))
            {
                p = next;
                continue;
            }

            flush_words(out, bytes, &charset);
            g_string_append_c(out, *p++);
            continue;
        }

        // A character may be split between words, so convert them together
        //
        g_autofree gchar* this_cs = g_strndup(cs, enc - cs);
        gchar*            lang    = strchr(this_cs, '*');

        if (lang)
        {
            *lang = '\0';
        }

        if (charset && g_ascii_strcasecmp(charset, this_cs) != 0)
        {
            flush_words(out, bytes, &charset);
        }
        if (!charset)
        {
            charset = g_strdup(this_cs);
        }

        if (g_ascii_toupper(enc[1]) == 'B')
        {
            g_autofree gchar*  b64  = g_strndup(txt, end - txt);
            gsize              len  = 0;
            g_autofree guchar* data = g_base64_decode(b64, &len);

            g_byte_array_append(bytes, data, len);
        }
        else
        {
            for (const gchar* c = txt; c < end; c++)
            {
                guint8 byte = *c == '_' ? ' ' : (guint8) *c;

                if (
                    *c == '=' && end - c > 2 &&
                    g_ascii_isxdigit(c[1]) && g_ascii_isxdigit(c[2])
                )
                {
                    byte =
                        g_ascii_xdigit_value(c[1]) * 16 +
                        g_ascii_xdigit_value(c[2]);
                    c += 2;
                }

                g_byte_array_append(bytes, &byte, 1);
            }
        }

        p = end + 2;
    }

    flush_words(out, bytes, &charset);

    // One clean line
    //
    g_autofree gchar* loose = g_string_free(out, FALSE);
    g_autofree gchar* valid = g_utf8_make_valid(loose, -1);
    GString*          line  = g_string_new(NULL);

    for (const gchar* c = valid; *c; c = g_utf8_next_char(c))
    {
        gunichar ch = g_utf8_get_char(c);

        if (g_unichar_isspace(ch) || g_unichar_iscntrl(ch))
        {
            if (line->len && line->str[line->len - 1] != ' ')
            {
                g_string_append_c(line, ' ');
            }
        }
        else
        {
            g_string_append_unichar(line, ch);
        }
    }

    return g_strchomp(g_string_free(line, FALSE));
}

// Value of a header in a block of headers, with folded lines joined
//
static gchar* get_header(
    const gchar* block,
    const gchar* name
)
{
    g_auto(GStrv) lines = g_strsplit(block, "\n", -1);
    GString*      value = NULL;
    gsize         len   = strlen(name);

    for (gchar** l = lines; *l; l++)
    {
        if (value && (**l == ' ' || **l == '\t'))
        {
            g_string_append(value, *l);
        }
        else if (value)
        {
            break;
        }
        else if (g_ascii_strncasecmp(*l, name, len) == 0 && (*l)[len] == ':')
        {
            value = g_string_new(*l + len + 1);
        }
    }

    if (!value)
    {
        return g_strdup("");
    }

    g_autofree gchar* raw = g_string_free(value, FALSE);

    return mail_decode_header(raw);
}

// "Maria" <maria@example.com> -> Maria
//
static gchar* sender_name(
    const gchar* from
)
{
    const gchar*      angle = strrchr(from, '<');
    g_autofree gchar* name  =
        angle && angle != from ? g_strndup(from, angle - from)
                               : g_strdup(from);

    g_strstrip(name);

    gsize len = strlen(name);

    if (len >= 2 && name[0] == '"' && name[len - 1] == '"')
    {
        name[len - 1] = '\0';
        return g_strcompress(name + 1);
    }

    return g_strdup(name);
}

//
// IMAP
//
static gboolean imap_send(
    Imap*        imap,
    const gchar* text,
    GError**     error
)
{
    return g_output_stream_write_all(
        g_io_stream_get_output_stream(imap->io),
        text, strlen(text), NULL, imap->watch->cancel, error
    );
}

// Reads one response, with any literals ({123} and then 123 bytes) in it
//
static gchar* imap_read(
    Imap*    imap,
    GError** error
)
{
    GString* full = g_string_new(NULL);

    g_clear_pointer(&(imap->literal), g_free);

    while (TRUE)
    {
        gsize             len  = 0;
        GError*           err  = NULL;
        g_autofree gchar* line =
            g_data_input_stream_read_line(
                imap->in, &len, imap->watch->cancel, &err
            );

        if (!line || full->len + len > MAX_LINE)
        {
            if (err)
            {
                g_propagate_error(error, err);
            }
            else
            {
                g_set_error_literal(
                    error, G_IO_ERROR, G_IO_ERROR_CLOSED,
                    "The mail server closed the connection."
                );
            }

            g_string_free(full, TRUE);
            return NULL;
        }

        g_string_append(full, line);

        const gchar* brace = strrchr(line, '{');
        gchar*       end   = NULL;
        guint64      size  =
            brace ? g_ascii_strtoull(brace + 1, &end, 10) : 0;

        if (!brace || end == brace + 1 || strcmp(end, "}") != 0)
        {
            break;
        }

        if (size > MAX_LITERAL)
        {
            g_set_error_literal(
                error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
                "The mail server sent too much."
            );
            g_string_free(full, TRUE);
            return NULL;
        }

        gsize got = 0;

        g_free(imap->literal);
        imap->literal = g_malloc0(size + 1);

        if (
            !g_input_stream_read_all(
                G_INPUT_STREAM(imap->in), imap->literal, size, &got,
                imap->watch->cancel, error
            )
        )
        {
            g_string_free(full, TRUE);
            return NULL;
        }
    }

    if (g_str_has_prefix(full->str, "* ") && g_str_has_suffix(full->str, " EXISTS"))
    {
        imap->exists = TRUE;
    }

    return g_string_free(full, FALSE);
}

typedef void (*ImapLineFunc) (
    Imap*        imap,
    const gchar* line,
    gpointer     user_data
);

// Reads up to the tagged OK/NO/BAD
//
static gboolean imap_finish(
    Imap*        imap,
    const gchar* tag,
    ImapLineFunc func,
    gpointer     user_data,
    GError**     error
)
{
    while (TRUE)
    {
        g_autofree gchar* line = imap_read(imap, error);

        if (!line)
        {
            return FALSE;
        }

        if (g_str_has_prefix(line, tag) && line[strlen(tag)] == ' ')
        {
            const gchar* result = line + strlen(tag) + 1;

            if (g_ascii_strncasecmp(result, "OK", 2) == 0)
            {
                return TRUE;
            }

            const gchar* text = strchr(result, ' ');

            g_set_error(
                error, G_IO_ERROR, G_IO_ERROR_FAILED, "%s",
                text ? text + 1 : result
            );
            return FALSE;
        }

        if (func)
        {
            func(imap, line, user_data);
        }
    }
}

static gboolean imap_command(
    Imap*        imap,
    const gchar* command,
    ImapLineFunc func,
    gpointer     user_data,
    GError**     error
)
{
    g_autofree gchar* tag  = g_strdup_printf("A%u", ++(imap->tag));
    gchar*            line = g_strdup_printf("%s %s\r\n", tag, command);
    gboolean          ok   = imap_send(imap, line, error);

    secret_free(line); // It may hold the key

    return ok && imap_finish(imap, tag, func, user_data, error);
}

static gchar* quote(
    const gchar* text
)
{
    GString* s = g_string_new("\"");

    for (const gchar* c = text; *c; c++)
    {
        if (*c == '"' || *c == '\\')
        {
            g_string_append_c(s, '\\');
        }
        if (!g_ascii_iscntrl(*c))
        {
            g_string_append_c(s, *c);
        }
    }

    g_string_append_c(s, '"');

    return g_string_free(s, FALSE);
}

static void imap_close(
    Imap* imap
)
{
    if (imap->io)
    {
        g_io_stream_close(imap->io, NULL, NULL);
    }

    g_clear_object(&(imap->in));
    g_clear_object(&(imap->io));
    g_clear_pointer(&(imap->literal), g_free);
}

static gboolean imap_connect(
    Imap*    imap,
    GError** error
)
{
    MailConfig*              config = &(imap->watch->config);
    g_autoptr(GSocketClient) client = g_socket_client_new();

    // Certificates are checked, which is GIO's default
    //
    g_socket_client_set_timeout(client, IO_TIMEOUT);
    g_socket_client_set_tls(client, config->tls);

    imap->conn =
        g_socket_client_connect_to_host(
            client, config->host, config->port, imap->watch->cancel, error
        );

    if (!imap->conn)
    {
        return FALSE;
    }

    imap->io = G_IO_STREAM(imap->conn);
    imap->in =
        g_data_input_stream_new(g_io_stream_get_input_stream(imap->io));
    g_data_input_stream_set_newline_type(
        imap->in, G_DATA_STREAM_NEWLINE_TYPE_CR_LF
    );

    g_autofree gchar* greeting = imap_read(imap, error);

    if (greeting && !g_str_has_prefix(greeting, "* OK"))
    {
        g_set_error_literal(
            error, G_IO_ERROR, G_IO_ERROR_FAILED,
            "The mail server is not available."
        );
        return FALSE;
    }

    return greeting != NULL;
}

// Waits a while for the server to say something, *ready tells if it did
//
static gboolean imap_wait(
    Imap*     imap,
    gint64    timeout,
    gboolean* ready,
    GError**  error
)
{
    GInputStream* base = g_io_stream_get_input_stream(imap->io);
    GError*       err  = NULL;
    gint64        wall = g_get_real_time() - g_get_monotonic_time();

    *ready = TRUE;

    if (
        g_buffered_input_stream_get_available(
            G_BUFFERED_INPUT_STREAM(imap->in)
        ) > 0 ||
        (G_IS_POLLABLE_INPUT_STREAM(base) &&
         g_pollable_input_stream_is_readable(G_POLLABLE_INPUT_STREAM(base)))
    )
    {
        return TRUE;
    }

    if (
        !g_socket_condition_timed_wait(
            g_socket_connection_get_socket(imap->conn), G_IO_IN, timeout, imap->watch->cancel, &err
        )
    )
    {
        *ready = FALSE;

        if (!g_error_matches(err, G_IO_ERROR, G_IO_ERROR_TIMED_OUT))
        {
            g_propagate_error(error, err);
            return FALSE;
        }

        g_error_free(err);
    }

    // The monotonic clock stops while the PC sleeps, and the connection is
    // almost certainly dead after that
    //
    if (
        ABS(g_get_real_time() - g_get_monotonic_time() - wall) >
        60 * G_USEC_PER_SEC
    )
    {
        g_set_error_literal(
            error, G_IO_ERROR, G_IO_ERROR_CLOSED, "The PC was asleep."
        );
        return FALSE;
    }

    return TRUE;
}

//
// WATCHING
//
typedef struct _Mailbox
{
    guint32     validity;
    guint32     next;      // UID the next mail will get
    guint32     last;      // Everything up to here has been dealt with
    guint32     newest;
    GHashTable* told;      // UIDs newer than last that were already shown
    GHashTable* open;      // UIDs told about that are still unread
} Mailbox;

static guint32 number_after(
    const gchar* line,
    const gchar* key
)
{
    const gchar* at = strstr(line, key);

    return at ? (guint32) g_ascii_strtoull(at + strlen(key), NULL, 10) : 0;
}

static void on_examine_line(
    G_GNUC_UNUSED Imap* imap,
    const gchar*        line,
    gpointer            user_data
)
{
    Mailbox* box = user_data;

    if (strstr(line, "[UIDVALIDITY "))
    {
        box->validity = number_after(line, "[UIDVALIDITY ");
    }
    if (strstr(line, "[UIDNEXT "))
    {
        box->next = number_after(line, "[UIDNEXT ");
    }
}

static void on_capability_line(
    Imap*                  imap,
    const gchar*           line,
    G_GNUC_UNUSED gpointer user_data
)
{
    if (g_str_has_prefix(line, "* CAPABILITY") && strstr(line, "X-GM-EXT-1"))
    {
        imap->gmail = TRUE;
    }
}

static void on_search_line(
    G_GNUC_UNUSED Imap* imap,
    const gchar*        line,
    gpointer            user_data
)
{
    if (!g_str_has_prefix(line, "* SEARCH"))
    {
        return;
    }

    g_auto(GStrv) ids = g_strsplit(line + strlen("* SEARCH"), " ", -1);

    for (gchar** id = ids; *id; id++)
    {
        guint32 uid = (guint32) g_ascii_strtoull(*id, NULL, 10);

        if (uid)
        {
            g_array_append_val((GArray*) user_data, uid);
        }
    }
}

static void on_fetch_line(
    Imap*        imap,
    const gchar* line,
    gpointer     user_data
)
{
    MailItem** item = user_data;

    if (!strstr(line, " FETCH ") || !imap->literal || *item)
    {
        return;
    }

    g_autofree gchar* from    = get_header(imap->literal, "From");
    g_autofree gchar* subject = get_header(imap->literal, "Subject");
    const gchar*      id      = strstr(line, "X-GM-MSGID ");

    *item = g_new0(MailItem, 1);
    (*item)->from    = sender_name(from);
    (*item)->subject = g_strdup(*subject ? subject : "(no subject)");

    if (id)
    {
        g_autofree gchar* account =
            g_uri_escape_string(imap->watch->config.account, NULL, FALSE);

        (*item)->link =
            g_strdup_printf(
                "https://mail.google.com/mail/?authuser=%s#all/%"
                G_GINT64_MODIFIER "x",
                account,
                g_ascii_strtoull(id + strlen("X-GM-MSGID "), NULL, 10)
            );
    }
}

// The accounts have a thread each, but one state file
//
static GMutex S_STATE_LOCK;

static void state_load(
    MailWatch* watch,
    Mailbox*   box
)
{
    g_autoptr(GKeyFile)     file = g_key_file_new();
    g_autoptr(GMutexLocker) lock = g_mutex_locker_new(&S_STATE_LOCK);

    if (
        g_key_file_load_from_file(
            file, watch->config.state_file, G_KEY_FILE_NONE, NULL
        ) &&
        g_key_file_get_uint64(
            file, watch->config.account, "UidValidity", NULL
        ) == box->validity
    )
    {
        box->last =
            (guint32) g_key_file_get_uint64(
                file, watch->config.account, "LastUid", NULL
            );

        gsize           n    = 0;
        g_autofree gint* open =
            g_key_file_get_integer_list(
                file, watch->config.account, "Unread", &n, NULL
            );

        for (gsize i = 0; i < n; i++)
        {
            g_hash_table_add(box->open, GUINT_TO_POINTER((guint) open[i]));
        }
    }

    // The first time, only mail from now on counts
    //
    if (!box->last && box->next)
    {
        box->last = box->next - 1;
    }
}

static void state_save(
    MailWatch* watch,
    Mailbox*   box
)
{
    g_autoptr(GKeyFile)     file  = g_key_file_new();
    g_autoptr(GError)       error = NULL;
    g_autoptr(GMutexLocker) lock  = g_mutex_locker_new(&S_STATE_LOCK);

    g_key_file_load_from_file(
        file, watch->config.state_file, G_KEY_FILE_NONE, NULL
    );
    g_key_file_remove_key(file, watch->config.account, "Unread", NULL);

    g_key_file_set_uint64(
        file, watch->config.account, "UidValidity", box->validity
    );
    g_key_file_set_uint64(file, watch->config.account, "LastUid", box->last);

    if (g_hash_table_size(box->open))
    {
        g_autoptr(GArray) uids = g_array_new(FALSE, FALSE, sizeof (gint));
        GHashTableIter    iter;
        gpointer          uid;

        g_hash_table_iter_init(&iter, box->open);

        while (g_hash_table_iter_next(&iter, &uid, NULL))
        {
            gint value = GPOINTER_TO_INT(uid);

            g_array_append_val(uids, value);
        }

        g_key_file_set_integer_list(
            file, watch->config.account, "Unread", (gint*) uids->data, uids->len
        );
    }

    if (!g_key_file_save_to_file(file, watch->config.state_file, &error))
    {
        g_warning("mailalert: %s", error->message);
    }
}

static gboolean tell(
    Imap*    imap,
    Mailbox* box,
    guint32  uid,
    GError** error
)
{
    MailItem*         item  = NULL;
    g_autofree gchar* fetch =
        g_strdup_printf(
            "UID FETCH %u (%sBODY.PEEK[HEADER.FIELDS (FROM SUBJECT)])",
            uid, imap->gmail ? "X-GM-MSGID " : ""
        );

    if (!imap_command(imap, fetch, on_fetch_line, &item, error))
    {
        g_clear_pointer(&item, mail_item_free);
        return FALSE;
    }

    g_hash_table_add(box->told, GUINT_TO_POINTER(uid));

    if (item)
    {
        item->uid = uid;
        g_hash_table_add(box->open, GUINT_TO_POINTER(uid));
        post(imap->watch, MAIL_WATCH_OK, NULL, item, 0);
    }

    return TRUE;
}

// Sees which mail that was told about has been read or moved since. With
// `again`, the rest is told about again (after a restart).
//
static gboolean check_open(
    Imap*    imap,
    Mailbox* box,
    gboolean again,
    GError** error
)
{
    gpointer uid;
    gboolean changed = FALSE;

    while ((uid = g_async_queue_try_pop(imap->watch->forget)))
    {
        changed |= g_hash_table_remove(box->open, uid);
    }

    if (g_hash_table_size(box->open))
    {
        g_autoptr(GArray)     unread =
            g_array_new(FALSE, FALSE, sizeof (guint32));
        g_autoptr(GHashTable) still  = g_hash_table_new(NULL, NULL);
        g_autoptr(GString)    search = g_string_new("UID SEARCH UID ");
        g_autoptr(GList)      uids   = g_hash_table_get_keys(box->open);

        for (GList* l = uids; l; l = l->next)
        {
            g_string_append_printf(
                search, "%s%u",
                l == uids ? "" : ",", GPOINTER_TO_UINT(l->data)
            );
        }

        g_string_append(search, " UNSEEN");

        if (!imap_command(imap, search->str, on_search_line, unread, error))
        {
            return FALSE;
        }

        for (guint i = 0; i < unread->len; i++)
        {
            g_hash_table_add(
                still, GUINT_TO_POINTER(g_array_index(unread, guint32, i))
            );
        }

        for (GList* l = uids; l; l = l->next)
        {
            if (!g_hash_table_contains(still, l->data))
            {
                g_hash_table_remove(box->open, l->data);
                post(
                    imap->watch, MAIL_WATCH_OK, NULL, NULL,
                    GPOINTER_TO_UINT(l->data)
                );
                changed = TRUE;
            }
            else if (
                again &&
                !tell(imap, box, GPOINTER_TO_UINT(l->data), error)
            )
            {
                return FALSE;
            }
        }
    }

    if (changed)
    {
        state_save(imap->watch, box);
    }

    return TRUE;
}

// Tells about unread mail newer than box->last that matches the filter
//
static gboolean look(
    Imap*    imap,
    Mailbox* box,
    GError** error
)
{
    MailConfig*       config = &(imap->watch->config);
    g_autoptr(GArray) all    = g_array_new(FALSE, FALSE, sizeof (guint32));
    g_autoptr(GArray) found  = g_array_new(FALSE, FALSE, sizeof (guint32));
    g_autofree gchar* range  =
        g_strdup_printf("UID SEARCH UID %u:*", box->last + 1);

    imap->exists = FALSE;

    if (!imap_command(imap, range, on_search_line, all, error))
    {
        return FALSE;
    }

    for (guint i = 0; i < all->len; i++)
    {
        box->newest = MAX(box->newest, g_array_index(all, guint32, i));
    }

    if (box->newest <= box->last)
    {
        return TRUE;
    }

    g_autofree gchar* filter =
        imap->gmail && config->filter && *(config->filter) ?
            quote(config->filter) : NULL;
    g_autofree gchar* search =
        g_strdup_printf(
            "%s UNSEEN%s%s",
            range, filter ? " X-GM-RAW " : "", filter ? filter : ""
        );

    if (!imap_command(imap, search, on_search_line, found, error))
    {
        return FALSE;
    }

    for (guint i = 0; i < found->len; i++)
    {
        guint32 uid = g_array_index(found, guint32, i);

        // "123:*" always matches the newest mail, even when it's older
        //
        if (
            uid <= box->last ||
            g_hash_table_contains(box->told, GUINT_TO_POINTER(uid))
        )
        {
            continue;
        }

        if (!tell(imap, box, uid, error))
        {
            return FALSE;
        }

        state_save(imap->watch, box);
    }

    return TRUE;
}

// Lets the server tell us about new mail. Returns when there is some, or
// after `duration`.
//
static gboolean idle(
    Imap*    imap,
    gint64   duration,
    GError** error
)
{
    g_autofree gchar* tag     = g_strdup_printf("A%u", ++(imap->tag));
    g_autofree gchar* command = g_strdup_printf("%s IDLE\r\n", tag);
    gint64            end     =
        g_get_monotonic_time() + duration;

    if (!imap_send(imap, command, error))
    {
        return FALSE;
    }

    while (!imap->exists && g_get_monotonic_time() < end)
    {
        gboolean ready;

        if (!imap_wait(imap, MIN(IDLE_SLICE, duration), &ready, error))
        {
            return FALSE;
        }

        if (ready)
        {
            g_autofree gchar* line = imap_read(imap, error);

            if (!line)
            {
                return FALSE;
            }

            if (g_str_has_prefix(line, tag))
            {
                g_set_error_literal(
                    error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
                    "The mail server can't announce new mail (IDLE)."
                );
                return FALSE;
            }
        }
    }

    return
        imap_send(imap, "DONE\r\n", error) &&
        imap_finish(imap, tag, NULL, NULL, error);
}

// If the key is refused, the server explains first and waits for an answer
//
static void on_auth_line(
    Imap*                  imap,
    const gchar*           line,
    G_GNUC_UNUSED gpointer user_data
)
{
    if (line[0] == '+')
    {
        imap_send(imap, "\r\n", NULL);
    }
}

// Runs one connection until it breaks. *sign_in is set if the key is refused.
//
static void session(
    MailWatch*   watch,
    Mailbox*     box,
    const gchar* token,
    gboolean*    worked,
    gboolean*    sign_in,
    GError**     error
)
{
    Imap  imap  = { .watch = watch };
    guint looks = LOOKS;

    if (!imap_connect(&imap, error))
    {
        imap_close(&imap);
        return;
    }

    gchar* plain =
        g_strdup_printf(
            "user=%s\001auth=Bearer %s\001\001", watch->config.account, token
        );
    gchar* coded = g_base64_encode((const guchar*) plain, strlen(plain));
    gchar* auth  = g_strdup_printf("AUTHENTICATE XOAUTH2 %s", coded);

    gboolean ok = imap_command(&imap, auth, on_auth_line, NULL, error);

    secret_free(plain);
    secret_free(coded);
    secret_free(auth);

    if (!ok)
    {
        *sign_in =
            error && *error &&
            g_error_matches(*error, G_IO_ERROR, G_IO_ERROR_FAILED) &&
            !strstr((*error)->message, "[UNAVAILABLE]") &&
            !strstr((*error)->message, "[INUSE]") &&
            !strstr((*error)->message, "[LIMIT]");
        imap_close(&imap);
        return;
    }

    guint32 validity = box->validity;

    if (
        !imap_command(&imap, "CAPABILITY", on_capability_line, NULL, error) ||
        !imap_command(&imap, "EXAMINE INBOX", on_examine_line, box, error)
    )
    {
        imap_close(&imap);
        return;
    }

    if (!box->last || validity != box->validity)
    {
        box->last   = 0;
        box->newest = 0;
        g_hash_table_remove_all(box->told);
        g_hash_table_remove_all(box->open);
        state_load(watch, box);
        state_save(watch, box);

        if (!check_open(&imap, box, TRUE, error))
        {
            // Load it again next time
            //
            box->last = 0;
            imap_close(&imap);
            return;
        }
    }

    *worked = TRUE;
    post(watch, MAIL_WATCH_OK, NULL, NULL, 0);

    while (!g_cancellable_is_cancelled(watch->cancel))
    {
        if (imap.exists)
        {
            looks = LOOKS;
        }

        if (looks > 0)
        {
            if (!look(&imap, box, error))
            {
                break;
            }

            if (--looks == 0 && box->newest > box->last)
            {
                box->last = box->newest;
                g_hash_table_remove_all(box->told);
                state_save(watch, box);
            }
        }

        gint64 duration =
            looks > 0 ? IDLE_SLICE :
            g_hash_table_size(box->open) ? OPEN_CHECK : IDLE_MAX;

        if (!idle(&imap, duration, error))
        {
            break;
        }

        if (g_hash_table_size(box->open))
        {
            // Opening the inbox anew is the sure way to see what was read
            // elsewhere. That reports EXISTS too, so go by UIDNEXT here.
            //
            guint32  next   = box->next;
            gboolean exists = imap.exists;

            validity = box->validity;

            if (
                !imap_command(
                    &imap, "EXAMINE INBOX", on_examine_line, box, error
                ) ||
                validity != box->validity
            )
            {
                if (validity != box->validity)
                {
                    box->last = 0;
                }
                break;
            }

            // Set before checking, as more can arrive during that
            //
            imap.exists = exists || box->next != next;

            if (!check_open(&imap, box, FALSE, error))
            {
                break;
            }
        }
    }

    imap_close(&imap);
}

static gpointer watch_thread(
    gpointer user_data
)
{
    MailWatch*    watch   = user_data;
    GMainContext* context = g_main_context_new();
    Mailbox       box     = {
        .told = g_hash_table_new(NULL, NULL),
        .open = g_hash_table_new(NULL, NULL)
    };
    guint         delay   = 5;

    g_main_context_push_thread_default(context);

    while (!g_cancellable_is_cancelled(watch->cancel))
    {
        g_autoptr(GError) error   = NULL;
        gboolean          worked  = FALSE;
        gboolean          sign_in = FALSE;

        gchar* token =
            mail_account_token(watch->config.path, watch->cancel, &error);

        if (token)
        {
            session(watch, &box, token, &worked, &sign_in, &error);
            secret_free(token);
        }
        else
        {
            sign_in =
                g_error_matches(
                    error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED
                );
        }

        if (g_cancellable_is_cancelled(watch->cancel))
        {
            break;
        }

        if (sign_in)
        {
            post(
                watch, MAIL_WATCH_SIGN_IN,
                error ? error->message : NULL,
                NULL, 0
            );
            break;
        }

        // Google ends connections every hour or so, which is only worth
        // mentioning if we can't get back in
        //
        if (!worked)
        {
            post(
                watch, MAIL_WATCH_OFFLINE, error ? error->message : NULL, NULL, 0
            );
        }

        delay = worked ? 5 : MIN(delay * 2, RETRY_MAX);

        GPollFD  fd;
        gboolean pollable = g_cancellable_make_pollfd(watch->cancel, &fd);

        g_poll(&fd, pollable ? 1 : 0, delay * 1000);

        if (pollable)
        {
            g_cancellable_release_fd(watch->cancel);
        }
    }

    g_hash_table_unref(box.told);
    g_hash_table_unref(box.open);
    g_main_context_pop_thread_default(context);
    g_main_context_unref(context);
    watch_unref(watch);

    return NULL;
}

MailWatch* mail_watch_start(
    const MailConfig* config,
    MailStateFunc     on_state,
    MailNewFunc       on_new,
    MailReadFunc      on_read,
    gpointer          user_data
)
{
    MailWatch* watch = g_new0(MailWatch, 1);

    watch->refs              = 2; // The caller's and the thread's
    watch->config.host       = g_strdup(config->host);
    watch->config.port       = config->port;
    watch->config.tls        = config->tls;
    watch->config.account    = g_strdup(config->account);
    watch->config.path       = g_strdup(config->path);
    watch->config.filter     = g_strdup(config->filter);
    watch->config.state_file = g_strdup(config->state_file);
    watch->cancel            = g_cancellable_new();
    watch->on_state          = on_state;
    watch->on_new            = on_new;
    watch->on_read           = on_read;
    watch->forget            = g_async_queue_new();
    watch->user_data         = user_data;

    on_state(MAIL_WATCH_CONNECTING, NULL, user_data);
    g_thread_unref(g_thread_new("mailalert", watch_thread, watch));

    return watch;
}

void mail_watch_stop(
    MailWatch* watch
)
{
    // The thread ends on its own, and nothing it posts is delivered any more
    //
    watch->stopped = TRUE;
    g_cancellable_cancel(watch->cancel);
    watch_unref(watch);
}

void mail_watch_forget(
    MailWatch* watch,
    guint32    uid
)
{
    g_async_queue_push(watch->forget, GUINT_TO_POINTER(uid));
}
