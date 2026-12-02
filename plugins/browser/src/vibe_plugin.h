/*
 * Native plugin ABI, version 2. The app loads a plugin's library (plugin.json: "native"), looks up the three
 * functions below, and passes the host's table to vibe_plugin_init. The plugin runs in the app's process, so
 * it uses only what the table gives it.
 *
 * Version 1 (plugins/ghostty/src/vibe_plugin.h) has the first three fields of vibe_host and nothing more. A
 * plugin declares its version in plugin.json ("native": { "abi": 2 }); the app gives it the table for that
 * version. Version 2 appends data_dir, so a version 1 plugin never reads past app_eval.
 */
#ifndef VIBE_PLUGIN_H
#define VIBE_PLUGIN_H

#include <stddef.h>

#define VIBE_NATIVE_ABI 4

typedef struct vibe_host {
  int abi;                                 /* the version this table was made for */
  void *(*app_overlay)(void);              /* the app window's GtkOverlay (a GtkWidget *) */
  void (*app_eval)(const char *script);    /* runs a script in the app window's page */
  /* ABI 2: this plugin's private data folder (<userData>/plugin-data/<id>), NUL-terminated, already created. */
  const char *data_dir;
  /* ABI 3: opens a link in the app's browser panel (a new tab). */
  void (*app_open_url)(const char *url);
  /* ABI 4: runs an app command by name (plugin_list, plugin_set, plugin_registry, ...) with a JSON payload. Writes the
   * JSON answer to out (cap bytes) and returns its length, or -1 (the reason is in out). Commands that wait on the
   * network block: call them off the GTK thread. */
  long (*app_command)(const char *name, const char *payload, char *out, size_t cap);
} vibe_host;

/* Called once, before anything else. Returns 0 on success. */
int vibe_plugin_init(const vibe_host *host);
/* Creates the panel's widget (hidden) and records the command to run in it; NULL-terminated argv, an empty
   command runs the user's shell. A second call keeps the first panel. Returns 0 on success. */
int vibe_panel_open(char **argv);
/* Places the panel over the window at (x, y) with the size, in CSS pixels; hidden when not visible. */
void vibe_panel_frame(double x, double y, double width, double height, int visible);

/* Optional (any ABI): the app's theme, 1 for dark and 0 for light. The host looks this function up and calls it when
 * the plugin is loaded (before vibe_panel_open) and whenever the theme setting changes; a plugin without it simply never
 * hears about the theme. It may be called from any thread: a plugin hands the work to its own UI thread. */
void vibe_plugin_set_theme(int dark);

#endif
