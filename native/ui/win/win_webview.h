/* The web view of the Windows shell: one WebView2 that shows the page of the plugin panel chosen in the list.
 * Creating the view is asynchronous (WebView2 starts its browser process); navigation waits until it is ready. */
#ifndef VIBE_WIN_WEBVIEW_H
#define VIBE_WIN_WEBVIEW_H

#include <windows.h>

/* Starts the view as a child of `parent`. `data_dir` is where WebView2 keeps its profile (created if missing).
 * Returns 0 when the start was requested; -1 when the WebView2 loader is not in the app's folder. Whether the
 * runtime is installed is known later: webview_status() then says so. */
int webview_start(HWND parent, const wchar_t *data_dir);

/* Shows `url` (http or https) in the view, as soon as it is ready. Returns 0. */
int webview_navigate(const wchar_t *url);

/* Places the view in `rect` (client coordinates of its parent). */
void webview_place(RECT rect);

/* Hides the view (another panel, or no page). */
void webview_hide(void);

/* A text for the status bar: "" while all is well; the reason otherwise (e.g. the runtime is missing). */
const wchar_t *webview_status(void);

/* Closes the view and its browser (when the app exits). */
void webview_close(void);

#endif
