#define _POSIX_C_SOURCE 200809L
// Native UI (GTK4): the window shell, the CPU/Memory meter with its hover list, and the process tree (Ctrl+Shift+Esc).
// It calls the Zig command layer in-process through native/src/ui_bridge.zig; there is no webview here.
// Plugins are the panels: the title bar has an icon for each one (plugin.json "panel"); native panels draw their own
// panel on the content area. Screens still to move (chats, editor, settings) are added one at a time (docs/native-ui-plan.md).

#include <gtk/gtk.h>
#include <graphene.h>
#include <ctype.h>
#include <signal.h>
#include <sys/types.h>
#include <unistd.h>
#include <webkit/webkit.h>
#include <string.h>

#include "json.h"
#include "keys.h"
#include "shortcuts.h"
#include "palette.h"
#include "manager.h"
#include "tray.h"
#include "icons.h"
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
void vibe_ui_set_url_opener(void (*open_url)(const char *url));
int vibe_plugin_open_url(const char *id, const char *url);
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
static GtkWidget *g_menu_reveal; // the menu bar: slides out to the left of the logo (status, panels, theme, settings)
static GtkWidget *g_float_handle; // the logo button: the only place a drag starts, and the menu bar's toggle
static GtkWidget *g_float_group;  // the menu bar and the logo
static int g_menu_open;      // the menu card is shown: the figures are read for it
static double g_cpu_pct, g_mem_pct;  // the two meter values, 0..100
static GtkWidget *g_tree_view;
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
/* The rows are made once; each refresh only sets their text (a grid rebuilt every second cost more than the figures). */
static GtkWidget *g_pop_rows[POPOVER_ROWS][4];

static GtkWidget *popover_build(void) {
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
    for (int r = 0; r < POPOVER_ROWS; r++) {
        for (int c = 0; c < 4; c++) {
            GtkWidget *l = gtk_label_new("");
            gtk_label_set_xalign(GTK_LABEL(l), c >= 2 ? 1.0f : 0.0f);
            if (c == 0) {
                gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
                gtk_label_set_max_width_chars(GTK_LABEL(l), 28);
            }
            gtk_grid_attach(GTK_GRID(grid), l, c, r + 1, 1, 1);
            g_pop_rows[r][c] = l;
        }
    }
    return grid;
}

/* The figures of the busiest processes, into the rows. */
static void fill_popover(void) {
    size_t rows = g_count < POPOVER_ROWS ? g_count : POPOVER_ROWS;
    for (int r = 0; r < POPOVER_ROWS; r++) {
        if ((size_t)r >= rows) {
            for (int c = 0; c < 4; c++) gtk_label_set_text(GTK_LABEL(g_pop_rows[r][c]), "");
            continue;
        }
        const CProc *p = &g_procs[r];
        char cpu[32], mem[32];
        snprintf(cpu, sizeof cpu, "%.1f%%", p->cpu);
        fmt_bytes(mem, sizeof mem, p->mem_bytes);
        gtk_label_set_text(GTK_LABEL(g_pop_rows[r][0]), p->name);
        gtk_label_set_text(GTK_LABEL(g_pop_rows[r][1]), strcmp(p->group, "app") == 0 ? "" : p->group);
        gtk_label_set_text(GTK_LABEL(g_pop_rows[r][2]), cpu);
        gtk_label_set_text(GTK_LABEL(g_pop_rows[r][3]), mem);
    }
}

static void update_popover(void) {
    if (!gtk_widget_is_visible(g_popover)) return;
    fill_popover();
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
    /* a long text is cut ("…") at the column's width, and the column never grows past its maximum: the panel stays narrow */
    g_object_set(r, "ellipsize", col == COL_PATH ? PANGO_ELLIPSIZE_MIDDLE : PANGO_ELLIPSIZE_END, NULL);
    GtkTreeViewColumn *c = gtk_tree_view_column_new_with_attributes(title, r, "text", col, NULL);
    gtk_tree_view_column_set_resizable(c, TRUE);
    if (!right) gtk_tree_view_column_set_max_width(c, col == COL_PATH ? 150 : 110);
    if (expander) gtk_tree_view_column_set_expand(c, FALSE);
    return c;
}

// ---- settings: a dropdown under the gear (Plugins, Keyboard shortcuts, Processes) ----

enum { PAGE_PLUGINS, PAGE_SHORTCUTS, PAGE_PROCESSES };

static void rebuild_tree(void);
static void shell_run(const char *name, const char *payload, ManagerDone done, void *user);
static void on_plugins_changed(void *user);

static GtkWidget *g_gear;           // the settings button in the title bar
static GtkWidget *g_settings_tab[3]; // the page icons, in a vertical strip beside the pages
static GtkWidget *g_settings_pop;   // the dropdown under it
static GtkWidget *g_settings_root;  // its content: the strip and the panel
static GtkWidget *g_settings_strip; // the strip of section icons
static int g_settings_solo = -1;    // the one section shown (it was opened by a key), or -1 for all of them
static GtkWidget *g_settings_scroll; /* the one scrolled panel of the settings */
static GtkWidget *g_sections;       /* its column of sections */
static GtkWidget *g_section[3];
static GtkWidget *g_end_button;     // ends the selected process
static GtkWidget *g_proc_note;      // the totals under the process list

static void update_proc_note(void) {
    char text[160], mem[32];
    fmt_bytes(mem, sizeof mem, g_totals.mem_bytes);
    snprintf(text, sizeof text, "%zu processes · CPU %.1f%% · %s", (size_t)g_totals.processes, g_totals.cpu, mem);
    gtk_label_set_text(GTK_LABEL(g_proc_note), text);
}

// The pid of the selected process, or 0.
static int selected_pid(void) {
    GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(g_tree_view));
    GtkTreeModel *model = NULL;
    GtkTreeIter it;
    if (!gtk_tree_selection_get_selected(sel, &model, &it)) return 0;
    int pid = 0;
    gtk_tree_model_get(model, &it, COL_PID, &pid, -1);
    return pid;
}

static void on_selection_changed(GtkTreeSelection *sel, gpointer data) {
    (void)sel; (void)data;
    int pid = selected_pid();
    gtk_widget_set_sensitive(g_end_button, pid > 0 && pid != (int)getpid());
}

// Ends the selected process (SIGTERM). Only the processes the app started are listed, and never the app itself.
static void on_end_process(GtkButton *b, gpointer data) {
    (void)b; (void)data;
    int pid = selected_pid();
    if (pid <= 0 || pid == (int)getpid()) return;
    kill(pid, SIGTERM);
    rebuild_tree();
}

static GtkWidget *build_processes_page(void) {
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
    gtk_tree_selection_set_mode(gtk_tree_view_get_selection(GTK_TREE_VIEW(g_tree_view)), GTK_SELECTION_SINGLE);
    g_signal_connect(gtk_tree_view_get_selection(GTK_TREE_VIEW(g_tree_view)), "changed", G_CALLBACK(on_selection_changed), NULL);

    /* not scrolled on its own: the settings page scrolls as a whole */
    gtk_widget_set_size_request(g_tree_view, -1, 380);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_box_append(GTK_BOX(box), g_tree_view);
    GtkWidget *foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    g_proc_note = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(g_proc_note), 0.0f);
    gtk_label_set_max_width_chars(GTK_LABEL(g_proc_note), 36);
    gtk_label_set_ellipsize(GTK_LABEL(g_proc_note), PANGO_ELLIPSIZE_END);
    gtk_label_set_single_line_mode(GTK_LABEL(g_proc_note), TRUE);
    gtk_widget_set_hexpand(g_proc_note, TRUE);
    gtk_widget_add_css_class(g_proc_note, "dim-label");
    g_end_button = gtk_button_new_with_label("End process");
    gtk_widget_set_sensitive(g_end_button, FALSE);
    g_signal_connect(g_end_button, "clicked", G_CALLBACK(on_end_process), NULL);
    gtk_box_append(GTK_BOX(foot), g_proc_note);
    gtk_box_append(GTK_BOX(foot), g_end_button);
    gtk_box_append(GTK_BOX(box), foot);
    return box;
}


static void on_settings_tab(GtkButton *b, gpointer data);

// One icon of the settings' strip.
static GtkWidget *settings_tab(int page, const char *icon, const char *tip) {
    GtkWidget *img = icon_image(icon, 16);
    GtkWidget *btn = gtk_button_new();
    gtk_button_set_child(GTK_BUTTON(btn), img);
    gtk_widget_add_css_class(btn, "stack-btn");
    gtk_widget_add_css_class(btn, "flat");
    gtk_widget_set_tooltip_text(btn, tip);
    g_object_set_data(G_OBJECT(btn), "page", GINT_TO_POINTER(page));
    g_signal_connect(btn, "clicked", G_CALLBACK(on_settings_tab), NULL);
    g_settings_tab[page] = btn;
    return btn;
}

static void open_keybindings_file(void);

static void on_open_keybindings_clicked(GtkButton *b, gpointer data) {
    (void)b; (void)data;
    open_keybindings_file();
}

// The button beside a section's title that opens its file (the keybindings.json of the shortcuts).
static GtkWidget *section_file_button(const char *tip) {
    GtkWidget *b = gtk_button_new();
    gtk_button_set_child(GTK_BUTTON(b), icon_image("file-text", 16));
    gtk_widget_add_css_class(b, "stack-btn");
    gtk_widget_add_css_class(b, "flat");
    gtk_widget_set_valign(b, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(b, tip);
    g_signal_connect(b, "clicked", G_CALLBACK(on_open_keybindings_clicked), NULL);
    return b;
}

// One section of the settings: its title (with an optional button at its right), then its content.
static GtkWidget *settings_section(int page, const char *title, GtkWidget *content, GtkWidget *action) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *head = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_margin_top(head, 6);
    GtkWidget *label = gtk_label_new(title);
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_widget_add_css_class(label, "title-4");
    gtk_widget_set_hexpand(label, TRUE);
    gtk_box_append(GTK_BOX(head), label);
    if (action) gtk_box_append(GTK_BOX(head), action);
    gtk_box_append(GTK_BOX(box), head);
    gtk_box_append(GTK_BOX(box), content);
    g_section[page] = box;
    return box;
}

// Where a section starts, in the coordinates of the sections column.
static double section_top(int page) {
    graphene_point_t zero = GRAPHENE_POINT_INIT(0, 0);
    graphene_point_t out = GRAPHENE_POINT_INIT(0, 0);
    if (!g_section[page] || !gtk_widget_compute_point(g_section[page], g_sections, &zero, &out)) return 0.0;
    return out.y;
}

// The section the top of the view is in: its icon is lit.
static void light_current_section(void) {
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(g_settings_scroll));
    double value = gtk_adjustment_get_value(adj);
    double bottom = value + gtk_adjustment_get_page_size(adj);
    int current = 0;
    for (int i = 0; i < 3; i++) {
        if (section_top(i) <= value + 24.0) current = i;
    }
    /* at the end of the panel the last section is the one in view, even when it cannot be scrolled to the top */
    if (bottom >= gtk_adjustment_get_upper(adj) - 2.0) current = 2;
    for (int i = 0; i < 3; i++) {
        if (i == current) gtk_widget_add_css_class(g_settings_tab[i], "on");
        else gtk_widget_remove_css_class(g_settings_tab[i], "on");
    }
}

static void on_scroll_changed(GtkAdjustment *adj, gpointer data) {
    (void)adj; (void)data;
    light_current_section();
}

// The processes list is read while its section is on screen.
static int settings_processes_shown(void) {
    if (!g_settings_pop || !gtk_widget_is_visible(g_settings_pop)) return 0;
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(g_settings_scroll));
    double value = gtk_adjustment_get_value(adj);
    double page = gtk_adjustment_get_page_size(adj);
    double top = section_top(2);
    double bottom = top + (g_section[2] ? gtk_widget_get_height(g_section[2]) : 0);
    return top < value + page && bottom > value;
}

// The strip of section icons: a click goes to that section, and the icon of the section in view is lit.
static GtkWidget *build_settings_strip(void) {
    GtkWidget *tabs = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_widget_add_css_class(tabs, "settings-tabs");
    gtk_box_append(GTK_BOX(tabs), settings_tab(PAGE_PLUGINS, "puzzle", "Plugins"));
    gtk_box_append(GTK_BOX(tabs), settings_tab(PAGE_SHORTCUTS, "keyboard", "Keyboard shortcuts"));
    gtk_box_append(GTK_BOX(tabs), settings_tab(PAGE_PROCESSES, "activity", "Processes"));
    return tabs;
}

// Every section in order in one panel, with one scrollbar for all of it. Its width follows its sections
// (see place_settings): no horizontal scrollbar, only the vertical one.
static GtkWidget *build_settings_scroll(void) {
    g_sections = gtk_box_new(GTK_ORIENTATION_VERTICAL, 18);
    gtk_widget_set_margin_end(g_sections, 8);
    gtk_box_append(GTK_BOX(g_sections), settings_section(PAGE_PLUGINS, "Plugins", manager_widget(), NULL));
    gtk_box_append(GTK_BOX(g_sections), settings_section(PAGE_SHORTCUTS, "Keyboard shortcuts", shortcuts_widget(),
                                                         section_file_button("Open keybindings.json")));
    gtk_box_append(GTK_BOX(g_sections), settings_section(PAGE_PROCESSES, "Processes", build_processes_page(), NULL));

    g_settings_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(g_settings_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    /* the panel's width is set by place_settings (the scroller's minimum content width), not by its sections' natural
     * width: a popover takes the natural width of its child, so a long text would otherwise widen the whole panel */
    gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(g_settings_scroll), FALSE);
    gtk_widget_set_vexpand(g_settings_scroll, TRUE);
    gtk_widget_set_hexpand(g_settings_scroll, TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(g_settings_scroll), g_sections);
    g_signal_connect(gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(g_settings_scroll)), "value-changed",
                     G_CALLBACK(on_scroll_changed), NULL);
    return g_settings_scroll;
}

static void build_settings(void) {
    g_expanded = g_hash_table_new(NULL, NULL);
    g_tree_store = gtk_tree_store_new(N_COLS,
        G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING, G_TYPE_STRING,
        G_TYPE_STRING, G_TYPE_STRING, G_TYPE_INT);
    g_settings_pop = gtk_popover_new();
    gtk_widget_add_css_class(g_settings_pop, "settings-card"); /* the same see-through as the menu bar */
    gtk_widget_set_parent(g_settings_pop, g_gear);
    gtk_popover_set_has_arrow(GTK_POPOVER(g_settings_pop), FALSE);

    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    g_settings_root = root;
    gtk_widget_set_margin_start(root, 10);
    gtk_widget_set_margin_end(root, 10);
    gtk_widget_set_margin_top(root, 10);
    gtk_widget_set_margin_bottom(root, 10);

    g_settings_strip = build_settings_strip();
    gtk_box_append(GTK_BOX(root), g_settings_strip);
    gtk_box_append(GTK_BOX(root), build_settings_scroll());
    gtk_popover_set_child(GTK_POPOVER(g_settings_pop), root);
}

// The dropdown hangs under the gear, its right edge on the gear's right edge. It is SETTINGS_WIDTH wide (or the window
// when it is narrower), and as tall as the window below the gear.
#define SETTINGS_WIDTH 640
static void place_settings(void) {
    graphene_point_t zero = GRAPHENE_POINT_INIT(0, 0);
    graphene_point_t gear_at = GRAPHENE_POINT_INIT(0, 0);
    (void)gtk_widget_compute_point(g_gear, g_window, &zero, &gear_at);
    int win_w = gtk_widget_get_width(g_window), win_h = gtk_widget_get_height(g_window);
    int gear_w = gtk_widget_get_width(g_gear);
    int gear_bottom = (int)gear_at.y + gtk_widget_get_height(g_gear);

    /* a fixed width: the sections cut their long texts, so their natural width never sets the panel's */
    int width = SETTINGS_WIDTH;
    if (width > win_w - 16) width = win_w - 16;
    /* the strip, the gaps and the margins are about 70 px: the sections get the rest */
    gtk_scrolled_window_set_min_content_width(GTK_SCROLLED_WINDOW(g_settings_scroll), width - 70);
    /* the popover's frame (its shadow and padding, about 40 px) must fit too: GTK hides a popover that runs off the screen */
    int height = win_h - gear_bottom - 52;
    if (height < 320) height = 320;
    gtk_widget_set_size_request(g_settings_root, width, height);
    /* the popover centres itself under the gear: move it by half the difference of the two widths */
    gtk_popover_set_offset(GTK_POPOVER(g_settings_pop), (gear_w - width) / 2, 0);
}

// Scrolls the panel to a section and lights its icon.
static void show_settings_page(int page) {
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(g_settings_scroll));
    gtk_adjustment_set_value(adj, section_top(page));
    light_current_section();
}

static void on_settings_tab(GtkButton *b, gpointer data) {
    (void)data;
    show_settings_page(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "page")));
}

// Refreshes what a section shows (the plugins, the shortcuts, the processes).
static void refresh_sections(void) {
    manager_show(shell_run, on_plugins_changed, NULL);
    shortcuts_reload();
    refresh();
    rebuild_tree();
    update_proc_note();
}

static gboolean scroll_when_mapped(gpointer data) {
    show_settings_page(GPOINTER_TO_INT(data));
    return G_SOURCE_REMOVE;
}

static void open_settings(int page);
static void open_settings_only(int page);

// Shows every section with the strip, or only the one section (no strip) when it is opened by a key.
static void apply_settings_layout(void) {
    for (int i = 0; i < 3; i++) gtk_widget_set_visible(g_section[i], g_settings_solo < 0 || g_settings_solo == i);
    gtk_widget_set_visible(g_settings_strip, g_settings_solo < 0);
}

// Opens the dropdown with its sections refreshed; the page asked for is scrolled to.
static void show_settings(int page, int solo) {
    refresh_sections();
    g_settings_solo = solo ? page : -1;
    apply_settings_layout();
    place_settings();
    gtk_popover_popup(GTK_POPOVER(g_settings_pop));
    g_idle_add(scroll_when_mapped, GINT_TO_POINTER(page));
}

static void open_settings(int page) { show_settings(page, 0); }
// A section opened by a key: only that section is in the dropdown.
static void open_settings_only(int page) { show_settings(page, 1); }

static void on_gear_clicked(GtkButton *b, gpointer data) {
    (void)b; (void)data;
    if (gtk_widget_is_visible(g_settings_pop)) {
        gtk_popover_popdown(GTK_POPOVER(g_settings_pop));
        return;
    }
    open_settings(PAGE_PLUGINS);
}

// ---- meter ----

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
static GtkWidget *meter_part(const char *icon, GtkWidget **area, double *value) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    GtkWidget *img = icon_image(icon, 14);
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
    fill_popover(); /* before it shows: the popover is not visible yet, so update_popover would skip it */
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
    gtk_box_append(GTK_BOX(box), meter_part("cpu", &g_cpu_bar, &g_cpu_pct));
    gtk_box_append(GTK_BOX(box), meter_part("memory", &g_mem_bar, &g_mem_pct));
    g_meter_text = gtk_label_new("…");
    gtk_widget_add_css_class(g_meter_text, "res-text");
    gtk_box_append(GTK_BOX(box), g_meter_text);

    g_popover = gtk_popover_new();
    gtk_popover_set_child(GTK_POPOVER(g_popover), popover_build());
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
        ".settings-tabs .stack-btn { min-height: 40px; min-width: 40px; padding: 0; }"
        ".stack-btn.on { background-color: alpha(@theme_fg_color, 0.12); color: @theme_fg_color; }"
        ".res-text { font-size: 12px; font-variant-numeric: tabular-nums; }"
        /* a shortcut's key, drawn as a key cap (as VS Code draws them) */
        ".keycap { font-family: monospace; padding: 1px 6px; border-radius: 4px; border: 1px solid alpha(@theme_fg_color, 0.25); background-color: alpha(@theme_fg_color, 0.06); }"
        ".float-btn { min-width: 16px; min-height: 16px; padding: 0; border: none; border-radius: 0; box-shadow: none; background: none; opacity: 0.75; outline: none; }"
        ".float-btn:hover, .float-btn:checked { opacity: 1; background: none; }"
        ".float-btn:focus, .float-btn:focus-visible, .float-btn:active { outline: none; box-shadow: none; background: none; }"
        ".menu-card { padding: 0 8px; color: @theme_fg_color; border-radius: 10px; box-shadow: 0 2px 10px alpha(#000, 0.25); }"
        /* the menu bar is slim: its buttons are the logo's size (16 px icons), its slider a thin line */
        ".menu-card .stack-btn { min-height: 16px; min-width: 20px; padding: 0 2px; }"
        ".menu-card scale trough { min-height: 4px; }"
        ".menu-card scale slider { min-width: 10px; min-height: 10px; margin: -3px 0; }"
        ".menu-card scale { min-height: 0; margin: 0; padding: 0; }"
        ".menu-card button { min-height: 16px; margin: 0; padding-top: 0; padding-bottom: 0; }"
        ".menu-card label { margin: 0; padding: 0; }"
        "";
    GtkCssProvider *provider = gtk_css_provider_new();
    gtk_css_provider_load_from_string(provider, css);
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(provider),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(provider);
}

// ---- timer and window ----

// The figures are read only while the menu card is open or the Processes page is: otherwise nobody sees them.
static gboolean on_tick(gpointer data) {
    (void)data;
    if (!g_menu_open && !settings_processes_shown()) return G_SOURCE_CONTINUE;
    /* one snapshot serves both the card and the Processes page */
    if (refresh() != 0) return G_SOURCE_CONTINUE;
    if (g_menu_open) {
        update_meter();
        update_popover();
    }
    if (settings_processes_shown()) {
        rebuild_tree();
        update_proc_note();
    }
    return G_SOURCE_CONTINUE;
}

// The menu bar slid out or back in. When it opens, its figures are read right away instead of waiting for the next tick.
static void update_clock(void);

static void on_menu_revealed(GObject *obj, GParamSpec *spec, gpointer data) {
    (void)spec; (void)data;
    g_menu_open = gtk_revealer_get_reveal_child(GTK_REVEALER(obj));
    if (g_menu_open) {
        refresh();
        update_meter();
        update_clock();
    }
}

static void open_settings(int page);
static void rebuild_tree(void);

// ---- keys, fullscreen and the panels: the shell is their host (docs/plugins.md) ----

#define MAX_PANELS 32
#define PANEL_KIND_NATIVE 1
#define PANEL_KIND_PAGE 2

typedef struct {
    char id[64];
    char title[64];
    int kind;
    GtkWidget *pane;   // the panel's area: a GtkOverlay holding the page view and the status line (we hold a ref)
    GtkWidget *status; // the status line in the pane: starting, an error, or a hint
    GtkWidget *web;    // page panels: the WebKitGTK view, made when the page first loads
    GtkWidget *tab;    // its icon in the title bar
    int starting;      // page panels: the sidecar is starting
    char error[512];   // page panels: why the page could not start ("" when it did)
    int pinned;        // shown together with the selected panel
    int closed;        // closed by the user: not shown until it is chosen again
    int framed;        // native panels: their frame is on the window now
    double fx, fy, fw, fh; // native panels: the frame last sent
    unsigned gen;      // page panels: counts the closes, so a start made before a close is recognized
} Panel;

static Panel g_panels[MAX_PANELS];
static int g_panel_count;
static int g_active = -1;      // the panel chosen last (shown even when not pinned)
static int g_solo;             // the chosen panel is unpinned and was chosen by a key: it is shown alone, the pins hide
static int g_focus;            // full window: the selected panel is the only one shown, and it fills the window
static int g_fullscreen;

static GtkWidget *g_overlay;   // the window's GtkOverlay: native panels are added here
static GtkWidget *g_content;   // the content area: the panes, side by side (GtkPaned between them)
static GtkWidget *g_empty;     // shown when no panel is shown
static GtkWidget *g_tabs;      // the panel buttons (icons), in the menu card, in a row
static GtkWidget *g_chain[MAX_PANELS]; // the GtkPaned widgets of the current layout
static int g_chain_count;

static void *shell_overlay(void) { return g_overlay; }
static void shell_eval(const char *script) { (void)script; }

// Hand-written weak stubs: native_plugins.zig refers to zero-native's window functions, which this executable does
// not link. The host functions above take their place.
void *zero_native_gtk_app_overlay(void) __attribute__((weak));
void *zero_native_gtk_app_overlay(void) { return NULL; }
void zero_native_gtk_app_eval(const char *script) __attribute__((weak));
void zero_native_gtk_app_eval(const char *script) { (void)script; }

// The index of the panel with this id, or -1 when there is none.
static int panel_index(const char *id) {
    for (int i = 0; i < g_panel_count; i++) {
        if (!strcmp(g_panels[i].id, id)) return i;
    }
    return -1;
}

static void hide_native_frame(const Panel *p);
static void refresh_status(int index);

// Calls fn for every panel, in order, with the panel, its index and the caller's pointer.
static void each_panel(void (*fn)(Panel *p, int index, void *user), void *user) {
    for (int i = 0; i < g_panel_count; i++) fn(&g_panels[i], i, user);
}

static void unparent_pane(Panel *p, int index, void *user) {
    (void)index; (void)user;
    if (p->pane && gtk_widget_get_parent(p->pane)) gtk_widget_unparent(p->pane);
}

static void release_pane(Panel *p, int index, void *user) {
    (void)index; (void)user;
    if (!p->pane) return;
    if (gtk_widget_get_parent(p->pane)) gtk_widget_unparent(p->pane);
    g_object_unref(p->pane);
}

static void hide_frame_of(Panel *p, int index, void *user) {
    (void)index; (void)user;
    if (p->framed) hide_native_frame(p);
}

static void status_of(Panel *p, int index, void *user) {
    (void)p; (void)user;
    refresh_status(index);
}

static void hide_native_frame(const Panel *p) {
    vibe_plugin_native_frame(p->id, 0, 0, 0, 0, 0);
}

static int panel_shown(int i) {
    const Panel *p = &g_panels[i];
    if (p->closed) return 0;
    if (g_focus) return i == g_active;
    if (i == g_active) return 1;
    return p->pinned && !g_solo;
}

static void set_status_text(Panel *p, const char *text) {
    gtk_label_set_text(GTK_LABEL(p->status), text);
    gtk_widget_set_visible(p->status, *text != 0);
}

// The status line shows while the panel has no page yet: starting, or the reason it did not start.
static void refresh_status(int index) {
    Panel *p = &g_panels[index];
    if (p->kind == PANEL_KIND_NATIVE || p->web) {
        gtk_widget_set_visible(p->status, FALSE);
        return;
    }
    if (p->error[0]) set_status_text(p, p->error);
    else if (p->starting) {
        char text[160];
        snprintf(text, sizeof text, "Starting %s…", p->title);
        set_status_text(p, text);
    } else {
        char text[160];
        snprintf(text, sizeof text, "%s is stopped. Click its icon to start it.", p->title);
        set_status_text(p, text);
    }
}

// Keeps the title bar icons in step with the selection and the pins.
static void tab_style_of(Panel *p, int index, void *user) {
    (void)user;
    GtkWidget *tab = p->tab;
    if (!tab) return;
    if (index == g_active) gtk_widget_add_css_class(tab, "on");
    else gtk_widget_remove_css_class(tab, "on");
    if (p->pinned) gtk_widget_add_css_class(tab, "pinned");
    else gtk_widget_remove_css_class(tab, "pinned");
}

static void refresh_tabs(void) {
    each_panel(tab_style_of, NULL);
}

// Runs every frame: places each shown native panel over its pane, and hides the ones no longer shown. A frame is
// sent only when a pane moved.
// Places one native panel over its pane, or hides it. A frame is sent only when its pane moved.
static void frame_panel(Panel *p, int index, void *user) {
    (void)user;
    if (p->kind != PANEL_KIND_NATIVE) return;
    if (!panel_shown(index) || !p->pane || !gtk_widget_get_mapped(p->pane)) {
        if (p->framed) {
            hide_native_frame(p);
            p->framed = 0;
        }
        return;
    }
    graphene_rect_t r;
    if (!gtk_widget_compute_bounds(p->pane, g_overlay, &r)) return;
    double x = graphene_rect_get_x(&r), y = graphene_rect_get_y(&r);
    double w = graphene_rect_get_width(&r), h = graphene_rect_get_height(&r);
    if (p->framed && x == p->fx && y == p->fy && w == p->fw && h == p->fh) return;
    vibe_plugin_native_frame(p->id, x, y, w, h, 1);
    p->framed = 1;
    p->fx = x;
    p->fy = y;
    p->fw = w;
    p->fh = h;
}

// The frame clock runs this only while a native panel is shown: its frame follows the pane (a window resize, a split).
// With no native panel shown the callback stops, so an idle app does not redraw at the frame rate.
static guint g_layout_tick; // the tick callback's id, 0 when it is not running

static int native_panel_shown(void) {
    for (int i = 0; i < g_panel_count; i++) {
        if (g_panels[i].kind == PANEL_KIND_NATIVE && panel_shown(i)) return 1;
    }
    return 0;
}

static gboolean on_layout_tick(GtkWidget *w, GdkFrameClock *clock, gpointer data) {
    (void)w; (void)clock; (void)data;
    each_panel(frame_panel, NULL);
    if (native_panel_shown()) return G_SOURCE_CONTINUE;
    g_layout_tick = 0;
    return G_SOURCE_REMOVE; /* this pass also hid the frames of panels no longer shown */
}

static void ensure_layout_tick(void) {
    if (!g_layout_tick) g_layout_tick = gtk_widget_add_tick_callback(g_content, on_layout_tick, NULL, NULL);
}

// The shown panes, side by side in the panel order: one pane, or a chain of GtkPaned (drag a handle to resize).
// Takes the GtkPaned widgets of the last layout apart, and every pane off its parent.
static void clear_layout(void) {
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(g_content))) gtk_box_remove(GTK_BOX(g_content), child);
    for (int i = 0; i < g_chain_count; i++) {
        gtk_paned_set_start_child(GTK_PANED(g_chain[i]), NULL);
        gtk_paned_set_end_child(GTK_PANED(g_chain[i]), NULL);
        g_object_unref(g_chain[i]);
    }
    g_chain_count = 0;
    each_panel(unparent_pane, NULL);
}

// A resizable split: the start pane and the end pane side by side, with a handle between them.
static GtkWidget *make_split(GtkWidget *start, GtkWidget *end) {
    GtkWidget *paned = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_paned_set_wide_handle(GTK_PANED(paned), TRUE);
    gtk_paned_set_start_child(GTK_PANED(paned), start);
    gtk_paned_set_end_child(GTK_PANED(paned), end);
    gtk_paned_set_resize_start_child(GTK_PANED(paned), TRUE);
    gtk_paned_set_resize_end_child(GTK_PANED(paned), TRUE);
    /* the panes may shrink: a narrow window then fits them all, instead of the chain asking for more room than it has */
    gtk_paned_set_shrink_start_child(GTK_PANED(paned), TRUE);
    gtk_paned_set_shrink_end_child(GTK_PANED(paned), TRUE);
    g_object_ref_sink(paned);
    return paned;
}

// The shown panes in panel order, joined by splits: the root of the chain, or NULL when none is shown.
// Joins one shown pane to the chain built so far (user points at the chain's root).
// The size of each split, by the id of the panel on its right. A relayout builds new splits, so without this a size the
// user set would be lost on every pin, close, move or plugin change. Only sizes that were laid out (> 0) are kept.
#define SPLIT_KEYS MAX_PANELS
static char g_split_id[SPLIT_KEYS][64];
static int g_split_pos[SPLIT_KEYS];
static int g_split_n;
static char g_chain_end_id[MAX_PANELS][64]; // the id of the panel each split in g_chain joins on its right

static void remember_splits(void) {
    for (int i = 0; i < g_chain_count; i++) {
        int pos = gtk_paned_get_position(GTK_PANED(g_chain[i]));
        if (pos <= 0) continue;
        int k = 0;
        while (k < g_split_n && strcmp(g_split_id[k], g_chain_end_id[i])) k++;
        if (k == g_split_n) {
            if (g_split_n == SPLIT_KEYS) continue;
            snprintf(g_split_id[k], sizeof g_split_id[k], "%s", g_chain_end_id[i]);
            g_split_n++;
        }
        g_split_pos[k] = pos;
    }
}

static void restore_split(GtkWidget *paned, const Panel *right) {
    for (int k = 0; k < g_split_n; k++) {
        if (!strcmp(g_split_id[k], right->id)) {
            gtk_paned_set_position(GTK_PANED(paned), g_split_pos[k]);
            return;
        }
    }
}

static void join_panel(Panel *p, int index, void *user) {
    GtkWidget **root = user;
    if (!panel_shown(index)) return;
    if (!*root) {
        *root = p->pane;
        return;
    }
    *root = make_split(*root, p->pane);
    restore_split(*root, p);
    snprintf(g_chain_end_id[g_chain_count], sizeof g_chain_end_id[0], "%s", p->id);
    g_chain[g_chain_count++] = *root;
}

static GtkWidget *build_layout(void) {
    GtkWidget *root = NULL;
    each_panel(join_panel, &root);
    return root;
}

static void relayout(void) {
    remember_splits();
    clear_layout();
    GtkWidget *root = build_layout();
    if (root) {
        gtk_box_append(GTK_BOX(g_content), root);
        gtk_widget_set_visible(g_empty, FALSE);
    } else {
        /* clear_layout took the hint out of the window with the other children: it goes back in */
        if (!gtk_widget_get_parent(g_empty)) gtk_box_append(GTK_BOX(g_content), g_empty);
        gtk_widget_set_visible(g_empty, TRUE);
    }
    gtk_widget_set_hexpand(root ? root : g_empty, TRUE);
    gtk_widget_set_vexpand(root ? root : g_empty, TRUE);
    each_panel(status_of, NULL);
    refresh_tabs();
    ensure_layout_tick(); /* places the native panels shown now, and hides those no longer shown */
}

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
    unsigned gen;  /* JOB_PAGE: the panel's close count when the start was made */
} Job;

enum { JOB_PAGE, JOB_CMD };
#define CMD_OUT (1024 * 1024)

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
    /* found by id: the panels may have been moved or reloaded meanwhile */
    int index = panel_index(job->id);
    if (index < 0) {
        g_free(job);
        return G_SOURCE_REMOVE;
    }
    Panel *p = &g_panels[index];
    if (job->gen != p->gen) {
        /* the panel was closed after this start: its sidecar was stopped after it started, so the URL is dead.
         * The panel's starting flag belongs to a later start, so it is left alone. */
        g_free(job);
        return G_SOURCE_REMOVE;
    }
    p->starting = 0;
    if (job->ok) {
        p->error[0] = 0;
        if (!p->web) {
            p->web = GTK_WIDGET(webkit_web_view_new());
            gtk_widget_set_hexpand(p->web, TRUE);
            gtk_widget_set_vexpand(p->web, TRUE);
            gtk_overlay_add_overlay(GTK_OVERLAY(p->pane), p->web);
        }
        webkit_web_view_load_uri(WEBKIT_WEB_VIEW(p->web), job->text);
    } else {
        snprintf(p->error, sizeof p->error, "%s", job->text);
    }
    refresh_status(index);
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
    job->gen = p->gen;
    job->dark = vibe_app_prefers_dark();
    g_async_queue_push(g_page_queue, job);
}

// Chooses a panel: it is shown (and started, when it is a page that is not up). solo: the panel is shown alone, the
// pinned ones hide. A pinned panel is never alone: choosing it brings the pinned panels back together.
static void choose_panel(int index, int solo) {
    if (index < 0 || index >= g_panel_count) {
        g_active = -1;
        g_solo = 0;
        relayout();
        return;
    }
    Panel *p = &g_panels[index];
    solo = solo && !p->pinned;
    int unchanged = index == g_active && !p->closed && solo == g_solo; /* clicking the panel that is shown: the layout stays */
    p->closed = 0;
    g_active = index;
    g_solo = solo;
    if (p->kind == PANEL_KIND_PAGE && !p->web && !p->starting) start_page(index);
    if (unchanged) {
        refresh_status(index);
        return;
    }
    relayout();
}

static void show_panel(int index) { choose_panel(index, 0); }

/* Settings are saved at once, on this thread: the write is a small JSON file, and a save that ran on the worker
   could be lost when the app quits right after (a pin made just before a quit). */
static char g_save_answer[256]; /* the answer of a settings save: not read */
// Keeps the pinned panels in the app settings (pinnedPanels), so the next start shows them together again.
static void save_pinned(void) {
    char payload[4096];
    size_t len = (size_t)snprintf(payload, sizeof payload, "{\"patch\":{\"pinnedPanels\":[");
    int first = 1;
    for (int i = 0; i < g_panel_count && len < sizeof payload - 128; i++) {
        if (!g_panels[i].pinned) continue;
        len += (size_t)snprintf(payload + len, sizeof payload - len, "%s\"%s\"", first ? "" : ",", g_panels[i].id);
        first = 0;
    }
    snprintf(payload + len, sizeof payload - len, "]}}");
    vibe_cmd("app_set_settings", payload, g_save_answer, sizeof g_save_answer - 1);
}

// Shows or hides a panel beside the selected one.
static void toggle_pin(int index) {
    if (index < 0 || index >= g_panel_count) return;
    Panel *p = &g_panels[index];
    p->pinned = !p->pinned;
    if (p->pinned) {
        p->closed = 0;
        /* a pinned page shows its content: a stopped one is started, as a click on its icon would */
        if (p->kind == PANEL_KIND_PAGE && !p->web && !p->starting) start_page(index);
        /* the selected panel pinned: it is no longer alone, the pins show together with it */
        if (index == g_active) g_solo = 0;
    }
    save_pinned();
    relayout();
}

static void cycle_panel(int step);

static gboolean on_tabs_scroll(GtkEventControllerScroll *c, double dx, double dy, gpointer data) {
    (void)c; (void)data;
    double d = dy + dx;
    if (d == 0.0) return FALSE;
    cycle_panel(d > 0 ? 1 : -1);
    return TRUE;
}

// The icon of the last click and when it came: two clicks on one icon, close enough in time, are a double click.
static int g_tab_click_index = -1;
static gint64 g_tab_click_time;

// A click on a panel's icon shows it. A double click (two clicks on the same icon within the system's double click
// time) pins or unpins it; the first click of it still shows the panel, as a single click does.
static void on_tab_clicked(GtkButton *button, gpointer data) {
    (void)data;
    int index = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "index"));
    show_panel(index);
    gint double_click_ms = 400;
    g_object_get(gtk_settings_get_default(), "gtk-double-click-time", &double_click_ms, NULL);
    gint64 now = g_get_monotonic_time();
    if (index == g_tab_click_index && now - g_tab_click_time < (gint64)double_click_ms * 1000) {
        g_tab_click_index = -1; /* a third click starts a new count */
        toggle_pin(index);
    } else {
        g_tab_click_index = index;
    }
    g_tab_click_time = now;
}

// Closes a panel's process. A page plugin (a sidecar) is stopped and its page removed; the next choice starts it
// again. A native panel is hidden: its library draws in this process, and it has no way to stop yet.
static void on_stopped(int ok, const char *json, size_t n, void *user) {
    (void)n; (void)user;
    if (!ok) fprintf(stderr, "plugin stop failed: %s\n", json);
}

static void close_panel(int index) {
    if (index < 0 || index >= g_panel_count) return;
    Panel *p = &g_panels[index];
    p->closed = 1;
    p->pinned = 0;
    save_pinned();
    if (g_active == index) {
        g_active = -1;
        g_solo = 0;
    }
    if (p->kind == PANEL_KIND_PAGE) {
        p->gen++;
        if (p->web) {
            gtk_overlay_remove_overlay(GTK_OVERLAY(p->pane), p->web);
            p->web = NULL;
        }
        p->starting = 0;
        p->error[0] = 0;
        char payload[128];
        snprintf(payload, sizeof payload, "{\"id\":\"%s\"}", p->id);
        shell_run("plugin_stop", payload, on_stopped, NULL);
    }
    relayout();
}

static void on_close_clicked(GtkButton *item, gpointer data) {
    (void)data;
    GtkWidget *tab = g_object_get_data(G_OBJECT(item), "tab");
    GtkWidget *menu = gtk_widget_get_ancestor(GTK_WIDGET(item), GTK_TYPE_POPOVER);
    if (menu) gtk_popover_popdown(GTK_POPOVER(menu));
    close_panel(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(tab), "index")));
}

static void on_pin_clicked(GtkButton *item, gpointer data) {
    (void)data;
    GtkWidget *tab = g_object_get_data(G_OBJECT(item), "tab");
    GtkWidget *menu = gtk_widget_get_ancestor(GTK_WIDGET(item), GTK_TYPE_POPOVER);
    if (menu) gtk_popover_popdown(GTK_POPOVER(menu));
    toggle_pin(GPOINTER_TO_INT(g_object_get_data(G_OBJECT(tab), "index")));
}

// Right-click on a panel's icon: a menu with Show together (pin) and Close.
static void on_tab_right_click(GtkGestureClick *gesture, int n, double x, double y, gpointer data) {
    (void)gesture; (void)n; (void)x; (void)y;
    GtkWidget *tab = data;
    int index = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(tab), "index"));
    GtkWidget *menu = g_object_get_data(G_OBJECT(tab), "menu");
    if (!menu) {
        menu = gtk_popover_new();
        gtk_widget_set_parent(menu, tab);
        GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
        GtkWidget *pin = gtk_button_new();
        gtk_widget_add_css_class(pin, "flat");
        g_object_set_data(G_OBJECT(pin), "tab", tab);
        g_signal_connect(pin, "clicked", G_CALLBACK(on_pin_clicked), NULL);
        GtkWidget *close = gtk_button_new_with_label("Close");
        gtk_widget_add_css_class(close, "flat");
        g_object_set_data(G_OBJECT(close), "tab", tab);
        g_signal_connect(close, "clicked", G_CALLBACK(on_close_clicked), NULL);
        gtk_box_append(GTK_BOX(box), pin);
        gtk_box_append(GTK_BOX(box), close);
        gtk_popover_set_child(GTK_POPOVER(menu), box);
        g_object_set_data(G_OBJECT(tab), "menu", menu);
        g_object_set_data(G_OBJECT(tab), "pin", pin);
    }
    GtkWidget *pin = g_object_get_data(G_OBJECT(tab), "pin");
    gtk_button_set_label(GTK_BUTTON(pin), (index >= 0 && g_panels[index].pinned) ? "Stop showing together" : "Show together");
    gtk_popover_popup(GTK_POPOVER(menu));
}

// One icon button per panel, in the title bar.
// A panel as the plugins list it, before it gets its widgets.
typedef struct {
    char id[64];
    char title[64];
    char icon[32];
    int kind;
} PanelInfo;

// The panels in the order the user left them (panelOrder in the app settings); the others follow in the plugins' order.
static int saved_panel_order(const PanelInfo *infos, int count, int *order) {
    char out[4096];
    long n = vibe_cmd("app_settings", "null", out, sizeof out - 1);
    if (n < 0) return 0;
    out[n] = 0;
    JVal *root = json_parse(out);
    size_t saved = 0;
    const JVal *list = json_arr(root, "panelOrder", &saved);
    int used[MAX_PANELS] = {0};
    int found = 0;
    for (size_t k = 0; list && k < saved; k++) {
        const JVal *item = json_at(list, k);
        const char *id = (item && item->type == J_STRING && item->string) ? item->string : "";
        for (int i = 0; i < count; i++) {
            if (!used[i] && !strcmp(infos[i].id, id)) {
                order[found++] = i;
                used[i] = 1;
                break;
            }
        }
    }
    for (int i = 0; i < count; i++) {
        if (!used[i]) order[found++] = i;
    }
    json_free(root);
    return found;
}

// A panel's pane: a blank area for its page, with the status line over it (starting, an error, or a hint).
static void build_panel_pane(Panel *p) {
    p->pane = gtk_overlay_new();
    g_object_ref_sink(p->pane);
    GtkWidget *blank = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_hexpand(blank, TRUE);
    gtk_widget_set_vexpand(blank, TRUE);
    gtk_overlay_set_child(GTK_OVERLAY(p->pane), blank);
    p->status = gtk_label_new("");
    gtk_widget_add_css_class(p->status, "dim-label");
    gtk_widget_set_halign(p->status, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(p->status, GTK_ALIGN_CENTER);
    gtk_overlay_add_overlay(GTK_OVERLAY(p->pane), p->status);
}

// A panel's icon in the menu card: a click shows it, and a right click opens its menu (pin, close).
static GtkWidget *make_panel_tab(int index, const char *title, const char *icon) {
    GtkWidget *img = icon_image(icon, 16);
    GtkWidget *btn = gtk_button_new();
    gtk_button_set_child(GTK_BUTTON(btn), img);
    gtk_widget_add_css_class(btn, "stack-btn");
    gtk_widget_add_css_class(btn, "flat");
    char tip[160];
    snprintf(tip, sizeof tip, "%s: click to show it, right-click for more", title);
    gtk_widget_set_tooltip_text(btn, tip);
    g_object_set_data(G_OBJECT(btn), "index", GINT_TO_POINTER(index));
    g_signal_connect(btn, "clicked", G_CALLBACK(on_tab_clicked), NULL);
    GtkGesture *right = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(right), GDK_BUTTON_SECONDARY);
    g_signal_connect(right, "pressed", G_CALLBACK(on_tab_right_click), btn);
    gtk_widget_add_controller(btn, GTK_EVENT_CONTROLLER(right));
    return btn;
}

// The panels the user pinned last time (pinnedPanels in the app settings) are pinned again.
static void load_pinned(void) {
    char out[4096];
    long n = vibe_cmd("app_settings", "null", out, sizeof out - 1);
    if (n < 0) return;
    out[n] = 0;
    JVal *root = json_parse(out);
    size_t saved = 0;
    const JVal *list = json_arr(root, "pinnedPanels", &saved);
    for (size_t k = 0; list && k < saved; k++) {
        const JVal *item = json_at(list, k);
        if (!item || item->type != J_STRING || !item->string) continue;
        int i = panel_index(item->string);
        if (i >= 0) g_panels[i].pinned = 1;
    }
    json_free(root);
}

static void load_panels(void) {
    int count = vibe_plugin_panel_count();
    if (count > MAX_PANELS) count = MAX_PANELS;
    PanelInfo infos[MAX_PANELS];
    int have = 0;
    for (int i = 0; i < count; i++) {
        PanelInfo *info = &infos[have];
        info->kind = 0;
        info->icon[0] = 0;
        if (vibe_plugin_panel_info((size_t)i, info->id, sizeof info->id, info->title, sizeof info->title, info->icon, sizeof info->icon, &info->kind) != 0) continue;
        have++;
    }
    int order[MAX_PANELS];
    saved_panel_order(infos, have, order);
    int shown = 0;
    for (int k = 0; k < have; k++) {
        const PanelInfo *info = &infos[order[k]];
        Panel *p = &g_panels[shown];
        snprintf(p->id, sizeof p->id, "%s", info->id);
        snprintf(p->title, sizeof p->title, "%s", info->title);
        const char *icon = info->icon;
        int kind = info->kind;
        p->kind = kind;
        if (p->kind == PANEL_KIND_NATIVE && vibe_plugin_native_open(p->id) != 0) {
            fprintf(stderr, "plugin %s: its panel could not be opened\n", p->id);
        }
        build_panel_pane(p);
        GtkWidget *btn = make_panel_tab(shown, p->title, icon);
        gtk_box_append(GTK_BOX(g_tabs), btn);
        p->tab = btn;
        shown++;
    }
    g_panel_count = shown;
    load_pinned();
}

// Drops every panel (its pane, its page, its title bar icon) and builds the list again. What the user arranged stays:
// each panel's pins and closes, the shown panel, and the sizes of the splits, matched by panel id.
typedef struct { char id[64]; int pinned, closed; unsigned gen; } KeptPanel;

static void reload_panels(void) {
    KeptPanel kept[MAX_PANELS];
    int kept_n = g_panel_count;
    int solo = g_solo;
    char active_id[64] = "";
    for (int i = 0; i < kept_n; i++) {
        snprintf(kept[i].id, sizeof kept[i].id, "%s", g_panels[i].id);
        kept[i].pinned = g_panels[i].pinned;
        kept[i].closed = g_panels[i].closed;
        kept[i].gen = g_panels[i].gen;
    }
    if (g_active >= 0) snprintf(active_id, sizeof active_id, "%s", g_panels[g_active].id);
    remember_splits();

    each_panel(hide_frame_of, NULL);
    for (int i = 0; i < g_chain_count; i++) {
        gtk_paned_set_start_child(GTK_PANED(g_chain[i]), NULL);
        gtk_paned_set_end_child(GTK_PANED(g_chain[i]), NULL);
        g_object_unref(g_chain[i]);
    }
    g_chain_count = 0;
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(g_content))) gtk_box_remove(GTK_BOX(g_content), child);
    while ((child = gtk_widget_get_first_child(g_tabs))) gtk_box_remove(GTK_BOX(g_tabs), child);
    each_panel(release_pane, NULL);
    memset(g_panels, 0, sizeof g_panels);
    g_panel_count = 0;
    g_active = -1;
    load_panels();
    for (int i = 0; i < g_panel_count; i++) {
        for (int k = 0; k < kept_n; k++) {
            if (strcmp(kept[k].id, g_panels[i].id)) continue;
            g_panels[i].pinned = kept[k].pinned;
            g_panels[i].closed = kept[k].closed;
            /* a start made before the reload belongs to the old panel: its job no longer matches */
            g_panels[i].gen = kept[k].gen + 1;
            break;
        }
    }
    int active = -1;
    for (int i = 0; active_id[0] && i < g_panel_count; i++) {
        if (!strcmp(g_panels[i].id, active_id)) active = i;
    }
    choose_panel(active >= 0 ? active : (g_panel_count > 0 ? 0 : -1), solo);
}

static void on_plugins_changed(void *user) {
    (void)user;
    reload_panels();
}


// ---- keys ----

static char *read_user_keys(void) {
    char out[CMD_OUT];
    long n = vibe_cmd("keybindings_read", "null", out, sizeof out - 1);
    if (n < 0) return NULL;
    out[n] = 0;
    JVal *root = json_parse(out);
    char *text = NULL;
    if (root && root->type == J_STRING) text = g_strdup(root->string);
    json_free(root);
    return text;
}

// Reads keybindings.json (the defaults stay when it is missing or broken).
static void load_keys(void) {
    char *text = read_user_keys();
    keys_load(text);
    g_free(text);
    if (keys_problem()[0]) fprintf(stderr, "keybindings.json: %s\n", keys_problem());
}

// Reload Window: a new copy of the app starts a second after this one has quit, so the windows and the plugins close
// first. It is started from here (not by the command layer) so that it keeps this process's display and session.
static void relaunch_app(void) {
    char *exe = g_file_read_link("/proc/self/exe", NULL);
    /* a binary rebuilt while running is linked as "<path> (deleted)": the new file is at <path> */
    static const char deleted[] = " (deleted)";
    if (exe) {
        size_t len = strlen(exe), tail = sizeof deleted - 1;
        if (len > tail && !strcmp(exe + len - tail, deleted)) exe[len - tail] = 0;
    }
    /* this copy stays open when there is no file to start: quitting without a new copy would lose the app */
    if (!exe || access(exe, X_OK) != 0) {
        fprintf(stderr, "reload window: cannot start %s\n", exe ? exe : "the app");
        g_free(exe);
        return;
    }
    char *argv[] = {"/bin/sh", "-c", "sleep 1; exec \"$0\"", exe, NULL};
    GError *err = NULL;
    gboolean started = g_spawn_async(NULL, argv, NULL, G_SPAWN_DEFAULT, NULL, NULL, NULL, &err);
    if (!started) {
        fprintf(stderr, "reload window: %s\n", err->message);
        g_clear_error(&err);
    }
    g_free(exe);
    if (started) g_application_quit(g_application_get_default());
}

static void set_fullscreen(int on) {
    if (on) gtk_window_fullscreen(GTK_WINDOW(g_window));
    else gtk_window_unfullscreen(GTK_WINDOW(g_window));
}

static void on_fullscreen_changed(GObject *obj, GParamSpec *spec, gpointer data) {
    (void)spec; (void)data;
    g_fullscreen = gtk_window_is_fullscreen(GTK_WINDOW(obj));
}

// Ctrl+K Ctrl+L / Ctrl+K Ctrl+R: moves the selected panel one place left or right in the title bar.
// Keeps the order of the panels in the app settings (panelOrder), so the next start shows them in it.
static void save_panel_order(void) {
    char payload[2048];
    size_t len = (size_t)snprintf(payload, sizeof payload, "{\"patch\":{\"panelOrder\":[");
    for (int i = 0; i < g_panel_count && len < sizeof payload - 64; i++) {
        len += (size_t)snprintf(payload + len, sizeof payload - len, "%s\"%s\"", i ? "," : "", g_panels[i].id);
    }
    snprintf(payload + len, sizeof payload - len, "]}}");
    vibe_cmd("app_set_settings", payload, g_save_answer, sizeof g_save_answer - 1);
}

static void move_panel(int step) {
    int i = g_active;
    int j = i + step;
    if (i < 0 || j < 0 || j >= g_panel_count) return;
    Panel tmp = g_panels[i];
    g_panels[i] = g_panels[j];
    g_panels[j] = tmp;
    g_active = j;
    for (int k = 0; k < g_panel_count; k++) {
        if (g_panels[k].tab) g_object_set_data(G_OBJECT(g_panels[k].tab), "index", GINT_TO_POINTER(k));
    }
    /* the title bar icon follows its panel: after the one before it, or first */
    GtkWidget *before = (j > 0) ? g_panels[j - 1].tab : NULL;
    gtk_box_reorder_child_after(GTK_BOX(g_tabs), g_panels[j].tab, before);
    save_panel_order();
    relayout();
}


// Alt+Shift+←/→: the previous or the next panel, in the title bar's order. An unpinned panel is shown alone; a pinned
// one brings the pinned panels back together.
static void cycle_panel(int step) {
    if (g_panel_count == 0) return;
    int i = g_active < 0 ? 0 : g_active;
    choose_panel((i + step + g_panel_count) % g_panel_count, 1);
}

// Opens keybindings.json in the desktop's editor, creating it (empty rules) when it is missing.
static void open_keybindings_file(void) {
    char out[4096];
    long n = vibe_cmd("keybindings_path", "null", out, sizeof out - 1);
    if (n < 0) return;
    out[n] = 0;
    JVal *root = json_parse(out);
    const char *path = root && root->type == J_STRING ? root->string : NULL;
    if (path) {
        if (!g_file_test(path, G_FILE_TEST_EXISTS)) {
            char payload[4096];
            snprintf(payload, sizeof payload, "{\"text\":\"[\\n]\\n\"}");
            char answer[256];
            vibe_cmd("keybindings_write", payload, answer, sizeof answer - 1);
        }
        char *uri = g_filename_to_uri(path, NULL, NULL);
        if (uri) {
            gtk_show_uri(GTK_WINDOW(g_window), uri, GDK_CURRENT_TIME);
            g_free(uri);
        }
    }
    json_free(root);
}

static GtkWidget *g_theme_btn; // the light / dark button in the title bar, left of the gear

// The button shows the theme the app has now (a moon in the dark one, a sun in the light one); a click switches it.
static void update_theme_button(void) {
    if (!g_theme_btn) return;
    int dark = vibe_app_prefers_dark();
    icon_set(gtk_button_get_child(GTK_BUTTON(g_theme_btn)), dark ? "moon" : "sun", 14);
    gtk_widget_set_tooltip_text(g_theme_btn, dark ? "Dark theme: switch to light" : "Light theme: switch to dark");
}

// The GTK theme of the shell: the desktop's theme in its light variant, and its "-dark" variant for the dark one
// (Yaru and Yaru-dark). A theme with no installed "-dark" variant keeps its name and only gets the dark preference.
static char g_base_theme[128] = "";

static int theme_installed(const char *name) {
    char path[512];
    snprintf(path, sizeof path, "%s/.themes/%s", g_get_home_dir(), name);
    if (g_file_test(path, G_FILE_TEST_IS_DIR)) return 1;
    snprintf(path, sizeof path, "%s/themes/%s", g_get_user_data_dir(), name);
    if (g_file_test(path, G_FILE_TEST_IS_DIR)) return 1;
    const char *const *dirs = g_get_system_data_dirs();
    for (int i = 0; dirs[i]; i++) {
        snprintf(path, sizeof path, "%s/themes/%s", dirs[i], name);
        if (g_file_test(path, G_FILE_TEST_IS_DIR)) return 1;
    }
    return 0;
}

// The desktop's theme name, without its "-dark" suffix. Read once, before the shell changes it.
static void read_base_theme(void) {
    char *name = NULL;
    g_object_get(gtk_settings_get_default(), "gtk-theme-name", &name, NULL);
    snprintf(g_base_theme, sizeof g_base_theme, "%s", name ? name : "");
    g_free(name);
    size_t n = strlen(g_base_theme);
    if (n > 5 && !strcmp(g_base_theme + n - 5, "-dark")) g_base_theme[n - 5] = '\0';
}

static void set_theme_variant(int dark) {
    char dark_name[160];
    snprintf(dark_name, sizeof dark_name, "%s-dark", g_base_theme);
    const char *name = g_base_theme;
    if (dark && theme_installed(dark_name)) name = dark_name;
    g_object_set(gtk_settings_get_default(), "gtk-theme-name", name,
                 "gtk-application-prefer-dark-theme", dark ? TRUE : FALSE, NULL);
}

// Sets the theme of the whole app: the shell's own widgets, the native panels (told by the settings command), and the
// page panels, which are loaded again so their page follows it (their address carries the theme).
static void apply_theme(int dark);
static void open_settings(int page);
static void show_panel(int index);
// Starts a page panel whose page is up but whose sidecar is not running any more.
static void start_if_stopped(Panel *p, int index, void *user) {
    (void)user;
    if (p->kind == PANEL_KIND_PAGE && p->web && !p->starting) start_page(index);
}

static void apply_theme(int dark) {
    set_theme_variant(dark);
    char payload[64];
    snprintf(payload, sizeof payload, "{\"patch\":{\"theme\":\"%s\"}}", dark ? "dark" : "light");
    vibe_cmd("app_set_settings", payload, g_save_answer, sizeof g_save_answer - 1);
    icons_refresh(g_window); /* the icons take the new theme's color: the theme is saved now */
    each_panel(start_if_stopped, NULL);
    update_theme_button();
}

static void toggle_theme(void) { apply_theme(!vibe_app_prefers_dark()); }

static void on_theme_clicked(GtkButton *b, gpointer d) { (void)b; (void)d; toggle_theme(); }

// The child of an agent pane ends here: its exit status goes to the log, and the pane stays as herdr left it.
static void on_agent_pane_exit(GPid pid, gint status, gpointer data) {
    (void)data;
    if (!g_spawn_check_wait_status(status, NULL)) fprintf(stderr, "agent pane: herdr failed (pid %d)\n", (int)pid);
    g_spawn_close_pid(pid);
}

// "agentPane:<kind> [args...]" (a key rule's command): splits the focused herdr pane to the right, and
// "agentPaneDown:<kind> [args...]" splits it down. The agent <kind> starts in the new pane, with the args after it
// (e.g. "agentPane:claude --permission-mode acceptEdits"). herdr does the work; this runs in the background so the
// window never waits on it (herdr waits for the agent to be ready).
static void open_agent_pane(const char *spec, const char *direction) {
    char **words = g_strsplit(spec, " ", -1);
    if (!words || !words[0] || !words[0][0]) { g_strfreev(words); return; }
    for (const char *p = words[0]; *p; p++) {
        if (!isalnum((unsigned char)*p) && *p != '-') { fprintf(stderr, "agent pane: '%s' is not an agent kind\n", words[0]); g_strfreev(words); return; }
    }
    GPtrArray *argv = g_ptr_array_new();
    // The script takes the direction as $1, the kind as $2, and the agent's args as the rest. HERDR_PANE_ID is dropped
    // so herdr splits the focused pane, not the pane this app was started from.
    g_ptr_array_add(argv, (gpointer)"/bin/sh");
    g_ptr_array_add(argv, (gpointer)"-c");
    g_ptr_array_add(argv, (gpointer)
        "dir=$1; kind=$2; shift 2\n"
        "out=$(env -u HERDR_PANE_ID herdr pane split --direction \"$dir\" --focus) || exit 1\n"
        "id=$(printf '%s' \"$out\" | sed -n 's/.*\"pane_id\":\"\\([^\"]*\\)\".*/\\1/p' | head -n 1)\n"
        "[ -n \"$id\" ] || exit 1\n"
        "name=\"$kind-$$\"\n"
        "if [ $# -gt 0 ]; then exec herdr agent start \"$name\" --kind \"$kind\" --pane \"$id\" -- \"$@\"; fi\n"
        "exec herdr agent start \"$name\" --kind \"$kind\" --pane \"$id\"\n");
    g_ptr_array_add(argv, (gpointer)"sh");   // $0 of the script
    g_ptr_array_add(argv, (gpointer)direction); // $1: right or down
    g_ptr_array_add(argv, words[0]);         // $2: the kind
    for (char **w = words + 1; *w; w++) if ((*w)[0]) g_ptr_array_add(argv, *w);
    g_ptr_array_add(argv, NULL);
    GPid pid = 0;
    GError *err = NULL;
    if (!g_spawn_async(NULL, (gchar **)argv->pdata, NULL, G_SPAWN_SEARCH_PATH | G_SPAWN_DO_NOT_REAP_CHILD, NULL, NULL, &pid, &err)) {
        fprintf(stderr, "agent pane: could not start herdr: %s\n", err->message);
        g_error_free(err);
    } else {
        g_child_watch_add(pid, on_agent_pane_exit, NULL);
    }
    g_ptr_array_free(argv, TRUE);
    g_strfreev(words);
}

// A link to open in the app's browser panel (the panel's new tab, shown). Only http and https links are taken. There is
// no fallback to the desktop's browser: this app is that browser now, so handing it the link again would loop.
static void open_link(const char *url) {
    if (strncmp(url, "http://", 7) && strncmp(url, "https://", 8)) return;
    int browser = panel_index("browser");
    if (browser >= 0 && vibe_plugin_open_url("browser", url) == 0) {
        show_panel(browser);
        return;
    }
    fprintf(stderr, "link not opened (the browser panel is not up): %s\n", url);
}

// A link given on the command line (the desktop opens one when it is the default browser): opened once the panels are up.
static char g_startup_url[4096];

// ---- commands: the names key rules (keys.c) and the palette run ----

typedef void (*CommandFn)(void);

static void cmd_reload_keys(void) { load_keys(); }
static void cmd_reload_window(void) { relaunch_app(); }
static void cmd_palette(void) { palette_toggle(); }
static void cmd_theme(void) { toggle_theme(); }
static void cmd_fullscreen(void) { set_fullscreen(!g_fullscreen); }

// Alt+Shift+Enter: the selected panel is the only one shown, and it fills the window. The pins are left as they are,
// so a second press brings the layout back as it was. The floating bar stays where it is.
static void set_focus_mode(int on) {
    g_focus = on;
    relayout();
}
static void cmd_focus_panel(void) { set_focus_mode(!g_focus); }
static void cmd_panel_prev(void) { cycle_panel(-1); }
static void cmd_panel_next(void) { cycle_panel(1); }
static void cmd_move_left(void) { move_panel(-1); }
static void cmd_move_right(void) { move_panel(1); }
static void cmd_plugins(void) { open_settings_only(PAGE_PLUGINS); }
static void cmd_shortcuts(void) { open_settings_only(PAGE_SHORTCUTS); }
/* the Settings panel hangs under the gear, which is in the menu card: the card is opened first so the gear shows */
static void cmd_processes(void) {
    /* through the logo's toggle, so the logo shows the open card and a click on it closes the card */
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g_float_handle), TRUE);
    open_settings_only(PAGE_PROCESSES);
}
static void cmd_claude_right(void) { open_agent_pane("claude", "right"); }
/* The floating logo's button: opens and closes the menu bar (the sliding card), as a click on the logo does. */
static void cmd_toggle_menu(void) {
    gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(g_float_handle), !gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(g_float_handle)));
}
static void cmd_claude_down(void) { open_agent_pane("claude", "down"); }

/* Every command with a fixed name. A title makes it a palette row; a NULL title keeps it off the palette. */
static const struct { const char *name, *title; CommandFn run; } COMMANDS[] = {
    {"reloadApp", "Reload Keybindings", cmd_reload_keys},
    {"reloadWindow", "Reload Window", cmd_reload_window},
    {"commandPalette", NULL, cmd_palette},
    {"theme", "Toggle Light and Dark Theme", cmd_theme},
    {"fullscreen", "Toggle Full Screen", cmd_fullscreen},
    {"focusPanel", "Toggle Full Window Panel", cmd_focus_panel},
    {"miniAppNext", "Show Next Panel", cmd_panel_next},
    {"miniAppPrev", "Show Previous Panel", cmd_panel_prev},
    {"movePanelLeft", "Move Panel Left", cmd_move_left},
    {"movePanelRight", "Move Panel Right", cmd_move_right},
    {"toggleMenu", "Toggle the Menu Bar", cmd_toggle_menu},
    {"viewPlugins", "Open Plugins", cmd_plugins},
    {"keyboardShortcuts", "Open Keyboard Shortcuts", cmd_shortcuts},
    {"processTree", "Show Processes", cmd_processes},
    {"agentPane:claude", "Open Claude Pane on the Right", cmd_claude_right},
    {"agentPaneDown:claude", "Open Claude Pane Below", cmd_claude_down},
};

// Runs a command by name. A fixed name runs its entry of COMMANDS; agentPane:<spec> and agentPaneDown:<spec> open
// the agent named by <spec>, with its arguments. Any other name does nothing.
static void run_command(const char *name) {
    for (size_t i = 0; i < sizeof COMMANDS / sizeof COMMANDS[0]; i++) {
        if (!strcmp(COMMANDS[i].name, name)) {
            COMMANDS[i].run();
            return;
        }
    }
    if (!strncmp(name, "agentPane:", 10)) open_agent_pane(name + 10, "right");
    else if (!strncmp(name, "agentPaneDown:", 14)) open_agent_pane(name + 14, "down");
}

// Runs the key rules for a key press. The context the `when` clauses read: focus, full screen, and each panel's
// shown and pinned state.
static gboolean on_main_key(GtkEventControllerKey *c, guint key, guint code, GdkModifierType st, gpointer d) {
    (void)c; (void)code; (void)d;
    static KeyContextVar vars[3 + 2 * MAX_PANELS];
    static char names[2 * MAX_PANELS][96];
    GtkWidget *focus = gtk_window_get_focus(GTK_WINDOW(g_window));
    int text_focus = focus && (GTK_IS_EDITABLE(focus) || GTK_IS_TEXT_VIEW(focus));
    int terminal = g_active >= 0 && g_panels[g_active].kind == PANEL_KIND_NATIVE && !strcmp(g_panels[g_active].id, "ghostty");
    int n = 0;
    vars[n++] = (KeyContextVar){"terminalFocus", 1, terminal, NULL};
    vars[n++] = (KeyContextVar){"textInputFocus", 1, text_focus, NULL};
    vars[n++] = (KeyContextVar){"fullscreenOn", 1, g_fullscreen, NULL};
    for (int i = 0; i < g_panel_count && i < MAX_PANELS; i++) {
        snprintf(names[2 * i], sizeof names[0], "%sShown", g_panels[i].id);
        snprintf(names[2 * i + 1], sizeof names[0], "%sPinned", g_panels[i].id);
        vars[n++] = (KeyContextVar){names[2 * i], 1, panel_shown(i), NULL};
        vars[n++] = (KeyContextVar){names[2 * i + 1], 1, g_panels[i].pinned, NULL};
    }
    KeyContext ctx = {n, vars};
    const char *keyname = gdk_keyval_name(key);
    char command[64];
    KeyResult r = keys_press(st & GDK_CONTROL_MASK ? 1 : 0, st & GDK_SHIFT_MASK ? 1 : 0, st & GDK_ALT_MASK ? 1 : 0,
                             keyname ? keyname : "", &ctx, command, sizeof command);
    if (r == KEY_PENDING) return TRUE;
    if (r == KEY_NONE) return FALSE;
    /* the key goes on to the focused panel: passToTerminal, and noop (a key a user rule leaves to the panel) */
    if (!strcmp(command, "passToTerminal") || !strcmp(command, "noop")) return FALSE;
    run_command(command);
    return TRUE;
}

// ---- window ----

// Closing the main window closes the app. The other windows (Plugins, Processes) only hide, so without this the
// application would keep running with no window to show, and its timers would point at destroyed widgets.
static gboolean on_main_close(GtkWindow *win, gpointer data) {
    (void)win;
    g_application_quit(G_APPLICATION(data));
    return FALSE; /* let GTK destroy the window */
}

// The logo and the menu bar beside it move together. The drag is measured in the top layer, which does not move, so the
// logo stays under the pointer. A drag starts only when the press is on the logo.
static GtkWidget *g_float_top;       // the window's top layer: the group's parent, and where the drag is measured
static double g_float_right, g_float_y; // the group's right edge and top when its drag began

static int clamp_int(int value, int low, int high) {
    if (high < low) high = low;
    return value < low ? low : value > high ? high : value;
}

// The see-through of the menu bar and the Settings panel: the share of the theme's background that shows (1 = solid).
// The slider changes it at once and saves it (barOpacity in the app settings) a moment after it stops.
static GtkCssProvider *g_opacity_css;
static double g_bar_opacity = 0.85;
static guint g_opacity_save;

static double clamp_opacity(double value) {
    return value < 0.3 ? 0.3 : value > 1.0 ? 1.0 : value;
}

static void apply_bar_opacity(void) {
    char css[512];
    snprintf(css, sizeof css,
             ".menu-card { background-color: alpha(@theme_bg_color, %.2f); }"
             ".settings-card > contents { background-color: alpha(@theme_bg_color, %.2f); }",
             g_bar_opacity, g_bar_opacity);
    gtk_css_provider_load_from_string(g_opacity_css, css);
}

static gboolean save_bar_opacity(gpointer data) {
    (void)data;
    g_opacity_save = 0;
    char payload[96];
    snprintf(payload, sizeof payload, "{\"patch\":{\"barOpacity\":%.2f}}", g_bar_opacity);
    vibe_cmd("app_set_settings", payload, g_save_answer, sizeof g_save_answer - 1);
    return G_SOURCE_REMOVE;
}

static void on_bar_opacity_changed(GtkRange *range, gpointer data) {
    (void)data;
    g_bar_opacity = clamp_opacity(gtk_range_get_value(range) / 100.0);
    apply_bar_opacity();
    if (g_opacity_save) g_source_remove(g_opacity_save);
    g_opacity_save = g_timeout_add(300, save_bar_opacity, NULL);
}

static void on_float_toggled(GtkToggleButton *b, gpointer data) {
    (void)data;
    gtk_revealer_set_reveal_child(GTK_REVEALER(g_menu_reveal), gtk_toggle_button_get_active(b));
}

static void on_float_drag_begin(GtkGestureDrag *g, double x, double y, gpointer data) {
    (void)data;
    graphene_rect_t handle;
    graphene_point_t start = { (float)x, (float)y };
    if (!gtk_widget_compute_bounds(g_float_handle, g_float_top, &handle) || !graphene_rect_contains_point(&handle, &start)) {
        gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_DENIED);
        return;
    }
    // the group keeps its right edge (the logo's side): the menu bar opens to the left and the logo does not move
    graphene_rect_t group;
    if (!gtk_widget_compute_bounds(g_float_group, g_float_top, &group)) return;
    g_float_right = group.origin.x + group.size.width;
    g_float_y = group.origin.y;
    gtk_widget_set_halign(g_float_group, GTK_ALIGN_END);
    gtk_widget_set_valign(g_float_group, GTK_ALIGN_START);
    gtk_widget_set_margin_end(g_float_group, gtk_widget_get_width(g_float_top) - (int)g_float_right);
    gtk_widget_set_margin_top(g_float_group, (int)g_float_y);
}

static void on_float_drag_update(GtkGestureDrag *g, double offset_x, double offset_y, gpointer data) {
    (void)g; (void)data;
    int top_w = gtk_widget_get_width(g_float_top);
    int top_h = gtk_widget_get_height(g_float_top);
    // the right edge stays inside the window, and the whole group (menu bar included) stays inside too
    int right = clamp_int((int)(g_float_right + offset_x), gtk_widget_get_width(g_float_group), top_w);
    int top = clamp_int((int)(g_float_y + offset_y), 0, top_h - gtk_widget_get_height(g_float_group));
    gtk_widget_set_margin_end(g_float_group, top_w - right);
    gtk_widget_set_margin_top(g_float_group, top);
}

// Starts what the shell runs beside its window: the tray, the command worker, the look and the saved keys.
static void start_services(void) {
    tray_start(); /* the tray icon, with "New VIBE CODE" in its menu */
    vibe_plugin_warm_up();
    vibe_ui_set_host(shell_overlay, shell_eval);
    vibe_ui_set_url_opener(open_link);
    g_page_queue = g_async_queue_new();
    g_thread_unref(g_thread_new("vibe-worker", worker, NULL));
    install_css();
    /* the see-through of the menu bar and the Settings panel: a provider the slider rewrites, and the saved value */
    g_opacity_css = gtk_css_provider_new();
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(g_opacity_css),
                                               GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    char saved[4096];
    long saved_n = vibe_cmd("app_settings", "null", saved, sizeof saved - 1);
    if (saved_n >= 0) {
        saved[saved_n] = 0;
        JVal *root = json_parse(saved);
        if (root) g_bar_opacity = clamp_opacity(json_num(root, "barOpacity", g_bar_opacity));
        json_free(root);
    }
    apply_bar_opacity();
    load_keys();
}

// The window: its title, its close and full screen handling, and a hidden title bar (the window has none).
static void build_window(GtkApplication *app) {
    g_window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(g_window), "VIBE CODE");
    gtk_window_set_icon_name(GTK_WINDOW(g_window), "vibe-code");
    gtk_window_set_default_size(GTK_WINDOW(g_window), 1100, 700);
    g_signal_connect(g_window, "close-request", G_CALLBACK(on_main_close), app);
    g_signal_connect(g_window, "notify::fullscreened", G_CALLBACK(on_fullscreen_changed), NULL);
    /* the window has no title bar: this hidden one keeps the window from drawing its own */
    GtkWidget *no_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_visible(no_bar, FALSE);
    gtk_window_set_titlebar(GTK_WINDOW(g_window), no_bar);
}

// The clock in the menu card: the date and the time, to the minute, in the local time zone.
static GtkWidget *g_clock;

static void update_clock(void) {
    GDateTime *now = g_date_time_new_now_local();
    char *text = g_date_time_format(now, "%a %d/%m  %H:%M");
    char *full = g_date_time_format(now, "%A, %d %B %Y, %H:%M:%S");
    gtk_label_set_text(GTK_LABEL(g_clock), text);
    gtk_widget_set_tooltip_text(g_clock, full);
    g_free(text);
    g_free(full);
    g_date_time_unref(now);
}

/* The clock is in the menu card: it is set to the minute when the card opens (on_menu_revealed) and then only while open. */
static gboolean on_clock_tick(gpointer data) {
    (void)data;
    if (g_menu_open) update_clock();
    return G_SOURCE_CONTINUE;
}

// The menu card the floating button opens: the meter, the see-through slider, the panel icons, theme and settings.
static GtkWidget *build_menu_card(void) {
    /* No title bar: the panel icons, the figures, and the theme and settings buttons sit in the menu card that the
       floating button at the top right opens. */
    g_tabs = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2); /* the panel icons: icons only, in a row */
    GtkEventController *tab_wheel = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL | GTK_EVENT_CONTROLLER_SCROLL_HORIZONTAL);
    g_signal_connect(tab_wheel, "scroll", G_CALLBACK(on_tabs_scroll), NULL);
    gtk_widget_add_controller(g_tabs, tab_wheel);
    g_gear = gtk_button_new();
    GtkWidget *gear_img = icon_image("settings", 16);
    gtk_button_set_child(GTK_BUTTON(g_gear), gear_img);
    gtk_widget_add_css_class(g_gear, "stack-btn");
    gtk_widget_add_css_class(g_gear, "flat");
    gtk_widget_set_tooltip_text(g_gear, "Settings: plugins, keyboard shortcuts, processes");
    g_signal_connect(g_gear, "clicked", G_CALLBACK(on_gear_clicked), NULL);
    g_theme_btn = gtk_button_new();
    gtk_button_set_child(GTK_BUTTON(g_theme_btn), gtk_image_new());
    gtk_image_set_pixel_size(GTK_IMAGE(gtk_button_get_child(GTK_BUTTON(g_theme_btn))), 16);
    gtk_widget_add_css_class(g_theme_btn, "stack-btn");
    gtk_widget_add_css_class(g_theme_btn, "flat");
    g_signal_connect(g_theme_btn, "clicked", G_CALLBACK(on_theme_clicked), NULL);
    /* the shell's widgets start in the theme the app's setting says, as its pages and native panels do */
    read_base_theme();
    set_theme_variant(vibe_app_prefers_dark());
    update_theme_button();
    build_settings();

    GtkWidget *footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_append(GTK_BOX(footer), g_theme_btn);
    gtk_box_append(GTK_BOX(footer), g_gear);
    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8); /* one row: status, panels, theme and settings */
    gtk_widget_add_css_class(card, "menu-card");
    /* the date and time at the far left, a group of their own */
    g_clock = gtk_label_new("");
    gtk_widget_add_css_class(g_clock, "res-text");
    update_clock();
    g_timeout_add_seconds(1, on_clock_tick, NULL);
    gtk_box_append(GTK_BOX(card), g_clock);
    gtk_box_append(GTK_BOX(card), gtk_separator_new(GTK_ORIENTATION_VERTICAL));
    gtk_box_append(GTK_BOX(card), build_meter()); /* the CPU and memory status */
    gtk_box_append(GTK_BOX(card), gtk_separator_new(GTK_ORIENTATION_VERTICAL));
    GtkWidget *slider = gtk_scale_new_with_range(GTK_ORIENTATION_HORIZONTAL, 30, 100, 5);
    gtk_scale_set_draw_value(GTK_SCALE(slider), FALSE);
    gtk_range_set_value(GTK_RANGE(slider), g_bar_opacity * 100.0);
    gtk_widget_set_size_request(slider, 140, -1);
    gtk_widget_set_tooltip_text(slider, "See-through of the menu bar and the Settings panel");
    g_signal_connect(slider, "value-changed", G_CALLBACK(on_bar_opacity_changed), NULL);
    gtk_box_append(GTK_BOX(card), slider);
    gtk_box_append(GTK_BOX(card), gtk_separator_new(GTK_ORIENTATION_VERTICAL));
    gtk_box_append(GTK_BOX(card), g_tabs);
    gtk_box_append(GTK_BOX(card), gtk_separator_new(GTK_ORIENTATION_VERTICAL));
    gtk_box_append(GTK_BOX(card), footer);
    return card;
}

// The panel area and the floating menu bar over it, which is the window's only child.
static void build_float_bar(GtkWidget *card) {
    g_overlay = gtk_overlay_new();
    g_content = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_hexpand(g_content, TRUE);
    gtk_widget_set_vexpand(g_content, TRUE);
    g_empty = gtk_label_new("Choose a panel from the button at the top right");
    g_object_ref_sink(g_empty); /* the layout takes it out and puts it back: we keep it alive */
    gtk_widget_add_css_class(g_empty, "dim-label");
    gtk_widget_set_hexpand(g_empty, TRUE);
    gtk_widget_set_vexpand(g_empty, TRUE);
    gtk_box_append(GTK_BOX(g_content), g_empty);
    gtk_overlay_set_child(GTK_OVERLAY(g_overlay), g_content);
    /* The top layer: the logo and the menu bar beside it float over every panel. The native panels (terminal, browser)
       add their widgets to g_overlay later, so this layer must be above it. */
    g_float_top = gtk_overlay_new();
    gtk_overlay_set_child(GTK_OVERLAY(g_float_top), g_overlay);
    g_float_group = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6); /* the menu bar, then the logo at its right end */
    gtk_widget_set_halign(g_float_group, GTK_ALIGN_END);
    gtk_widget_set_valign(g_float_group, GTK_ALIGN_START);
    gtk_widget_set_margin_top(g_float_group, 10);
    gtk_widget_set_margin_end(g_float_group, 10);
    g_menu_reveal = gtk_revealer_new();
    gtk_revealer_set_transition_type(GTK_REVEALER(g_menu_reveal), GTK_REVEALER_TRANSITION_TYPE_SLIDE_LEFT);
    gtk_revealer_set_transition_duration(GTK_REVEALER(g_menu_reveal), 150);
    gtk_revealer_set_child(GTK_REVEALER(g_menu_reveal), card);
    g_signal_connect(g_menu_reveal, "notify::reveal-child", G_CALLBACK(on_menu_revealed), NULL);
    gtk_box_append(GTK_BOX(g_float_group), g_menu_reveal);
    /* the app's logo, the same icon as the window's (the icon theme): see-through until the pointer is over it */
    GtkWidget *logo = gtk_image_new_from_icon_name("vibe-code");
    gtk_image_set_pixel_size(GTK_IMAGE(logo), 16); /* the size of a browser tab's favicon */
    g_float_handle = gtk_toggle_button_new();
    gtk_button_set_child(GTK_BUTTON(g_float_handle), logo);
    gtk_widget_add_css_class(g_float_handle, "float-btn");
    gtk_widget_set_tooltip_text(g_float_handle, "Panels, status, theme and settings. Drag to move.");
    g_signal_connect(g_float_handle, "toggled", G_CALLBACK(on_float_toggled), NULL);
    gtk_box_append(GTK_BOX(g_float_group), g_float_handle);
    gtk_overlay_add_overlay(GTK_OVERLAY(g_float_top), g_float_group);
    GtkGesture *float_drag = gtk_gesture_drag_new();
    g_signal_connect(float_drag, "drag-begin", G_CALLBACK(on_float_drag_begin), NULL);
    g_signal_connect(float_drag, "drag-update", G_CALLBACK(on_float_drag_update), NULL);
    gtk_widget_add_controller(g_float_top, GTK_EVENT_CONTROLLER(float_drag));
    gtk_window_set_child(GTK_WINDOW(g_window), g_float_top);
}

// The key rules of the window and the command palette, which lists the commands that have a title.
static void install_keys(void) {
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_main_key), NULL);
    gtk_widget_add_controller(g_window, keys);
    for (size_t i = 0; i < sizeof COMMANDS / sizeof COMMANDS[0]; i++) {
        if (COMMANDS[i].title) palette_register(COMMANDS[i].title, COMMANDS[i].name);
    }
    palette_init(GTK_WINDOW(g_window), run_command);
}

static void on_activate(GtkApplication *app, gpointer data) {
    (void)data;
    start_services();
    build_window(app);
    GtkWidget *card = build_menu_card();
    build_float_bar(card);
    load_panels();
    install_keys();
    gtk_window_present(GTK_WINDOW(g_window));
    on_tick(NULL);
    g_timeout_add(METER_TICK_MS, on_tick, NULL);

    show_panel(g_panel_count > 0 ? 0 : -1);
    if (g_startup_url[0]) open_link(g_startup_url);
}

static void on_shutdown(GApplication *app, gpointer data) {
    (void)app; (void)data;
    g_async_queue_push(g_page_queue, NULL);
    vibe_plugin_stop_all();
}

int vibe_ui_main(int argc, char **argv) {
    vibe_ui_init();
    for (int i = 1; i < argc; i++) {
        if (!strncmp(argv[i], "http://", 7) || !strncmp(argv[i], "https://", 8)) {
            snprintf(g_startup_url, sizeof g_startup_url, "%s", argv[i]);
            break;
        }
    }
    GtkApplication *app = gtk_application_new("vn.tinjs.vibecode.ui", G_APPLICATION_NON_UNIQUE); /* several windows of the app may run at once */
    g_signal_connect(app, "activate", G_CALLBACK(on_activate), NULL);
    g_signal_connect(app, "shutdown", G_CALLBACK(on_shutdown), NULL);
    int status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return status;
}
