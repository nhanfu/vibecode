/* WebView2 for the Windows shell. The loader (WebView2Loader.dll, beside the exe) is loaded at run time, so the app
 * starts even where the WebView2 runtime is missing; the view then says so in the status bar.
 *
 * Flow: CreateCoreWebView2EnvironmentWithOptions -> env->CreateCoreWebView2Controller(hwnd) -> controller->
 * get_CoreWebView2 -> navigate (the URL asked for before it was ready is kept and used then). COM callbacks are
 * small C objects whose Invoke runs the next step. */
#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wchar.h>
#include <string.h>

#include "WebView2.h"
#include "win_webview.h"

typedef HRESULT(STDAPICALLTYPE *CreateEnvironmentFn)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions *,
                                                     ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *);

static HMODULE g_loader;
static CreateEnvironmentFn g_create_env;
static ICoreWebView2Environment *g_env;
static ICoreWebView2Controller *g_controller;
static ICoreWebView2 *g_web;
static HWND g_parent;
static wchar_t g_data_dir[MAX_PATH];
static wchar_t g_pending[2048];      /* the URL asked for before the view was ready */
static int g_has_pending;
static wchar_t g_status[256];
static RECT g_rect;
static int g_visible;

/* ---------------- COM callbacks ----------------
 * A WebView2 handler is an object whose first member is its vtable (IUnknown methods, then Invoke). The two
 * handlers here are static objects: the process owns them, so AddRef and Release do nothing. */

static void on_controller(HRESULT hr, ICoreWebView2Controller *controller);
static void on_environment(HRESULT hr, ICoreWebView2Environment *env);

static HRESULT STDMETHODCALLTYPE env_query(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *self, REFIID riid, void **out) {
    (void)riid;
    *out = self;
    return S_OK;
}
static ULONG STDMETHODCALLTYPE env_ref(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *self) {
    (void)self;
    return 1;
}
static HRESULT STDMETHODCALLTYPE env_invoke(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *self, HRESULT hr, ICoreWebView2Environment *env) {
    (void)self;
    on_environment(hr, env);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE controller_query(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *self, REFIID riid, void **out) {
    (void)riid;
    *out = self;
    return S_OK;
}
static ULONG STDMETHODCALLTYPE controller_ref(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *self) {
    (void)self;
    return 1;
}
static HRESULT STDMETHODCALLTYPE controller_invoke(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *self, HRESULT hr, ICoreWebView2Controller *controller) {
    (void)self;
    on_controller(hr, controller);
    return S_OK;
}

static ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandlerVtbl env_vtbl = {env_query, env_ref, env_ref, env_invoke};
static ICoreWebView2CreateCoreWebView2ControllerCompletedHandlerVtbl controller_vtbl = {controller_query, controller_ref, controller_ref, controller_invoke};
static ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler env_handler = {&env_vtbl};
static ICoreWebView2CreateCoreWebView2ControllerCompletedHandler controller_handler = {&controller_vtbl};

/* ---------------- steps ---------------- */

static void set_status(const wchar_t *text) { wcsncpy(g_status, text, 255); g_status[255] = L'\0'; }

static void do_navigate(void) {
    if (!g_web || !g_has_pending) return;
    g_web->lpVtbl->Navigate(g_web, g_pending);
    g_has_pending = 0;
}

static void on_controller(HRESULT hr, ICoreWebView2Controller *controller) {
    if (FAILED(hr) || !controller) {
        set_status(L"The WebView2 view could not start. Install the Microsoft Edge WebView2 Runtime.");
        return;
    }
    g_controller = controller;
    g_controller->lpVtbl->AddRef(g_controller);
    if (FAILED(g_controller->lpVtbl->get_CoreWebView2(g_controller, &g_web))) {
        set_status(L"The WebView2 view has no browser.");
        return;
    }
    webview_place(g_rect);
    g_controller->lpVtbl->put_IsVisible(g_controller, g_visible);
    set_status(L"");
    do_navigate();
}

static void on_environment(HRESULT hr, ICoreWebView2Environment *env) {
    if (FAILED(hr) || !env) {
        set_status(L"The Microsoft Edge WebView2 Runtime is not installed: web panels are not available.");
        return;
    }
    g_env = env;
    g_env->lpVtbl->CreateCoreWebView2Controller(g_env, g_parent, &controller_handler);
}

/* The app's folder, with a file name appended. */
static void beside_exe(const wchar_t *name, wchar_t *out, DWORD cap) {
    DWORD n = GetModuleFileNameW(NULL, out, cap);
    wchar_t *slash = wcsrchr(out, L'\\');
    if (slash) slash[1] = L'\0';
    else out[0] = L'\0';
    (void)n;
    wcscat_s(out, cap, name);
}

int webview_start(HWND parent, const wchar_t *data_dir) {
    g_parent = parent;
    wcsncpy(g_data_dir, data_dir, MAX_PATH - 1);
    wchar_t loader_path[MAX_PATH];
    beside_exe(L"WebView2Loader.dll", loader_path, MAX_PATH);
    g_loader = LoadLibraryW(loader_path);
    if (!g_loader) {
        set_status(L"WebView2Loader.dll is missing from the app's folder: web panels are not available.");
        return -1;
    }
    g_create_env = (CreateEnvironmentFn)GetProcAddress(g_loader, "CreateCoreWebView2EnvironmentWithOptions");
    if (!g_create_env) {
        set_status(L"WebView2Loader.dll is not the expected version.");
        return -1;
    }
    CreateDirectoryW(data_dir, NULL);
    HRESULT hr = g_create_env(NULL, g_data_dir, NULL, &env_handler);
    if (FAILED(hr)) {
        set_status(L"WebView2 could not start: the Microsoft Edge WebView2 Runtime may be missing.");
        return -1;
    }
    set_status(L"Starting the web view...");
    return 0;
}

int webview_navigate(const wchar_t *url) {
    wcsncpy(g_pending, url, 2047);
    g_pending[2047] = L'\0';
    g_has_pending = 1;
    g_visible = 1;
    do_navigate();
    return 0;
}

void webview_place(RECT rect) {
    g_rect = rect;
    if (g_controller) g_controller->lpVtbl->put_Bounds(g_controller, rect);
}

void webview_hide(void) {
    g_visible = 0;
    if (g_controller) g_controller->lpVtbl->put_IsVisible(g_controller, FALSE);
}

const wchar_t *webview_status(void) { return g_status; }

void webview_close(void) {
    if (g_controller) g_controller->lpVtbl->Close(g_controller);
    g_controller = NULL;
    g_web = NULL;
}
