/* The keyboard shortcuts editor (the Keyboard shortcuts page of Settings): the rules in force, with their keys and
 * `when` conditions, editable as in VS Code. Saved to keybindings.json. */
#ifndef VIBE_SHORTCUTS_H
#define VIBE_SHORTCUTS_H

#include <gtk/gtk.h>

GtkWidget *shortcuts_widget(void);
/* Reads keybindings.json and shows its rules (unless there are unsaved edits). */
void shortcuts_reload(void);

#endif
