#include <gio/gio.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>
#include <wintc/comgtk.h>

#include "files.h"

//
// PRIVATE CONSTANTS
//
// Limits so a search over a huge home folder stays quick - the results are
// for picking something by name, not an exhaustive listing
//
#define SEARCH_MAX_DEPTH       12
#define SEARCH_MAX_ENTRIES     500000
#define SEARCH_MAX_TIME_US     (4 * G_USEC_PER_SEC)
#define SEARCH_COLLECT_MATCHES 64
#define SEARCH_CANCEL_CHECK    512

//
// PRIVATE STRUCTURES
//
typedef struct _SearchParams
{
    gchar* query_folded;
    guint  max_results;
} SearchParams;

typedef struct _SearchDir
{
    gchar* path;
    guint  depth;
} SearchDir;

typedef struct _SearchMatch
{
    gchar* path;
    gchar* name_folded;
    guint  score;
} SearchMatch;

//
// FORWARD DECLARATIONS
//
static void search_params_free(
    SearchParams* params
);
static void search_dir_free(
    SearchDir* dir
);
static void search_match_free(
    SearchMatch* match
);
static gint search_match_compare(
    gconstpointer a,
    gconstpointer b
);
static gboolean is_skipped_dir(
    const gchar* name
);
static void search_files_thread(
    GTask*        task,
    gpointer      source_object,
    gpointer      task_data,
    GCancellable* cancellable
);

//
// PUBLIC FUNCTIONS
//
void wintc_srch_search_files_async(
    const gchar*        query,
    guint               max_results,
    GCancellable*       cancellable,
    GAsyncReadyCallback callback,
    gpointer            user_data
)
{
    GTask*        task   = g_task_new(NULL, cancellable, callback, user_data);
    SearchParams* params = g_new0(SearchParams, 1);

    params->query_folded = g_utf8_casefold(query, -1);
    params->max_results  = max_results;

    g_task_set_task_data(
        task,
        params,
        (GDestroyNotify) search_params_free
    );
    g_task_set_return_on_cancel(task, TRUE);

    g_task_run_in_thread(task, search_files_thread);
    g_object_unref(task);
}

GPtrArray* wintc_srch_search_files_finish(
    GAsyncResult* result,
    GError**      error
)
{
    return g_task_propagate_pointer(G_TASK(result), error);
}

//
// PRIVATE FUNCTIONS
//
static void search_params_free(
    SearchParams* params
)
{
    g_free(params->query_folded);
    g_free(params);
}

static void search_dir_free(
    SearchDir* dir
)
{
    g_free(dir->path);
    g_free(dir);
}

static void search_match_free(
    SearchMatch* match
)
{
    g_free(match->path);
    g_free(match->name_folded);
    g_free(match);
}

static gint search_match_compare(
    gconstpointer a,
    gconstpointer b
)
{
    const SearchMatch* match_a = *((SearchMatch**) a);
    const SearchMatch* match_b = *((SearchMatch**) b);

    if (match_a->score != match_b->score)
    {
        return match_a->score < match_b->score ? -1 : 1;
    }

    return g_strcmp0(match_a->name_folded, match_b->name_folded);
}

static gboolean is_skipped_dir(
    const gchar* name
)
{
    // Folders full of files nobody searches for by name
    //
    static const gchar* s_skipped[] = {
        "node_modules",
        "__pycache__",
        "site-packages"
    };

    for (gsize i = 0; i < G_N_ELEMENTS(s_skipped); i++)
    {
        if (g_strcmp0(name, s_skipped[i]) == 0)
        {
            return TRUE;
        }
    }

    return FALSE;
}

static void search_files_thread(
    GTask*        task,
    WINTC_UNUSED(gpointer source_object),
    gpointer      task_data,
    GCancellable* cancellable
)
{
    SearchParams* params  = (SearchParams*) task_data;
    GPtrArray*    matches =
        g_ptr_array_new_with_free_func((GDestroyNotify) search_match_free);
    GQueue*       queue   = g_queue_new();
    gint64        started = g_get_monotonic_time();
    guint         scanned = 0;

    // Breadth first, so things near the top of the home folder are found
    // before anything buried deep down
    //
    SearchDir* root = g_new0(SearchDir, 1);

    root->path  = g_strdup(g_get_home_dir());
    root->depth = 0;

    g_queue_push_tail(queue, root);

    while (
        !g_queue_is_empty(queue)              &&
        matches->len < SEARCH_COLLECT_MATCHES &&
        scanned      < SEARCH_MAX_ENTRIES
    )
    {
        SearchDir* dir    = g_queue_pop_head(queue);
        GDir*      handle = g_dir_open(dir->path, 0, NULL);

        if (!handle)
        {
            search_dir_free(dir);
            continue;
        }

        const gchar* name;

        while ((name = g_dir_read_name(handle)))
        {
            scanned++;

            if (scanned % SEARCH_CANCEL_CHECK == 0)
            {
                if (
                    g_cancellable_is_cancelled(cancellable) ||
                    g_get_monotonic_time() - started > SEARCH_MAX_TIME_US
                )
                {
                    break;
                }
            }

            if (name[0] == '.')
            {
                continue;
            }

            gchar*   full_path = g_build_filename(dir->path, name, NULL);
            gchar*   display   = g_filename_display_name(name);
            gchar*   folded    = g_utf8_casefold(display, -1);
            GStatBuf st;
            gboolean is_dir    =
                g_lstat(full_path, &st) == 0 && S_ISDIR(st.st_mode);

            g_free(display);

            if (strstr(folded, params->query_folded))
            {
                SearchMatch* match = g_new0(SearchMatch, 1);

                // Names starting with the query beat names merely
                // containing it, then shallower beats deeper
                //
                match->path        = g_strdup(full_path);
                match->name_folded = g_strdup(folded);
                match->score       =
                    (
                        g_str_has_prefix(folded, params->query_folded) ?
                            0 : 100
                    ) + dir->depth;

                g_ptr_array_add(matches, match);
            }

            if (
                is_dir                            &&
                dir->depth + 1 < SEARCH_MAX_DEPTH &&
                !is_skipped_dir(name)
            )
            {
                SearchDir* child = g_new0(SearchDir, 1);

                child->path  = g_steal_pointer(&full_path);
                child->depth = dir->depth + 1;

                g_queue_push_tail(queue, child);
            }

            g_free(full_path);
            g_free(folded);
        }

        g_dir_close(handle);
        search_dir_free(dir);

        if (
            g_cancellable_is_cancelled(cancellable) ||
            g_get_monotonic_time() - started > SEARCH_MAX_TIME_US
        )
        {
            break;
        }
    }

    g_queue_free_full(queue, (GDestroyNotify) search_dir_free);

    if (g_task_return_error_if_cancelled(task))
    {
        g_ptr_array_unref(matches);
        return;
    }

    // Best first, then hand back just the paths
    //
    g_ptr_array_sort(matches, search_match_compare);

    GPtrArray* results = g_ptr_array_new_with_free_func(g_free);

    for (guint i = 0; i < matches->len && i < params->max_results; i++)
    {
        SearchMatch* match = g_ptr_array_index(matches, i);

        g_ptr_array_add(results, g_steal_pointer(&(match->path)));
    }

    g_ptr_array_unref(matches);

    g_task_return_pointer(
        task,
        results,
        (GDestroyNotify) g_ptr_array_unref
    );
}
