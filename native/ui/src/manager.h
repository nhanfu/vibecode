/* The plugin panel: the installed plugins (on/off, start, stop, restart, start with the app, logs, remove), the
 * registry (install), and an install bar (a folder, an archive or a link). It runs commands through the shell,
 * which runs them on its worker thread and calls back on the UI thread. */
#ifndef VIBE_MANAGER_H
#define VIBE_MANAGER_H

#include <gtk/gtk.h>
#include <stddef.h>

/* Called with the command's JSON answer: n bytes, NUL-terminated at json[n]. ok is 0 when the command failed. */
typedef void (*ManagerDone)(int ok, const char *json, size_t n, void *user);
/* Runs a command by name with its JSON payload; done is called on the UI thread. */
typedef void (*ManagerRun)(const char *name, const char *payload, ManagerDone done, void *user);
/* Called after a change to the plugins (on, off, installed, removed): the shell reloads its panels. */
typedef void (*ManagerChanged)(void *user);

/* The panel as a widget, built once. */
GtkWidget *manager_widget(void);
/* Shows the panel's state: a fresh list and registry. */
void manager_show(ManagerRun run, ManagerChanged changed, void *user);

#endif
