/*
 * vibe-browser: the Browser plugin as a program of its own, without the VIBE CODE app.
 *
 * It does what the app does for a native plugin: opens a window, gives the plugin the window's GtkOverlay,
 * and lets it fill the window. The library is bin/libvibe-browser.so next to this program.
 *
 *   vibe-browser [--data DIR] [--theme light|dark|system] [--fullscreen]
 *
 * --data DIR   the browser's data folder (history, bookmarks, settings, cookies). Default:
 *              $XDG_DATA_HOME/vibe-browser (~/.local/share/vibe-browser). One program at a time may use a folder,
 *              so the app's own folder (<userData>/plugin-data/browser) is not shared while the app runs.
 * --theme      the theme of the panel and of the pages: light, dark, or system (default: the desktop's)
 * F11          full screen (the page's own full screen, for a video, is handled by the plugin).
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <glib-unix.h>
#include <gtk/gtk.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "vibe_plugin.h"

static GtkWidget *window = NULL;
static GtkWidget *overlay = NULL;
static void (*panel_frame)(double, double, double, double, int) = NULL;
static void (*engine_stop)(void) = NULL;
static void (*set_theme)(int) = NULL;
static const char *theme_choice = "system";

/* The desktop's colour scheme as GTK reports it (GTK 4.20 has the setting; older GTK has the dark-theme flag). */
static int system_dark(void) {
  GtkSettings *settings = gtk_settings_get_default();
  if (g_object_class_find_property(G_OBJECT_GET_CLASS(settings), "gtk-interface-color-scheme")) {
    int scheme = 0;
    g_object_get(settings, "gtk-interface-color-scheme", &scheme, NULL);
    if (scheme == GTK_INTERFACE_COLOR_SCHEME_DARK) return 1;
    if (scheme == GTK_INTERFACE_COLOR_SCHEME_LIGHT) return 0;
  }
  gboolean prefer_dark = FALSE;
  g_object_get(settings, "gtk-application-prefer-dark-theme", &prefer_dark, NULL);
  return prefer_dark;
}

/* Tells the plugin the theme: what --theme says, or the desktop's. */
static void push_theme(void) {
  if (!set_theme) return;
  int dark = !strcmp(theme_choice, "dark") ? 1 : !strcmp(theme_choice, "light") ? 0 : system_dark();
  set_theme(dark);
}

static void on_scheme_notify(GObject *settings, GParamSpec *pspec, gpointer data) {
  (void)settings; (void)pspec; (void)data;
  push_theme();
}

static void *host_overlay(void) { return overlay; }

/* The plugin sends the keys the app owns as a script for the app's page. Here F11 is the only one that applies. */
static void host_eval(const char *script) {
  if (script && strstr(script, "key:'F11'")) {
    if (gtk_window_is_fullscreen(GTK_WINDOW(window))) gtk_window_unfullscreen(GTK_WINDOW(window));
    else gtk_window_fullscreen(GTK_WINDOW(window));
  }
}

/* The panel follows the window: this drawing area is the overlay's child, so its size is the window's. */
static void on_resize(GtkDrawingArea *area, int width, int height, gpointer data) {
  (void)area; (void)data;
  if (panel_frame) panel_frame(0, 0, width, height, 1);
}

static gboolean on_close(GtkWindow *w, gpointer loop) {
  (void)w;
  g_main_loop_quit(loop);
  return TRUE;
}

/* Ctrl+C or a terminate signal closes the browser the same way as closing the window. */
static gboolean on_signal(gpointer loop) {
  g_main_loop_quit(loop);
  return G_SOURCE_REMOVE;
}

static char *default_data_dir(void) {
  return g_build_filename(g_get_user_data_dir(), "vibe-browser", NULL);
}

int main(int argc, char **argv) {
  char *data = NULL;
  gboolean fullscreen = FALSE;
  for (int i = 1; i < argc; i++) {
    if (!strcmp(argv[i], "--data") && i + 1 < argc) data = g_strdup(argv[++i]);
    else if (!strcmp(argv[i], "--theme") && i + 1 < argc) theme_choice = argv[++i];
    else if (!strcmp(argv[i], "--fullscreen")) fullscreen = TRUE;
    else if (!strcmp(argv[i], "--help") || !strcmp(argv[i], "-h")) {
      printf("usage: vibe-browser [--data DIR] [--theme light|dark|system] [--fullscreen]\n");
      return 0;
    }
  }
  if (!data) data = default_data_dir();
  g_mkdir_with_parents(data, 0700);

  char exe[PATH_MAX];
  ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
  if (n <= 0) { fprintf(stderr, "vibe-browser: cannot find itself\n"); return 1; }
  exe[n] = '\0';
  char *dir = g_path_get_dirname(exe);
  char *lib_path = g_build_filename(dir, "libvibe-browser.so", NULL);

  gtk_init();
  void *lib = dlopen(lib_path, RTLD_NOW | RTLD_GLOBAL);
  if (!lib) { fprintf(stderr, "vibe-browser: %s\n", dlerror()); return 1; }
  int (*init)(const vibe_host *) = dlsym(lib, "vibe_plugin_init");
  int (*open_panel)(char **) = dlsym(lib, "vibe_panel_open");
  panel_frame = dlsym(lib, "vibe_panel_frame");
  engine_stop = dlsym(lib, "engine_shutdown");
  set_theme = dlsym(lib, "vibe_plugin_set_theme");
  if (!init || !open_panel || !panel_frame) { fprintf(stderr, "vibe-browser: %s is not a plugin library\n", lib_path); return 1; }

  window = gtk_window_new();
  gtk_window_set_title(GTK_WINDOW(window), "Browser");
  gtk_window_set_default_size(GTK_WINDOW(window), 1280, 800);
  overlay = gtk_overlay_new();
  GtkWidget *base = gtk_drawing_area_new();
  gtk_widget_set_hexpand(base, TRUE);
  gtk_widget_set_vexpand(base, TRUE);
  g_signal_connect(base, "resize", G_CALLBACK(on_resize), NULL);
  gtk_overlay_set_child(GTK_OVERLAY(overlay), base);
  gtk_window_set_child(GTK_WINDOW(window), overlay);

  static vibe_host host;
  host.abi = VIBE_NATIVE_ABI;
  host.app_overlay = host_overlay;
  host.app_eval = host_eval;
  host.data_dir = data;
  char *none[] = {NULL};
  if (init(&host) != 0) {
    fprintf(stderr, "vibe-browser: the plugin did not start\n");
    return 1;
  }
  push_theme(); /* before the panel opens, so it starts in the right colours */
  if (strcmp(theme_choice, "system") == 0) {
    GtkSettings *settings = gtk_settings_get_default();
    g_signal_connect(settings, "notify::gtk-application-prefer-dark-theme", G_CALLBACK(on_scheme_notify), NULL);
    if (g_object_class_find_property(G_OBJECT_GET_CLASS(settings), "gtk-interface-color-scheme"))
      g_signal_connect(settings, "notify::gtk-interface-color-scheme", G_CALLBACK(on_scheme_notify), NULL);
  }
  if (open_panel(none) != 0) {
    fprintf(stderr, "vibe-browser: the browser did not start (is another one using %s?)\n", data);
    return 1;
  }
  if (fullscreen) gtk_window_fullscreen(GTK_WINDOW(window));
  gtk_window_present(GTK_WINDOW(window));

  GMainLoop *loop = g_main_loop_new(NULL, FALSE);
  g_signal_connect(window, "close-request", G_CALLBACK(on_close), loop);
  g_unix_signal_add(SIGINT, on_signal, loop);
  g_unix_signal_add(SIGTERM, on_signal, loop);
  g_main_loop_run(loop);

  if (engine_stop) engine_stop(); /* closes the pages, so cookies and the cache are written */
  return 0;
}
