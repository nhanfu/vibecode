/* The Windows shell (Win32): the plugin panels in a list on the left, the chosen panel's web page on the right (a
 * WebView2, see win_webview.c), and the app's CPU, memory and process count in the status bar. It is a shell over
 * the same command layer as the GTK shell (native/src/ui_bridge.zig, C API in native/include/vibe_core.h).
 *
 * vibe-ui.exe --smoke   creates the window, handles messages for about a second, and exits 0 when the status bar
 *                       was set. It does not need the WebView2 runtime: without it the status bar says so.
 *                       CI runs it on Windows to check the window works. */
#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "vibe_core.h"
#include "win_webview.h"

#define ID_PANELS 101
#define ID_TIMER 1
#define REFRESH_MS 2000
#define MAX_PANELS 64
#define LIST_WIDTH 200
#define STATUS_HEIGHT 24
#define WM_APP_PAGE (WM_APP + 1)

/* A page address (or the reason there is none), made on the worker thread and handed to the window. */
typedef struct PageResult {
    int index;
    int ok;
    wchar_t text[2048];
} PageResult;

static HWND g_window;
static HWND g_panels_list;
static HWND g_status;
static int g_panel_count;
static int g_status_ready;
static int g_selected = -1;
static char g_panel_ids[MAX_PANELS][64];
static char g_panel_titles[MAX_PANELS][128];
static int g_panel_kinds[MAX_PANELS];
static wchar_t g_stats_text[256];
static int g_native_shown = -1; /* the native panel placed on the window (its index), or -1 */

/* UTF-8 to a wide string in `out` (cut to `cap` characters). */
static void to_wide(const char *utf8, wchar_t *out, int cap) {
    if (MultiByteToWideChar(CP_UTF8, 0, utf8, -1, out, cap) == 0) out[0] = L'\0';
}

static void format_bytes(wchar_t *out, int cap, unsigned long long bytes) {
    if (bytes >= 1024ULL * 1024 * 1024) {
        _snwprintf(out, cap, L"%.1f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    } else {
        _snwprintf(out, cap, L"%llu MB", bytes / (1024ULL * 1024));
    }
}

/* Puts the status bar text: the app's totals, then the web view's note when it has one. */
static void show_status(void) {
    wchar_t text[512];
    const wchar_t *note = webview_status();
    if (note[0]) _snwprintf(text, 512, L"%s   |   %s", g_stats_text, note);
    else wcsncpy(text, g_stats_text, 511);
    text[511] = L'\0';
    SetWindowTextW(g_status, text);
}

/* Fills the list with the enabled panels of the command layer. */
static void load_panels(void) {
    SendMessageW(g_panels_list, LB_RESETCONTENT, 0, 0);
    g_panel_count = vibe_plugin_panel_count();
    if (g_panel_count < 0) g_panel_count = 0;
    if (g_panel_count > MAX_PANELS) g_panel_count = MAX_PANELS;
    for (int i = 0; i < g_panel_count; i++) {
        char id[64] = {0}, title[128] = {0}, icon[64] = {0};
        int kind = 0;
        if (vibe_plugin_panel_info((size_t)i, id, sizeof id, title, sizeof title, icon, sizeof icon, &kind) != 0) continue;
        strncpy(g_panel_ids[i], id, sizeof g_panel_ids[i] - 1);
        strncpy(g_panel_titles[i], title, sizeof g_panel_titles[i] - 1);
        g_panel_kinds[i] = kind;
        wchar_t wtitle[160];
        to_wide(title, wtitle, 160);
        SendMessageW(g_panels_list, LB_ADDSTRING, 0, (LPARAM)wtitle);
    }
}

/* Writes the app's totals for the status bar. */
static void refresh_stats(void) {
    CTotals totals;
    CProc none;
    if (vibe_app_snapshot(&none, 0, &totals) != 0) {
        wcscpy(g_stats_text, L"The process list is not available on this system");
        g_status_ready = 1;
        show_status();
        return;
    }
    wchar_t mem[32], total[32];
    format_bytes(mem, 32, totals.mem_bytes);
    format_bytes(total, 32, totals.mem_total);
    _snwprintf(g_stats_text, 256, L"CPU %.1f%%   Memory %s of %s   Processes %llu", totals.cpu, mem, total,
               (unsigned long long)totals.processes);
    g_status_ready = 1;
    show_status();
}

/* The window is the overlay native panels are children of (ABI: app_overlay). */
static void *win_overlay(void) { return g_window; }

/* A link a native panel clicks (a terminal's web address) opens in the default browser. */
static void open_link(const char *url) {
    wchar_t wide[2048];
    to_wide(url, wide, 2048);
    ShellExecuteW(g_window, L"open", wide, NULL, NULL, SW_SHOWNORMAL);
}

/* The right part of the window, between the list and the status bar: where the chosen panel is shown. */
static void layout(int width, int height) {
    MoveWindow(g_panels_list, 0, 0, LIST_WIDTH, height - STATUS_HEIGHT, TRUE);
    MoveWindow(g_status, 0, height - STATUS_HEIGHT, width, STATUS_HEIGHT, TRUE);
    RECT view = {LIST_WIDTH, 0, width, height - STATUS_HEIGHT};
    webview_place(view);
    if (g_native_shown >= 0) vibe_plugin_native_frame(g_panel_ids[g_native_shown], LIST_WIDTH, 0, width - LIST_WIDTH, height - STATUS_HEIGHT, 1);
}

static void hide_native(void) {
    if (g_native_shown >= 0) vibe_plugin_native_frame(g_panel_ids[g_native_shown], 0, 0, 0, 0, 0);
    g_native_shown = -1;
}

/* Runs on a worker thread: asks the command layer for the panel's page (it may start the plugin's sidecar, which
 * takes a while) and hands the result to the window. */
static DWORD WINAPI page_worker(LPVOID arg) {
    int index = (int)(INT_PTR)arg;
    PageResult *result = (PageResult *)calloc(1, sizeof *result);
    if (!result) return 0;
    result->index = index;
    char out[2048] = {0};
    int rc = vibe_plugin_page_url(g_panel_ids[index], vibe_app_prefers_dark(), out, sizeof out);
    result->ok = rc == 0;
    to_wide(out, result->text, 2048);
    PostMessageW(g_window, WM_APP_PAGE, 0, (LPARAM)result);
    return 0;
}

/* The panel chosen in the list: a web panel's page is shown in the web view, a native panel is placed on the window
 * (the plugin draws it), and a panel that cannot open says why in the status bar. */
static void select_panel(int index) {
    g_selected = index;
    hide_native();
    if (index < 0 || index >= g_panel_count) {
        webview_hide();
        return;
    }
    if (g_panel_kinds[index] == 2) {
        webview_hide();
        HANDLE thread = CreateThread(NULL, 0, page_worker, (LPVOID)(INT_PTR)index, 0, NULL);
        if (thread) CloseHandle(thread);
        return;
    }
    webview_hide();
    wchar_t note[256];
    wchar_t title[160];
    to_wide(g_panel_titles[index], title, 160);
    if (vibe_plugin_native_open(g_panel_ids[index]) != 0) {
        _snwprintf(note, 256, L"%s: the panel could not open on this system", title);
        SetWindowTextW(g_status, note);
        return;
    }
    g_native_shown = index;
    RECT rc;
    GetClientRect(g_window, &rc);
    layout(rc.right - rc.left, rc.bottom - rc.top);
    show_status();
}

/* The worker's answer: navigate when it is an address, else show the reason in the status bar. */
static void on_page(PageResult *result) {
    if (result->index == g_selected) {
        if (result->ok) {
            webview_navigate(result->text);
        } else {
            wchar_t note[2200];
            _snwprintf(note, 2200, L"%s", result->text);
            SetWindowTextW(g_status, note);
        }
    }
    free(result);
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_panels_list = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY,
                                        0, 0, 0, 0, hwnd, (HMENU)ID_PANELS, NULL, NULL);
        g_status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, NULL, NULL, NULL);
        wchar_t data_dir[MAX_PATH];
        wchar_t base[MAX_PATH];
        DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
        if (n == 0 || n >= MAX_PATH) wcscpy(base, L".");
        _snwprintf(data_dir, MAX_PATH, L"%s\\VIBE CODE\\WebView2", base);
        webview_start(hwnd, data_dir);
        load_panels();
        refresh_stats();
        SetTimer(hwnd, ID_TIMER, REFRESH_MS, NULL);
        return 0;
    }
    case WM_SIZE: {
        RECT rc;
        GetClientRect(hwnd, &rc);
        layout(rc.right - rc.left, rc.bottom - rc.top);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == ID_PANELS && HIWORD(wp) == LBN_SELCHANGE) {
            select_panel((int)SendMessageW(g_panels_list, LB_GETCURSEL, 0, 0));
        }
        return 0;
    case WM_APP_PAGE:
        on_page((PageResult *)lp);
        return 0;
    case WM_TIMER:
        if (wp == ID_TIMER) refresh_stats();
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, ID_TIMER);
        webview_close();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

/* Creates the window. Returns 0 on success. */
static int create_window(HINSTANCE instance) {
    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = window_proc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"VibeCodeWindow";
    if (!RegisterClassExW(&wc)) return -1;
    g_window = CreateWindowExW(0, L"VibeCodeWindow", L"VIBE CODE", WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                               1100, 680, NULL, NULL, instance, NULL);
    return g_window ? 0 : -1;
}

/* The shell's entry point. Returns the process exit code. */
int vibe_win_main(int smoke, const char *panel) {
    HINSTANCE instance = GetModuleHandleW(NULL);
    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    vibe_ui_init();
    vibe_ui_set_host(win_overlay, NULL);
    vibe_ui_set_url_opener(open_link);
    if (create_window(instance) != 0) return 1;
    ShowWindow(g_window, SW_SHOW);
    UpdateWindow(g_window);
    if (panel && panel[0]) {
        for (int i = 0; i < g_panel_count; i++) {
            if (strcmp(g_panel_ids[i], panel) != 0) continue;
            SendMessageW(g_panels_list, LB_SETCURSEL, (WPARAM)i, 0);
            select_panel(i);
            break;
        }
    }

    if (smoke) {
        DWORD start = GetTickCount();
        while (GetTickCount() - start < 1000) {
            MSG m;
            while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
            Sleep(10);
        }
        int ok = g_status_ready;
        /* the status line goes to stdout (when redirected), so a log shows what the web view said */
        char line[1024] = {0};
        WideCharToMultiByte(CP_UTF8, 0, g_stats_text, -1, line, sizeof line, NULL, NULL);
        char web[1024] = {0};
        WideCharToMultiByte(CP_UTF8, 0, webview_status(), -1, web, sizeof web, NULL, NULL);
        char note[2200];
        int n = snprintf(note, sizeof note, "smoke: %s | web: %s\n", line, web[0] ? web : "(ready)");
        HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
        DWORD written = 0;
        if (out && out != INVALID_HANDLE_VALUE && n > 0) WriteFile(out, note, (DWORD)n, &written, NULL);
        DestroyWindow(g_window);
        /* drain the quit message the window posted when it was destroyed */
        MSG m;
        while (PeekMessageW(&m, NULL, 0, 0, PM_REMOVE)) {
        }
        return ok ? 0 : 1;
    }

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    vibe_plugin_stop_all();
    return (int)msg.wParam;
}
