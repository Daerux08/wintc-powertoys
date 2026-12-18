#ifndef __LANGBAR_H__
#define __LANGBAR_H__

#include <gtk/gtk.h>

//
// PUBLIC FUNCTIONS
//

/**
 * Creates the keyboard language indicator for the notification area: it
 * shows the active keyboard layout (eg. EN, BG) and clicking it opens a menu
 * to switch layout, like the minimized Language bar in XP. It hides itself
 * while there is only one layout.
 *
 * @return The widget, or NULL if the display is not X11.
 */
GtkWidget* wintc_lang_bar_new(void);

#endif
