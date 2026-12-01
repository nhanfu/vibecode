#include "shortcuts.h"

#include <glib.h>
#include <gdk/gdk.h>
#include <stdio.h>
#include <string.h>

#include "json.h"
#include "keys.h"

long vibe_cmd(const char *name, const char *payload, char *out, size_t cap);

#define MAX_FILE 256
#define ANSWER_CAP (1024 * 1024)

/* The user's rules, as the file has them: the model the editor changes. */
static KeyEntry g_file[MAX_FILE];
static int g_file_count;
static int g_dirty;    /* edits not saved yet */
static int g_adding;   /* a new rule is being typed in the last row */
static int g_busy;     /* rows are being rebuilt: events from them are ignored */
static int g_rebuild_pending;
static int g_unreadable;  /* the file could not be read or is not a rules array: saving would overwrite it */

static GtkWidget *g_root, *g_rows, *g_status, *g_save_button;

/* What a row remembers: the rule as it was shown, and where it is in the file. */
typedef struct {
    char command[64], key[96], when[192];
    int user;        /* the rule came from the user's file */
    int user_index;  /* its place in g_file, or -1 */
    int adding;      /* the new-rule row */
    int recording;   /* the key is being recorded */
    int presses;
    char saved_key[96];
} Row;

static void set_status(const char *text) {
    gtk_label_set_text(GTK_LABEL(g_status), text);
}

static void json_string(GString *out, const char *s) {
    g_string_append_c(out, '"');
    for (const char *p = s; *p; p++) {
        if (*p == '"' || *p == '\\') g_string_append_printf(out, "\\%c", *p);
        else if (*p == '\n') g_string_append(out, "\\n");
        else g_string_append_c(out, *p);
    }
    g_string_append_c(out, '"');
}

/* The rules as the file text, and the rules in force from it. */
static void apply(void) {
    char *text = keys_format_file(g_file, g_file_count);
    keys_load(text);
    g_free(text);
}

static void read_file(void) {
    char *out = g_malloc(ANSWER_CAP + 1);
    long n = vibe_cmd("keybindings_read", "null", out, ANSWER_CAP);
    char *text = NULL;
    if (n >= 0) {
        out[n] = 0;
        JVal *root = json_parse(out);
        if (root && root->type == J_STRING) text = g_strdup(root->string);
        json_free(root);
    }
    g_file_count = keys_parse_file(text ? text : "", g_file, MAX_FILE);
    g_unreadable = n < 0;
    if (g_file_count < 0) {
        g_file_count = 0;
        g_unreadable = 1;
        set_status("keybindings.json is not a JSON array: the defaults are in force");
    } else if (g_unreadable) {
        set_status("keybindings.json could not be read: the defaults are in force");
    }
    keys_load(text);
    g_free(text);
    g_free(out);
    g_dirty = 0;
    g_adding = 0;
}

static void save_file(void) {
    if (g_unreadable) {
        set_status("keybindings.json is not valid, so it is not overwritten: fix it in a text editor first");
        return;
    }
    char *text = keys_format_file(g_file, g_file_count);
    GString *payload = g_string_new("{\"text\":");
    json_string(payload, text);
    g_string_append_c(payload, '}');
    char answer[256];
    long rc = vibe_cmd("keybindings_write", payload->str, answer, sizeof answer - 1);
    g_string_free(payload, TRUE);
    keys_load(text);
    g_free(text);
    if (rc < 0) {
        set_status("Could not write keybindings.json");
        return;
    }
    g_dirty = 0;
    gtk_widget_set_sensitive(g_save_button, FALSE);
    set_status("Saved to keybindings.json");
}

static void mark_dirty(void) {
    g_dirty = 1;
    gtk_widget_set_sensitive(g_save_button, TRUE);
    set_status("Unsaved changes: Save writes keybindings.json");
}

static gboolean rebuild_idle(gpointer data);

static void schedule_rebuild(void) {
    if (!g_rebuild_pending) {
        g_rebuild_pending = 1;
        g_idle_add(rebuild_idle, NULL);
    }
}

/* The index in the file of the user's rule that is this row, or -1. */
static int file_index_of(const char *command, const char *key, const char *when) {
    for (int i = 0; i < g_file_count; i++) {
        if (g_file[i].command[0] == '-') continue;
        if (!strcmp(g_file[i].command, command) && keys_same_key(g_file[i].key, key) && !strcmp(g_file[i].when, when)) return i;
    }
    return -1;
}

static void remove_file_entry(int index) {
    if (index < 0 || index >= g_file_count) return;
    memmove(&g_file[index], &g_file[index + 1], sizeof g_file[0] * (size_t)(g_file_count - index - 1));
    g_file_count--;
}

static void append_file_entry(const char *command, const char *key, const char *when) {
    if (g_file_count >= MAX_FILE) return;
    KeyEntry *e = &g_file[g_file_count++];
    snprintf(e->command, sizeof e->command, "%s", command);
    snprintf(e->key, sizeof e->key, "%s", key);
    snprintf(e->when, sizeof e->when, "%s", when);
}

/* Reads the row's fields and changes the file. Called when a field is confirmed (Enter, or leaving it). */
static void commit_row(GtkWidget *row) {
    if (g_busy) return;
    Row *r = g_object_get_data(G_OBJECT(row), "row");
    if (!r) return;
    GtkWidget *cmd_e = g_object_get_data(G_OBJECT(row), "cmd");
    GtkWidget *key_e = g_object_get_data(G_OBJECT(row), "key");
    GtkWidget *when_e = g_object_get_data(G_OBJECT(row), "when");
    char command[64], key[96], when[192];
    snprintf(command, sizeof command, "%s", gtk_editable_get_text(GTK_EDITABLE(cmd_e)));
    snprintf(key, sizeof key, "%s", gtk_editable_get_text(GTK_EDITABLE(key_e)));
    snprintf(when, sizeof when, "%s", gtk_editable_get_text(GTK_EDITABLE(when_e)));

    gtk_widget_remove_css_class(cmd_e, "error");
    gtk_widget_remove_css_class(key_e, "error");
    gtk_widget_remove_css_class(when_e, "error");
    if (!command[0] || command[0] == '-') {
        gtk_widget_add_css_class(cmd_e, "error");
        set_status("A rule needs a command (its name, as in the list)");
        return;
    }
    if (!keys_check_key(key)) {
        gtk_widget_add_css_class(key_e, "error");
        set_status("The key is not one the editor can read (e.g. ctrl+shift+p, or a chord: ctrl+k ctrl+t)");
        return;
    }
    if (!keys_check_when(when)) {
        gtk_widget_add_css_class(when_e, "error");
        set_status("The when condition does not read (use names, ! && || == != and brackets)");
        return;
    }
    if (!strcmp(command, r->command) && !strcmp(key, r->key) && !strcmp(when, r->when) && !r->adding) return;

    if (r->adding) {
        append_file_entry(command, key, when);
        g_adding = 0;
    } else if (r->user_index >= 0) {
        KeyEntry *e = &g_file[r->user_index];
        snprintf(e->command, sizeof e->command, "%s", command);
        snprintf(e->key, sizeof e->key, "%s", key);
        snprintf(e->when, sizeof e->when, "%s", when);
    } else {
        /* a built-in rule: a new rule for the change, and "-command" to drop the built-in one */
        char removal[80];
        snprintf(removal, sizeof removal, "-%s", r->command);
        append_file_entry(command, key, when);
        append_file_entry(removal, r->key, r->when);
    }
    apply();
    mark_dirty();
    schedule_rebuild();
}

static void on_delete_row(GtkButton *b, gpointer data) {
    (void)data;
    GtkWidget *row = gtk_widget_get_parent(GTK_WIDGET(b));
    Row *r = g_object_get_data(G_OBJECT(row), "row");
    if (!r || g_busy) return;
    if (r->adding) {
        g_adding = 0;
    } else if (r->user_index >= 0) {
        remove_file_entry(r->user_index);
    } else {
        char removal[80];
        snprintf(removal, sizeof removal, "-%s", r->command);
        append_file_entry(removal, r->key, r->when);
    }
    apply();
    mark_dirty();
    schedule_rebuild();
}

static void on_field_activate(GtkEntry *e, gpointer data) {
    (void)data;
    commit_row(gtk_widget_get_parent(GTK_WIDGET(e)));
}

static void on_field_leave(GtkEventControllerFocus *c, gpointer data) {
    (void)data;
    GtkWidget *w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(c));
    commit_row(gtk_widget_get_parent(w));
}

static gboolean is_modifier(guint keyval) {
    switch (keyval) {
    case GDK_KEY_Control_L: case GDK_KEY_Control_R: case GDK_KEY_Shift_L: case GDK_KEY_Shift_R:
    case GDK_KEY_Alt_L: case GDK_KEY_Alt_R: case GDK_KEY_Super_L: case GDK_KEY_Super_R:
    case GDK_KEY_ISO_Level3_Shift: case GDK_KEY_Meta_L: case GDK_KEY_Meta_R:
        return TRUE;
    default:
        return FALSE;
    }
}

static void stop_recording(Row *r, GtkWidget *row) {
    r->recording = 0;
    GtkWidget *rec = g_object_get_data(G_OBJECT(row), "rec");
    if (gtk_toggle_button_get_active(GTK_TOGGLE_BUTTON(rec))) gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(rec), FALSE);
}

/* While recording, the presses go into the key field: one key, or a chord of two. Enter ends it, Escape cancels. */
static gboolean on_key_pressed(GtkEventControllerKey *c, guint keyval, guint code, GdkModifierType st, gpointer data) {
    (void)code; (void)data;
    GtkWidget *entry = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(c));
    GtkWidget *row = gtk_widget_get_parent(entry);
    Row *r = g_object_get_data(G_OBJECT(row), "row");
    if (!r || !r->recording) return FALSE;
    if (keyval == GDK_KEY_Escape) {
        gtk_editable_set_text(GTK_EDITABLE(entry), r->saved_key);
        stop_recording(r, row);
        return TRUE;
    }
    if (keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) {
        stop_recording(r, row);
        commit_row(row);
        return TRUE;
    }
    if (is_modifier(keyval)) return TRUE;
    const char *name = gdk_keyval_name(keyval);
    if (!name) return TRUE;
    char press[96] = "";
    if (st & GDK_CONTROL_MASK) strncat(press, "ctrl+", sizeof press - strlen(press) - 1);
    if (st & GDK_SHIFT_MASK) strncat(press, "shift+", sizeof press - strlen(press) - 1);
    if (st & GDK_ALT_MASK) strncat(press, "alt+", sizeof press - strlen(press) - 1);
    char lower[64];
    snprintf(lower, sizeof lower, "%s", name);
    for (char *p = lower; *p; p++) *p = (char)g_ascii_tolower(*p);
    strncat(press, lower, sizeof press - strlen(press) - 1);
    const char *now = gtk_editable_get_text(GTK_EDITABLE(entry));
    char text[200];
    snprintf(text, sizeof text, "%s%s%s", now, *now ? " " : "", press);
    gtk_editable_set_text(GTK_EDITABLE(entry), text);
    r->presses++;
    if (r->presses >= 2) {
        stop_recording(r, row);
        commit_row(row);
    }
    return TRUE;
}

static void on_record_toggled(GtkToggleButton *b, gpointer data) {
    (void)data;
    GtkWidget *row = gtk_widget_get_parent(GTK_WIDGET(b));
    Row *r = g_object_get_data(G_OBJECT(row), "row");
    GtkWidget *key_e = g_object_get_data(G_OBJECT(row), "key");
    if (!r || g_busy) return;
    if (gtk_toggle_button_get_active(b)) {
        snprintf(r->saved_key, sizeof r->saved_key, "%s", gtk_editable_get_text(GTK_EDITABLE(key_e)));
        gtk_editable_set_text(GTK_EDITABLE(key_e), "");
        r->recording = 1;
        r->presses = 0;
        set_status("Press the key (or two keys for a chord). Enter ends, Escape cancels.");
        gtk_widget_grab_focus(key_e);
    } else if (r->recording) {
        gtk_editable_set_text(GTK_EDITABLE(key_e), r->saved_key);
        r->recording = 0;
    }
}

static GtkWidget *icon_image(const char *const *names, int count) {
    GIcon *icon = g_themed_icon_new_from_names((char **)names, count);
    GtkWidget *img = gtk_image_new_from_gicon(icon);
    g_object_unref(icon);
    gtk_image_set_pixel_size(GTK_IMAGE(img), 14);
    return img;
}

static GtkWidget *icon_button(const char *const *names, int count, const char *tip) {
    GtkWidget *b = gtk_button_new();
    gtk_button_set_child(GTK_BUTTON(b), icon_image(names, count));
    gtk_widget_add_css_class(b, "flat");
    gtk_widget_set_tooltip_text(b, tip);
    return b;
}

static GtkWidget *entry(int width, const char *text, const char *placeholder) {
    GtkWidget *e = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(e), text);
    gtk_entry_set_placeholder_text(GTK_ENTRY(e), placeholder);
    gtk_widget_set_size_request(e, width, -1);
    /* the natural width is a few characters, not the whole text: a long rule must not widen the settings panel */
    gtk_editable_set_width_chars(GTK_EDITABLE(e), 12);
    g_object_set(e, "max-width-chars", 20, NULL);
    g_signal_connect(e, "activate", G_CALLBACK(on_field_activate), NULL);
    GtkEventController *leave = gtk_event_controller_focus_new();
    g_signal_connect(leave, "leave", G_CALLBACK(on_field_leave), NULL);
    gtk_widget_add_controller(e, leave);
    return e;
}

/* One rule: command, key, when, source, and delete. */
static GtkWidget *make_row(const char *command, const char *key, const char *when, int user, int user_index, int adding) {
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_widget_set_margin_top(row, 3);
    gtk_widget_set_margin_bottom(row, 3);
    Row *r = g_new0(Row, 1);
    snprintf(r->command, sizeof r->command, "%s", command);
    snprintf(r->key, sizeof r->key, "%s", key);
    snprintf(r->when, sizeof r->when, "%s", when);
    r->user = user;
    r->user_index = user_index;
    r->adding = adding;
    g_object_set_data_full(G_OBJECT(row), "row", r, g_free);

    GtkWidget *cmd = entry(170, command, "command");
    GtkWidget *key_e = entry(130, key, "key, e.g. ctrl+k ctrl+t");
    gtk_widget_add_css_class(key_e, "monospace");
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key_pressed), NULL);
    gtk_widget_add_controller(key_e, keys);
    static const char *const rec_icons[] = {"media-record-symbolic", "media-record"};
    GtkWidget *rec = gtk_toggle_button_new(); /* a toggle: pressed while recording */
    gtk_button_set_child(GTK_BUTTON(rec), icon_image(rec_icons, 2));
    gtk_widget_add_css_class(rec, "flat");
    gtk_widget_set_tooltip_text(rec, "Record the key");
    g_signal_connect(rec, "toggled", G_CALLBACK(on_record_toggled), NULL);
    GtkWidget *when_e = entry(160, when, "when, e.g. !terminalFocus");
    gtk_widget_set_hexpand(when_e, TRUE);

    GtkWidget *source = gtk_label_new(adding ? "new" : (user ? "user" : "default"));
    gtk_widget_add_css_class(source, "dim-label");
    static const char *const trash_icons[] = {"user-trash-symbolic", "edit-delete-symbolic", "window-close-symbolic"};
    GtkWidget *del = icon_button(trash_icons, 3, adding ? "Cancel the new rule" : (user ? "Delete this rule" : "Remove this built-in key (adds a removal rule)"));
    g_signal_connect(del, "clicked", G_CALLBACK(on_delete_row), NULL);

    gtk_box_append(GTK_BOX(row), cmd);
    gtk_box_append(GTK_BOX(row), key_e);
    gtk_box_append(GTK_BOX(row), rec);
    gtk_box_append(GTK_BOX(row), when_e);
    gtk_box_append(GTK_BOX(row), source);
    gtk_box_append(GTK_BOX(row), del);
    g_object_set_data(G_OBJECT(row), "cmd", cmd);
    g_object_set_data(G_OBJECT(row), "key", key_e);
    g_object_set_data(G_OBJECT(row), "when", when_e);
    g_object_set_data(G_OBJECT(row), "rec", rec);
    return row;
}

static gboolean rebuild_idle(gpointer data) {
    (void)data;
    g_rebuild_pending = 0;
    g_busy = 1;
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(g_rows))) gtk_box_remove(GTK_BOX(g_rows), child);
    int n = keys_rule_count();
    for (int i = 0; i < n; i++) {
        char command[64], key[96], when[192];
        int user = 0;
        if (keys_rule_at(i, command, sizeof command, key, sizeof key, when, sizeof when, &user) != 0) continue;
        int file_index = user ? file_index_of(command, key, when) : -1;
        gtk_box_append(GTK_BOX(g_rows), make_row(command, key, when, user, file_index, 0));
    }
    if (g_adding) gtk_box_append(GTK_BOX(g_rows), make_row("", "", "", 1, -1, 1));
    g_busy = 0;
    if (!g_dirty && !g_unreadable) set_status(n ? "Click a field to change it. Enter or leaving the field applies it." : "No shortcuts.");
    return G_SOURCE_REMOVE;
}

static void on_add(GtkButton *b, gpointer data) {
    (void)b; (void)data;
    if (g_adding) return;
    g_adding = 1;
    schedule_rebuild();
}

static void on_revert(GtkButton *b, gpointer data) {
    (void)b; (void)data;
    read_file();
    schedule_rebuild();
    set_status("Reverted to keybindings.json");
}

static void on_save(GtkButton *b, gpointer data) {
    (void)b; (void)data;
    /* a new rule that was not finished is left out of the file */
    if (g_adding) {
        g_adding = 0;
        schedule_rebuild();
    }
    save_file();
}

GtkWidget *shortcuts_widget(void) {
    if (g_root) return g_root;
    g_root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    GtkWidget *help = gtk_label_new(
        "when: a condition for the key. Names: terminalFocus, textInputFocus, fullscreenOn, floating, "
        "<panel>Shown, <panel>Pinned (e.g. dbxShown). Operators: ! && || == != and brackets.");
    gtk_label_set_wrap(GTK_LABEL(help), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(help), 90);
    gtk_label_set_xalign(GTK_LABEL(help), 0.0f);
    gtk_widget_add_css_class(help, "dim-label");
    gtk_box_append(GTK_BOX(g_root), help);

    /* the rules are not scrolled on their own: the settings page scrolls as a whole */
    g_rows = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(g_root), g_rows);

    GtkWidget *foot = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    g_status = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(g_status), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(g_status), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(g_status), 60);
    gtk_widget_set_hexpand(g_status, TRUE);
    gtk_widget_add_css_class(g_status, "dim-label");
    static const char *const add_icons[] = {"list-add-symbolic", "add"};
    GtkWidget *add = icon_button(add_icons, 2, "Add a shortcut");
    g_signal_connect(add, "clicked", G_CALLBACK(on_add), NULL);
    static const char *const revert_icons[] = {"document-revert-symbolic", "view-refresh-symbolic"};
    GtkWidget *revert = icon_button(revert_icons, 2, "Revert to keybindings.json");
    g_signal_connect(revert, "clicked", G_CALLBACK(on_revert), NULL);
    static const char *const save_icons[] = {"document-save-symbolic", "media-floppy-symbolic"};
    g_save_button = icon_button(save_icons, 2, "Save to keybindings.json");
    gtk_widget_set_sensitive(g_save_button, FALSE);
    g_signal_connect(g_save_button, "clicked", G_CALLBACK(on_save), NULL);
    gtk_box_append(GTK_BOX(foot), g_status);
    gtk_box_append(GTK_BOX(foot), add);
    gtk_box_append(GTK_BOX(foot), revert);
    gtk_box_append(GTK_BOX(foot), g_save_button);
    gtk_box_append(GTK_BOX(g_root), foot);
    return g_root;
}

void shortcuts_reload(void) {
    if (!g_dirty) read_file();
    rebuild_idle(NULL);
}
