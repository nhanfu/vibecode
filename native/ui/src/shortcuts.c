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

/* The widths of the fixed columns. The command and the when take the rest of the row, so a long text is cut with
 * "…" (the full text is in its tooltip) instead of widening the panel. */
#define KEY_W 104
#define SRC_W 52
#define ACT_W 60

/* The user's rules, as the file has them: the model the editor changes. */
static KeyEntry g_file[MAX_FILE];
static int g_file_count;
static int g_dirty;     /* edits not saved yet */
static int g_adding;    /* a new rule is being typed in the last row */
static int g_busy;     /* rows are being rebuilt: events from them are ignored */
static int g_rebuild_pending;
static int g_unreadable; /* the file could not be read or is not a rules array: saving would overwrite it */
static char g_query[64]; /* the search text: only the rules that contain it are shown */

static GtkWidget *g_root, *g_rows, *g_status, *g_save_button, *g_search;

/* One rule: its cells on a line of the grid, or its editor across the same line while the rule is being changed. */
typedef struct {
    GtkWidget *view[5];  /* the cells of the rule: command, key, when, source, actions (the grid's columns) */
    GtkWidget *editor;   /* the editor, across the same columns; shown instead of the cells while the rule changes */
    GtkWidget *e_cmd, *e_key, *e_when;            /* the fields of the editor */
    int shown;       /* the search text matches the rule */
    char command[64], key[96], when[192];         /* the rule as it is in force */
    int user;        /* the rule came from the user's file */
    int user_index;  /* its place in g_file, or -1 */
    int adding;      /* the new-rule row */
    int editing;     /* the editor is open */
    int recording;   /* the key field takes the presses */
    int presses;
    char saved_key[96];
} Row;

static GSList *g_row_list; /* the rows on screen: freed when they are rebuilt */

static void start_edit_row(Row *r);

/* The grid's columns, the same for the header and every rule, so the rules line up. */
enum { COL_CMD, COL_KEY, COL_WHEN, COL_SOURCE, COL_ACT, COL_COUNT };

static void set_status(const char *text) {
    gtk_label_set_text(GTK_LABEL(g_status), text);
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
    json_append_string(payload, text);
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

/* Shows the rule's cells, or its editor while it changes, and nothing when the search hides it. */
static void row_show(Row *r) {
    for (int i = 0; i < COL_COUNT; i++) gtk_widget_set_visible(r->view[i], r->shown && !r->editing);
    gtk_widget_set_visible(r->editor, r->shown && r->editing);
}

/* Closes the editor of a row and shows the rule as it is in force. */
static void exit_edit(Row *r) {
    r->editing = 0;
    r->recording = 0;
    gtk_widget_remove_css_class(r->e_cmd, "error");
    gtk_widget_remove_css_class(r->e_key, "error");
    gtk_widget_remove_css_class(r->e_when, "error");
    row_show(r);
    if (!g_dirty && !g_unreadable) set_status("Click the pencil, or double-click a rule, to change it");
}

static void cancel_edit(Row *r) {
    if (g_busy || !r->editing) return;
    if (r->adding) {
        g_adding = 0;
        schedule_rebuild();
        return;
    }
    exit_edit(r);
}

/* Reads the editor's fields and changes the file. Called when the editor is confirmed (Enter, or OK). */
static void commit_row(Row *r) {
    if (g_busy || !r->editing) return;
    char command[64], key[96], when[192];
    snprintf(command, sizeof command, "%s", r->adding ? gtk_editable_get_text(GTK_EDITABLE(r->e_cmd)) : r->command);
    snprintf(key, sizeof key, "%s", gtk_editable_get_text(GTK_EDITABLE(r->e_key)));
    snprintf(when, sizeof when, "%s", gtk_editable_get_text(GTK_EDITABLE(r->e_when)));

    gtk_widget_remove_css_class(r->e_cmd, "error");
    gtk_widget_remove_css_class(r->e_key, "error");
    gtk_widget_remove_css_class(r->e_when, "error");
    if (!command[0] || command[0] == '-') {
        gtk_widget_add_css_class(r->e_cmd, "error");
        set_status("A rule needs a command (its name, as in the list)");
        return;
    }
    if (!keys_check_key(key)) {
        gtk_widget_add_css_class(r->e_key, "error");
        set_status("The key is not one the editor can read (e.g. ctrl+shift+p, or a chord: ctrl+k ctrl+t)");
        return;
    }
    if (!keys_check_when(when)) {
        gtk_widget_add_css_class(r->e_when, "error");
        set_status("The when condition does not read (use names, ! && || == != and brackets)");
        return;
    }
    if (!r->adding && !strcmp(command, r->command) && !strcmp(key, r->key) && !strcmp(when, r->when)) {
        exit_edit(r);
        return;
    }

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
    r->editing = 0;
    apply();
    mark_dirty();
    schedule_rebuild();
}

static void on_delete_clicked(GtkButton *b, gpointer data) {
    (void)b;
    Row *r = data;
    if (g_busy) return;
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

/* Enter (or OK) with no key pressed keeps the key the rule had. */
static void confirm_edit(Row *r) {
    if (r->recording) {
        if (!r->presses) gtk_editable_set_text(GTK_EDITABLE(r->e_key), r->saved_key);
        r->recording = 0;
    }
    commit_row(r);
}

/* While the key field records, the presses go into it: one key, or a chord of two. Enter confirms, Escape cancels. */
static gboolean on_key_pressed(GtkEventControllerKey *c, guint keyval, guint code, GdkModifierType st, gpointer data) {
    (void)c; (void)code;
    Row *r = data;
    if (!r->recording) return FALSE;
    if (keyval == GDK_KEY_Escape) {
        cancel_edit(r);
        return TRUE;
    }
    if (keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) {
        confirm_edit(r);
        return TRUE;
    }
    if (keyval == GDK_KEY_Tab || keyval == GDK_KEY_ISO_Left_Tab) return FALSE;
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
    const char *now = gtk_editable_get_text(GTK_EDITABLE(r->e_key));
    char text[200];
    snprintf(text, sizeof text, "%s%s%s", now, *now ? " " : "", press);
    gtk_editable_set_text(GTK_EDITABLE(r->e_key), text);
    r->presses++;
    if (r->presses >= 2) confirm_edit(r);
    return TRUE;
}

/* The record button: the key field is cleared and takes the next presses. */
static void on_record_clicked(GtkButton *b, gpointer data) {
    (void)b;
    Row *r = data;
    if (g_busy || !r->editing) return;
    gtk_editable_set_text(GTK_EDITABLE(r->e_key), "");
    r->recording = 1;
    r->presses = 0;
    set_status("Press the key (or two keys for a chord). Enter confirms, Escape cancels.");
    gtk_widget_grab_focus(r->e_key);
}

static void on_ok_clicked(GtkButton *b, gpointer data) {
    (void)b;
    confirm_edit(data);
}

static void on_cancel_clicked(GtkButton *b, gpointer data) {
    (void)b;
    cancel_edit(data);
}

static void on_field_activate(GtkEntry *e, gpointer data) {
    (void)e;
    confirm_edit(data);
}

/* Escape in the command or when field cancels (the key field takes its own Escape first). */
static gboolean on_editor_key(GtkEventControllerKey *c, guint keyval, guint code, GdkModifierType st, gpointer data) {
    (void)c; (void)code; (void)st;
    if (keyval != GDK_KEY_Escape) return FALSE;
    cancel_edit(data);
    return TRUE;
}

/* Leaving the editor (a click elsewhere) cancels it, as VS Code's keybinding dialog does. */
static void on_editor_leave(GtkEventControllerFocus *c, gpointer data) {
    (void)c;
    cancel_edit(data);
}

/* A double-click on a rule opens its editor. */
static void on_view_pressed(GtkGestureClick *g, gint n_press, gdouble x, gdouble y, gpointer data) {
    (void)g; (void)x; (void)y;
    if (n_press == 2) start_edit_row(data);
}

static void on_edit_clicked(GtkButton *b, gpointer data) {
    (void)b;
    start_edit_row(data);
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

/* A text field of the editor: it takes the space it is given, and a short natural width. */
static GtkWidget *field(const char *placeholder) {
    GtkWidget *e = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(e), placeholder);
    gtk_editable_set_width_chars(GTK_EDITABLE(e), 8);
    g_object_set(e, "max-width-chars", 20, NULL);
    gtk_widget_set_hexpand(e, TRUE);
    return e;
}

/* A text cell of a row: a box of a fixed width (or the rest of the row), with its text cut with "…" when it is longer.
 * The box, not the label, takes the width: a label's natural width would otherwise set the column's. */
static GtkWidget *cell(const char *text, int width, gboolean monospace, gboolean dim) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    GtkWidget *l = gtk_label_new(text);
    gtk_label_set_xalign(GTK_LABEL(l), 0.0f);
    gtk_label_set_single_line_mode(GTK_LABEL(l), TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
    /* a monospace character is about 8 px: the fixed columns hold as many characters as their width */
    gtk_label_set_max_width_chars(GTK_LABEL(l), width > 0 ? width / 8 : 20);
    gtk_widget_set_hexpand(l, TRUE);
    gtk_widget_set_halign(l, GTK_ALIGN_START);
    if (monospace) gtk_widget_add_css_class(l, "monospace");
    if (dim) gtk_widget_add_css_class(l, "dim-label");
    gtk_box_append(GTK_BOX(box), l);
    if (width > 0) gtk_widget_set_size_request(box, width, -1);
    else gtk_widget_set_hexpand(box, TRUE);
    gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
    return box;
}

/* The editor: the command (a new rule only) and the key on the first line, the when and OK / Cancel on the second. */
static GtkWidget *build_editor(Row *r) {
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);

    GtkWidget *first = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    r->e_cmd = field("command");
    r->e_key = field("press a key, then Enter");
    gtk_widget_add_css_class(r->e_key, "monospace");
    static const char *const rec_icons[] = {"media-record-symbolic", "media-record"};
    GtkWidget *rec = icon_button(rec_icons, 2, "Record the key again");
    g_signal_connect(rec, "clicked", G_CALLBACK(on_record_clicked), r);
    gtk_box_append(GTK_BOX(first), r->e_cmd);
    gtk_box_append(GTK_BOX(first), r->e_key);
    gtk_box_append(GTK_BOX(first), rec);

    GtkWidget *second = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    r->e_when = field("when (optional), e.g. !terminalFocus");
    GtkWidget *ok = gtk_button_new_with_label("OK");
    gtk_widget_add_css_class(ok, "flat");
    GtkWidget *cancel = gtk_button_new_with_label("Cancel");
    gtk_widget_add_css_class(cancel, "flat");
    g_signal_connect(ok, "clicked", G_CALLBACK(on_ok_clicked), r);
    g_signal_connect(cancel, "clicked", G_CALLBACK(on_cancel_clicked), r);
    gtk_box_append(GTK_BOX(second), r->e_when);
    gtk_box_append(GTK_BOX(second), ok);
    gtk_box_append(GTK_BOX(second), cancel);

    gtk_box_append(GTK_BOX(box), first);
    gtk_box_append(GTK_BOX(box), second);

    g_signal_connect(r->e_cmd, "activate", G_CALLBACK(on_field_activate), r);
    g_signal_connect(r->e_when, "activate", G_CALLBACK(on_field_activate), r);
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key_pressed), r);
    gtk_widget_add_controller(r->e_key, keys);
    GtkEventController *esc = gtk_event_controller_key_new();
    g_signal_connect(esc, "key-pressed", G_CALLBACK(on_editor_key), r);
    gtk_widget_add_controller(box, esc);
    GtkEventController *leave = gtk_event_controller_focus_new();
    g_signal_connect(leave, "leave", G_CALLBACK(on_editor_leave), r);
    gtk_widget_add_controller(box, leave);
    return box;
}

/* Opens the editor of a rule: the key is recorded from the next press (Enter keeps the old one). */
static void start_edit_row(Row *r) {
    if (g_busy || r->editing) return;
    r->editing = 1;
    snprintf(r->saved_key, sizeof r->saved_key, "%s", r->key);
    gtk_editable_set_text(GTK_EDITABLE(r->e_cmd), r->adding ? "" : r->command);
    gtk_editable_set_editable(GTK_EDITABLE(r->e_cmd), r->adding);
    gtk_editable_set_text(GTK_EDITABLE(r->e_key), "");
    gtk_editable_set_text(GTK_EDITABLE(r->e_when), r->when);
    r->recording = 1;
    r->presses = 0;
    row_show(r);
    set_status("Press the key (or two keys for a chord). Enter confirms, Escape cancels.");
    gtk_widget_grab_focus(r->adding ? r->e_cmd : r->e_key);
}

/* One rule, on the grid's line `top`: its cells (the command, key, when, source and the edit and delete buttons) and
 * its editor, which takes the cells' place while the rule changes. */
static Row *make_row(GtkWidget *grid, int top, const char *command, const char *key, const char *when, int user, int user_index, int adding) {
    Row *r = g_new0(Row, 1);
    snprintf(r->command, sizeof r->command, "%s", command);
    snprintf(r->key, sizeof r->key, "%s", key);
    snprintf(r->when, sizeof r->when, "%s", when);
    r->user = user;
    r->user_index = user_index;
    r->adding = adding;
    r->shown = 1;

    GtkWidget *actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(actions, ACT_W, -1);
    static const char *const edit_icons[] = {"document-edit-symbolic", "text-editor-symbolic"};
    GtkWidget *edit = icon_button(edit_icons, 2, "Change this shortcut (or double-click it)");
    g_signal_connect(edit, "clicked", G_CALLBACK(on_edit_clicked), r);
    static const char *const trash_icons[] = {"user-trash-symbolic", "edit-delete-symbolic", "window-close-symbolic"};
    GtkWidget *del = icon_button(trash_icons, 3, adding ? "Cancel the new shortcut" : (user ? "Delete this shortcut" : "Remove this built-in key (adds a removal rule)"));
    g_signal_connect(del, "clicked", G_CALLBACK(on_delete_clicked), r);
    gtk_box_append(GTK_BOX(actions), edit);
    gtk_box_append(GTK_BOX(actions), del);

    r->view[COL_CMD] = cell(command, 0, FALSE, FALSE);
    r->view[COL_KEY] = cell(key, KEY_W, TRUE, FALSE);
    gtk_widget_add_css_class(gtk_widget_get_first_child(r->view[COL_KEY]), "keycap"); /* drawn as a key cap */
    r->view[COL_WHEN] = cell(when, 0, FALSE, TRUE);
    r->view[COL_SOURCE] = cell(adding ? "new" : (user ? "user" : "default"), SRC_W, FALSE, TRUE);
    r->view[COL_ACT] = actions;
    gtk_widget_set_tooltip_text(r->view[COL_CMD], command);
    gtk_widget_set_tooltip_text(r->view[COL_KEY], key);
    gtk_widget_set_tooltip_text(r->view[COL_WHEN], when);
    for (int i = 0; i < COL_COUNT; i++) gtk_grid_attach(GTK_GRID(grid), r->view[i], i, top, 1, 1);

    /* a double-click on the cells (not the buttons) opens the editor */
    for (int i = COL_CMD; i <= COL_SOURCE; i++) {
        GtkGesture *click = gtk_gesture_click_new();
        g_signal_connect(click, "pressed", G_CALLBACK(on_view_pressed), r);
        gtk_widget_add_controller(r->view[i], GTK_EVENT_CONTROLLER(click));
    }

    r->editor = build_editor(r);
    gtk_grid_attach(GTK_GRID(grid), r->editor, 0, top, COL_COUNT, 1);
    /* the caller opens the editor of a new rule (start_edit_row): until then the row shows nothing */
    row_show(r);
    return r;
}

/* What a `when` clause can read: the tooltip of the When column title (the editor has no line for it). */
#define WHEN_HELP "when: a condition for the key, e.g. terminalFocus or !textInputFocus. Names: terminalFocus, " \
    "textInputFocus, fullscreenOn, floating, <panel>Shown, <panel>Pinned. Operators: ! && || == != and brackets."

/* The column titles, on the grid's first line. */
static void header_row(GtkWidget *grid) {
    gtk_grid_attach(GTK_GRID(grid), cell("Command", 0, FALSE, TRUE), COL_CMD, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), cell("Keybinding", KEY_W, FALSE, TRUE), COL_KEY, 0, 1, 1);
    GtkWidget *when = cell("When", 0, FALSE, TRUE);
    gtk_widget_set_tooltip_text(when, WHEN_HELP);
    gtk_grid_attach(GTK_GRID(grid), when, COL_WHEN, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), cell("Source", SRC_W, FALSE, TRUE), COL_SOURCE, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), gtk_label_new(""), COL_ACT, 0, 1, 1);
}

/* Case-insensitive: does `text` contain `needle`? An empty needle matches. */
static gboolean contains_ci(const char *text, const char *needle) {
    if (!*needle) return TRUE;
    size_t n = strlen(needle);
    for (const char *p = text; *p; p++) {
        size_t i = 0;
        while (i < n && p[i] && g_ascii_tolower(p[i]) == g_ascii_tolower(needle[i])) i++;
        if (i == n) return TRUE;
    }
    return FALSE;
}

/* Shows the rules that match the search text. The new rule is always shown. */
static void apply_filter(void) {
    for (GSList *l = g_row_list; l; l = l->next) {
        Row *r = l->data;
        if (r->adding) continue;
        r->shown = contains_ci(r->command, g_query) || contains_ci(r->key, g_query) || contains_ci(r->when, g_query);
        row_show(r);
    }
}

static void on_query_changed(GtkSearchEntry *e, gpointer data) {
    (void)data;
    snprintf(g_query, sizeof g_query, "%s", gtk_editable_get_text(GTK_EDITABLE(e)));
    apply_filter();
}

static void row_free(gpointer p) {
    g_free(p);
}

static gboolean rebuild_idle(gpointer data) {
    (void)data;
    g_rebuild_pending = 0;
    g_busy = 1;
    GtkWidget *child;
    while ((child = gtk_widget_get_first_child(g_rows))) gtk_grid_remove(GTK_GRID(g_rows), child);
    g_slist_free_full(g_row_list, row_free);
    g_row_list = NULL;
    header_row(g_rows);
    int top = 1;

    int n = keys_rule_count();
    for (int i = 0; i < n; i++) {
        char command[64], key[96], when[192];
        int user = 0;
        if (keys_rule_at(i, command, sizeof command, key, sizeof key, when, sizeof when, &user) != 0) continue;
        int file_index = user ? file_index_of(command, key, when) : -1;
        Row *r = make_row(g_rows, top++, command, key, when, user, file_index, 0);
        g_row_list = g_slist_append(g_row_list, r);
    }
    Row *fresh = NULL;
    if (g_adding) {
        fresh = make_row(g_rows, top++, "", "", "", 1, -1, 1);
        g_row_list = g_slist_append(g_row_list, fresh);
    }
    g_busy = 0;
    apply_filter();
    /* the new rule is typed at once, as VS Code's "+" opens its editor */
    if (fresh) start_edit_row(fresh);
    if (!g_dirty && !g_unreadable) set_status(n ? "Click the pencil, or double-click a rule, to change it" : "No shortcuts.");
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

    /* one toolbar, as in VS Code's editor: the search, then the actions */
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    g_search = gtk_search_entry_new();
    gtk_search_entry_set_placeholder_text(GTK_SEARCH_ENTRY(g_search), "Type to search in keybindings");
    gtk_widget_set_hexpand(g_search, TRUE);
    g_signal_connect(g_search, "search-changed", G_CALLBACK(on_query_changed), NULL);
    gtk_box_append(GTK_BOX(bar), g_search);
    static const char *const add_icons[] = {"list-add-symbolic", "add"};
    GtkWidget *add = icon_button(add_icons, 2, "Add Keybinding");
    g_signal_connect(add, "clicked", G_CALLBACK(on_add), NULL);
    static const char *const revert_icons[] = {"document-revert-symbolic", "view-refresh-symbolic"};
    GtkWidget *revert = icon_button(revert_icons, 2, "Revert to keybindings.json");
    g_signal_connect(revert, "clicked", G_CALLBACK(on_revert), NULL);
    static const char *const save_icons[] = {"document-save-symbolic", "media-floppy-symbolic"};
    g_save_button = icon_button(save_icons, 2, "Save to keybindings.json");
    gtk_widget_set_sensitive(g_save_button, FALSE);
    g_signal_connect(g_save_button, "clicked", G_CALLBACK(on_save), NULL);
    gtk_box_append(GTK_BOX(bar), add);
    gtk_box_append(GTK_BOX(bar), revert);
    gtk_box_append(GTK_BOX(bar), g_save_button);
    gtk_box_append(GTK_BOX(g_root), bar);

    /* the rules (and their column titles) are one grid, so every column lines up; the settings page scrolls as a whole */
    g_rows = gtk_grid_new();
    gtk_grid_set_column_spacing(GTK_GRID(g_rows), 8);
    gtk_grid_set_row_spacing(GTK_GRID(g_rows), 4);
    gtk_box_append(GTK_BOX(g_root), g_rows);

    g_status = gtk_label_new("");
    gtk_label_set_xalign(GTK_LABEL(g_status), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(g_status), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(g_status), 40);
    gtk_label_set_single_line_mode(GTK_LABEL(g_status), TRUE);
    gtk_widget_add_css_class(g_status, "dim-label");
    gtk_box_append(GTK_BOX(g_root), g_status);
    return g_root;
}

void shortcuts_reload(void) {
    if (!g_dirty) read_file();
    rebuild_idle(NULL);
}
