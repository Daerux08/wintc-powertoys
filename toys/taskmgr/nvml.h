#ifndef __TM_NVML_H__
#define __TM_NVML_H__

#include <glib.h>

//
// NVIDIA GPU usage, through the driver's own library (loaded at run time,
// so the task manager works without it)
//

typedef struct _TmGpuTotals
{
    gboolean available;
    gdouble  util;      // Percent
    guint64  mem_used;  // Bytes
    guint64  mem_total;
} TmGpuTotals;

typedef struct _TmGpuProc
{
    gdouble util;       // Percent of the GPU
    guint64 mem_used;   // Bytes, 0 if the driver doesn't say
} TmGpuProc;

gboolean tm_nvml_init(void);

/**
 * Fills totals, and a table of PID -> TmGpuProc (free with
 * g_hash_table_unref()).
 */
GHashTable* tm_nvml_sample(
    TmGpuTotals* totals
);

#endif
