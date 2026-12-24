#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>
#include <unistd.h>

#include "../toys/autodim/ddc.h"
#include "../toys/autodim/sun.h"

#define SOFIA_LAT 42.6833
#define SOFIA_LON 23.3167

static gdouble elevation_at(
    const gchar* iso
)
{
    GDateTime* time = g_date_time_new_from_iso8601(iso, NULL);
    gdouble    ret  = autodim_sun_elevation(SOFIA_LAT, SOFIA_LON, time);

    g_date_time_unref(time);

    return ret;
}

// Checked against published sun tables for Sofia
//
static void test_sun_elevation(void)
{
    // Midwinter: highest at solar noon, 12:26 in Sofia, at
    // 90 - 42.7 - 23.4 = about 23.9 degrees; sunrise at 07:55, when it's
    // -0.8 (for the air bending the light)
    //
    g_assert_cmpfloat_with_epsilon(
        elevation_at("2026-12-24T12:26:00+02:00"), 23.9, 0.3
    );
    g_assert_cmpfloat_with_epsilon(
        elevation_at("2026-12-24T07:55:00+02:00"), -0.8, 0.5
    );

    // Sunset is about 17:00
    //
    gdouble sunset = elevation_at("2026-12-24T17:00:00+02:00");

    g_assert_cmpfloat(sunset, >, -2.0);
    g_assert_cmpfloat(sunset, <,  0.5);

    // Midsummer: 90 - 42.7 + 23.4 = about 70.8 degrees at solar noon,
    // 13:29 summer time
    //
    g_assert_cmpfloat_with_epsilon(
        elevation_at("2026-06-21T13:29:00+03:00"), 70.8, 0.3
    );

    g_assert_cmpfloat(elevation_at("2026-12-24T23:00:00+02:00"), <, -40.0);

    // The same moment in another time zone gives the same answer
    //
    g_assert_cmpfloat_with_epsilon(
        elevation_at("2026-12-24T15:00:00+02:00"),
        elevation_at("2026-12-24T13:00:00+00:00"),
        0.001
    );
}

static void test_level(void)
{
    g_assert_cmpfloat(autodim_level_for_elevation(30, 100, 40),  ==, 100);
    g_assert_cmpfloat(autodim_level_for_elevation(8,  100, 40),  ==, 100);
    g_assert_cmpfloat(autodim_level_for_elevation(-6, 100, 40),  ==, 40);
    g_assert_cmpfloat(autodim_level_for_elevation(-50, 100, 40), ==, 40);

    // Half way through dusk, half way between
    //
    g_assert_cmpfloat_with_epsilon(
        autodim_level_for_elevation(1, 100, 40), 70, 0.001
    );

    // Always going down as the sun goes down
    //
    gdouble last = 101;

    for (gdouble e = 10; e >= -10; e -= 0.5)
    {
        gdouble level = autodim_level_for_elevation(e, 100, 40);

        g_assert_cmpfloat(level, <=, last);
        last = level;
    }
}

static void test_timezone(void)
{
    gchar*  path = NULL;
    gint    fd   = g_file_open_tmp("autodim-XXXXXX", &path, NULL);
    gdouble lat;
    gdouble lon;

    g_assert_cmpint(fd, >=, 0);
    close(fd);

    g_assert_true(
        g_file_set_contents(
            path,
            "# comment\n"
            "BG\t+4241+02319\tEurope/Sofia\n"
            "US\t+404251-0740023\tAmerica/New_York\tEastern (most areas)\n"
            "AQ\t-7824+10654\tAntarctica/Vostok\n",
            -1,
            NULL
        )
    );

    g_assert_true(autodim_location_for_timezone("Europe/Sofia", path, &lat, &lon));
    g_assert_cmpfloat_with_epsilon(lat, 42.6833, 0.001);
    g_assert_cmpfloat_with_epsilon(lon, 23.3167, 0.001);

    g_assert_true(
        autodim_location_for_timezone("America/New_York", path, &lat, &lon)
    );
    g_assert_cmpfloat_with_epsilon(lat,  40.7142, 0.001);
    g_assert_cmpfloat_with_epsilon(lon, -74.0064, 0.001);

    g_assert_true(
        autodim_location_for_timezone("Antarctica/Vostok", path, &lat, &lon)
    );
    g_assert_cmpfloat_with_epsilon(lat, -78.4, 0.001);

    g_assert_false(autodim_location_for_timezone("Mars/Base", path, &lat, &lon));
    g_assert_false(autodim_location_for_timezone(NULL, path, &lat, &lon));
    g_assert_false(
        autodim_location_for_timezone("Europe/Sofia", "/nonexistent", &lat, &lon)
    );

    g_unlink(path);
    g_free(path);

    // And the system's own table, if it's there
    //
    if (g_file_test("/usr/share/zoneinfo/zone1970.tab", G_FILE_TEST_EXISTS))
    {
        g_assert_true(
            autodim_location_for_timezone(
                "Europe/Sofia", "/usr/share/zoneinfo/zone1970.tab", &lat, &lon
            )
        );
        g_assert_cmpfloat_with_epsilon(lat, 42.6833, 0.001);
    }
}

// Packets as given in the VESA DDC/CI standard's examples
//
static void test_ddc_packets(void)
{
    guint8 buffer[8];

    static const guint8 get[] = { 0x51, 0x82, 0x01, 0x10, 0xAC };

    g_assert_cmpuint(autodim_ddc_build_get(0x10, buffer), ==, sizeof(get));
    g_assert_cmpmem(buffer, sizeof(get), get, sizeof(get));

    static const guint8 set[] = { 0x51, 0x84, 0x03, 0x10, 0x00, 0x32, 0x9A };

    g_assert_cmpuint(autodim_ddc_build_set(0x10, 50, buffer), ==, sizeof(set));
    g_assert_cmpmem(buffer, sizeof(set), set, sizeof(set));

    guint8 reply[] = {
        0x6E, 0x88, 0x02, 0x00, 0x10, 0x00, 0x00, 0x64, 0x00, 0x32, 0xF2
    };
    guint  current = 0;
    guint  maximum = 0;

    g_assert_true(
        autodim_ddc_parse_get_reply(reply, sizeof(reply), 0x10, &current, &maximum)
    );
    g_assert_cmpuint(current, ==, 50);
    g_assert_cmpuint(maximum, ==, 100);

    // Wrong code, bad checksum, "unsupported" result, too short
    //
    g_assert_false(
        autodim_ddc_parse_get_reply(reply, sizeof(reply), 0x12, &current, &maximum)
    );

    reply[10] ^= 0xFF;
    g_assert_false(
        autodim_ddc_parse_get_reply(reply, sizeof(reply), 0x10, &current, &maximum)
    );
    reply[10] ^= 0xFF;

    reply[3]   = 0x01;
    reply[10] ^= 0x01;
    g_assert_false(
        autodim_ddc_parse_get_reply(reply, sizeof(reply), 0x10, &current, &maximum)
    );

    g_assert_false(
        autodim_ddc_parse_get_reply(reply, 5, 0x10, &current, &maximum)
    );
}

int main(
    int   argc,
    char* argv[]
)
{
    g_test_init(&argc, &argv, NULL);

    g_test_add_func("/autodim/sun-elevation", test_sun_elevation);
    g_test_add_func("/autodim/level",         test_level);
    g_test_add_func("/autodim/timezone",      test_timezone);
    g_test_add_func("/autodim/ddc-packets",   test_ddc_packets);

    return g_test_run();
}
