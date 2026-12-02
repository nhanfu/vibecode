/* The VIBE CODE command layer as a C API (native/src/ui_bridge.zig). The shell calls these from its own UI:
 * on Linux the GTK shell in native/ui, on iOS the app that links libvibe_core.a (built by `zig build ios-core`).
 *
 * Strings written to a buffer are NUL-terminated and cut to fit. Commands that wait on a network or a sidecar block:
 * call them off the UI thread. */
#ifndef VIBE_CORE_H
#define VIBE_CORE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CProc {
    int32_t pid;
    int32_t ppid;
    double cpu;
    uint64_t mem_bytes;
    char name[96];
    char group[48];
    char exe[512];
} CProc;

typedef struct CTotals {
    double cpu;
    uint64_t mem_bytes;
    uint64_t mem_total;
    uint64_t processes;
    uint64_t count;
} CTotals;

/* The host functions the shell gives plugins. Set before opening any panel. */
typedef void *(*vibe_overlay_fn)(void);
typedef void (*vibe_eval_fn)(const char *script);
typedef void (*vibe_url_opener_fn)(const char *url);

/* Sets up the I/O and allocator the command layer uses. Safe to call more than once. */
void vibe_ui_init(void);

/* Fills `procs` (up to `cap` rows, busiest first) and `totals`. Returns 0, or -1 when processes cannot be listed. */
int vibe_app_snapshot(CProc *procs, size_t cap, CTotals *totals);

void vibe_ui_set_host(vibe_overlay_fn overlay, vibe_eval_fn eval);

/* How many plugins the shell lists as panels. */
int vibe_plugin_panel_count(void);

/* kind: 1 native panel, 2 page (its sidecar's web page), 0 other. Returns 0, or -1 when out of range. */
int vibe_plugin_panel_info(size_t index, char *id, size_t id_cap, char *title, size_t title_cap, char *icon, size_t icon_cap, int *kind);

/* Starts the page of plugin `id` and writes its address to `out`. Returns 0 with the address, or -1 with the reason. */
int vibe_plugin_page_url(const char *id, int dark, char *out, size_t cap);

void vibe_plugin_stop_all(void);
void vibe_plugin_warm_up(void);

int vibe_plugin_native_open(const char *id);
void vibe_plugin_native_frame(const char *id, double x, double y, double width, double height, int visible);

void vibe_ui_set_url_opener(vibe_url_opener_fn f);
int vibe_plugin_open_url(const char *id, const char *url);

/* 1 when the app's theme is dark. */
int vibe_app_prefers_dark(void);

/* Runs the command `name` with the JSON `payload`, writes its JSON answer to `out`. Returns the answer's length,
 * or -1 when there is no such command or it failed (the reason is written to `out`). */
long vibe_cmd(const char *name, const char *payload, char *out, size_t cap);

#ifdef __cplusplus
}
#endif

#endif /* VIBE_CORE_H */
