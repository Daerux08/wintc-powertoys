#ifndef __AUTODIM_DDC_H__
#define __AUTODIM_DDC_H__

#include <glib.h>

//
// The monitor's own brightness, over DDC/CI (I2C through the video cable).
// These block for a few hundred milliseconds, so call them off the main
// thread.
//

#define AUTODIM_VCP_BRIGHTNESS 0x10

#define AUTODIM_DDC_ERROR autodim_ddc_error_quark()

typedef enum
{
    AUTODIM_DDC_ERROR_NO_ACCESS,   // Not allowed to use the I2C devices
    AUTODIM_DDC_ERROR_NO_MONITOR,  // No monitor answered
    AUTODIM_DDC_ERROR_FAILED
} AutodimDdcError;

GQuark autodim_ddc_error_quark(void);

/**
 * Finds a monitor that answers DDC/CI brightness requests.
 *
 * @return An open file descriptor, or -1.
 */
gint autodim_ddc_open_monitor(
    GError** error
);

gboolean autodim_ddc_get(
    gint     fd,
    guint8   vcp,
    guint*   current,
    guint*   maximum,
    GError** error
);

gboolean autodim_ddc_set(
    gint     fd,
    guint8   vcp,
    guint    value,
    GError** error
);

// The packets, separate so they can be tested
//
gsize autodim_ddc_build_get(
    guint8  vcp,
    guint8* buffer
);

gsize autodim_ddc_build_set(
    guint8  vcp,
    guint   value,
    guint8* buffer
);

gboolean autodim_ddc_parse_get_reply(
    const guint8* reply,
    gsize         length,
    guint8        vcp,
    guint*        current,
    guint*        maximum
);

#endif
