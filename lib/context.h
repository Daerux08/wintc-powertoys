#ifndef __WINTC_PT_CONTEXT_H__
#define __WINTC_PT_CONTEXT_H__

#include "powertoys.h"

G_BEGIN_DECLS

//
// For hosts only, toys are given their context
//
WinTCPtContext* wintc_pt_context_new(
    GtkWindow*   window,
    const gchar* dir
);

/**
 * Undoes everything the toy hooked up through its context.
 */
void wintc_pt_context_free(
    WinTCPtContext* ctx
);

G_END_DECLS

#endif
