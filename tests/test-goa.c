#include "../toys/mailalert/goa.h"

// Only Google accounts with Mail turned on count, and all of those do
//
int main(void)
{
    const gchar* text =
        "({'/a/manager': {'org.gnome.OnlineAccounts.Manager': @a{sv} {}},"
        "'/a/1': {'org.gnome.OnlineAccounts.Account': {'ProviderType': <'google'>, 'MailDisabled': <false>},"
        "         'org.gnome.OnlineAccounts.Mail': {'EmailAddress': <'one@gmail.com'>}},"
        "'/a/2': {'org.gnome.OnlineAccounts.Account': {'ProviderType': <'google'>, 'MailDisabled': <true>}},"
        "'/a/3': {'org.gnome.OnlineAccounts.Account': {'ProviderType': <'exchange'>, 'MailDisabled': <false>},"
        "         'org.gnome.OnlineAccounts.Mail': {'EmailAddress': <'x@work.com'>}},"
        "'/a/4': {'org.gnome.OnlineAccounts.Account': {'ProviderType': <'google'>, 'MailDisabled': <false>},"
        "         'org.gnome.OnlineAccounts.Mail': {'EmailAddress': <'two@gmail.com'>}}},)";
    g_autoptr(GError)   error = NULL;
    g_autoptr(GVariant) reply =
        g_variant_parse(
            G_VARIANT_TYPE("(a{oa{sa{sv}}})"), text, NULL, NULL, &error
        );

    g_assert_no_error(error);

    g_autoptr(GPtrArray) found = mail_accounts_parse(reply);

    g_assert_cmpuint(found->len, ==, 2);
    g_assert_cmpstr(((MailAccount*) found->pdata[0])->address, ==, "one@gmail.com");
    g_assert_cmpstr(((MailAccount*) found->pdata[1])->address, ==, "two@gmail.com");
    g_assert_cmpstr(((MailAccount*) found->pdata[1])->path,    ==, "/a/4");

    return 0;
}
