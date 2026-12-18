#include <dlfcn.h>
#include <glib.h>

#include "nvml.h"

//
// The parts of nvml.h we need - the header isn't installed with the driver
//
#define NVML_SUCCESS                 0
#define NVML_ERROR_INSUFFICIENT_SIZE 7
#define NVML_VALUE_NOT_AVAILABLE     (~0ULL)

typedef void* nvmlDevice_t;

typedef struct
{
    unsigned int gpu;
    unsigned int memory;
} nvmlUtilization_t;

typedef struct
{
    unsigned long long total;
    unsigned long long free;
    unsigned long long used;
} nvmlMemory_t;

typedef struct
{
    unsigned int       pid;
    unsigned long long usedGpuMemory;
    unsigned int       gpuInstanceId;
    unsigned int       computeInstanceId;
} nvmlProcessInfo_t;

typedef struct
{
    unsigned int       pid;
    unsigned long long timeStamp;
    unsigned int       smUtil;
    unsigned int       memUtil;
    unsigned int       encUtil;
    unsigned int       decUtil;
} nvmlProcessUtilizationSample_t;

typedef int (*InitFunc)          (void);
typedef int (*GetCountFunc)      (unsigned int*);
typedef int (*GetHandleFunc)     (unsigned int, nvmlDevice_t*);
typedef int (*GetUtilFunc)       (nvmlDevice_t, nvmlUtilization_t*);
typedef int (*GetMemFunc)        (nvmlDevice_t, nvmlMemory_t*);
typedef int (*GetProcsFunc)      (nvmlDevice_t, unsigned int*, nvmlProcessInfo_t*);
typedef int (*GetProcUtilFunc)   (
    nvmlDevice_t,
    nvmlProcessUtilizationSample_t*,
    unsigned int*,
    unsigned long long
);

//
// STATIC DATA
//
static gboolean        s_loaded = FALSE;
static GetCountFunc    p_get_count;
static GetHandleFunc   p_get_handle;
static GetUtilFunc     p_get_util;
static GetMemFunc      p_get_mem;
static GetProcsFunc    p_get_graphics_procs;
static GetProcsFunc    p_get_compute_procs;
static GetProcUtilFunc p_get_proc_util;

static unsigned long long s_last_seen = 0;

//
// PRIVATE FUNCTIONS
//
static void* find_symbol(
    void*        dl,
    const gchar* name_new,
    const gchar* name_old
)
{
    void* sym = dlsym(dl, name_new);

    return sym ? sym : (name_old ? dlsym(dl, name_old) : NULL);
}

static void add_procs(
    nvmlDevice_t device,
    GetProcsFunc get_procs,
    GHashTable*  procs
)
{
    unsigned int       count = 0;
    nvmlProcessInfo_t* infos = NULL;

    if (!get_procs)
    {
        return;
    }

    // Processes come and go between the two calls, so allow some spare
    //
    if (get_procs(device, &count, NULL) != NVML_ERROR_INSUFFICIENT_SIZE)
    {
        return;
    }

    count += 8;
    infos  = g_new0(nvmlProcessInfo_t, count);

    if (get_procs(device, &count, infos) == NVML_SUCCESS)
    {
        for (unsigned int i = 0; i < count; i++)
        {
            TmGpuProc* proc =
                g_hash_table_lookup(procs, GUINT_TO_POINTER(infos[i].pid));

            if (!proc)
            {
                proc = g_new0(TmGpuProc, 1);
                g_hash_table_insert(
                    procs, GUINT_TO_POINTER(infos[i].pid), proc
                );
            }

            if (infos[i].usedGpuMemory != NVML_VALUE_NOT_AVAILABLE)
            {
                proc->mem_used += infos[i].usedGpuMemory;
            }
        }
    }

    g_free(infos);
}

//
// PUBLIC FUNCTIONS
//
gboolean tm_nvml_init(void)
{
    void* dl = dlopen("libnvidia-ml.so.1", RTLD_LAZY | RTLD_LOCAL);

    if (!dl)
    {
        return FALSE;
    }

    InitFunc init = (InitFunc) find_symbol(dl, "nvmlInit_v2", "nvmlInit");

    p_get_count          = (GetCountFunc)
        find_symbol(dl, "nvmlDeviceGetCount_v2", "nvmlDeviceGetCount");
    p_get_handle         = (GetHandleFunc)
        find_symbol(
            dl, "nvmlDeviceGetHandleByIndex_v2", "nvmlDeviceGetHandleByIndex"
        );
    p_get_util           = (GetUtilFunc)
        find_symbol(dl, "nvmlDeviceGetUtilizationRates", NULL);
    p_get_mem            = (GetMemFunc)
        find_symbol(dl, "nvmlDeviceGetMemoryInfo", NULL);
    p_get_graphics_procs = (GetProcsFunc)
        find_symbol(
            dl,
            "nvmlDeviceGetGraphicsRunningProcesses_v3",
            "nvmlDeviceGetGraphicsRunningProcesses_v2"
        );
    p_get_compute_procs  = (GetProcsFunc)
        find_symbol(
            dl,
            "nvmlDeviceGetComputeRunningProcesses_v3",
            "nvmlDeviceGetComputeRunningProcesses_v2"
        );
    p_get_proc_util      = (GetProcUtilFunc)
        find_symbol(dl, "nvmlDeviceGetProcessUtilization", NULL);

    s_loaded =
        init && p_get_count && p_get_handle && p_get_util && p_get_mem &&
        init() == NVML_SUCCESS;

    return s_loaded;
}

GHashTable* tm_nvml_sample(
    TmGpuTotals* totals
)
{
    GHashTable*  procs =
        g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
    unsigned int n_devices = 0;
    gdouble      util_sum  = 0;

    totals->available = FALSE;
    totals->util      = 0;
    totals->mem_used  = 0;
    totals->mem_total = 0;

    if (!s_loaded || p_get_count(&n_devices) != NVML_SUCCESS)
    {
        return procs;
    }

    unsigned long long newest = s_last_seen;

    for (unsigned int d = 0; d < n_devices; d++)
    {
        nvmlDevice_t      device;
        nvmlUtilization_t util;
        nvmlMemory_t      mem;

        if (p_get_handle(d, &device) != NVML_SUCCESS)
        {
            continue;
        }

        if (
            p_get_util(device, &util) == NVML_SUCCESS &&
            p_get_mem(device, &mem)   == NVML_SUCCESS
        )
        {
            totals->available  = TRUE;
            util_sum          += util.gpu;
            totals->mem_used  += mem.used;
            totals->mem_total += mem.total;
        }

        add_procs(device, p_get_graphics_procs, procs);
        add_procs(device, p_get_compute_procs,  procs);

        // Per process use, over the samples since we last asked
        //
        unsigned int count = 0;

        if (
            p_get_proc_util &&
            p_get_proc_util(device, NULL, &count, s_last_seen) ==
                NVML_ERROR_INSUFFICIENT_SIZE &&
            count > 0
        )
        {
            nvmlProcessUtilizationSample_t* samples =
                g_new0(nvmlProcessUtilizationSample_t, count);

            if (
                p_get_proc_util(device, samples, &count, s_last_seen) ==
                    NVML_SUCCESS
            )
            {
                for (unsigned int i = 0; i < count; i++)
                {
                    TmGpuProc* proc =
                        g_hash_table_lookup(
                            procs, GUINT_TO_POINTER(samples[i].pid)
                        );

                    if (!proc)
                    {
                        proc = g_new0(TmGpuProc, 1);
                        g_hash_table_insert(
                            procs, GUINT_TO_POINTER(samples[i].pid), proc
                        );
                    }

                    proc->util = MAX(proc->util, (gdouble) samples[i].smUtil);
                    newest     = MAX(newest, samples[i].timeStamp);
                }
            }

            g_free(samples);
        }
    }

    s_last_seen  = newest;
    totals->util = n_devices ? util_sum / n_devices : 0;

    return procs;
}
