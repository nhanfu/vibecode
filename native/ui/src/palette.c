#include "palette.h"

#include <gdk/gdk.h>
#include <glib.h>
#include <string.h>

#include "keys.h"

typedef struct {
    char *title;
    char *command;
} Entry;

static GPtrArray *g_entries;   /* every command the palette knows, in the order it lists them (Entry*) */
static GPtrArray *g_shown;     /* the entries of the rows now in the list, in row order (Entry*) */
static GtkWindow *g_window;
static GtkWidget *g_entry, *g_list, *g_scroll;
static PaletteRun g_run;

/* The shell's own commands. The name is the one run_command takes. */
static const struct { const char *title, *command; } BUILT_IN[] = {
    {"Reload Window", "reloadWindow"},
    {"Reload Keybindings", "reloadApp"},
    {"Toggle Light and Dark Theme", "theme"},
    {"Toggle Full Screen", "fullscreen"},
    {"Show Next Panel", "miniAppNext"},
    {"Show Previous Panel", "miniAppPrev"},
    {"Move Panel Left", "movePanelLeft"},
    {"Move Panel Right", "movePanelRight"},
    {"Open Claude Pane on the Right", "agentPane:claude"},
    {"Open Claude Pane Below", "agentPaneDown:claude"},
    {"Open Plugins", "viewPlugins"},
    {"Open Keyboard Shortcuts", "keyboardShortcuts"},
    {"Show Processes", "processTree"},
};

static void add_entry(const char *title, const char *command) {
    if (!g_entries) g_entries = g_ptr_array_new();
    Entry *e = g_new0(Entry, 1);
    e->title = g_strdup(title);
    e->command = g_strdup(command);
    g_ptr_array_add(g_entries, e);
}

void palette_register(const char *title, const char *command) {
    if (title && command) add_entry(title, command);
}

static void hide(void) {
    gtk_widget_set_visible(GTK_WIDGET(g_window), FALSE);
}

/* Empties the list and fills it with the commands whose title and name contain every word of the query. */
static void rebuild(const char *query) {
    GtkListBoxRow *row;
    while ((row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(g_list), 0)))
        gtk_list_box_remove(GTK_LIST_BOX(g_list), GTK_WIDGET(row));
    g_ptr_array_set_size(g_shown, 0);

    gchar **words = g_strsplit(query ? query : "", " ", -1);
    for (guint i = 0; i < g_entries->len; i++) {
        Entry *e = g_ptr_array_index(g_entries, i);
        gchar *hay = g_utf8_strdown(e->title, -1);
        gchar *name = g_utf8_strdown(e->command, -1);
        gchar *all = g_strconcat(hay, " ", name, NULL);
        gboolean match = TRUE;
        for (gchar **w = words; match && w && *w; w++) {
            gchar *lw = g_utf8_strdown(*w, -1);
            if (*lw && !strstr(all, lw)) match = FALSE;
            g_free(lw);
        }
        g_free(all);
        g_free(hay);
        g_free(name);
        if (!match) continue;

        char keys[128] = "";
        keys_for(e->command, keys, sizeof keys);
        GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
        gtk_widget_set_margin_start(box, 10);
        gtk_widget_set_margin_end(box, 10);
        gtk_widget_set_margin_top(box, 6);
        gtk_widget_set_margin_bottom(box, 6);
        GtkWidget *title = gtk_label_new(e->title);
        gtk_label_set_xalign(GTK_LABEL(title), 0);
        gtk_widget_set_hexpand(title, TRUE);
        gtk_box_append(GTK_BOX(box), title);
        if (keys[0]) {
            GtkWidget *k = gtk_label_new(keys);
            gtk_widget_add_css_class(k, "dim-label");
            gtk_box_append(GTK_BOX(box), k);
        }
        gtk_list_box_append(GTK_LIST_BOX(g_list), box);
        g_ptr_array_add(g_shown, e);
    }
    g_strfreev(words);
    if (g_shown->len) gtk_list_box_select_row(GTK_LIST_BOX(g_list), gtk_list_box_get_row_at_index(GTK_LIST_BOX(g_list), 0));
}

/* Runs the command of a row: the palette closes first, so the command's window is the one that comes up. */
static void run_row(GtkListBoxRow *row) {
    if (!row) return;
    int i = gtk_list_box_row_get_index(row);
    if (i < 0 || (guint)i >= g_shown->len) return;
    Entry *e = g_ptr_array_index(g_shown, i);
    char *command = g_strdup(e->command);
    hide();
    if (g_run) g_run(command);
    g_free(command);
}

static void on_entry_changed(GtkEditable *ed, gpointer data) {
    (void)data;
    rebuild(gtk_editable_get_text(ed));
}

static void on_entry_activate(GtkEntry *entry, gpointer data) {
    (void)entry; (void)data;
    run_row(gtk_list_box_get_selected_row(GTK_LIST_BOX(g_list)));
}

static void on_row_activated(GtkListBox *box, GtkListBoxRow *row, gpointer data) {
    (void)box; (void)data;
    run_row(row);
}

/* Moves the selection by one row and keeps the selected row in view. */
static void move_selection(int step) {
    if (!g_shown->len) return;
    GtkListBoxRow *cur = gtk_list_box_get_selected_row(GTK_LIST_BOX(g_list));
    int i = cur ? gtk_list_box_row_get_index(cur) : -1;
    int next = i + step;
    if (next < 0) next = 0;
    if ((guint)next >= g_shown->len) next = (int)g_shown->len - 1;
    GtkListBoxRow *row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(g_list), next);
    if (!row) return;
    gtk_list_box_select_row(GTK_LIST_BOX(g_list), row);

    graphene_rect_t b;
    if (!gtk_widget_compute_bounds(GTK_WIDGET(row), g_list, &b)) return;
    GtkAdjustment *adj = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(g_scroll));
    double top = b.origin.y, bottom = b.origin.y + b.size.height;
    double value = gtk_adjustment_get_value(adj), page = gtk_adjustment_get_page_size(adj);
    if (top < value) gtk_adjustment_set_value(adj, top);
    else if (bottom > value + page) gtk_adjustment_set_value(adj, bottom - page);
}

static gboolean on_key(GtkEventControllerKey *c, guint key, guint code, GdkModifierType st, gpointer data) {
    (void)c; (void)code; (void)st; (void)data;
    if (key == GDK_KEY_Escape) {
        hide();
        return TRUE;
    }
    if (key == GDK_KEY_Down) {
        move_selection(1);
        return TRUE;
    }
    if (key == GDK_KEY_Up) {
        move_selection(-1);
        return TRUE;
    }
    return FALSE;
}

void palette_init(GtkWindow *window, PaletteRun run) {
    if (g_window) return;
    g_run = run;
    if (!g_entries) for (size_t i = 0; i < sizeof BUILT_IN / sizeof BUILT_IN[0]; i++) add_entry(BUILT_IN[i].title, BUILT_IN[i].command);
    g_shown = g_ptr_array_new();

    g_window = GTK_WINDOW(gtk_window_new());
    gtk_window_set_transient_for(g_window, window);
    gtk_window_set_modal(g_window, TRUE);
    gtk_window_set_decorated(g_window, FALSE);
    gtk_window_set_hide_on_close(g_window, TRUE);
    gtk_window_set_default_size(g_window, 560, -1);
    gtk_widget_add_css_class(GTK_WIDGET(g_window), "palette-window");

    GtkWidget *card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_start(card, 8);
    gtk_widget_set_margin_end(card, 8);
    gtk_widget_set_margin_top(card, 8);
    gtk_widget_set_margin_bottom(card, 8);

    g_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(g_entry), "Type a command");
    g_signal_connect(g_entry, "changed", G_CALLBACK(on_entry_changed), NULL);
    g_signal_connect(g_entry, "activate", G_CALLBACK(on_entry_activate), NULL);
    gtk_box_append(GTK_BOX(card), g_entry);

    g_list = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(g_list), GTK_SELECTION_SINGLE);
    g_signal_connect(g_list, "row-activated", G_CALLBACK(on_row_activated), NULL);
    g_scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(g_scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(g_scroll), TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(g_scroll), 360);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(g_scroll), g_list);
    gtk_box_append(GTK_BOX(card), g_scroll);

    gtk_window_set_child(g_window, card);

    /* Escape and the arrow keys are taken before the entry sees them. */
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key), NULL);
    gtk_widget_add_controller(GTK_WIDGET(g_window), keys);
}

void palette_toggle(void) {
    if (!g_window) return;
    if (gtk_widget_get_visible(GTK_WIDGET(g_window))) {
        hide();
        return;
    }
    gtk_editable_set_text(GTK_EDITABLE(g_entry), "");
    rebuild(""); /* every command, with the keys in force now (set_text does not signal when it was empty) */
    gtk_window_present(g_window);
    gtk_widget_grab_focus(g_entry);
}
