#include <glib.h>
#include <glib/gstdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nvml.h"
#include "procs.h"

#define PF_KTHREAD 0x00200000

//
// PRIVATE STRUCTURES
//
struct _TmSampler
{
    GHashTable* prev_ticks; // PID -> guint64 CPU ticks
    guint64     prev_total;
    guint64     prev_idle;

    guint64     prev_net_bytes;
    gint64      prev_net_time;

    gsize       page_size;
    gboolean    have_nvml;
};

//
// PRIVATE FUNCTIONS
//
static void proc_free(
    TmProc* proc
)
{
    g_free(proc->name);
    g_free(proc);
}

static gboolean read_cpu_totals(
    guint64* total,
    guint64* idle
)
{
    gchar*   contents = NULL;
    gboolean success  = FALSE;

    if (g_file_get_contents("/proc/stat", &contents, NULL, NULL))
    {
        guint64 v[10] = { 0 };

        if (
            sscanf(
                contents,
                "cpu %lu %lu %lu %lu %lu %lu %lu %lu %lu %lu",
                &v[0], &v[1], &v[2], &v[3], &v[4],
                &v[5], &v[6], &v[7], &v[8], &v[9]
            ) >= 4
        )
        {
            // guest time is already counted in user time
            //
            *total  = v[0] + v[1] + v[2] + v[3] + v[4] + v[5] + v[6] + v[7];
            *idle   = v[3] + v[4];
            success = TRUE;
        }
    }

    g_free(contents);

    return success;
}

static gdouble read_cpu_ghz(void)
{
    gchar*  contents = NULL;
    gdouble sum      = 0;
    gint    n        = 0;

    if (g_file_get_contents("/proc/cpuinfo", &contents, NULL, NULL))
    {
        gchar** lines = g_strsplit(contents, "\n", -1);

        for (gchar** line = lines; *line; line++)
        {
            if (g_str_has_prefix(*line, "cpu MHz"))
            {
                const gchar* colon = strchr(*line, ':');

                if (colon)
                {
                    sum += g_ascii_strtod(colon + 1, NULL);
                    n++;
                }
            }
        }

        g_strfreev(lines);
    }

    g_free(contents);

    return n ? sum / n / 1000.0 : 0;
}

static void read_memory(
    TmTotals* totals
)
{
    gchar*  contents  = NULL;
    guint64 total     = 0;
    guint64 available = 0;

    if (g_file_get_contents("/proc/meminfo", &contents, NULL, NULL))
    {
        gchar** lines = g_strsplit(contents, "\n", -1);

        for (gchar** line = lines; *line; line++)
        {
            sscanf(*line, "MemTotal: %lu kB",     &total);
            sscanf(*line, "MemAvailable: %lu kB", &available);
        }

        g_strfreev(lines);
    }

    g_free(contents);

    totals->mem_total = total * 1024;
    totals->mem_used  = (total - MIN(available, total)) * 1024;
}

// Real network cards only - not loopback, VPNs or bridges, which would
// count the same traffic twice
//
static void read_network(
    TmSampler* sampler,
    TmTotals*  totals
)
{
    gchar*  contents   = NULL;
    guint64 bytes      = 0;
    gdouble link       = 0;

    if (g_file_get_contents("/proc/net/dev", &contents, NULL, NULL))
    {
        gchar** lines = g_strsplit(contents, "\n", -1);

        for (gchar** line = lines; *line; line++)
        {
            gchar*  colon = strchr(*line, ':');
            guint64 rx    = 0;
            guint64 tx    = 0;

            if (!colon)
            {
                continue;
            }

            *colon = '\0';

            gchar* iface  = g_strstrip(*line);
            gchar* device =
                g_build_filename("/sys/class/net", iface, "device", NULL);

            if (
                g_file_test(device, G_FILE_TEST_EXISTS) &&
                sscanf(
                    colon + 1,
                    "%lu %*u %*u %*u %*u %*u %*u %*u %lu",
                    &rx,
                    &tx
                ) == 2
            )
            {
                gchar* path_state =
                    g_build_filename("/sys/class/net", iface, "operstate", NULL);
                gchar* path_speed =
                    g_build_filename("/sys/class/net", iface, "speed", NULL);
                gchar* state      = NULL;
                gchar* speed      = NULL;

                bytes += rx + tx;

                if (
                    g_file_get_contents(path_state, &state, NULL, NULL) &&
                    g_str_has_prefix(state, "up")
                )
                {
                    gint mbits = 0;

                    if (g_file_get_contents(path_speed, &speed, NULL, NULL))
                    {
                        mbits = atoi(speed);
                    }

                    if (mbits > 0)
                    {
                        link += mbits * 1000.0 * 1000.0 / 8.0;
                    }
                }

                g_free(state);
                g_free(speed);
                g_free(path_state);
                g_free(path_speed);
            }

            g_free(device);
        }

        g_strfreev(lines);
    }

    g_free(contents);

    gint64 now = g_get_monotonic_time();

    if (sampler->prev_net_time && bytes >= sampler->prev_net_bytes)
    {
        totals->net_bytes_per_sec =
            (bytes - sampler->prev_net_bytes) /
            ((now - sampler->prev_net_time) / (gdouble) G_USEC_PER_SEC);
    }

    // Cards that don't give a speed (eg. Wi-Fi) are left out of the
    // percentage
    //
    totals->net_link_bytes_per_sec = link;

    sampler->prev_net_bytes = bytes;
    sampler->prev_net_time  = now;
}

static gchar* read_name(
    gint         pid,
    const gchar* comm
)
{
    // comm is cut off at 15 characters, the command line isn't
    //
    gchar* path    = g_strdup_printf("/proc/%d/cmdline", pid);
    gchar* cmdline = NULL;
    gsize  length  = 0;
    gchar* name    = NULL;

    if (
        g_file_get_contents(path, &cmdline, &length, NULL) &&
        length > 0 && cmdline[0] == '/'
    )
    {
        // Some programs (eg. Electron ones) rewrite their command line
        // into one string with spaces
        //
        gchar* space = strchr(cmdline, ' ');

        if (space)
        {
            *space = '\0';
        }

        gchar* base = g_path_get_basename(cmdline);

        // Only if it's the same program, scripts show as their interpreter
        //
        if (g_str_has_prefix(base, comm))
        {
            name = base;
        }
        else
        {
            g_free(base);
        }
    }

    g_free(cmdline);
    g_free(path);

    // The kernel cuts comm at 15 bytes, which can be in the middle of a letter
    // in Cyrillic and others, and GLib and GTK can't handle half a letter
    //
    gchar* valid = g_utf8_make_valid(name ? name : comm, -1);

    g_free(name);

    return valid;
}

static TmProc* read_proc(
    TmSampler* sampler,
    gint       pid,
    guint64*   ticks
)
{
    gchar*   path     = g_strdup_printf("/proc/%d/stat", pid);
    gchar*   contents = NULL;
    TmProc*  proc     = NULL;
    GStatBuf st;

    if (g_file_get_contents(path, &contents, NULL, NULL))
    {
        // The name is in brackets and can have spaces and brackets in it
        //
        gchar* open  = strchr(contents, '(');
        gchar* close = strrchr(contents, ')');

        guint   flags = 0;
        gint    ppid  = 0;
        guint64 utime = 0;
        guint64 stime = 0;
        glong   rss   = 0;

        if (
            open && close && close > open &&
            sscanf(
                close + 2,
                "%*c %d %*d %*d %*d %*d %u %*u %*u %*u %*u %lu %lu "
                "%*d %*d %*d %*d %*d %*d %*u %*u %ld",
                &ppid,
                &flags,
                &utime,
                &stime,
                &rss
            ) == 5
        )
        {
            gchar* proc_dir = g_strdup_printf("/proc/%d", pid);

            *close = '\0';

            proc          = g_new0(TmProc, 1);
            proc->pid     = pid;
            proc->ppid    = ppid;
            proc->kthread = (flags & PF_KTHREAD) != 0;
            proc->name    = read_name(pid, open + 1);
            proc->mem     = rss > 0 ? (guint64) rss * sampler->page_size : 0;
            proc->uid     = g_stat(proc_dir, &st) == 0 ? st.st_uid : 0;

            *ticks = utime + stime;

            g_free(proc_dir);
        }
    }

    g_free(contents);
    g_free(path);

    return proc;
}

//
// PUBLIC FUNCTIONS
//
TmSampler* tm_sampler_new(void)
{
    TmSampler* sampler = g_new0(TmSampler, 1);

    sampler->prev_ticks =
        g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    sampler->page_size  = (gsize) sysconf(_SC_PAGESIZE);
    sampler->have_nvml  = tm_nvml_init();

    return sampler;
}

void tm_sampler_free(
    TmSampler* sampler
)
{
    g_hash_table_unref(sampler->prev_ticks);
    g_free(sampler);
}

GHashTable* tm_sampler_sample(
    TmSampler* sampler,
    TmTotals*  totals
)
{
    GHashTable* procs      =
        g_hash_table_new_full(
            g_direct_hash, g_direct_equal, NULL, (GDestroyNotify) proc_free
        );
    GHashTable* ticks      =
        g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    guint64     total      = 0;
    guint64     idle       = 0;
    guint64     total_diff = 0;

    memset(totals, 0, sizeof(TmTotals));

    if (read_cpu_totals(&total, &idle))
    {
        total_diff = total - sampler->prev_total;

        if (sampler->prev_total && total_diff > 0)
        {
            totals->cpu =
                100.0 * (total_diff - (idle - sampler->prev_idle)) /
                total_diff;
        }

        sampler->prev_total = total;
        sampler->prev_idle  = idle;
    }

    // Processes
    //
    GDir*        dir = g_dir_open("/proc", 0, NULL);
    const gchar* entry;

    while (dir && (entry = g_dir_read_name(dir)))
    {
        if (!g_ascii_isdigit(entry[0]))
        {
            continue;
        }

        gint     pid       = atoi(entry);
        guint64  proc_ticks = 0;
        TmProc*  proc      = read_proc(sampler, pid, &proc_ticks);

        if (!proc)
        {
            continue;
        }

        guint64* prev =
            g_hash_table_lookup(sampler->prev_ticks, GINT_TO_POINTER(pid));

        if (prev && total_diff > 0 && proc_ticks >= *prev)
        {
            proc->cpu = 100.0 * (proc_ticks - *prev) / total_diff;
        }

        guint64* stored = g_new(guint64, 1);

        *stored = proc_ticks;

        g_hash_table_insert(ticks, GINT_TO_POINTER(pid), stored);
        g_hash_table_insert(procs, GINT_TO_POINTER(pid), proc);
    }

    if (dir)
    {
        g_dir_close(dir);
    }

    g_hash_table_unref(sampler->prev_ticks);
    sampler->prev_ticks = ticks;

    // GPU
    //
    TmGpuTotals    gpu;
    GHashTable*    gpu_procs = tm_nvml_sample(&gpu);
    GHashTableIter iter;
    gpointer       key;
    gpointer       value;

    totals->gpu_available = gpu.available;
    totals->gpu           = gpu.util;
    totals->gpu_mem_used  = gpu.mem_used;
    totals->gpu_mem_total = gpu.mem_total;

    g_hash_table_iter_init(&iter, gpu_procs);

    while (g_hash_table_iter_next(&iter, &key, &value))
    {
        TmProc*    proc     = g_hash_table_lookup(procs, key);
        TmGpuProc* gpu_proc = (TmGpuProc*) value;

        if (proc)
        {
            proc->gpu     = gpu_proc->util;
            proc->gpu_mem = gpu_proc->mem_used;
        }
    }

    g_hash_table_unref(gpu_procs);

    // The rest
    //
    totals->cpu_ghz = read_cpu_ghz();
    totals->n_procs = g_hash_table_size(procs);

    read_memory(totals);
    read_network(sampler, totals);

    return procs;
}
