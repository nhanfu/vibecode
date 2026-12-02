/*
 * Browser engine contract for the Browser plugin (Chromium through CEF, off-screen rendering into GTK).
 *
 * Everything here is called and delivered on the GTK main thread, except the block filter (see below). CEF's work
 * happens in its message loop, which the engine runs itself on the GTK main loop when CEF asks for it (and every
 * 250 ms as a safety net); a caller does not pump.
 * Strings passed to callbacks are valid only during the call; copy them if they are kept.
 * This header is the only thing the plugin's UI (src/plugin.c) knows about the engine.
 */
#ifndef VIBE_ENGINE_H
#define VIBE_ENGINE_H

#include <gtk/gtk.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct EngineView EngineView;

typedef enum {
  ENGINE_PERM_CAMERA,
  ENGINE_PERM_MICROPHONE,
  ENGINE_PERM_GEOLOCATION,
  ENGINE_PERM_NOTIFICATIONS,
  ENGINE_PERM_CLIPBOARD,
  ENGINE_PERM_OTHER
} EnginePermission;

/* JavaScript dialogs of a page (alert, confirm, prompt, and the "leave this site?" question). The UI must answer
 * with engine_dialog_answer(request_id, ok, text); text is the prompt's input (NULL for the others). */
typedef enum { ENGINE_DIALOG_ALERT, ENGINE_DIALOG_CONFIRM, ENGINE_DIALOG_PROMPT, ENGINE_DIALOG_UNLOAD } EngineDialogKind;

/* A file chooser asked for by the page (<input type=file>). */
typedef enum { ENGINE_FILE_OPEN, ENGINE_FILE_OPEN_MULTIPLE, ENGINE_FILE_FOLDER, ENGINE_FILE_SAVE } EngineFileMode;

/* What is under the pointer when the page's context menu is asked for. Strings are NULL when absent and valid only
 * during the call. x, y are in the view widget's coordinates. */
typedef struct {
  const char *page_uri;
  const char *link_url;
  const char *image_url;
  const char *selection;
  gboolean editable, can_cut, can_copy, can_paste, can_select_all;
  double x, y;
} EngineContext;

typedef enum { ENGINE_EDIT_CUT, ENGINE_EDIT_COPY, ENGINE_EDIT_PASTE, ENGINE_EDIT_SELECT_ALL } EngineEdit;

/* Events of one view. Any member may be NULL. */
typedef struct {
  void *user;
  /* loading started or stopped; progress is 0..1 (1 when done) */
  void (*load_changed)(void *user, EngineView *v, gboolean loading, double progress);
  /* the current address changed (committed navigation, pushState, or redirect) */
  void (*address_changed)(void *user, EngineView *v, const char *uri);
  void (*title_changed)(void *user, EngineView *v, const char *title);
  /* the link under the pointer; NULL or "" when there is none */
  void (*link_hover)(void *user, EngineView *v, const char *uri);
  /* the page asked for a new window (target=_blank, window.open); the UI opens a tab for uri when the request
     came from a user gesture (a click), and blocks it otherwise */
  void (*new_view_request)(void *user, EngineView *v, const char *uri, gboolean user_gesture);
  /* find in page: matches < 0 means "no matches"; active is the 1-based current match */
  void (*find_result)(void *user, EngineView *v, int matches, int active);
  /* the page asks for a permission. The UI must answer with engine_permission_answer(request_id, allow). */
  void (*permission_request)(void *user, EngineView *v, EnginePermission kind, const char *origin, guint64 request_id);
  /* the page withdrew a request before it was answered */
  void (*permission_cancelled)(void *user, EngineView *v, guint64 request_id);
  /* the certificate of uri is not trusted; the UI shows its own page. engine_allow_certificate(host) lets it go on. */
  void (*tls_error)(void *user, EngineView *v, const char *uri, const char *host, const char *error);
  /* a download started; the engine saves it into the download folder (engine_set_download_dir) */
  void (*download_started)(void *user, guint64 download_id, const char *file_name);
  /* progress: total is -1 when unknown; path is the file being written */
  void (*download_progress)(void *user, guint64 download_id, gint64 received, gint64 total, const char *path);
  /* finished (ok = TRUE) or failed/cancelled (ok = FALSE); path is the saved file or NULL */
  void (*download_done)(void *user, guint64 download_id, gboolean ok, const char *path);
  /* the page's favicon, as PNG bytes (may be NULL when the page has none); called when it changes */
  void (*favicon)(void *user, EngineView *v, GdkTexture *texture);
  /* a JavaScript dialog; answer with engine_dialog_answer */
  void (*js_dialog)(void *user, EngineView *v, EngineDialogKind kind, const char *origin, const char *message,
                    const char *default_text, guint64 request_id);
  /* a file chooser; answer with engine_file_answer. extensions is NULL-terminated (".png", ...) or empty. */
  void (*file_dialog)(void *user, EngineView *v, EngineFileMode mode, const char *title, const char *default_path,
                      const char *const *extensions, guint64 request_id);
  /* the page's right-click menu: the UI shows its own */
  void (*context_menu)(void *user, EngineView *v, const EngineContext *ctx);
  /* the page enters or leaves full screen (a video): the UI hides its bars while on */
  void (*fullscreen_changed)(void *user, EngineView *v, gboolean on);
  /* the page shows a notification (the Notification API, once the user allowed it): the UI shows it on the desktop */
  void (*notification)(void *user, EngineView *v, const char *title, const char *body);
} EngineEvents;

/* Navigation filter: called before a navigation starts. Return TRUE to cancel it (the UI handled it,
 * for example an internal action or a search). main_frame is FALSE for iframes. */
typedef gboolean (*EngineNavFilter)(void *user, EngineView *v, const char *uri, gboolean user_gesture, gboolean main_frame);

/* Internal pages: for scheme "vibe", the engine asks for the HTML of vibe:PATH?QUERY. The returned string
 * is g_free()d by the engine. */
typedef char *(*EnginePageProvider)(void *user, const char *path, const char *query);

/* Blocking of requests: return TRUE to block the request. kind is one of the BLK_ values in blocker.h.
 * Unlike everything else, this is called on CEF's network (IO) thread, once for every request of a page, so it
 * must be thread-safe and quick. (A hop to the GTK thread for each request made every page load wait for it.) */
typedef gboolean (*EngineBlockFilter)(void *user, const char *url, const char *page_host, int kind);

/* Subprocess entry point: the helper executable's main() returns this. CEF starts renderer, GPU and utility
 * processes from the helper, and they need the same CefApp as the browser process. */
int engine_subprocess_run(int argc, char **argv);

/* Lifecycle. runtime_dir holds libcef.so, the resources, locales and the helper executable. data_dir is the
 * plugin's data folder (cache, cookies are in memory for private views). Returns 0 on success. */
int engine_init(const char *runtime_dir, const char *data_dir);
void engine_pump(void);
void engine_shutdown(void);

void engine_set_nav_filter(EngineNavFilter fn, void *user);
void engine_set_page_provider(EnginePageProvider fn, void *user);
void engine_set_block_filter(EngineBlockFilter fn, void *user);
void engine_set_download_dir(const char *dir);
/* Stops a download that is still running (the download_done event then says it failed). */
void engine_download_cancel(guint64 download_id);
/* The theme of the pages: dark or light. Sites that have a dark style (prefers-color-scheme) use it; sites that have
 * none are darkened by the engine's automatic dark mode. Applies to every view, open and future. */
void engine_set_dark(gboolean dark);
/* One view's own theme: mode -1 follows engine_set_dark (the default), 0 is light, 1 is dark. */
void engine_view_set_dark(EngineView *v, int mode);
/* The theme the view's pages have now: 1 dark, 0 light. */
int engine_view_dark(EngineView *v);

void engine_permission_answer(guint64 request_id, gboolean allow);
/* lets the certificate for host through in every view (the user chose "continue") */
void engine_allow_certificate(const char *host);

/* Views. A view is one page (one tab). priv = TRUE: no history kept by the UI, cookies and storage in memory
 * only and removed when the last private view closes. */
EngineView *engine_view_new(const EngineEvents *events, gboolean priv, const char *url);
GtkWidget *engine_view_widget(EngineView *v);       /* the widget that paints the page and takes input */
void engine_view_destroy(EngineView *v);

void engine_view_load(EngineView *v, const char *url);
void engine_view_back(EngineView *v);
void engine_view_forward(EngineView *v);
void engine_view_reload(EngineView *v);
/* Reloads the page and asks the server again for every file it uses (Ctrl+Shift+R: the frontend code, not the cache). */
void engine_view_reload_ignore_cache(EngineView *v);
void engine_view_stop(EngineView *v);
gboolean engine_view_can_back(EngineView *v);
gboolean engine_view_can_forward(EngineView *v);
const char *engine_view_uri(EngineView *v);          /* valid until the next call on this view */
const char *engine_view_title(EngineView *v);
gboolean engine_view_loading(EngineView *v);

double engine_view_zoom(EngineView *v);               /* 1.0 = 100% */
void engine_view_set_zoom(EngineView *v, double level);

void engine_view_find(EngineView *v, const char *text, gboolean forward);  /* text "" clears the search */
void engine_view_find_stop(EngineView *v);

/* Per-site switches for the page in this view; they apply from the next navigation. */
void engine_view_set_js(EngineView *v, gboolean enabled);
/* CSS added to every document of this view (NULL or "" removes it). */
void engine_view_set_css(EngineView *v, const char *css);

/* Runs script in the page. done gets the result as text, or error (both may be NULL on success). */
void engine_view_eval(EngineView *v, const char *script,
                      void (*done)(void *user, const char *result, const char *error), void *user);
/* Downloads a web address into memory (a small file: an image, a JSON answer), by the browser's own network stack.
 * done gets the bytes, or NULL and 0 when it failed; it runs on the main thread. Call it from the main thread. */
void engine_fetch(const char *url, void (*done)(void *user, const char *data, gsize len), void *user);
/* Prints the page to a PDF file (the whole page, with its backgrounds); done runs on the main thread. */
void engine_view_print_pdf(EngineView *v, const char *pdf_path, void (*done)(void *user, gboolean ok), void *user);
/* Saves the visible part of the page as PNG. */
void engine_view_screenshot(EngineView *v, const char *png_path, void (*done)(void *user, gboolean ok), void *user);
void engine_view_focus(EngineView *v);
/* A view that is not on screen (a background tab, a hidden panel) stops painting and runs its timers slowly. */
void engine_view_set_hidden(EngineView *v, gboolean hidden);

/* Answers a js_dialog / file_dialog event. paths is NULL-terminated (NULL or empty: cancelled). */
void engine_dialog_answer(guint64 request_id, gboolean ok, const char *text);
void engine_file_answer(guint64 request_id, const char *const *paths);

/* Editing commands of the focused frame, DevTools (opened at x, y in the view) and saving a URL into the
 * download folder. (View source is the address "view-source:URL" in a tab: CEF's own ViewSource() opens the
 * system's text editor.) */
void engine_view_edit(EngineView *v, EngineEdit cmd);
void engine_view_devtools(EngineView *v, double x, double y);
void engine_view_download(EngineView *v, const char *url);
/* A mouse click at x, y in the view (button 1 left, 2 middle, 3 right): for tests and the control socket. */
void engine_view_click(EngineView *v, double x, double y, int button);
/* Leaves page full screen (Esc). */
void engine_view_exit_fullscreen(EngineView *v);

#ifdef __cplusplus
}
#endif

#endif
