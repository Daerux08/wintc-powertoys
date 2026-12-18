#include <glib.h>
#include <glib/gstdio.h>

#include "../lib/manager.h"

static gchar* s_bundle;

static void make_toy(
    const gchar* parent,
    const gchar* id,
    const gchar* version
)
{
    gchar* dir = g_build_filename(parent, id, NULL);
    gchar* ini = g_build_filename(dir, "toy.ini", NULL);
    gchar* lib = g_build_filename(dir, "toy.so", NULL);
    gchar* txt =
        g_strdup_printf(
            "[PowerToy]\nName=Toy %s\nVersion=%s\n"
            "Program=taskband\nApiVersion=1\n",
            id, version
        );

    g_assert_cmpint(g_mkdir_with_parents(dir, 0700), ==, 0);
    g_assert_true(g_file_set_contents(ini, txt, -1, NULL));
    g_assert_true(g_file_set_contents(lib, version, -1, NULL));

    g_free(dir); g_free(ini); g_free(lib); g_free(txt);
}

static void check(
    const gchar* id,
    gboolean     installed,
    gboolean     enabled,
    gboolean     crashed,
    const gchar* version
)
{
    GPtrArray* toys  = wintc_pt_manager_list();
    gboolean   found = FALSE;

    for (guint i = 0; i < toys->len; i++)
    {
        WinTCPtToyInfo* info = g_ptr_array_index(toys, i);

        if (g_strcmp0(info->id, id) == 0)
        {
            found = TRUE;
            g_assert_cmpint(info->installed, ==, installed);
            g_assert_cmpint(info->enabled,   ==, enabled);
            g_assert_cmpint(info->crashed,   ==, crashed);
            g_assert_cmpstr(info->version,   ==, version);
        }
    }

    g_assert_true(found);
    g_ptr_array_unref(toys);
}

static void test_lifecycle(void)
{
    make_toy(s_bundle, "one", "1.0");
    check("one", FALSE, FALSE, FALSE, "1.0");

    g_assert_true(wintc_pt_manager_add("one", NULL));
    check("one", TRUE, TRUE, FALSE, "1.0");

    g_assert_true(wintc_pt_manager_set_enabled("one", FALSE, NULL));
    check("one", TRUE, FALSE, FALSE, "1.0");

    g_assert_true(wintc_pt_manager_add("one", NULL));
    check("one", TRUE, TRUE, FALSE, "1.0");

    g_assert_true(wintc_pt_manager_remove("one", NULL));
    check("one", FALSE, FALSE, FALSE, "1.0");

    g_assert_true(wintc_pt_manager_remove("one", NULL));
}

static void test_update(void)
{
    make_toy(s_bundle, "two", "1.0");
    g_assert_true(wintc_pt_manager_add("two", NULL));

    make_toy(s_bundle, "two", "2.0");
    check("two", TRUE, TRUE, FALSE, "1.0");

    wintc_pt_manager_update_installed();
    check("two", TRUE, TRUE, FALSE, "2.0");
}

static void test_crashed(void)
{
    make_toy(s_bundle, "three", "1.0");
    g_assert_true(wintc_pt_manager_add("three", NULL));

    wintc_pt_manager_begin_load("taskband", "three");
    wintc_pt_manager_end_load("taskband");
    wintc_pt_manager_check_crashed("taskband");
    check("three", TRUE, TRUE, FALSE, "1.0");

    wintc_pt_manager_begin_load("taskband", "three");
    g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*three crashed*");
    wintc_pt_manager_check_crashed("taskband");
    g_test_assert_expected_messages();
    check("three", TRUE, FALSE, TRUE, "1.0");

    g_assert_true(wintc_pt_manager_add("three", NULL));
    check("three", TRUE, TRUE, FALSE, "1.0");
}

static void test_program_kept_runnable(void)
{
    gchar* prog = g_build_filename(s_bundle, "prog", "helper", NULL);
    gchar* data = g_build_filename(s_bundle, "prog", "toy.css", NULL);

    make_toy(s_bundle, "prog", "1.0");
    g_assert_true(g_file_set_contents(prog, "#!/bin/sh\n", -1, NULL));
    g_assert_true(g_file_set_contents(data, "", -1, NULL));
    g_assert_cmpint(g_chmod(prog, 0755), ==, 0);

    g_assert_true(wintc_pt_manager_add("prog", NULL));

    gchar* installed =
        g_build_filename(
            g_get_user_data_dir(), "wintc", "powertoys", "prog", NULL
        );
    gchar* prog_inst = g_build_filename(installed, "helper",  NULL);
    gchar* data_inst = g_build_filename(installed, "toy.css", NULL);

    g_assert_true(g_file_test(prog_inst, G_FILE_TEST_IS_EXECUTABLE));
    g_assert_false(g_file_test(data_inst, G_FILE_TEST_IS_EXECUTABLE));

    g_free(prog); g_free(data); g_free(installed);
    g_free(prog_inst); g_free(data_inst);
}

static void test_bad_ids(void)
{
    const gchar* ids[] = { "", "..", "../x", "a/b", "A", NULL };

    for (gint i = 0; ids[i]; i++)
    {
        GError* error = NULL;

        g_assert_false(wintc_pt_manager_add(ids[i], &error));
        g_assert_nonnull(error);
        g_clear_error(&error);

        g_assert_false(wintc_pt_manager_remove(ids[i], &error));
        g_assert_nonnull(error);
        g_clear_error(&error);
    }

    g_assert_false(wintc_pt_manager_add("missing", NULL));
}

int main(
    int   argc,
    char* argv[]
)
{
    g_test_init(&argc, &argv, G_TEST_OPTION_ISOLATE_DIRS, NULL);

    s_bundle = g_dir_make_tmp("wintc-powertoys-XXXXXX", NULL);
    g_setenv("WINTC_POWERTOYS_BUNDLE_DIR", s_bundle, TRUE);

    g_test_add_func("/manager/lifecycle", test_lifecycle);
    g_test_add_func("/manager/update",    test_update);
    g_test_add_func("/manager/crashed",   test_crashed);
    g_test_add_func("/manager/bad-ids",   test_bad_ids);
    g_test_add_func("/manager/program-kept-runnable",
                    test_program_kept_runnable);

    return g_test_run();
}
