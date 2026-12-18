#ifndef __FILES_H__
#define __FILES_H__

#include <gio/gio.h>
#include <glib.h>

//
// PUBLIC FUNCTIONS
//

/**
 * Searches the user's home folder for files and folders whose name contains
 * the query, on a worker thread. Hidden files and folders are skipped and
 * links to folders are not followed. Shallower matches, and names starting
 * with the query, come first.
 *
 * @param query       The text to search for.
 * @param max_results The maximum number of results.
 * @param cancellable Cancels the search.
 * @param callback    Called on the calling thread's main context when done.
 * @param user_data   Passed to the callback.
 */
void wintc_srch_search_files_async(
    const gchar*        query,
    guint               max_results,
    GCancellable*       cancellable,
    GAsyncReadyCallback callback,
    gpointer            user_data
);

/**
 * Finishes a file search.
 *
 * @param result The result passed to the callback.
 * @param error  Storage for an error (G_IO_ERROR_CANCELLED if cancelled).
 * @return An array of absolute paths (gchar*), or NULL on error. Free with
 *         g_ptr_array_unref().
 */
GPtrArray* wintc_srch_search_files_finish(
    GAsyncResult* result,
    GError**      error
);

#endif
