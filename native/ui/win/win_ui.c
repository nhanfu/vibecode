/* The Windows shell (Win32): a window with the plugin panels in a list and the app's CPU, memory and process count in
 * the status bar. It is a shell over the same command layer as the GTK shell (native/src/ui_bridge.zig, C API in
 * native/include/vibe_core.h). Web panels (WebView2) and native panels come next.
 *
 * vibe-ui.exe --smoke   creates the window, handles messages for about a second, and exits 0 when the status bar
 *                       got a reading from the command layer. CI runs it on Windows to check the window works. */
#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <stdio.h>
#include <string.h>

#include "vibe_core.h"

#define ID_PANELS 101
#define ID_TIMER 1
#define REFRESH_MS 2000
#define MAX_PANELS 64

static HWND g_window;
static HWND g_panels_list;
static HWND g_status;
static int g_panel_count;
static int g_status_ready;
static char g_panel_ids[MAX_PANELS][64];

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
        wchar_t wtitle[160];
        to_wide(title, wtitle, 160);
        SendMessageW(g_panels_list, LB_ADDSTRING, 0, (LPARAM)wtitle);
    }
}

/* Writes the app's totals to the status bar (or why they are not there). Returns 1 when they are a reading. */
static int refresh_status(void) {
    CTotals totals;
    CProc none;
    if (vibe_app_snapshot(&none, 0, &totals) != 0) {
        /* no process table on this system yet: say so, and the status is still set */
        SetWindowTextW(g_status, L"The process list is not available on this system");
        g_status_ready = 1;
        return 0;
    }
    wchar_t mem[32], total[32], text[256];
    format_bytes(mem, 32, totals.mem_bytes);
    format_bytes(total, 32, totals.mem_total);
    _snwprintf(text, 256, L"CPU %.1f%%   Memory %s of %s   Processes %llu", totals.cpu, mem, total,
               (unsigned long long)totals.processes);
    SetWindowTextW(g_status, text);
    g_status_ready = 1;
    return 1;
}

static void layout(int width, int height) {
    const int status_h = 24;
    MoveWindow(g_panels_list, 0, 0, width, height - status_h, TRUE);
    MoveWindow(g_status, 0, height - status_h, width, status_h, TRUE);
}

static LRESULT CALLBACK window_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        g_panels_list = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY,
                                        0, 0, 0, 0, hwnd, (HMENU)ID_PANELS, NULL, NULL);
        g_status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, NULL, NULL, NULL);
        load_panels();
        refresh_status();
        SetTimer(hwnd, ID_TIMER, REFRESH_MS, NULL);
        return 0;
    case WM_SIZE: {
        RECT rc;
        GetClientRect(hwnd, &rc);
        layout(rc.right - rc.left, rc.bottom - rc.top);
        return 0;
    }
    case WM_TIMER:
        if (wp == ID_TIMER) refresh_status();
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, ID_TIMER);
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
                               960, 600, NULL, NULL, instance, NULL);
    return g_window ? 0 : -1;
}

/* The shell's entry point. Returns the process exit code. */
int vibe_win_main(int smoke) {
    HINSTANCE instance = GetModuleHandleW(NULL);
    INITCOMMONCONTROLSEX icc = {sizeof icc, ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    vibe_ui_init();
    if (create_window(instance) != 0) return 1;
    ShowWindow(g_window, SW_SHOW);
    UpdateWindow(g_window);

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
        int ok = g_status_ready; /* the window, its messages and the status bar all ran */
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
