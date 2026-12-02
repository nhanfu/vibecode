/*
 * Native plugin ABI, version 3. The app loads a plugin's library (plugin.json: "native"), looks up the three
 * functions below, and passes the host's table to vibe_plugin_init. The plugin runs in the app's process, so
 * it uses only what the table gives it. The table is for the ABI the plugin declares in plugin.json ("abi");
 * version 1 has the first three fields, version 2 adds data_dir, version 3 adds app_open_url.
 */
#ifndef VIBE_PLUGIN_H
#define VIBE_PLUGIN_H

#define VIBE_NATIVE_ABI 3

/* The entry points are exported from the library: on Windows the DLL's exports, elsewhere nothing to mark. */
#ifdef _WIN32
#define VIBE_API __declspec(dllexport)
#else
#define VIBE_API
#endif

typedef struct vibe_host {
  int abi;                                 /* the version this table was made for */
  void *(*app_overlay)(void);              /* the app window's GtkOverlay (a GtkWidget *) */
  void (*app_eval)(const char *script);    /* runs a script in the app window's page */
  const char *data_dir;                    /* ABI 2: this plugin's private data folder, NUL-terminated */
  void (*app_open_url)(const char *url);   /* ABI 3: opens a http(s) link in the app's browser panel */
} vibe_host;

/* Called once, before anything else. Returns 0 on success. */
VIBE_API int vibe_plugin_init(const vibe_host *host);
/* Creates the panel's widget (hidden) and records the command to run in it; NULL-terminated argv, an empty
   command runs the user's shell. A second call keeps the first panel. Returns 0 on success. */
VIBE_API int vibe_panel_open(char **argv);
/* Places the panel over the window at (x, y) with the size, in CSS pixels; hidden when not visible. */
VIBE_API void vibe_panel_frame(double x, double y, double width, double height, int visible);

#endif
