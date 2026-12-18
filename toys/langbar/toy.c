#include <glib.h>
#include <gtk/gtk.h>

#include "../../lib/powertoys.h"
#include "langbar.h"

static gboolean langbar_enable(
    WinTCPtContext* ctx,
    GError**        error
)
{
    GtkWidget* lang_bar = wintc_lang_bar_new();

    if (!lang_bar)
    {
        g_set_error_literal(
            error,
            G_IO_ERROR,
            G_IO_ERROR_NOT_SUPPORTED,
            "the keyboard layout can only be shown on X11"
        );
        return FALSE;
    }

    if (!wintc_pt_context_add_tray_widget(ctx, lang_bar))
    {
        gtk_widget_destroy(lang_bar);

        g_set_error_literal(
            error,
            G_IO_ERROR,
            G_IO_ERROR_NOT_SUPPORTED,
            "the taskbar has no notification area"
        );
        return FALSE;
    }

    return TRUE;
}

// The indicator is destroyed by the host, and lets go of everything then
//
static void langbar_disable(
    G_GNUC_UNUSED WinTCPtContext* ctx
) {}

const WinTCPtToy* wintc_powertoy_get(void)
{
    static const WinTCPtToy s_toy = {
        WINTC_PT_API_VERSION,
        langbar_enable,
        langbar_disable
    };

    return &s_toy;
}
