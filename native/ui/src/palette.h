/* The command palette (Ctrl+Shift+P, as in VS Code): a box over the app where every command of the shell is found by
 * typing part of its name, and Enter runs it. It belongs to the app, not to a panel: any module may add commands. */
#ifndef VIBE_PALETTE_H
#define VIBE_PALETTE_H

#include <gtk/gtk.h>

/* Runs a shell command by its name (the shell's run_command). */
typedef void (*PaletteRun)(const char *command);

/* Makes the palette for the app's window. Call once, after the window exists. */
void palette_init(GtkWindow *window, PaletteRun run);
/* Adds a command to the list: its title as shown, and the name the shell runs it by. */
void palette_register(const char *title, const char *command);
/* Shows the palette, or hides it when it is shown. */
void palette_toggle(void);

#endif
