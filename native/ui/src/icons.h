#ifndef VIBE_ICONS_H
#define VIBE_ICONS_H

#include <gtk/gtk.h>

/* An icon of the shell, by its name in icons.c (an unknown name is the "puzzle" icon), drawn size px square. */
GtkWidget *icon_image(const char *name, int size);

/* Replaces the icon of an image widget made by icon_image, the same size. */
void icon_set(GtkWidget *image, const char *name, int size);

/* Draws again the icons under a widget, in the color of the theme now (after a theme change). */
void icons_refresh(GtkWidget *root);

#endif
