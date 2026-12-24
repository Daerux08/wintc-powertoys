#include <glib.h>
#include <math.h>
#include <X11/extensions/Xrandr.h>
#include <X11/Xlib.h>

#include "gamma.h"

struct _AutodimGamma
{
    Display* xdisplay;
    GArray*  crtcs;     // RRCrtc
    GPtrArray* originals; // XRRCrtcGamma*
};

//
// PRIVATE FUNCTIONS
//
static void free_gamma(
    gpointer data
)
{
    XRRFreeGamma((XRRCrtcGamma*) data);
}

//
// PUBLIC FUNCTIONS
//
AutodimGamma* autodim_gamma_new(
    Display* xdisplay
)
{
    AutodimGamma* gamma = g_new0(AutodimGamma, 1);
    gint          event_base;
    gint          error_base;

    gamma->xdisplay  = xdisplay;
    gamma->crtcs     = g_array_new(FALSE, FALSE, sizeof(RRCrtc));
    gamma->originals = g_ptr_array_new_with_free_func(free_gamma);

    if (!XRRQueryExtension(xdisplay, &event_base, &error_base))
    {
        return gamma;
    }

    XRRScreenResources* res =
        XRRGetScreenResourcesCurrent(xdisplay, DefaultRootWindow(xdisplay));

    for (gint i = 0; res && i < res->ncrtc; i++)
    {
        XRRCrtcInfo* info = XRRGetCrtcInfo(xdisplay, res, res->crtcs[i]);

        // Only CRTCs that show something
        //
        if (info && info->mode != None && info->noutput > 0)
        {
            gint size = XRRGetCrtcGammaSize(xdisplay, res->crtcs[i]);

            if (size > 1)
            {
                XRRCrtcGamma* original =
                    XRRGetCrtcGamma(xdisplay, res->crtcs[i]);

                if (original)
                {
                    g_array_append_val(gamma->crtcs, res->crtcs[i]);
                    g_ptr_array_add(gamma->originals, original);
                }
            }
        }

        if (info)
        {
            XRRFreeCrtcInfo(info);
        }
    }

    if (res)
    {
        XRRFreeScreenResources(res);
    }

    return gamma;
}

gboolean autodim_gamma_available(
    AutodimGamma* gamma
)
{
    return gamma->crtcs->len > 0;
}

void autodim_gamma_apply(
    AutodimGamma* gamma,
    gdouble       level
)
{
    level = CLAMP(level, 0.0, 1.0);

    for (guint c = 0; c < gamma->crtcs->len; c++)
    {
        XRRCrtcGamma* original = g_ptr_array_index(gamma->originals, c);
        XRRCrtcGamma* dimmed   = XRRAllocGamma(original->size);

        for (gint i = 0; i < original->size; i++)
        {
            dimmed->red[i]   = (gushort) lround(original->red[i]   * level);
            dimmed->green[i] = (gushort) lround(original->green[i] * level);
            dimmed->blue[i]  = (gushort) lround(original->blue[i]  * level);
        }

        XRRSetCrtcGamma(
            gamma->xdisplay,
            g_array_index(gamma->crtcs, RRCrtc, c),
            dimmed
        );
        XRRFreeGamma(dimmed);
    }

    XFlush(gamma->xdisplay);
}

void autodim_gamma_free(
    AutodimGamma* gamma
)
{
    for (guint c = 0; c < gamma->crtcs->len; c++)
    {
        XRRSetCrtcGamma(
            gamma->xdisplay,
            g_array_index(gamma->crtcs, RRCrtc, c),
            g_ptr_array_index(gamma->originals, c)
        );
    }

    XFlush(gamma->xdisplay);

    g_array_unref(gamma->crtcs);
    g_ptr_array_unref(gamma->originals);
    g_free(gamma);
}

gboolean autodim_display_is_remote(
    Display* xdisplay
)
{
    XRRScreenResources* res =
        XRRGetScreenResourcesCurrent(xdisplay, DefaultRootWindow(xdisplay));
    gboolean            remote = FALSE;

    for (gint i = 0; res && i < res->noutput; i++)
    {
        XRROutputInfo* info = XRRGetOutputInfo(xdisplay, res, res->outputs[i]);

        if (info && g_str_has_prefix(info->name, "rdp"))
        {
            remote = TRUE;
        }

        if (info)
        {
            XRRFreeOutputInfo(info);
        }
    }

    if (res)
    {
        XRRFreeScreenResources(res);
    }

    return remote;
}
