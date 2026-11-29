// Native UI (GTK4): the window shell, the CPU/Memory meter with its hover list, and the process tree (Ctrl+Shift+Esc).
// It calls the Zig command layer in-process through native/src/ui_bridge.zig; there is no webview here.
// Plugins are the panels: the title bar has an icon for each one (plugin.json "panel"); native panels draw their own
// panel on the content area. Screens still to move (chats, editor, settings) are added one at a time (docs/native-ui-plan.md).

#include <gtk/gtk.h>
#include <graphene.h>
#include <webkit/webkit.h>
#include <string.h>

#include "json.h"
#include "manager.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    int32_t pid, ppid;
    double cpu;
    uint64_t mem_bytes;
    char name[96];
    char group[48];
    char exe[512];
} CProc;

typedef struct {
    double cpu;
    uint64_t mem_bytes, mem_total, processes, count;
} CTotals;

// Zig side (native/src/ui_bridge.zig)
void vibe_ui_init(void);
int vibe_app_snapshot(CProc *procs, size_t cap, CTotals *totals);
void vibe_ui_set_host(void *(*overlay)(void), void (*eval)(const char *script));
long vibe_cmd(const char *name, const char *payload, char *out, size_t cap);
int vibe_plugin_panel_count(void);
int vibe_plugin_panel_info(size_t index, char *id, size_t id_cap, char *title, size_t title_cap, char *icon, size_t icon_cap, int *kind);
int vibe_plugin_page_url(const char *id, int dark, char *out, size_t cap);
void vibe_plugin_stop_all(void);
void vibe_plugin_warm_up(void);
int vibe_plugin_native_open(const char *id);
void vibe_plugin_native_frame(const char *id, double x, double y, double width, double height, int visible);
int vibe_app_prefers_dark(void);

#define MAX_PROCS 4096
#define METER_TICK_MS 1000
#define POPOVER_ROWS 10

enum { COL_NAME, COL_TAB, COL_CPU, COL_MEM, COL_PID_TEXT, COL_PATH, COL_PID, N_COLS };

static CProc g_procs[MAX_PROCS];
static CTotals g_totals;
static size_t g_count;

static GtkWidget *g_window;
static GtkWidget *g_cpu_bar, *g_mem_bar, *g_meter_text, *g_popover;
static double g_cpu_pct, g_mem_pct;  // the two meter values, 0..100
static GtkWidget *g_tree_window, *g_tree_view;
static GtkTreeStore *g_tree_store;
static GHashTable *g_expanded; // pid -> TRUE for the rows the user opened
static int g_tree_built_once;

static void fmt_bytes(char *buf, size_t n, uint64_t bytes) {
    static const char *units[] = {"B", "KB", "MB", "GB", "TB"};
    double v = (double)bytes;
    int i = 0;
    while (v >= 1024.0 && i < 4) {
        v /= 1024.0;
        i++;
    }
    snprintf(buf, n, i == 0 ? "%.0f %s" : "%.1f %s", v, units[i]);
}

// Reads the app's processes and totals. Returns 0 on success.
static int refresh(void) {
    CTotals t;
    int rc = vibe_app_snapshot(g_procs, MAX_PROCS, &t);
    if (rc != 0) return rc;
    g_totals = t;
    g_count = (size_t)t.count;
    return 0;
}

static double mem_fraction(void) {
    if (g_totals.mem_total == 0) return 0.0;
    return (double)g_totals.mem_bytes / (double)g_totals.mem_total * 100.0;
}

// Each bar shows the share of the machine (CPU) or of the memory total: 10 segments, as the old app drew them.
static void update_meter(void) {
    char mem[32], text[64];
    fmt_bytes(mem, sizeof mem, g_totals.mem_bytes);
    g_cpu_pct = g_totals.cpu > 100.0 ? 100.0 : g_totals.cpu;
    g_mem_pct = mem_fraction();
    gtk_widget_queue_draw(g_cpu_bar);
    gtk_widget_queue_draw(g_mem_bar);
    snprintf(text, sizeof text, "%.0f%% · %s", g_totals.cpu, mem);
    gtk_label_set_text(GTK_LABEL(g_meter_text), text);
}

// The hover list: the busiest processes of the app, name first.
static GtkWidget *popover_list(void) {
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(grid), 14);
    gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
    gtk_widget_set_margin_start(grid, 12);
    gtk_widget_set_margin_end(grid, 12);
    gtk_widget_set_margin_top(grid, 10);
    gtk_widget_set_margin_bottom(grid, 10);

    const char *heads[] = {"Process", "Tab", "CPU", "Memory"};
    for (int c = 0; c < 4; c++) {
        GtkWidget *h = gtk_label_new(heads[c]);
        gtk_widget_add_css_class(h, "dim-label");
        gtk_label_set_xalign(GTK_LABEL(h), c < 2 ? 0.0f : 1.0f);
        gtk_grid_attach(GTK_GRID(grid), h, c, 0, 1, 1);
    }
    size_t rows = g_count < POPOVER_ROWS ? g_count : POPOVER_ROWS;
    for (size_t i = 0; i < rows; i++) {
        CProc *p = &g_procs[i];
        char cpu[32], mem[32];
        snprintf(cpu, sizeof cpu, "%.1f%%", p->cpu);
        fmt_bytes(mem, sizeof mem, p->mem_bytes);
        GtkWidget *name = gtk_label_new(p->name);
        gtk_label_set_xalign(GTK_LABEL(name), 0.0f);
        gtk_label_set_ellipsize(GTK_LABEL(name), PANGO_ELLIPSIZE_END);
        gtk_label_set_max_width_chars(GTK_LABEL(name), 28);
        GtkWidget *tab = gtk_label_new(strcmp(p->group, "app") == 0 ? "" : p->group);
        gtk_label_set_xalign(GTK_LABEL(tab), 0.0f);
        GtkWidget *c = gtk_label_new(cpu);
        gtk_label_set_xalign(GTK_LABEL(c), 1.0f);
        GtkWidget *m = gtk_label_new(mem);
        gtk_label_set_xalign(GTK_LABEL(m), 1.0f);
        gtk_grid_attach(GTK_GRID(grid), name, 0, (int)i + 1, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), tab, 1, (int)i + 1, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), c, 2, (int)i + 1, 1, 1);
        gtk_grid_attach(GTK_GRID(grid), m, 3, (int)i + 1, 1, 1);
    }
    return grid;
}

static void update_popover(void) {
    if (!gtk_widget_is_visible(g_popover)) return;
    gtk_popover_set_child(GTK_POPOVER(g_popover), popover_list());
}

// ---- process tree (Ctrl+Shift+Esc) ----

static void fill_row(GtkTreeIter *it, const CProc *p, const char *tab, int depth) {
    (void)depth;
    char cpu[32], mem[32], id[16];
    snprintf(cpu, sizeof cpu, "%.1f%%", p->cpu);
    fmt_bytes(mem, sizeof mem, p->mem_bytes);
    snprintf(id, sizeof id, "%d", p->pid);
    gtk_tree_store_set(g_tree_store, it,
        COL_NAME, p->name,
        COL_TAB, tab,
        COL_CPU, cpu,
        COL_MEM, mem,
        COL_PID_TEXT, id,
        COL_PATH, p->exe,
        COL_PID, (int)p->pid,
        -1);
}

typedef struct {
    int head[MAX_PROCS]; // first child of each process (index), -1 when none
    int next[MAX_PROCS]; // next sibling
    GHashTable *index;   // pid -> index + 1
} Tree;

static void add_node(Tree *t, GtkTreeIter *parent, int idx, int depth) {
    GtkTreeIter it;
    gtk_tree_store_append(g_tree_store, &it, parent);
    CProc *p = &g_procs[idx];
    fill_row(&it, p, strcmp(p->group, "app") == 0 ? "" : p->group, depth);
    for (int c = t->head[idx]; c >= 0; c = t->next[c]) add_node(t, &it, c, depth + 1);
}

static gboolean expand_known(GtkTreeModel *model, GtkTreePath *path, GtkTreeIter *iter, gpointer data) {
    (void)data;
    int pid = 0;
    gtk_tree_model_get(model, iter, COL_PID, &pid, -1);
    if (g_hash_table_contains(g_expanded, GINT_TO_POINTER(pid))) gtk_tree_view_expand_row(GTK_TREE_VIEW(g_tree_view), path, FALSE);
    return FALSE;
}

static void rebuild_tree(void) {
    Tree *t = g_malloc(sizeof *t);
    t->index = g_hash_table_new(NULL, NULL);
    for (size_t i = 0; i < g_count; i++) {
        t->head[i] = -1;
        t->next[i] = -1;
        g_hash_table_insert(t->index, GINT_TO_POINTER(g_procs[i].pid), GINT_TO_POINTER((int)i + 1));
    }
    // Children are linked from the last process back, so each list keeps the busiest-first order.
    int roots[MAX_PROCS];
    size_t root_count = 0;
    for (size_t i = g_count; i-- > 0;) {
        int parent = (int)(intptr_t)g_hash_table_lookup(t->index, GINT_TO_POINTER(g_procs[i].ppid)) - 1;
        if (parent < 0 || (size_t)parent == i) {
            roots[root_count++] = (int)i;
        } else {
            t->next[i] = t->head[parent];
            t->head[parent] = (int)i;
        }
    }
    gtk_tree_store_clear(g_tree_store);
    for (size_t r = 0; r < root_count; r++) add_node(t, NULL, roots[r], 0);
    g_hash_table_destroy(t->index);
    g_free(t);

    if (!g_tree_built_once) {
        g_tree_built_once = 1;
        gtk_tree_view_expand_all(GTK_TREE_VIEW(g_tree_view));
    } else {
        gtk_tree_model_foreach(GTK_TREE_MODEL(g_tree_store), expand_known, NULL);
    }
}

static void on_row_expanded(GtkTreeView *view, GtkTreeIter *iter, GtkTreePath *path, gpointer data) {
    (void)path;
    (void)data;
    int pid = 0;
    gtk_tree_model_get(gtk_tree_view_get_model(view), iter, COL_PID, &pid, -1);
    g_hash_table_add(g_expanded, GINT_TO_POINTER(pid));
}

static void on_row_collapsed(GtkTreeView *view, GtkTreeIter *iter, GtkTreePath *path, gpointer data) {
    (void)path;
    (void)data;
    int pid = 0;
    gtk_tree_model_get(gtk_tree_view_get_model(view), iter, COL_PID, &pid, -1);
    g_hash_table_remove(g_expanded, GINT_TO_POINTER(pid));
}

static GtkTreeViewColumn *text_column(const char *title, int col, gboolean right, gboolean expander) {
    GtkCellRenderer *r = gtk_cell_renderer_text_new();
    if (right) g_object_set(r, "xalign", 1.0, NULL);
    if (col == COL_PATH) g_object_set(r, "ellipsize", PANGO_ELLIPSIZE_MIDDLE, NULL);
    GtkTreeViewColumn *c = gtk_tree_view_column_new_with_attributes(title, r, "text", col, NULL);
    gtk_tree_view_column_set_resizable(c, TRUE);
    if (expander) gtk_tree_view_column_set_expand(c, FALSE);
    return c;
}

static gboolean on_tree_close(GtkWindow *win, gpointer data) {
    (void)data;
    gtk_widget_set_visible(GTK_WIDGET(win), FALSE);
    return TRUE;
}

static gboolean on_tree_key(GtkEventControllerKey *c, guint key, guint code, GdkModifierType st, gpointer d) {
    (void)c; (void)code; (void)st; (void)d;
    if (key != GDK_KEY_Escape) return FALSE;
    gtk_widget_set_visible(g_tree_window, FALSE);
    return TRUE;
}

static void build_tree_window(GtkApplication *app) {
    g_expanded = g_hash_table_new(NULL, NULL);
    g_tree_store = gtk_tree_store_new(N_COLS,
        G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
        G_TYPE_STRING, G_TYPE_STRING, G_TYPE_INT);

    g_tree_window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(g_tree_window), "Processes");
    gtk_window_set_default_size(GTK_WINDOW(g_tree_window), 960, 560);
    gtk_window_set_transient_for(GTK_WINDOW(g_tree_window), GTK_WINDOW(g_window));
    g_signal_connect(g_tree_window, "close-request", G_CALLBACK(on_tree_close), NULL);

    g_tree_view = gtk_tree_view_new_with_model(GTK_TREE_MODEL(g_tree_store));
    gtk_tree_view_set_headers_visible(GTK_TREE_VIEW(g_tree_view), TRUE);
    gtk_tree_view_append_column(GTK_TREE_VIEW(g_tree_view), text_column("Process", COL_NAME, FALSE, TRUE));
    gtk_tree_view_set_expander_column(GTK_TREE_VIEW(g_tree_view), gtk_tree_view_get_column(GTK_TREE_VIEW(g_tree_view), 0));
    gtk_tree_view_append_column(GTK_TREE_VIEW(g_tree_view), text_column("Tab", COL_TAB, FALSE, FALSE));
    gtk_tree_view_append_column(GTK_TREE_VIEW(g_tree_view), text_column("CPU", COL_CPU, TRUE, FALSE));
    gtk_tree_view_append_column(GTK_TREE_VIEW(g_tree_view), text_column("Memory", COL_MEM, TRUE, FALSE));
    gtk_tree_view_append_column(GTK_TREE_VIEW(g_tree_view), text_column("ID", COL_PID_TEXT, TRUE, FALSE));
    gtk_tree_view_append_column(GTK_TREE_VIEW(g_tree_view), text_column("Path", COL_PATH, FALSE, FALSE));
    g_signal_connect(g_tree_view, "row-expanded", G_CALLBACK(on_row_expanded), NULL);
    g_signal_connect(g_tree_view, "row-collapsed", G_CALLBACK(on_row_collapsed), NULL);

    GtkWidget *scroller = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(scroller, TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroller), g_tree_view);
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_start(box, 12);
    gtk_widget_set_margin_end(box, 12);
    gtk_widget_set_margin_top(box, 12);
    gtk_widget_set_margin_bottom(box, 12);
    GtkWidget *note = gtk_label_new("VIBE CODE and what it started, grouped by tab");
    gtk_label_set_xalign(GTK_LABEL(note), 0.0f);
    gtk_widget_add_css_class(note, "dim-label");
    gtk_box_append(GTK_BOX(box), note);
    gtk_box_append(GTK_BOX(box), scroller);
    gtk_window_set_child(GTK_WINDOW(g_tree_window), box);

    GtkEventController *esc = gtk_event_controller_key_new();
    g_signal_connect(esc, "key-pressed", G_CALLBACK(on_tree_key), NULL);
    gtk_widget_add_controller(g_tree_window, esc);
}

static void open_tree(void) {
    if (!g_tree_window) return;
    refresh();
    rebuild_tree();
    gtk_widget_set_visible(g_tree_window, TRUE);
    gtk_window_present(GTK_WINDOW(g_tree_window));
}

// ---- meter ----

static const char *const CPU_ICONS[] = {"computer-symbolic", "utilities-system-monitor-symbolic", "processor-symbolic"};
static const char *const MEM_ICONS[] = {"media-flash-symbolic", "drive-harddisk-symbolic", "memory-symbolic"};

#define SEGMENTS 10

// Draws the segments: lit up to the value, colored by level (green, then yellow from 60%, red from 85%).
static void draw_segments(GtkDrawingArea *area, cairo_t *cr, int width, int height, gpointer data) {
    (void)area;
    double pct = *(double *)data;
    int lit = (int)(pct / 10.0 + 0.5);
    double r = 0.2, g = 0.75, b = 0.35;
    if (pct >= 85.0) { r = 0.9; g = 0.3; b = 0.3; }
    else if (pct >= 60.0) { r = 0.95; g = 0.75; b = 0.2; }
    double gap = 2.0;
    double seg = (width - gap * (SEGMENTS - 1)) / SEGMENTS;
    for (int i = 0; i < SEGMENTS; i++) {
        double x = i * (seg + gap);
        cairo_rectangle(cr, x, 0, seg, height);
        if (i < lit) cairo_set_source_rgb(cr, r, g, b);
        else cairo_set_source_rgba(cr, 0.5, 0.5, 0.5, 0.25);
        cairo_fill(cr);
    }
}

// An icon (the first of the names the theme has) and the 10 segments beside it.
static GtkWidget *meter_part(const char *const *names, int count, GtkWidget **area, double *value) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GIcon *icon = g_themed_icon_new_from_names((char **)names, count);
    GtkWidget *img = gtk_image_new_from_gicon(icon);
    g_object_unref(icon);
    gtk_image_set_pixel_size(GTK_IMAGE(img), 13);
    gtk_widget_add_css_class(img, "dim-label");
    *area = gtk_drawing_area_new();
    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(*area), 58);
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(*area), 11);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(*area), draw_segments, value, NULL);
    gtk_widget_set_valign(*area, GTK_ALIGN_CENTER);
    gtk_box_append(GTK_BOX(box), img);
    gtk_box_append(GTK_BOX(box), *area);
    return box;
}

static void on_meter_enter(GtkEventControllerMotion *c, double x, double y, gpointer d) {
    (void)c; (void)x; (void)y; (void)d;
    update_popover();
    gtk_popover_popup(GTK_POPOVER(g_popover));
}

static void on_meter_leave(GtkEventControllerMotion *c, gpointer d) {
    (void)c; (void)d;
    gtk_popover_popdown(GTK_POPOVER(g_popover));
}

static GtkWidget *build_meter(void) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_hexpand(box, FALSE);
    gtk_widget_add_css_class(box, "res-meter");
    gtk_box_append(GTK_BOX(box), meter_part(CPU_ICONS, 3, &g_cpu_bar, &g_cpu_pct));
    gtk_box_append(GTK_BOX(box), meter_part(MEM_ICONS, 3, &g_mem_bar, &g_mem_pct));
    g_meter_text = gtk_label_new("…");
    gtk_widget_add_css_class(g_meter_text, "res-text");
    gtk_box_append(GTK_BOX(box), g_meter_text);

    g_popover = gtk_popover_new();
    gtk_popover_set_autohide(GTK_POPOVER(g_popover), FALSE);
    gtk_widget_set_parent(g_popover, box);

    GtkEventController *motion = gtk_event_controller_motion_new();
    g_signal_connect(motion, "enter", G_CALLBACK(on_meter_enter), NULL);
    g_signal_connect(motion, "leave", G_CALLBACK(on_meter_leave), NULL);
    gtk_widget_add_controller(box, motion);
    return box;
}

// The look of the title bar: icon tabs, a compact meter (the old app's title bar).
static void install_css(void) {
    static const char css[] =
        ".stack-btn { min-height: 24px; min-width: 28px; padding: 0 6px; border-radius: 6px; }"
        ".stack-btn.on { background-color: alpha(@theme_fg_color, 0.12); color: @theme_fg_color; }"
        ".res-text { font-size: 12px; font-variant-numeric: tabular-nums; }"
        "";
    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_string(provider, css);
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(provider),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
}

// ---- timer and window ----

static gboolean on_tick(gpointer data) {
    (void)data;
    if (refresh() != 0) return G_SOURCE_CONTINUE;
    update_meter();
    update_popover();
    if (g_tree_window && gtk_widget_is_visible(g_tree_window)) rebuild_tree();
    return G_SOURCE_CONTINUE;
}

static void open_plugins(void);

static gboolean on_main_key(GtkEventControllerKey *c, guint key, guint code, GdkModifierType st, gpointer d) {
    (void)c; (void)code; (void)d;
    const GdkModifierType want = GDK_CONTROL_MASK | GDK_SHIFT_MASK;
    if (key == GDK_KEY_Escape && (st & want) == want) {
        open_tree();
        return TRUE;
    }
    if ((key == GDK_KEY_X || key == GDK_KEY_x) && (st & want) == want) {
        open_plugins();
        return TRUE;
    }
    return FALSE;
}

// ---- panels: the shell is their host (docs/plugins.md) ----
// A native plugin draws its own panel: its library adds it to the window's overlay and the shell places it. A
// page plugin is its sidecar's web page, shown in a WebKitGTK view on the content area. The status line in the
// content area (chosen panel, starting, error) is native too.

#define MAX_PANELS 32
#define PANEL_KIND_NATIVE 1
#define PANEL_KIND_PAGE 2

typedef struct {
    char id[64];
    char title[64];
    int kind;
    GtkWidget *web;   // page panels: the WebKitGTK view, made when the page first loads
    int starting;     // page panels: the sidecar is starting
    char error[512];  // page panels: why the page could not start ("" when it did)
} Panel;

static Panel g_panels[MAX_PANELS];
static int g_panel_count;
static int g_active = -1;
static int g_frame_known;
static double g_frame[4];

static GtkWidget *g_overlay;  // the window's GtkOverlay: native panels are added here
static GtkWidget *g_slot;     // the content area: page views are added here, status on top
static GtkWidget *g_status;   // the status line: nothing chosen, starting, or an error
static GtkWidget *g_tabs;     // the panel buttons (icons) in the title bar
static GtkWidget *g_tab_buttons[MAX_PANELS];

// What a plugin gets as its host (vibe_host): the overlay to add its panel to, and script calls. The page-based
// app runs such scripts in its page; this shell has no page, so the keys and focus they carried are handled by
// GTK here, and the scripts are dropped.
static void *shell_overlay(void) { return g_overlay; }
static void shell_eval(const char *script) { (void)script; }

// Hand-written weak stubs: native_plugins.zig refers to zero-native's window functions, which this executable does
// not link. The host functions above take their place.
void *zero_native_gtk_app_overlay(void) __attribute__((weak));
void *zero_native_gtk_app_overlay(void) { return NULL; }
void zero_native_gtk_app_eval(const char *script) __attribute__((weak));
void zero_native_gtk_app_eval(const char *script) { (void)script; }

static void hide_native_frame(const Panel *p) {
    vibe_plugin_native_frame(p->id, 0, 0, 0, 0, 0);
}

// Runs every frame: keeps the active native panel on the content area. Sends a new frame only when the area moved.
static gboolean on_slot_tick(GtkWidget *w, GdkFrameClock *clock, gpointer data) {
    (void)w; (void)clock; (void)data;
    if (g_active < 0 || g_panels[g_active].kind != PANEL_KIND_NATIVE) return G_SOURCE_CONTINUE;
    graphene_rect_t r;
    if (!gtk_widget_compute_bounds(g_slot, g_overlay, &r)) return G_SOURCE_CONTINUE;
    double now[4] = {graphene_rect_get_x(&r), graphene_rect_get_y(&r), graphene_rect_get_width(&r), graphene_rect_get_height(&r)};
    if (g_frame_known && memcmp(now, g_frame, sizeof now) == 0) return G_SOURCE_CONTINUE;
    memcpy(g_frame, now, sizeof now);
    g_frame_known = 1;
    vibe_plugin_native_frame(g_panels[g_active].id, now[0], now[1], now[2], now[3], 1);
    return G_SOURCE_CONTINUE;
}

static void set_status(const char *text) {
    gtk_label_set_text(GTK_LABEL(g_status), text);
    gtk_widget_set_visible(g_status, TRUE);
}

// The status line is shown unless the panel is a native one or its page is up.
static void refresh_status(int index) {
    const Panel *p = &g_panels[index];
    if (p->kind == PANEL_KIND_NATIVE || (p->web && !p->starting)) {
        gtk_widget_set_visible(g_status, FALSE);
        return;
    }
    if (p->error[0]) {
        set_status(p->error);
    } else {
        char text[160];
        snprintf(text, sizeof text, "Starting %s…", p->title);
        set_status(text);
    }
}

/* Work for the worker thread: a page's sidecar to start, or a command to run. The answer comes back to the UI thread. */
#define CMD_OUT (1024 * 1024)

typedef struct Job {
    int kind;      /* JOB_PAGE or JOB_CMD */
    /* JOB_PAGE: the plugin, its index in the panel list, the app's theme; the answer is text */
    char id[64];
    int index;
    int dark;
    char text[1024];
    /* JOB_CMD: the command and its payload; the answer is out[0..n) (NUL-terminated at n) */
    char *name;
    char *payload;
    char *out;
    size_t n;
    ManagerDone done;
    void *user;
    int ok;
} Job;

enum { JOB_PAGE, JOB_CMD };

static gboolean page_ready(Job *job);

// One long-lived worker runs every job. A sidecar is spawned from this thread and dies when it exits (its
// parent-death signal), so the thread must outlive the sidecars: it stops only at shutdown (a NULL job).
static GAsyncQueue *g_page_queue;

static gboolean job_ready(gpointer data) {
    Job *job = data;
    if (job->kind == JOB_PAGE) {
        page_ready(job); /* frees the job */
        return G_SOURCE_REMOVE;
    }
    job->done(job->ok, job->out, job->n, job->user);
    g_free(job->name);
    g_free(job->payload);
    g_free(job->out);
    g_free(job);
    return G_SOURCE_REMOVE;
}

static gpointer worker(gpointer data) {
    (void)data;
    for (;;) {
        Job *job = g_async_queue_pop(g_page_queue);
        if (!job) break;
        if (job->kind == JOB_PAGE) {
            job->ok = vibe_plugin_page_url(job->id, job->dark, job->text, sizeof job->text) == 0;
        } else {
            long rc = vibe_cmd(job->name, job->payload, job->out, CMD_OUT);
            job->ok = rc >= 0;
            job->n = rc >= 0 ? (size_t)rc : strlen(job->out);
            job->out[job->n] = 0;
        }
        g_idle_add(job_ready, job);
    }
    return NULL;
}

// Runs a command on the worker thread; `done` is called on the UI thread with its JSON answer.
static void shell_run(const char *name, const char *payload, ManagerDone done, void *user) {
    Job *job = g_new0(Job, 1);
    job->kind = JOB_CMD;
    job->name = g_strdup(name);
    job->payload = g_strdup(payload);
    job->out = g_malloc(CMD_OUT + 1);
    job->done = done;
    job->user = user;
    g_async_queue_push(g_page_queue, job);
}

static gboolean page_ready(Job *job) {
    if (job->index < 0 || job->index >= g_panel_count || strcmp(g_panels[job->index].id, job->id) != 0) {
        g_free(job); /* the panels were reloaded meanwhile */
        return G_SOURCE_REMOVE;
    }
    Panel *p = &g_panels[job->index];
    p->starting = 0;
    if (job->ok) {
        p->error[0] = 0;
        if (!p->web) {
            p->web = GTK_WIDGET(webkit_web_view_new());
            gtk_widget_set_hexpand(p->web, TRUE);
            gtk_widget_set_vexpand(p->web, TRUE);
            gtk_overlay_add_overlay(GTK_OVERLAY(g_slot), p->web);
        }
        webkit_web_view_load_uri(WEBKIT_WEB_VIEW(p->web), job->text);
        gtk_widget_set_visible(p->web, g_active == job->index);
    } else {
        snprintf(p->error, sizeof p->error, "%s", job->text);
    }
    if (g_active == job->index) refresh_status(job->index);
    g_free(job);
    return G_SOURCE_REMOVE;
}

static void start_page(int index) {
    Panel *p = &g_panels[index];
    p->starting = 1;
    p->error[0] = 0;
    Job *job = g_new0(Job, 1);
    job->kind = JOB_PAGE;
    snprintf(job->id, sizeof job->id, "%s", p->id);
    job->index = index;
    job->dark = vibe_app_prefers_dark();
    g_async_queue_push(g_page_queue, job);
}

static void mark_tab(int index) {
    for (int i = 0; i < g_panel_count; i++) {
        if (!g_tab_buttons[i]) continue;
        if (i == index) gtk_widget_add_css_class(g_tab_buttons[i], "on");
        else gtk_widget_remove_css_class(g_tab_buttons[i], "on");
    }
}

static void show_panel(int index) {
    if (g_active >= 0 && g_active != index) {
        const Panel *old = &g_panels[g_active];
        if (old->kind == PANEL_KIND_NATIVE) hide_native_frame(old);
        else if (old->web) gtk_widget_set_visible(old->web, FALSE);
    }
    g_active = index;
    g_frame_known = 0;
    mark_tab(index);
    if (index < 0) {
        set_status("Choose a panel");
        return;
    }
    Panel *p = &g_panels[index];
    if (p->kind == PANEL_KIND_PAGE) {
        if (p->web) gtk_widget_set_visible(p->web, TRUE);
        else if (!p->starting) start_page(index);
    }
    refresh_status(index);
}

static void on_tab_clicked(GtkButton *button, gpointer data) {
    (void)data;
    show_panel(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "index")));
}

// Icon names: the first one the theme has is used (the lucide names of the old app, as GTK names).
static GIcon *panel_icon(const char *name) {
    static const char *const code[] = {"applications-development-symbolic", "text-x-script-symbolic"};
    static const char *const database[] = {"drive-harddisk-symbolic", "network-server-symbolic"};
    static const char *const globe[] = {"applications-internet-symbolic", "web-browser-symbolic"};
    static const char *const folder[] = {"folder-symbolic"};
    static const char *const bot[] = {"applications-science-symbolic", "face-smile-symbolic"};
    static const char *const terminal[] = {"utilities-terminal-symbolic", "terminal-symbolic"};
    static const char *const puzzle[] = {"application-x-addon-symbolic", "application-x-executable-symbolic"};
    const char *const *names = puzzle;
    int count = 2;
    if (!strcmp(name, "code")) { names = code; count = 2; }
    else if (!strcmp(name, "database")) { names = database; count = 2; }
    else if (!strcmp(name, "globe")) { names = globe; count = 2; }
    else if (!strcmp(name, "folder")) { names = folder; count = 1; }
    else if (!strcmp(name, "bot")) { names = bot; count = 2; }
    else if (!strcmp(name, "terminal")) { names = terminal; count = 2; }
    return g_themed_icon_new_from_names((char **)names, count);
}

// One icon button per panel, in the title bar. Native panels are drawn by their library; page panels show their page.
static void load_panels(void) {
    g_panel_count = vibe_plugin_panel_count();
    if (g_panel_count > MAX_PANELS) g_panel_count = MAX_PANELS;
    int shown = 0;
    for (int i = 0; i < g_panel_count; i++) {
        Panel *p = &g_panels[shown];
        int kind = 0;
        char icon[32] = "";
        if (vibe_plugin_panel_info((size_t)i, p->id, sizeof p->id, p->title, sizeof p->title, icon, sizeof icon, &kind) != 0) continue;
        p->kind = kind;
        if (p->kind == PANEL_KIND_NATIVE && vibe_plugin_native_open(p->id) != 0) {
            fprintf(stderr, "plugin %s: its panel could not be opened\n", p->id);
        }
        GIcon *gicon = panel_icon(icon);
        GtkWidget *img = gtk_image_new_from_gicon(gicon);
        g_object_unref(gicon);
        gtk_image_set_pixel_size(GTK_IMAGE(img), 13);
        GtkWidget *btn = gtk_button_new();
        gtk_button_set_child(GTK_BUTTON(btn), img);
        gtk_widget_add_css_class(btn, "stack-btn");
        gtk_widget_add_css_class(btn, "flat");
        char tip[160];
        snprintf(tip, sizeof tip, "%s: click to show it", p->title);
        gtk_widget_set_tooltip_text(btn, tip);
        g_object_set_data(G_OBJECT(btn), "index", GINT_TO_POINTER(shown));
        g_signal_connect(btn, "clicked", G_CALLBACK(on_tab_clicked), NULL);
        gtk_box_append(GTK_BOX(g_tabs), btn);
        g_tab_buttons[shown] = btn;
        shown++;
    }
    g_panel_count = shown;
}

// Rebuilds the panel list after a plugin was turned on or off, installed or removed.
static void reload_panels(void) {
    if (g_active >= 0 && g_panels[g_active].kind == PANEL_KIND_NATIVE) hide_native_frame(&g_panels[g_active]);
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(g_tabs))) gtk_box_remove(GTK_BOX(g_tabs), child);
    for (int i = 0; i < g_panel_count; i++) {
        if (g_panels[i].web) gtk_overlay_remove_overlay(GTK_OVERLAY(g_slot), g_panels[i].web);
    }
    memset(g_panels, 0, sizeof g_panels);
    memset(g_tab_buttons, 0, sizeof g_tab_buttons);
    g_panel_count = 0;
    g_active = -1;
    g_frame_known = 0;
    load_panels();
    show_panel(g_panel_count > 0 ? 0 : -1);
}

static void on_plugins_changed(void *user) {
    (void)user;
    reload_panels();
}

static void open_plugins(void) {
    manager_open(GTK_WINDOW(g_window), shell_run, on_plugins_changed, NULL);
}

static void on_plugins_button(GtkButton *b, gpointer data) {
    (void)b; (void)data;
    open_plugins();
}

static void on_activate(GtkApplication *app, gpointer data) {
    (void)data;
    vibe_plugin_warm_up();
    vibe_ui_set_host(shell_overlay, shell_eval);
    g_page_queue = g_async_queue_new();
    g_thread_unref(g_thread_new("vibe-worker", worker, NULL));
    install_css();

    g_window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(g_window), "VIBE CODE");
    gtk_window_set_icon_name(GTK_WINDOW(g_window), "vibe-code");
    gtk_window_set_default_size(GTK_WINDOW(g_window), 1100, 700);

    GtkWidget *bar = gtk_header_bar_new();
    gtk_header_bar_set_title_widget(GTK_HEADER_BAR(bar), gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0));
    g_tabs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(bar), g_tabs);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(bar), build_meter());
    GtkWidget *plugins_btn = gtk_button_new();
    GIcon *plugin_icon = panel_icon("puzzle");
    GtkWidget *plugin_img = gtk_image_new_from_gicon(plugin_icon);
    g_object_unref(plugin_icon);
    gtk_image_set_pixel_size(GTK_IMAGE(plugin_img), 13);
    gtk_button_set_child(GTK_BUTTON(plugins_btn), plugin_img);
    gtk_widget_add_css_class(plugins_btn, "stack-btn");
    gtk_widget_add_css_class(plugins_btn, "flat");
    gtk_widget_set_tooltip_text(plugins_btn, "Plugins (Ctrl+Shift+X)");
    g_signal_connect(plugins_btn, "clicked", G_CALLBACK(on_plugins_button), NULL);
    gtk_header_bar_pack_end(GTK_HEADER_BAR(bar), plugins_btn);
    gtk_window_set_titlebar(GTK_WINDOW(g_window), bar);

    g_overlay = gtk_overlay_new();
    g_slot = gtk_overlay_new();
    gtk_widget_set_hexpand(g_slot, TRUE);
    gtk_widget_set_vexpand(g_slot, TRUE);
    GtkWidget *blank = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(blank, TRUE);
    gtk_widget_set_vexpand(blank, TRUE);
    gtk_overlay_set_child(GTK_OVERLAY(g_slot), blank);
    g_status = gtk_label_new("");
    gtk_widget_add_css_class(g_status, "dim-label");
    gtk_widget_set_halign(g_status, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(g_status, GTK_ALIGN_CENTER);
    gtk_overlay_add_overlay(GTK_OVERLAY(g_slot), g_status);
    gtk_widget_add_tick_callback(g_slot, on_slot_tick, NULL, NULL);
    gtk_overlay_set_child(GTK_OVERLAY(g_overlay), g_slot);
    gtk_window_set_child(GTK_WINDOW(g_window), g_overlay);

    build_tree_window(app);
    load_panels();

    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_main_key), NULL);
    gtk_widget_add_controller(g_window, keys);

    gtk_window_present(GTK_WINDOW(g_window));
    on_tick(NULL);
    g_timeout_add(METER_TICK_MS, on_tick, NULL);

    show_panel(g_panel_count > 0 ? 0 : -1);
}

static void on_shutdown(GApplication *app, gpointer data) {
    (void)app; (void)data;
    g_async_queue_push(g_page_queue, NULL);
    vibe_plugin_stop_all();
}

// Entry point called from ui/src/main.zig.
int vibe_ui_main(int argc, char **argv) {
    vibe_ui_init();
    GtkApplication *app = gtk_application_new("vn.tinjs.vibecode.ui", G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
    g_signal_connect(app, "shutdown", G_CALLBACK(on_shutdown), NULL);
    int status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return status;
}
