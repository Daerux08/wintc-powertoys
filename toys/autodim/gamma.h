#ifndef __AUTODIM_GAMMA_H__
#define __AUTODIM_GAMMA_H__

#include <glib.h>
#include <X11/Xlib.h>

//
// Dims the picture through the video card's gamma tables, for monitors
// whose own brightness can't be set
//

typedef struct _AutodimGamma AutodimGamma;

/**
 * Remembers the gamma tables as they are, to put them back later.
 */
AutodimGamma* autodim_gamma_new(
    Display* xdisplay
);

gboolean autodim_gamma_available(
    AutodimGamma* gamma
);

/**
 * @param level 0 to 1, 1 being the remembered tables.
 */
void autodim_gamma_apply(
    AutodimGamma* gamma,
    gdouble       level
);

/**
 * Puts the remembered tables back.
 */
void autodim_gamma_free(
    AutodimGamma* gamma
);

/**
 * TRUE for remote sessions (xrdp), where there is no monitor to dim.
 */
gboolean autodim_display_is_remote(
    Display* xdisplay
);

#endif
