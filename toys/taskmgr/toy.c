#include <gio/gio.h>
#include <glib.h>
#include "../../lib/powertoys.h"

//
// Opens the Task Manager from the taskbar's menu ("Task Manager"), in place
// of the taskbar's own choice
//

static gchar* s_path_program = NULL;

static void on_action_taskmgr_activate(
    G_GNUC_UNUSED GSimpleAction* action,
    G_GNUC_UNUSED GVariant*      parameter,
    G_GNUC_UNUSED gpointer       user_data
)
{
    GError* error = NULL;
    gchar*  argv[] = { s_path_program, NULL };

    if (
        !g_spawn_async(
            NULL, argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, &error
        )
    )
    {
        g_warning("powertoys: taskmgr: %s", error->message);
        g_clear_error(&error);
    }
}

static gboolean taskmgr_enable(
    WinTCPtContext* ctx,
    GError**        error
)
{
    g_free(s_path_program);
    s_path_program = wintc_pt_context_get_file(ctx, "wintc-pt-taskmgr");

    if (!g_file_test(s_path_program, G_FILE_TEST_IS_EXECUTABLE))
    {
        g_set_error(
            error, G_FILE_ERROR, G_FILE_ERROR_NOENT,
            "The Task Manager program is missing (%s).", s_path_program
        );
        return FALSE;
    }

    GSimpleAction* action = g_simple_action_new("taskmgr", NULL);

    g_signal_connect(
        action, "activate", G_CALLBACK(on_action_taskmgr_activate), NULL
    );

    wintc_pt_context_add_action(ctx, G_ACTION(action));
    g_object_unref(action);

    return TRUE;
}

static void taskmgr_disable(
    G_GNUC_UNUSED WinTCPtContext* ctx
)
{
    // Actions are put back by the context
}

static const WinTCPtToy S_TOY = {
    .api_version = WINTC_PT_API_VERSION,
    .enable      = taskmgr_enable,
    .disable     = taskmgr_disable
};

const WinTCPtToy* wintc_powertoy_get(void)
{
    return &S_TOY;
}
