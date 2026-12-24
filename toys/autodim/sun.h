#ifndef __AUTODIM_SUN_H__
#define __AUTODIM_SUN_H__

#include <glib.h>

//
// Where the sun is, and how bright the screen should be for it
//

/**
 * The sun's height above the horizon, in degrees (negative below it), at a
 * place and time.
 */
gdouble autodim_sun_elevation(
    gdouble    latitude,
    gdouble    longitude,
    GDateTime* time
);

/**
 * Screen brightness for a sun height: day_level in daylight, night_level
 * once it's dark (the sun 6 degrees below the horizon, when street lights
 * come on), and a smooth change through dusk and dawn.
 */
gdouble autodim_level_for_elevation(
    gdouble elevation,
    gdouble day_level,
    gdouble night_level
);

/**
 * Finds a place for a time zone (eg. Europe/Sofia), from the system's time
 * zone table.
 *
 * @return TRUE if it was found.
 */
gboolean autodim_location_for_timezone(
    const gchar* tz_name,
    const gchar* path_table,
    gdouble*     latitude,
    gdouble*     longitude
);

#endif
