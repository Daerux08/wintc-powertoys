#ifndef __MAILALERT_GOA_H__
#define __MAILALERT_GOA_H__

#include <gio/gio.h>

//
// The Google accounts the user signed in to with GNOME Online Accounts
//

#define GOA_NAME  "org.gnome.OnlineAccounts"
#define GOA_PATH  "/org/gnome/OnlineAccounts"
#define GOA_IFACE "org.gnome.OnlineAccounts."

typedef struct _MailAccount
{
    gchar* address;
    gchar* path;     // D-Bus path, for mail_account_token()
} MailAccount;

/**
 * Picks the Google accounts that have Mail turned on out of the reply to
 * GetManagedObjects.
 *
 * @return An array of MailAccount, which frees them.
 */
GPtrArray* mail_accounts_parse(
    GVariant* reply
);

/**
 * Gets a key that opens the mailbox for about an hour. This blocks, so it is
 * only called from the mail threads.
 *
 * @return The key, or NULL. The error is G_IO_ERROR_PERMISSION_DENIED if the
 *         user has to sign in again.
 */
gchar* mail_account_token(
    const gchar*  path,
    GCancellable* cancel,
    GError**      error
);

#endif
