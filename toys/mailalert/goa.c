#include "goa.h"

static void account_free(
    MailAccount* account
)
{
    g_free(account->address);
    g_free(account->path);
    g_free(account);
}

GPtrArray* mail_accounts_parse(
    GVariant* reply
)
{
    GPtrArray*          accounts =
        g_ptr_array_new_with_free_func((GDestroyNotify) account_free);
    g_autoptr(GVariant) objects  = g_variant_get_child_value(reply, 0);
    GVariantIter        iter;
    const gchar*        object;
    GVariant*           ifaces;

    g_variant_iter_init(&iter, objects);

    while (g_variant_iter_next(&iter, "{&o@a{sa{sv}}}", &object, &ifaces))
    {
        g_autoptr(GVariant) account =
            g_variant_lookup_value(
                ifaces, GOA_IFACE "Account", G_VARIANT_TYPE_VARDICT
            );
        g_autoptr(GVariant) mail =
            g_variant_lookup_value(
                ifaces, GOA_IFACE "Mail", G_VARIANT_TYPE_VARDICT
            );
        const gchar* provider = "";
        const gchar* address  = "";
        gboolean     disabled = FALSE;

        // The Mail interface is only there while Mail is turned on
        //
        if (account && mail)
        {
            g_variant_lookup(account, "ProviderType", "&s", &provider);
            g_variant_lookup(account, "MailDisabled", "b",  &disabled);
            g_variant_lookup(mail,    "EmailAddress", "&s", &address);

            if (g_str_equal(provider, "google") && !disabled && *address)
            {
                MailAccount* found = g_new0(MailAccount, 1);

                found->address = g_strdup(address);
                found->path    = g_strdup(object);
                g_ptr_array_add(accounts, found);
            }
        }

        g_variant_unref(ifaces);
    }

    return accounts;
}

gchar* mail_account_token(
    const gchar*  path,
    GCancellable* cancel,
    GError**      error
)
{
    GError*                    err = NULL;
    g_autoptr(GDBusConnection) bus =
        g_bus_get_sync(G_BUS_TYPE_SESSION, cancel, error);

    if (!bus)
    {
        return NULL;
    }

    g_autoptr(GVariant) ret =
        g_dbus_connection_call_sync(
            bus, GOA_NAME, path,
            GOA_IFACE "OAuth2Based", "GetAccessToken",
            NULL, G_VARIANT_TYPE("(si)"),
            G_DBUS_CALL_FLAGS_NONE, -1, cancel, &err
        );
    gchar* token = NULL;

    if (ret)
    {
        g_variant_get(ret, "(si)", &token, NULL);
        return token;
    }

    g_autofree gchar* name = g_dbus_error_get_remote_error(err);

    if (g_strcmp0(name, GOA_IFACE "Error.NotAuthorized") == 0)
    {
        g_set_error_literal(
            error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
            "Google wants you to sign in again."
        );
        g_error_free(err);
    }
    else
    {
        g_dbus_error_strip_remote_error(err);
        g_propagate_error(error, err);
    }

    return NULL;
}
