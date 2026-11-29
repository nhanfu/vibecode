// Native UI (GTK4): the window shell, the CPU/Memory meter with its hover list, and the process tree (Ctrl+Shift+Esc).
// It calls the Zig command layer in-process through native/src/ui_bridge.zig; there is no webview here.
// Plugins are the panels: the sidebar lists the native plugins (plugin.json "native") and each one draws its own
// panel on the content area. Screens still to move (chats, editor, settings) are added one at a time (docs/native-ui-plan.md).

#include <gtk/gtk.h>
#include <graphene.h>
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
int vibe_plugin_native_count(void);
int vibe_plugin_native_info(size_t index, char *id, size_t id_cap, char *title, size_t title_cap);
int vibe_plugin_native_open(const char *id);
void vibe_plugin_native_frame(const char *id, double x, double y, double width, double height, int visible);

#define MAX_PROCS 4096
#define METER_TICK_MS 1000
#define POPOVER_ROWS 10

enum { COL_NAME, COL_TAB, COL_CPU, COL_MEM, COL_PID_TEXT, COL_PATH, COL_PID, N_COLS };

static CProc g_procs[MAX_PROCS];
static CTotals g_totals;
static size_t g_count;

static GtkWidget *g_window;
static GtkWidget *g_cpu_bar, *g_cpu_text, *g_mem_bar, *g_mem_text, *g_popover;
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

static void update_meter(void) {
    char buf[64];
    double cpu = g_totals.cpu > 100.0 ? 100.0 : g_totals.cpu;
    gtk_level_bar_set_value(GTK_LEVEL_BAR(g_cpu_bar), cpu);
    snprintf(buf, sizeof buf, "%.1f%%", g_totals.cpu);
    gtk_label_set_text(GTK_LABEL(g_cpu_text), buf);

    char mem[32];
    fmt_bytes(mem, sizeof mem, g_totals.mem_bytes);
    gtk_level_bar_set_value(GTK_LEVEL_BAR(g_mem_bar), mem_fraction());
    gtk_label_set_text(GTK_LABEL(g_mem_text), mem);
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

static GtkWidget *meter_item(const char *caption, GtkWidget **bar, GtkWidget **text) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *label = gtk_label_new(caption);
    gtk_widget_add_css_class(label, "dim-label");
    *bar = gtk_level_bar_new_for_interval(0.0, 100.0);
    gtk_widget_set_size_request(*bar, 72, -1);
    gtk_widget_set_valign(*bar, GTK_ALIGN_CENTER);
    *text = gtk_label_new("0");
    gtk_label_set_width_chars(GTK_LABEL(*text), 8);
    gtk_label_set_xalign(GTK_LABEL(*text), 0.0f);
    gtk_box_append(GTK_BOX(box), label);
    gtk_box_append(GTK_BOX(box), *bar);
    gtk_box_append(GTK_BOX(box), *text);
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
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 16);
    gtk_box_append(GTK_BOX(box), meter_item("CPU", &g_cpu_bar, &g_cpu_text));
    gtk_box_append(GTK_BOX(box), meter_item("Memory", &g_mem_bar, &g_mem_text));

    g_popover = gtk_popover_new();
    gtk_popover_set_autohide(GTK_POPOVER(g_popover), FALSE);
    gtk_widget_set_parent(g_popover, box);

    GtkEventController *motion = gtk_event_controller_motion_new();
    g_signal_connect(motion, "enter", G_CALLBACK(on_meter_enter), NULL);
    g_signal_connect(motion, "leave", G_CALLBACK(on_meter_leave), NULL);
    gtk_widget_add_controller(box, motion);
    return box;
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

static gboolean on_main_key(GtkEventControllerKey *c, guint key, guint code, GdkModifierType st, gpointer d) {
    (void)c; (void)code; (void)d;
    const GdkModifierType want = GDK_CONTROL_MASK | GDK_SHIFT_MASK;
    if (key == GDK_KEY_Escape && (st & want) == want) {
        open_tree();
        return TRUE;
    }
    return FALSE;
}

// ---- plugins: the shell is their host (docs/plugins.md, "native") ----

#define MAX_PLUGINS 32

typedef struct {
    char id[64];
    char title[64];
} PluginEntry;

static PluginEntry g_plugins[MAX_PLUGINS];
static int g_plugin_count;
static int g_active = -1;
static int g_frame_known;
static double g_frame[4];

static GtkWidget *g_overlay;  // the window's GtkOverlay: plugin panels are added here
static GtkWidget *g_slot;     // the area a plugin panel fills
static GtkWidget *g_empty;    // shown when no panel is chosen
static GtkWidget *g_list;     // the panels in the sidebar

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

static void frame_active(int visible) {
    if (g_active < 0) return;
    vibe_plugin_native_frame(g_plugins[g_active].id, g_frame[0], g_frame[1], g_frame[2], g_frame[3], visible);
}

// Runs every frame: keeps the active panel on the content area. Sends a new frame only when the area moved.
static gboolean on_slot_tick(GtkWidget *w, GdkFrameClock *clock, gpointer data) {
    (void)w; (void)clock; (void)data;
    if (g_active < 0) return G_SOURCE_CONTINUE;
    graphene_rect_t r;
    if (!gtk_widget_compute_bounds(g_slot, g_overlay, &r)) return G_SOURCE_CONTINUE;
    double now[4] = {graphene_rect_get_x(&r), graphene_rect_get_y(&r), graphene_rect_get_width(&r), graphene_rect_get_height(&r)};
    if (g_frame_known && memcmp(now, g_frame, sizeof now) == 0) return G_SOURCE_CONTINUE;
    memcpy(g_frame, now, sizeof now);
    g_frame_known = 1;
    frame_active(1);
    return G_SOURCE_CONTINUE;
}

static void show_plugin(int index) {
    if (g_active >= 0 && g_active != index) {
        frame_active(0);
    }
    g_active = index;
    g_frame_known = 0;
    gtk_widget_set_visible(g_empty, index < 0);
    if (index >= 0) gtk_widget_set_visible(g_slot, TRUE);
}

static void on_row_activated(GtkListBox *box, GtkListBoxRow *row, gpointer data) {
    (void)box; (void)data;
    show_plugin(gtk_list_box_row_get_index(row));
}

static void load_plugins(void) {
    g_plugin_count = vibe_plugin_native_count();
    if (g_plugin_count > MAX_PLUGINS) g_plugin_count = MAX_PLUGINS;
    for (int i = 0; i < g_plugin_count; i++) {
        PluginEntry *e = &g_plugins[i];
        if (vibe_plugin_native_info((size_t)i, e->id, sizeof e->id, e->title, sizeof e->title) != 0) {
            e->id[0] = e->title[0] = 0;
            continue;
        }
        if (vibe_plugin_native_open(e->id) != 0) fprintf(stderr, "plugin %s: its panel could not be opened\n", e->id);
        GtkWidget *row = gtk_label_new(e->title);
        gtk_label_set_xalign(GTK_LABEL(row), 0.0f);
        gtk_widget_set_margin_start(row, 12);
        gtk_widget_set_margin_top(row, 8);
        gtk_widget_set_margin_bottom(row, 8);
        gtk_list_box_append(GTK_LIST_BOX(g_list), row);
    }
}

static void on_activate(GtkApplication *app, gpointer data) {
    (void)data;
    vibe_ui_set_host(shell_overlay, shell_eval);

    g_window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(g_window), "VIBE CODE");
    gtk_window_set_default_size(GTK_WINDOW(g_window), 1100, 700);

    GtkWidget *bar = gtk_header_bar_new();
    gtk_header_bar_set_title_widget(GTK_HEADER_BAR(bar), gtk_label_new("VIBE CODE"));
    gtk_header_bar_pack_end(GTK_HEADER_BAR(bar), build_meter());
    gtk_window_set_titlebar(GTK_WINDOW(g_window), bar);

    g_overlay = gtk_overlay_new();
    GtkWidget *body = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *side = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_size_request(side, 220, -1);
    GtkWidget *heading = gtk_label_new("Panels");
    gtk_label_set_xalign(GTK_LABEL(heading), 0.0f);
    gtk_widget_set_margin_start(heading, 12);
    gtk_widget_set_margin_top(heading, 10);
    gtk_widget_set_margin_bottom(heading, 6);
    gtk_widget_add_css_class(heading, "dim-label");
    gtk_box_append(GTK_BOX(side), heading);
    g_list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(g_list), GTK_SELECTION_SINGLE);
    g_signal_connect(g_list, "row-activated", G_CALLBACK(on_row_activated), NULL);
    gtk_box_append(GTK_BOX(side), g_list);

    g_slot = gtk_overlay_new();
    gtk_widget_set_hexpand(g_slot, TRUE);
    gtk_widget_set_vexpand(g_slot, TRUE);
    g_empty = gtk_label_new("Choose a panel on the left");
    gtk_widget_add_css_class(g_empty, "dim-label");
    gtk_widget_set_hexpand(g_empty, TRUE);
    gtk_widget_set_vexpand(g_empty, TRUE);
    gtk_overlay_set_child(GTK_OVERLAY(g_slot), g_empty);
    gtk_widget_add_tick_callback(g_slot, on_slot_tick, NULL, NULL);

    gtk_box_append(GTK_BOX(body), side);
    gtk_box_append(GTK_BOX(body), g_slot);
    gtk_overlay_set_child(GTK_OVERLAY(g_overlay), body);
    gtk_window_set_child(GTK_WINDOW(g_window), g_overlay);

    build_tree_window(app);
    load_plugins();

    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_main_key), NULL);
    gtk_widget_add_controller(g_window, keys);

    gtk_window_present(GTK_WINDOW(g_window));
    on_tick(NULL);
    g_timeout_add(METER_TICK_MS, on_tick, NULL);

    if (g_plugin_count > 0) {
        GtkListBoxRow *first = gtk_list_box_get_row_at_index(GTK_LIST_BOX(g_list), 0);
        gtk_list_box_select_row(GTK_LIST_BOX(g_list), first);
        show_plugin(0);
    }
}

// Entry point called from ui/src/main.zig.
int vibe_ui_main(int argc, char **argv) {
    vibe_ui_init();
    GtkApplication *app = gtk_application_new("vn.tinjs.vibecode.ui", G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
    int status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return status;
}
