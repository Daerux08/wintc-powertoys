#ifndef __TM_PROCS_H__
#define __TM_PROCS_H__

#include <glib.h>

//
// Reads what each process uses from /proc, and the machine's totals
//

typedef struct _TmProc
{
    gint     pid;
    gint     ppid;
    guint    uid;
    gboolean kthread;
    gchar*   name;

    gdouble  cpu;      // Percent of the whole machine
    guint64  mem;      // Resident memory, bytes
    gdouble  gpu;      // Percent of the GPU
    guint64  gpu_mem;  // Bytes
} TmProc;

typedef struct _TmTotals
{
    gdouble  cpu;
    gdouble  cpu_ghz;

    guint64  mem_used;
    guint64  mem_total;

    gboolean gpu_available;
    gdouble  gpu;
    guint64  gpu_mem_used;
    guint64  gpu_mem_total;

    gdouble  net_bytes_per_sec;
    gdouble  net_link_bytes_per_sec; // 0 when the link speed isn't known

    guint    n_procs;
} TmTotals;

typedef struct _TmSampler TmSampler;

TmSampler* tm_sampler_new(void);
void tm_sampler_free(
    TmSampler* sampler
);

/**
 * @return The processes, as a table of PID -> TmProc, free with
 *         g_hash_table_unref().
 */
GHashTable* tm_sampler_sample(
    TmSampler* sampler,
    TmTotals*  totals
);

#endif
