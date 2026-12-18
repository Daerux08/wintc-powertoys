#include <glib.h>
#include <gtk/gtk.h>

#include "../../lib/powertoys.h"
#include "srchbar.h"

//
// STATIC DATA
//
static GtkCssProvider*     s_css  = NULL;
static WinTCToolbarSearch* s_srch = NULL;

//
// TOY
//
static gboolean search_enable(
    WinTCPtContext*        ctx,
    G_GNUC_UNUSED GError** error
)
{
    s_css = gtk_css_provider_new();

    gtk_css_provider_load_from_resource(
        s_css,
        "/io/github/daerux08/wintc-powertoys/search/appstyles.css"
    );
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(),
        GTK_STYLE_PROVIDER(s_css),
        GTK_STYLE_PROVIDER_PRIORITY_FALLBACK
    );

    // Registers the toggle-search action on the taskbar window itself
    //
    s_srch = wintc_toolbar_search_new(wintc_pt_context_get_window(ctx));

    return TRUE;
}

static void search_disable(
    G_GNUC_UNUSED WinTCPtContext* ctx
)
{
    g_clear_object(&s_srch);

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
        search_enable,
        search_disable
    };

    return &s_toy;
}
