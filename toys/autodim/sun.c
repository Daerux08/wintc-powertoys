#include <glib.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "sun.h"

// Below this the sky is dark, above DAY_ELEVATION it's daylight
//
#define DARK_ELEVATION -6.0
#define DAY_ELEVATION   8.0

#define RAD(d) ((d) * G_PI / 180.0)
#define DEG(r) ((r) * 180.0 / G_PI)

//
// PUBLIC FUNCTIONS
//

// NOAA's general solar position formulas, good to a fraction of a degree
//
gdouble autodim_sun_elevation(
    gdouble    latitude,
    gdouble    longitude,
    GDateTime* time
)
{
    GDateTime* utc   = g_date_time_to_utc(time);
    gint       days  = g_date_is_leap_year(g_date_time_get_year(utc)) ? 366 : 365;
    gdouble    hour  =
        g_date_time_get_hour(utc) +
        g_date_time_get_minute(utc) / 60.0 +
        g_date_time_get_seconds(utc) / 3600.0;
    gdouble    year  =
        2.0 * G_PI / days *
        (g_date_time_get_day_of_year(utc) - 1 + (hour - 12.0) / 24.0);

    g_date_time_unref(utc);

    gdouble eq_time =
        229.18 * (
            0.000075 +
            0.001868 * cos(year)     - 0.032077 * sin(year) -
            0.014615 * cos(2 * year) - 0.040849 * sin(2 * year)
        );
    gdouble decl =
        0.006918 -
        0.399912 * cos(year)     + 0.070257 * sin(year) -
        0.006758 * cos(2 * year) + 0.000907 * sin(2 * year) -
        0.002697 * cos(3 * year) + 0.00148  * sin(3 * year);

    gdouble solar_minutes = hour * 60.0 + eq_time + 4.0 * longitude;
    gdouble hour_angle    = RAD(solar_minutes / 4.0 - 180.0);
    gdouble lat           = RAD(latitude);
    gdouble cos_zenith    =
        sin(lat) * sin(decl) + cos(lat) * cos(decl) * cos(hour_angle);

    return 90.0 - DEG(acos(CLAMP(cos_zenith, -1.0, 1.0)));
}

gdouble autodim_level_for_elevation(
    gdouble elevation,
    gdouble day_level,
    gdouble night_level
)
{
    gdouble t =
        CLAMP(
            (elevation - DARK_ELEVATION) / (DAY_ELEVATION - DARK_ELEVATION),
            0.0,
            1.0
        );

    // Smooth at both ends, so there's no sudden start or stop
    //
    t = t * t * (3.0 - 2.0 * t);

    return night_level + (day_level - night_level) * t;
}

// Coordinates in the table are like +4241+02319 (DDMM) or +424130+0231900
// (DDMMSS)
//
static gboolean parse_coordinate(
    const gchar* text,
    gint         degree_digits,
    gdouble*     value
)
{
    gint len = 0;

    if (text[0] != '+' && text[0] != '-')
    {
        return FALSE;
    }

    while (g_ascii_isdigit(text[1 + len]))
    {
        len++;
    }

    gint rest = len - degree_digits;

    if (rest != 2 && rest != 4)
    {
        return FALSE;
    }

    gchar*  digits  = g_strndup(text + 1, len);
    gdouble seconds = rest == 4 ? atoi(digits + degree_digits + 2) : 0;

    digits[degree_digits + 2] = '\0';

    gdouble minutes = atoi(digits + degree_digits);

    digits[degree_digits] = '\0';

    gdouble degrees = atoi(digits);

    g_free(digits);

    *value = degrees + minutes / 60.0 + seconds / 3600.0;

    if (text[0] == '-')
    {
        *value = -*value;
    }

    return TRUE;
}

gboolean autodim_location_for_timezone(
    const gchar* tz_name,
    const gchar* path_table,
    gdouble*     latitude,
    gdouble*     longitude
)
{
    gchar*   contents = NULL;
    gboolean found    = FALSE;

    if (!tz_name || !g_file_get_contents(path_table, &contents, NULL, NULL))
    {
        return FALSE;
    }

    gchar** lines = g_strsplit(contents, "\n", -1);

    for (gchar** line = lines; *line && !found; line++)
    {
        if ((*line)[0] == '#')
        {
            continue;
        }

        gchar** fields = g_strsplit(*line, "\t", -1);

        if (
            g_strv_length(fields) >= 3 &&
            g_strcmp0(fields[2], tz_name) == 0
        )
        {
            // Latitude then longitude, with no gap: find the second sign
            //
            const gchar* coords = fields[1];
            const gchar* split  = coords + 1;

            while (*split && *split != '+' && *split != '-')
            {
                split++;
            }

            if (*split)
            {
                gchar* lat_text = g_strndup(coords, split - coords);

                found =
                    parse_coordinate(lat_text, 2, latitude) &&
                    parse_coordinate(split,    3, longitude);

                g_free(lat_text);
            }
        }

        g_strfreev(fields);
    }

    g_strfreev(lines);
    g_free(contents);

    return found;
}
