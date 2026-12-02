#include "manager.h"

#include <glib.h>
#include <string.h>

#include "json.h"

static GtkWidget *g_root; /* the plugin panel: placed in the settings dropdown */
static GtkWidget *g_install_entry;
static GtkWidget *g_installed_box;
static GtkWidget *g_browse_box;
static GtkWidget *g_registry_label;
static GtkWidget *g_status;
static GHashTable *g_installed; /* id -> status, as the last list said */
static ManagerRun g_run;
static ManagerChanged g_changed;
static void *g_user;

typedef enum { R_LIST, R_REGISTRY, R_ACTION, R_LOGS } ReqKind;

/* One command in flight: what to do with its answer. */
typedef struct {
    ReqKind kind;
    char *id;   /* the plugin the answer is for (R_ACTION, R_LOGS) */
    char *what; /* the action's words for the status line */
} Req;

static void handle_done(int ok, const char *json, size_t n, void *user);

/* The window the panel is in (for dialogs), or NULL before it is shown in one. */
static GtkWindow *dialog_parent(void) {
    if (!g_root) return NULL;
    GtkRoot *root = gtk_widget_get_root(g_root);
    return GTK_IS_WINDOW(root) ? GTK_WINDOW(root) : NULL;
}

static void say(const char *text) {
    gtk_label_set_text(GTK_LABEL(g_status), text);
}

/* A JSON string literal for `s`, quotes included. Free with g_free. */
static char *jstr(const char *s) {
    GString *out = g_string_new("\"");
    for (const unsigned char *p = (const unsigned char *)(s ? s : ""); *p; p++) {
        switch (*p) {
        case '"': g_string_append(out, "\\\""); break;
        case '\\': g_string_append(out, "\\\\"); break;
        case '\n': g_string_append(out, "\\n"); break;
        case '\r': g_string_append(out, "\\r"); break;
        case '\t': g_string_append(out, "\\t"); break;
        default:
            if (*p < 0x20) g_string_append_printf(out, "\\u%04x", *p);
            else g_string_append_c(out, (char)*p);
        }
    }
    g_string_append_c(out, '"');
    return g_string_free(out, FALSE);
}

static void clear_box(GtkWidget *box) {
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(box))) gtk_box_remove(GTK_BOX(box), child);
}

/* Starts a command. Its answer comes to handle_done on the UI thread. */
static void request(ReqKind kind, const char *name, const char *payload, const char *id, const char *what) {
    Req *req = g_new0(Req, 1);
    req->kind = kind;
    req->id = id ? g_strdup(id) : NULL;
    req->what = what ? g_strdup(what) : NULL;
    g_run(name, payload, handle_done, req);
}

static void refresh_installed(void) { request(R_LIST, "plugin_list", "null", NULL, NULL); }
static void refresh_registry(void) { request(R_REGISTRY, "plugin_registry", "null", NULL, NULL); }

/* A payload `{"id": ...}` for the plugin `id`. Free with g_free. */
static char *id_payload(const char *id) {
    char *q = jstr(id);
    char *payload = g_strdup_printf("{\"id\":%s}", q);
    g_free(q);
    return payload;
}

static void run_action(const char *id, const char *name, const char *what) {
    char *payload = id_payload(id);
    request(R_ACTION, name, payload, id, what);
    g_free(payload);
}

/* The button or switch's plugin id, kept on the widget. */
static GtkWidget *small_button(const char *label, const char *id, GCallback cb) {
    GtkWidget *b = gtk_button_new_with_label(label);
    g_object_set_data_full(G_OBJECT(b), "plugin-id", g_strdup(id), g_free);
    g_signal_connect(b, "clicked", cb, NULL);
    return b;
}

/* A cell of fixed width in a row: every row has the same cells, so the buttons line up; an empty cell keeps its place. */
static GtkWidget *cell(GtkWidget *child, int width) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(box, width, -1);
    gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
    if (child) gtk_box_append(GTK_BOX(box), child);
    return box;
}

static const char *plugin_id_of(gpointer widget) {
    return g_object_get_data(G_OBJECT(widget), "plugin-id");
}

static void on_start(GtkButton *b, gpointer data) { (void)data; run_action(plugin_id_of(b), "plugin_start", "Starting"); }
static void on_stop(GtkButton *b, gpointer data) { (void)data; run_action(plugin_id_of(b), "plugin_stop", "Stopping"); }
static void on_restart(GtkButton *b, gpointer data) { (void)data; run_action(plugin_id_of(b), "plugin_restart", "Restarting"); }

static void on_logs(GtkButton *b, gpointer data) {
    (void)data;
    char *payload = id_payload(plugin_id_of(b));
    request(R_LOGS, "plugin_logs", payload, plugin_id_of(b), NULL);
    g_free(payload);
}

static gboolean on_enabled(GtkSwitch *sw, gboolean state, gpointer data) {
    (void)data;
    char *q = jstr(plugin_id_of(sw));
    char *payload = g_strdup_printf("{\"id\":%s,\"enabled\":%s}", q, state ? "true" : "false");
    request(R_ACTION, "plugin_set", payload, plugin_id_of(sw), state ? "Turning on" : "Turning off");
    g_free(payload);
    g_free(q);
    return FALSE; /* the switch follows the answer */
}

static void on_autostart(GtkCheckButton *c, gpointer data) {
    (void)data;
    char *q = jstr(plugin_id_of(c));
    char *payload = g_strdup_printf("{\"id\":%s,\"autostart\":%s}", q,
        gtk_check_button_get_active(c) ? "true" : "false");
    request(R_ACTION, "plugin_set", payload, plugin_id_of(c), "Saving");
    g_free(payload);
    g_free(q);
}

static void on_remove_choice(GObject *source, GAsyncResult *result, gpointer user) {
    char *id = user;
    GError *err = NULL;
    int choice = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, &err);
    g_clear_error(&err);
    if (choice == 1 || choice == 2) {
        char *q = jstr(id);
        char *payload = g_strdup_printf("{\"id\":%s,\"purge\":%s}", q, choice == 2 ? "true" : "false");
        request(R_ACTION, "plugin_uninstall", payload, id, "Removing");
        g_free(payload);
        g_free(q);
    }
    g_free(id);
}

static void on_remove(GtkButton *b, gpointer data) {
    (void)data;
    const char *id = plugin_id_of(b);
    GtkAlertDialog *dialog = gtk_alert_dialog_new("Remove %s?", id);
    gtk_alert_dialog_set_detail(dialog, "Plugins you installed are deleted. A shipped one is only hidden, and installing it again brings it back.");
    static const char *const buttons[] = {"Cancel", "Remove", "Remove and delete its data", NULL};
    gtk_alert_dialog_set_buttons(dialog, buttons);
    gtk_alert_dialog_set_cancel_button(dialog, 0);
    gtk_alert_dialog_choose(dialog, dialog_parent(), NULL, on_remove_choice, g_strdup(id));
    g_object_unref(dialog);
}

static GtkWidget *label_wrapped(const char *text, const char *css) {
    GtkWidget *l = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(l), 0.0f);
    gtk_label_set_wrap(GTK_LABEL(l), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(l), 44); /* a long text wraps; it must not widen the panel */
    if (css) gtk_widget_add_css_class(l, css);
    return l;
}

/* A plugin's name in bold, then its version dimmed, on one line. */
static GtkWidget *name_label(const char *name, const char *version) {
    char *title = g_markup_printf_escaped("<b>%s</b>  <span alpha=\"60%%\">%s</span>", name, version);
    GtkWidget *label = gtk_label_new(NULL);
    gtk_label_set_markup(GTK_LABEL(label), title);
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_single_line_mode(GTK_LABEL(label), TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 18);
    g_free(title);
    return label;
}

/* The installed plugins are one grid: a heading row, then a row per plugin, with the same columns in every row, so each
 * control sits under its heading. Every column has a fixed width (the name takes the rest); an empty cell keeps its place. */
enum { COL_NAME, COL_STATE, COL_ON, COL_RUN, COL_RESTART, COL_AUTOSTART, COL_LOGS, COL_REMOVE, COL_COUNT };
/* the fixed columns are narrow: the panel is narrower than the name column's text, which is cut instead */
static const int col_width[COL_COUNT] = { 0, 64, 48, 56, 60, 40, 48, 62 };

static void grid_put(GtkWidget *grid, int col, int row, GtkWidget *child) {
    GtkWidget *c = cell(child, col_width[col]);
    if (col == COL_NAME) gtk_widget_set_hexpand(c, TRUE);
    gtk_grid_attach(GTK_GRID(grid), c, col, row, 1, 1);
}

static void grid_heading(GtkWidget *grid) {
    static const char *const titles[COL_COUNT] = { "Plugin", "State", "On", "", "", "Auto", "Logs", "" };
    static const char *const tips[COL_COUNT] = { NULL, NULL, NULL, NULL, NULL, "Start with the app", NULL, NULL };
    for (int c = 0; c < COL_COUNT; c++) {
        GtkWidget *h = gtk_label_new(titles[c]);
        gtk_label_set_xalign(GTK_LABEL(h), c == COL_NAME ? 0.0f : 0.5f);
        gtk_widget_add_css_class(h, "dim-label");
        if (tips[c]) gtk_widget_set_tooltip_text(h, tips[c]);
        grid_put(grid, c, 0, h);
    }
}

/* One plugin: its row in `grid` at `row`, and the separator under it. Returns the next free row. */
static int plugin_row(GtkWidget *grid, int row, const JVal *p) {
    const char *id = json_str(p, "id");
    const char *status = json_str(p, "status");
    const char *err = json_str(p, "error");
    int enabled = json_bool(p, "enabled", 1);
    int autostart = json_bool(p, "autostart", 0);
    int available = json_bool(p, "available", 0);
    int has_sidecar = json_bool(p, "hasSidecar", 0);
    int has_settings = json_bool(p, "hasSettings", 0);
    int running = !strcmp(status, "running") || !strcmp(status, "starting");

    /* the name and version, the description (two lines) and the error under them */
    GtkWidget *info = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    gtk_box_append(GTK_BOX(info), name_label(json_str(p, "name"), json_str(p, "version")));
    GtkWidget *desc = label_wrapped(json_str(p, "description"), "dim-label");
    gtk_label_set_lines(GTK_LABEL(desc), 2); /* two lines in every row: a longer text is cut with "...", a shorter one keeps the space */
    gtk_label_set_ellipsize(GTK_LABEL(desc), PANGO_ELLIPSIZE_END);
    gtk_label_set_yalign(GTK_LABEL(desc), 0.0f);
    gtk_box_append(GTK_BOX(info), desc);
    if (*err) gtk_box_append(GTK_BOX(info), label_wrapped(err, "error"));
    grid_put(grid, COL_NAME, row, info);

    GtkWidget *state = gtk_label_new(status);
    gtk_label_set_xalign(GTK_LABEL(state), 0.0f);
    gtk_widget_add_css_class(state, "dim-label");
    grid_put(grid, COL_STATE, row, state);

    GtkWidget *on = gtk_switch_new();
    gtk_switch_set_active(GTK_SWITCH(on), enabled);
    g_object_set_data_full(G_OBJECT(on), "plugin-id", g_strdup(id), g_free);
    g_signal_connect(on, "state-set", G_CALLBACK(on_enabled), NULL);
    grid_put(grid, COL_ON, row, on);

    GtkWidget *run_button = NULL, *restart_button = NULL, *auto_start = NULL;
    if (has_sidecar) {
        if (running) {
            run_button = small_button("Stop", id, G_CALLBACK(on_stop));
            restart_button = small_button("Restart", id, G_CALLBACK(on_restart));
        } else if (enabled && available) {
            run_button = small_button("Start", id, G_CALLBACK(on_start));
        }
        auto_start = gtk_check_button_new();
        gtk_check_button_set_active(GTK_CHECK_BUTTON(auto_start), autostart);
        g_object_set_data_full(G_OBJECT(auto_start), "plugin-id", g_strdup(id), g_free);
        g_signal_connect(auto_start, "toggled", G_CALLBACK(on_autostart), NULL);
    }
    grid_put(grid, COL_RUN, row, run_button);
    grid_put(grid, COL_RESTART, row, restart_button);
    grid_put(grid, COL_AUTOSTART, row, auto_start);
    GtkWidget *logs = (has_settings || has_sidecar) ? small_button("Logs", id, G_CALLBACK(on_logs)) : NULL;
    grid_put(grid, COL_LOGS, row, logs);
    grid_put(grid, COL_REMOVE, row, small_button("Remove", id, G_CALLBACK(on_remove)));

    GtkWidget *sep = gtk_separator_new(GTK_ORIENTATION_HORIZONTAL);
    gtk_widget_set_margin_top(sep, 4);
    gtk_widget_set_margin_bottom(sep, 4);
    gtk_grid_attach(GTK_GRID(grid), sep, 0, row + 1, COL_COUNT, 1);
    return row + 2;
}

static void show_installed(const char *json_text) {
    JVal *root = json_parse(json_text);
    clear_box(g_installed_box);
    g_hash_table_remove_all(g_installed);
    if (!root || json_get(root, "__error") || root->type != J_ARRAY) {
        const char *msg = root ? json_str(root, "__error") : "";
        GtkWidget *e = label_wrapped(*msg ? msg : "The plugins could not be listed.", "error");
        gtk_box_append(GTK_BOX(g_installed_box), e);
    } else if (root->count == 0) {
        GtkWidget *none = label_wrapped("No plugins found.", "dim-label");
        gtk_box_append(GTK_BOX(g_installed_box), none);
    } else {
        GtkWidget *grid = gtk_grid_new();
        gtk_grid_set_column_spacing(GTK_GRID(grid), 6);
        gtk_grid_set_row_spacing(GTK_GRID(grid), 4);
        grid_heading(grid);
        int row = 1;
        for (size_t i = 0; i < root->count; i++) {
            const JVal *p = json_at(root, i);
            g_hash_table_insert(g_installed, g_strdup(json_str(p, "id")), g_strdup(json_str(p, "status")));
            row = plugin_row(grid, row, p);
        }
        gtk_box_append(GTK_BOX(g_installed_box), grid);
    }
    json_free(root);
}

/* ---- install ---- */

typedef struct { char *source; char *sha; char *title; } InstallAsk;

static void on_install_choice(GObject *source, GAsyncResult *result, gpointer user) {
    InstallAsk *ask = user;
    GError *err = NULL;
    int choice = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(source), result, &err);
    g_clear_error(&err);
    if (choice == 1) {
        char *src = jstr(ask->source);
        char *sha = ask->sha ? jstr(ask->sha) : g_strdup("null");
        char *payload = g_strdup_printf("{\"source\":%s,\"sha256\":%s}", src, sha);
        request(R_ACTION, "plugin_install", payload, NULL, "Installing");
        g_free(payload);
        g_free(src);
        g_free(sha);
    }
    g_free(ask->source);
    g_free(ask->sha);
    g_free(ask->title);
    g_free(ask);
}

/* Asks before a plugin is installed: it is a program that runs with the user's permissions. */
static void install_from(const char *source, const char *sha, const char *title) {
    InstallAsk *ask = g_new0(InstallAsk, 1);
    ask->source = g_strdup(source);
    ask->sha = sha ? g_strdup(sha) : NULL;
    ask->title = g_strdup(title);
    GtkAlertDialog *dialog = gtk_alert_dialog_new("Install %s?", title);
    GString *detail = g_string_new("A plugin is a program that runs with your permissions.\n\nFrom: ");
    g_string_append(detail, source);
    if (!sha) g_string_append(detail, "\n\nNo checksum: it is installed unverified.");
    gtk_alert_dialog_set_detail(dialog, detail->str);
    g_string_free(detail, TRUE);
    static const char *const buttons[] = {"Cancel", "Install", NULL};
    gtk_alert_dialog_set_buttons(dialog, buttons);
    gtk_alert_dialog_set_cancel_button(dialog, 0);
    gtk_alert_dialog_choose(dialog, dialog_parent(), NULL, on_install_choice, ask);
    g_object_unref(dialog);
}

static void on_install_bar(GtkWidget *w, gpointer data) {
    (void)w; (void)data;
    const char *text = gtk_editable_get_text(GTK_EDITABLE(g_install_entry));
    if (!*text) {
        say("Give a folder, an archive (.zip, .tar.gz) or a link.");
        return;
    }
    install_from(text, NULL, text);
}

/* The registry's entry: its link and checksum, kept on the install button. */
static void on_offer_install(GtkButton *b, gpointer data) {
    (void)data;
    const char *url = g_object_get_data(G_OBJECT(b), "url");
    const char *sha = g_object_get_data(G_OBJECT(b), "sha");
    const char *name = g_object_get_data(G_OBJECT(b), "name");
    install_from(url, (sha && *sha) ? sha : NULL, name);
}

static void show_registry(const char *json_text) {
    JVal *root = json_parse(json_text);
    clear_box(g_browse_box);
    if (!root || json_get(root, "__error")) {
        const char *msg = root ? json_str(root, "__error") : "";
        gtk_box_append(GTK_BOX(g_browse_box), label_wrapped(*msg ? msg : "The registry could not be read.", "error"));
        json_free(root);
        return;
    }
    gtk_label_set_text(GTK_LABEL(g_registry_label), json_str(root, "url"));
    size_t n = 0;
    const JVal *list = json_arr(root, "entries", &n);
    for (size_t i = 0; list && i < n; i++) {
        const JVal *offer = json_at(list, i);
        const JVal *e = json_get(offer, "entry");
        if (!e) continue;
        const char *id = json_str(e, "id");
        int compatible = json_bool(offer, "compatible", 0);

        GtkWidget *row = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_widget_set_margin_top(row, 8);
        gtk_widget_set_margin_bottom(row, 8);
        gtk_box_append(GTK_BOX(row), name_label(json_str(e, "name"), json_str(e, "version")));
        if (*json_str(e, "description")) gtk_box_append(GTK_BOX(row), label_wrapped(json_str(e, "description"), "dim-label"));

        GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
        GtkWidget *meta = gtk_label_new(json_str(e, "license"));
        gtk_widget_add_css_class(meta, "dim-label");
        gtk_box_append(GTK_BOX(actions), meta);
        GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_set_hexpand(spacer, TRUE);
        gtk_box_append(GTK_BOX(actions), spacer);
        if (g_hash_table_contains(g_installed, id)) {
            GtkWidget *done = gtk_label_new("installed");
            gtk_widget_add_css_class(done, "dim-label");
            gtk_box_append(GTK_BOX(actions), done);
        } else if (compatible && *json_str(e, "url")) {
            GtkWidget *install = gtk_button_new_with_label("Install");
            g_object_set_data_full(G_OBJECT(install), "url", g_strdup(json_str(e, "url")), g_free);
            g_object_set_data_full(G_OBJECT(install), "sha", g_strdup(json_str(e, "sha256")), g_free);
            g_object_set_data_full(G_OBJECT(install), "name", g_strdup(json_str(e, "name")), g_free);
            g_signal_connect(install, "clicked", G_CALLBACK(on_offer_install), NULL);
            gtk_box_append(GTK_BOX(actions), install);
        } else {
            GtkWidget *no = gtk_label_new("not for this system");
            gtk_widget_add_css_class(no, "dim-label");
            gtk_box_append(GTK_BOX(actions), no);
        }
        gtk_box_append(GTK_BOX(row), actions);
        gtk_box_append(GTK_BOX(g_browse_box), row);
        gtk_box_append(GTK_BOX(g_browse_box), gtk_separator_new(GTK_ORIENTATION_HORIZONTAL));
    }
    json_free(root);
}

/* ---- logs ---- */

static void show_logs(const char *id, const char *json_text) {
    JVal *root = json_parse(json_text);
    GString *text = g_string_new(NULL);
    if (!root || root->type != J_ARRAY) {
        const char *msg = root ? json_str(root, "__error") : "";
        g_string_append(text, *msg ? msg : "The logs could not be read.");
    } else if (root->count == 0) {
        g_string_append(text, "No output yet.");
    } else {
        for (size_t i = 0; i < root->count; i++) {
            const JVal *line = json_at(root, i);
            if (line && line->type == J_STRING) g_string_append_printf(text, "%s\n", line->string);
        }
    }
    GtkWidget *win = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(win), id);
    gtk_window_set_transient_for(GTK_WINDOW(win), dialog_parent());
    gtk_window_set_default_size(GTK_WINDOW(win), 720, 460);
    GtkWidget *view = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(view), FALSE);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(view), TRUE);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(view)), text->str, -1);
    GtkWidget *scroll = gtk_scrolled_window_new();
    gtk_widget_set_vexpand(scroll, TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), view);
    gtk_window_set_child(GTK_WINDOW(win), scroll);
    gtk_window_present(GTK_WINDOW(win));
    g_string_free(text, TRUE);
    json_free(root);
}

/* ---- answers ---- */

static void handle_done(int ok, const char *json, size_t n, void *user) {
    (void)n;
    Req *req = user;
    JVal *root = json_parse(json);
    const char *error = root ? json_str(root, "__error") : "";
    int failed = !ok || *error;
    if (failed && req->kind != R_LIST && req->kind != R_REGISTRY) {
        char *msg = g_strdup_printf("%s failed: %s", req->what ? req->what : "The command", *error ? error : "no answer");
        say(msg);
        g_free(msg);
    }
    switch (req->kind) {
    case R_LIST:
        show_installed(json);
        break;
    case R_REGISTRY:
        show_registry(json);
        break;
    case R_LOGS:
        show_logs(req->id ? req->id : "", json);
        break;
    case R_ACTION:
        if (!failed) {
            say(req->what ? req->what : "Done");
            refresh_installed();
            refresh_registry();
            if (g_changed) g_changed(g_user);
        } else {
            refresh_installed();
        }
        break;
    }
    json_free(root);
    g_free(req->id);
    g_free(req->what);
    g_free(req);
}

/* ---- the window ---- */

static void on_registry_refresh(GtkButton *b, gpointer data) {
    (void)b; (void)data;
    refresh_registry();
}

/* The lists are not scrolled on their own: the settings page scrolls as a whole. */
static GtkWidget *scrolled(GtkWidget *child) {
    return child;
}

static void on_install_button(GtkButton *b, gpointer data) {
    (void)b; (void)data;
    on_install_bar(NULL, NULL);
}

static void build_window(void) {
    g_installed = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);

    GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_margin_start(root, 12);
    gtk_widget_set_margin_end(root, 12);
    gtk_widget_set_margin_top(root, 10);
    gtk_widget_set_margin_bottom(root, 10);

    GtkWidget *stack = gtk_stack_new();
    gtk_widget_set_vexpand(stack, TRUE);

    GtkWidget *installed = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    g_install_entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(g_install_entry), "A folder, a .zip or .tar.gz file, or an https link");
    gtk_editable_set_width_chars(GTK_EDITABLE(g_install_entry), 24);
    g_object_set(g_install_entry, "max-width-chars", 40, NULL);
    gtk_widget_set_hexpand(g_install_entry, TRUE);
    g_signal_connect(g_install_entry, "activate", G_CALLBACK(on_install_bar), NULL);
    GtkWidget *install = gtk_button_new_with_label("Install");
    g_signal_connect(install, "clicked", G_CALLBACK(on_install_button), NULL);
    gtk_box_append(GTK_BOX(bar), g_install_entry);
    gtk_box_append(GTK_BOX(bar), install);
    gtk_box_append(GTK_BOX(installed), bar);
    g_installed_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(installed), scrolled(g_installed_box));
    gtk_stack_add_titled(GTK_STACK(stack), installed, "installed", "Installed");

    GtkWidget *browse = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *rbar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    g_registry_label = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(g_registry_label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(g_registry_label), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_max_width_chars(GTK_LABEL(g_registry_label), 32);
    gtk_widget_set_hexpand(g_registry_label, TRUE);
    gtk_widget_add_css_class(g_registry_label, "dim-label");
    GtkWidget *refresh = gtk_button_new_with_label("Refresh");
    g_signal_connect(refresh, "clicked", G_CALLBACK(on_registry_refresh), NULL);
    gtk_box_append(GTK_BOX(rbar), g_registry_label);
    gtk_box_append(GTK_BOX(rbar), refresh);
    gtk_box_append(GTK_BOX(browse), rbar);
    g_browse_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(browse), scrolled(g_browse_box));
    gtk_stack_add_titled(GTK_STACK(stack), browse, "browse", "Browse");

    GtkWidget *switcher = gtk_stack_switcher_new();
    gtk_stack_switcher_set_stack(GTK_STACK_SWITCHER(switcher), GTK_STACK(stack));
    gtk_widget_set_halign(switcher, GTK_ALIGN_CENTER); /* the tabs (Installed, Browse) in the middle */
    gtk_box_append(GTK_BOX(root), switcher);
    gtk_box_append(GTK_BOX(root), stack);

    g_status = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(g_status), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(g_status), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(g_status), 32);
    gtk_label_set_single_line_mode(GTK_LABEL(g_status), TRUE);
    gtk_widget_add_css_class(g_status, "dim-label");
    gtk_box_append(GTK_BOX(root), g_status);
    g_root = root;
}

/* The panel itself: the list of plugins and their controls, as a widget to place anywhere. */
GtkWidget *manager_widget(void) {
    if (!g_root) build_window();
    return g_root;
}

/* Shows the panel's state: the callbacks, and a fresh list and registry. */
void manager_show(ManagerRun run, ManagerChanged changed, void *user) {
    g_run = run;
    g_changed = changed;
    g_user = user;
    if (!g_root) build_window();
    refresh_installed();
    refresh_registry();
}
