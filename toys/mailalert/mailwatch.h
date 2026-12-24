#ifndef __MAILWATCH_H__
#define __MAILWATCH_H__

#include <gio/gio.h>

//
// Watches an IMAP inbox from its own thread. The mailbox is opened read-only
// (EXAMINE) and mail is only peeked at, so nothing in it ever changes.
//

typedef struct _MailConfig
{
    gchar*   host;
    guint16  port;
    gboolean tls;
    gchar*   account;     // Email address
    gchar*   path;        // See goa.h
    gchar*   filter;      // A Gmail search, NULL or empty for all mail
    gchar*   state_file;  // Remembers the last mail seen, shared by all
} MailConfig;

typedef struct _MailItem
{
    guint32 uid;          // Its number in the inbox, 0 if it isn't a real mail
    gchar* from;
    gchar* subject;
    gchar* link;          // Opens the mail in the browser, or NULL
} MailItem;

typedef enum
{
    MAIL_WATCH_CONNECTING,
    MAIL_WATCH_OK,
    MAIL_WATCH_OFFLINE,   // Keeps trying
    MAIL_WATCH_SIGN_IN    // Stopped, the user has to sign in
} MailWatchState;

typedef struct _MailWatch MailWatch;

// Both are called on the main thread, and never after mail_watch_stop()
//
typedef void (*MailStateFunc) (
    MailWatchState state,
    const gchar*   message,
    gpointer       user_data
);
typedef void (*MailNewFunc) (
    const MailItem* item,
    gpointer        user_data
);

// A mail that was told about has been read, archived or deleted somewhere
//
typedef void (*MailReadFunc) (
    guint32  uid,
    gpointer user_data
);

/**
 * Starts watching one Google account.
 */
MailWatch* mail_watch_start(
    const MailConfig* config,
    MailStateFunc     on_state,
    MailNewFunc       on_new,
    MailReadFunc      on_read,
    gpointer          user_data
);

/**
 * Stops following a mail, because the user went to it. Mail that is still
 * being followed is told about again after a restart.
 */
void mail_watch_forget(
    MailWatch* watch,
    guint32    uid
);

void mail_watch_stop(
    MailWatch* watch
);

void mail_config_free(
    MailConfig* config
);

void mail_item_free(
    MailItem* item
);

/**
 * Decodes a mail header (=?UTF-8?B?...?=) to plain text on one line.
 */
gchar* mail_decode_header(
    const gchar* raw
);

#endif
