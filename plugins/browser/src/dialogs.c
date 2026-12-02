/* Downloads, permission prompts, JavaScript dialogs, the file chooser, the right-click menu and page full screen. */
#include "browser_internal.h"

/* ---- downloads ---- */


GHashTable *downloads = NULL; /* download id -> DlRow, for the rows still shown */

void dl_row_update(DlRow *r, const char *text, double fraction) {
  gtk_label_set_text(GTK_LABEL(r->label), text);
  if (fraction >= 0) gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(r->bar), fraction);
}

DlRow *dl_row_for(guint64 id) { return downloads ? g_hash_table_lookup(downloads, &id) : NULL; }

/* The engine saves the file into the download folder; the row stays until the user closes it. */
void on_dl_close(GtkButton *b, gpointer data) {
  (void)b;
  DlRow *r = data;
  if (!r->path) engine_download_cancel(r->id); /* closing a running download stops it */
  g_hash_table_remove(downloads, &r->id);
  gtk_box_remove(GTK_BOX(downloads_box), r->row);
  g_free(r->path);
  g_free(r);
  if (!gtk_widget_get_first_child(downloads_box)) gtk_widget_set_visible(downloads_box, FALSE); /* no bubble without rows */
}

void on_dl_cancel(GtkButton *b, gpointer data) {
  (void)b;
  DlRow *r = data;
  r->cancelled = TRUE;
  engine_download_cancel(r->id);
}

void dl_launch(const char *path, gboolean folder) {
  char *target = folder ? g_path_get_dirname(path) : g_strdup(path);
  char *uri = g_filename_to_uri(target, NULL, NULL);
  if (uri) g_app_info_launch_default_for_uri(uri, NULL, NULL);
  g_free(uri);
  g_free(target);
}

void on_dl_open(GtkButton *b, gpointer data) { (void)b; DlRow *r = data; if (r->path) dl_launch(r->path, FALSE); }
void on_dl_folder(GtkButton *b, gpointer data) { (void)b; DlRow *r = data; if (r->path) dl_launch(r->path, TRUE); }

void on_download_started(void *user, guint64 id, const char *file_name) {
  (void)user;
  if (!downloads) downloads = g_hash_table_new(g_int64_hash, g_int64_equal);
  DlRow *r = g_new0(DlRow, 1);
  r->id = id;
  r->row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_add_css_class(r->row, "vb-dl");
  gtk_widget_set_valign(r->row, GTK_ALIGN_CENTER);
  char *text = g_strconcat("Downloading ", file_name && *file_name ? file_name : "file", NULL);
  r->label = gtk_label_new(text);
  g_free(text);
  gtk_label_set_xalign(GTK_LABEL(r->label), 0);
  gtk_widget_set_hexpand(r->label, TRUE);
  r->bar = gtk_progress_bar_new();
  gtk_widget_add_css_class(r->bar, "vb-loadbar");
  gtk_widget_set_size_request(r->bar, 120, -1);
  gtk_widget_set_valign(r->bar, GTK_ALIGN_CENTER);
  GtkWidget *close = gtk_button_new_from_icon_name("vb-close-symbolic");
  gtk_widget_add_css_class(close, "vb-icon");
  gtk_widget_set_tooltip_text(close, "Close");
  g_signal_connect(close, "clicked", G_CALLBACK(on_dl_close), r);
  r->cancel_btn = gtk_button_new_with_label("Cancel");
  gtk_widget_add_css_class(r->cancel_btn, "vb-dl-btn");
  g_signal_connect(r->cancel_btn, "clicked", G_CALLBACK(on_dl_cancel), r);
  r->open_btn = gtk_button_new_with_label("Open");
  gtk_widget_add_css_class(r->open_btn, "vb-dl-btn");
  gtk_widget_set_visible(r->open_btn, FALSE);
  g_signal_connect(r->open_btn, "clicked", G_CALLBACK(on_dl_open), r);
  r->folder_btn = gtk_button_new_with_label("Show in folder");
  gtk_widget_add_css_class(r->folder_btn, "vb-dl-btn");
  gtk_widget_set_visible(r->folder_btn, FALSE);
  g_signal_connect(r->folder_btn, "clicked", G_CALLBACK(on_dl_folder), r);
  gtk_box_append(GTK_BOX(r->row), r->label);
  gtk_box_append(GTK_BOX(r->row), r->bar);
  gtk_box_append(GTK_BOX(r->row), r->cancel_btn);
  gtk_box_append(GTK_BOX(r->row), r->open_btn);
  gtk_box_append(GTK_BOX(r->row), r->folder_btn);
  gtk_box_append(GTK_BOX(r->row), close);
  gtk_box_append(GTK_BOX(downloads_box), r->row);
  gtk_widget_set_visible(downloads_box, TRUE);
  g_hash_table_insert(downloads, &r->id, r);
}

void on_download_progress(void *user, guint64 id, gint64 received, gint64 total, const char *path) {
  (void)user; (void)received;
  DlRow *r = dl_row_for(id);
  if (!r) return;
  char *name = path ? g_path_get_basename(path) : g_strdup("download");
  if (total > 0) {
    double fraction = (double)received / (double)total;
    char *text = g_strdup_printf("%s  %.0f%%", name, fraction * 100.0);
    dl_row_update(r, text, fraction);
    g_free(text);
  }
  g_free(name);
}

void done_dl_free(gpointer p) {
  DoneDl *d = p;
  g_free(d->name);
  g_free(d->path);
  g_free(d);
}

void on_download_done(void *user, guint64 id, gboolean ok, const char *path) {
  (void)user;
  if (!done_downloads) done_downloads = g_ptr_array_new_with_free_func(done_dl_free);
  DoneDl *d = g_new0(DoneDl, 1);
  d->name = path ? g_path_get_basename(path) : g_strdup("download");
  d->path = path ? g_strdup(path) : NULL;
  d->ok = ok;
  d->when = g_get_real_time() / G_USEC_PER_SEC;
  g_ptr_array_add(done_downloads, d);
  DlRow *r = dl_row_for(id);
  if (!r) return;
  gtk_widget_set_visible(r->cancel_btn, FALSE);
  if (ok) {
    char *name = path ? g_path_get_basename(path) : g_strdup("download");
    char *text = g_strdup_printf("Saved %s", name);
    dl_row_update(r, text, 1.0);
    g_free(text);
    g_free(name);
    r->path = g_strdup(path ? path : "");
    gtk_widget_set_visible(r->bar, FALSE);
    gtk_widget_set_visible(r->open_btn, TRUE);
    gtk_widget_set_visible(r->folder_btn, TRUE);
  } else {
    dl_row_update(r, r->cancelled ? "Download cancelled" : "Download failed", -1);
    r->path = g_strdup(""); /* finished: closing needs no cancel */
    gtk_widget_set_visible(r->bar, FALSE);
  }
}

/* ---- permissions ---- */

/* An origin is a URL ("https://host") or a bare host. */
char *origin_host(const char *origin) {
  if (!origin || !*origin) return NULL;
  return strstr(origin, "://") ? host_of(origin) : g_strdup(origin);
}

/* A permission prompt is a bubble under the padlock, one at a time; "Remember" keeps the choice for the site. */
GQueue perm_queue = G_QUEUE_INIT;
PermReq *perm_cur = NULL;
GtkWidget *perm_pop = NULL, *perm_label = NULL, *perm_remember = NULL;

void perm_free(PermReq *r) { g_free(r->host); g_free(r->what); g_free(r); }

char *perm_list(const char *verb, EnginePermission kind) {
  return g_strdup_printf("perm-%s-%d", verb, (int)kind);
}

void perm_show_next(void) {
  if (perm_cur || g_queue_is_empty(&perm_queue) || !perm_pop) return;
  perm_cur = g_queue_pop_head(&perm_queue);
  char *msg = g_strdup_printf("%s wants to %s", perm_cur->host ? perm_cur->host : "This site", perm_cur->what);
  gtk_label_set_text(GTK_LABEL(perm_label), msg);
  g_free(msg);
  gtk_check_button_set_active(GTK_CHECK_BUTTON(perm_remember), FALSE);
  gtk_popover_popup(GTK_POPOVER(perm_pop));
}

void perm_answer(gboolean allow) {
  PermReq *r = perm_cur;
  if (!r) return;
  perm_cur = NULL;
  if (r->host && gtk_check_button_get_active(GTK_CHECK_BUTTON(perm_remember))) {
    char *l = perm_list(allow ? "allow" : "deny", r->kind);
    host_list_set(l, r->host, TRUE);
    g_free(l);
  }
  engine_permission_answer(r->id, allow);
  perm_free(r);
  gtk_popover_popdown(GTK_POPOVER(perm_pop));
  perm_show_next();
}
void on_perm_allow(GtkButton *b, gpointer d) { (void)b; (void)d; perm_answer(TRUE); }
void on_perm_block(GtkButton *b, gpointer d) { (void)b; (void)d; perm_answer(FALSE); }

void perm_build(void) {
  perm_pop = gtk_popover_new();
  gtk_widget_add_css_class(perm_pop, "vb-popover");
  gtk_popover_set_autohide(GTK_POPOVER(perm_pop), FALSE); /* it stays until it is answered */
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 10);
  gtk_widget_set_margin_start(box, 8);
  gtk_widget_set_margin_end(box, 8);
  gtk_widget_set_margin_top(box, 6);
  gtk_widget_set_margin_bottom(box, 6);
  perm_label = gtk_label_new("");
  gtk_label_set_wrap(GTK_LABEL(perm_label), TRUE);
  gtk_label_set_xalign(GTK_LABEL(perm_label), 0);
  gtk_label_set_max_width_chars(GTK_LABEL(perm_label), 40);
  perm_remember = gtk_check_button_new_with_label("Remember for this site");
  GtkWidget *btns = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_halign(btns, GTK_ALIGN_END);
  GtkWidget *block = gtk_button_new_with_label("Block");
  GtkWidget *allow = gtk_button_new_with_label("Allow");
  gtk_widget_add_css_class(allow, "suggested-action");
  g_signal_connect(block, "clicked", G_CALLBACK(on_perm_block), NULL);
  g_signal_connect(allow, "clicked", G_CALLBACK(on_perm_allow), NULL);
  gtk_box_append(GTK_BOX(btns), block);
  gtk_box_append(GTK_BOX(btns), allow);
  gtk_box_append(GTK_BOX(box), perm_label);
  gtk_box_append(GTK_BOX(box), perm_remember);
  gtk_box_append(GTK_BOX(box), btns);
  gtk_popover_set_child(GTK_POPOVER(perm_pop), box);
  gtk_widget_set_parent(perm_pop, lock_btn);
}

/* A page's notification (the Notification API, already allowed): the desktop shows it through the app. */
void on_notification(void *user, EngineView *v, const char *title, const char *body) {
  (void)user; (void)v;
  GApplication *app = g_application_get_default();
  if (!app) return;
  GNotification *n = g_notification_new(title && *title ? title : "Browser");
  if (body && *body) g_notification_set_body(n, body);
  g_application_send_notification(app, NULL, n);
  g_object_unref(n);
}

void on_permission(void *user, EngineView *v, EnginePermission kind, const char *origin, guint64 request_id) {
  (void)user; (void)v;
  const char *what = "use a feature";
  switch (kind) {
    case ENGINE_PERM_CAMERA: what = "use the camera"; break;
    case ENGINE_PERM_MICROPHONE: what = "use the microphone"; break;
    case ENGINE_PERM_GEOLOCATION: what = "know your location"; break;
    case ENGINE_PERM_NOTIFICATIONS: what = "show notifications"; break;
    case ENGINE_PERM_CLIPBOARD: what = "read the clipboard"; break;
    default: break;
  }
  char *h = origin_host(origin);
  if (h) { /* a choice remembered for the site answers at once */
    char *la = perm_list("allow", kind), *ld = perm_list("deny", kind);
    gboolean yes = host_list_has(la, h), no = host_list_has(ld, h);
    g_free(la); g_free(ld);
    if (yes || no) { engine_permission_answer(request_id, yes); g_free(h); return; }
  }
  PermReq *r = g_new0(PermReq, 1);
  r->id = request_id; r->kind = kind; r->host = h; r->what = g_strdup(what);
  g_queue_push_tail(&perm_queue, r);
  perm_show_next();
}

/* The page withdrew its question (it navigated away, or the tab closed). */
void on_permission_cancelled(void *user, EngineView *v, guint64 request_id) {
  (void)user; (void)v;
  if (perm_cur && perm_cur->id == request_id) {
    perm_free(perm_cur);
    perm_cur = NULL;
    if (perm_pop) gtk_popover_popdown(GTK_POPOVER(perm_pop));
    perm_show_next();
    return;
  }
  for (GList *l = perm_queue.head; l; l = l->next) {
    PermReq *r = l->data;
    if (r->id == request_id) { g_queue_delete_link(&perm_queue, l); perm_free(r); return; }
  }
}

/* ---- JavaScript dialogs ---- */


void on_dialog_answer(GObject *src, GAsyncResult *res, gpointer data) {
  DialogReq *r = data;
  GError *err = NULL;
  int choice = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(src), res, &err);
  g_clear_error(&err);
  engine_dialog_answer(r->id, r->kind == ENGINE_DIALOG_ALERT ? TRUE : choice == 1, NULL);
  g_free(r);
  g_object_unref(src);
}

/* prompt(): a small window with the message, an entry and Cancel / OK. */

void prompt_finish(PromptReq *r, gboolean ok) {
  if (r->answered) return;
  r->answered = TRUE;
  engine_dialog_answer(r->id, ok, ok ? gtk_editable_get_text(GTK_EDITABLE(r->entry)) : NULL);
  gtk_window_destroy(GTK_WINDOW(r->win));
}
void on_prompt_ok(GtkButton *b, gpointer d) { (void)b; prompt_finish(d, TRUE); }
void on_prompt_entry(GtkEntry *e, gpointer d) { (void)e; prompt_finish(d, TRUE); }
void on_prompt_cancel(GtkButton *b, gpointer d) { (void)b; prompt_finish(d, FALSE); }
gboolean on_prompt_close(GtkWindow *w, gpointer d) { (void)w; prompt_finish(d, FALSE); return TRUE; }
void on_prompt_destroy(GtkWidget *w, gpointer d) { (void)w; g_free(d); }

void show_prompt(const char *title, const char *message, const char *def, guint64 id) {
  PromptReq *r = g_new0(PromptReq, 1);
  r->id = id;
  r->win = gtk_window_new();
  gtk_window_set_title(GTK_WINDOW(r->win), title);
  gtk_window_set_modal(GTK_WINDOW(r->win), TRUE);
  gtk_window_set_resizable(GTK_WINDOW(r->win), FALSE);
  GtkRoot *root = panel ? gtk_widget_get_root(panel) : NULL;
  if (root) gtk_window_set_transient_for(GTK_WINDOW(r->win), GTK_WINDOW(root));
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 12);
  gtk_widget_set_margin_start(box, 18);
  gtk_widget_set_margin_end(box, 18);
  gtk_widget_set_margin_top(box, 16);
  gtk_widget_set_margin_bottom(box, 16);
  GtkWidget *label = gtk_label_new(message);
  gtk_label_set_wrap(GTK_LABEL(label), TRUE);
  gtk_label_set_xalign(GTK_LABEL(label), 0);
  gtk_label_set_max_width_chars(GTK_LABEL(label), 48);
  r->entry = gtk_entry_new();
  gtk_editable_set_text(GTK_EDITABLE(r->entry), def ? def : "");
  gtk_widget_set_size_request(r->entry, 320, -1);
  g_signal_connect(r->entry, "activate", G_CALLBACK(on_prompt_entry), r);
  GtkWidget *buttons = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
  gtk_widget_set_halign(buttons, GTK_ALIGN_END);
  GtkWidget *cancel = gtk_button_new_with_label("Cancel");
  GtkWidget *ok = gtk_button_new_with_label("OK");
  gtk_widget_add_css_class(ok, "suggested-action");
  g_signal_connect(cancel, "clicked", G_CALLBACK(on_prompt_cancel), r);
  g_signal_connect(ok, "clicked", G_CALLBACK(on_prompt_ok), r);
  gtk_box_append(GTK_BOX(buttons), cancel);
  gtk_box_append(GTK_BOX(buttons), ok);
  gtk_box_append(GTK_BOX(box), label);
  gtk_box_append(GTK_BOX(box), r->entry);
  gtk_box_append(GTK_BOX(box), buttons);
  gtk_window_set_child(GTK_WINDOW(r->win), box);
  g_signal_connect(r->win, "close-request", G_CALLBACK(on_prompt_close), r);
  g_signal_connect(r->win, "destroy", G_CALLBACK(on_prompt_destroy), r);
  gtk_window_present(GTK_WINDOW(r->win));
  gtk_widget_grab_focus(r->entry);
}

/* alert, confirm and the "leave site?" question: a native dialog headed "<host> says". */
void on_js_dialog(void *user, EngineView *v, EngineDialogKind kind, const char *origin, const char *message,
                         const char *def, guint64 id) {
  (void)user; (void)v;
  char *h = origin_host(origin);
  char *title = kind == ENGINE_DIALOG_UNLOAD ? g_strdup("Leave site?") : g_strdup_printf("%s says", h ? h : "This page");
  g_free(h);
  if (kind == ENGINE_DIALOG_PROMPT) {
    show_prompt(title, message, def, id);
    g_free(title);
    return;
  }
  GtkAlertDialog *dlg = gtk_alert_dialog_new("%s", title);
  g_free(title);
  gtk_alert_dialog_set_detail(dlg, kind == ENGINE_DIALOG_UNLOAD ? "Changes you made may not be saved." : message);
  static const char *alert_buttons[] = {"OK", NULL};
  static const char *confirm_buttons[] = {"Cancel", "OK", NULL};
  static const char *unload_buttons[] = {"Stay", "Leave", NULL};
  gtk_alert_dialog_set_buttons(dlg, kind == ENGINE_DIALOG_ALERT ? alert_buttons
                                    : kind == ENGINE_DIALOG_UNLOAD ? unload_buttons : confirm_buttons);
  gtk_alert_dialog_set_cancel_button(dlg, 0);
  gtk_alert_dialog_set_default_button(dlg, kind == ENGINE_DIALOG_ALERT ? 0 : 1);
  DialogReq *r = g_new0(DialogReq, 1);
  r->id = id;
  r->kind = kind;
  gtk_alert_dialog_choose(dlg, GTK_WINDOW(gtk_widget_get_root(panel)), NULL, on_dialog_answer, r);
}

/* ---- file chooser (<input type=file>) ---- */


void on_file_chosen(GObject *src, GAsyncResult *res, gpointer data) {
  FileReq *r = data;
  GtkFileDialog *dlg = GTK_FILE_DIALOG(src);
  GError *err = NULL;
  GFile *one = NULL;
  GListModel *many = NULL;
  switch (r->mode) {
    case ENGINE_FILE_OPEN: one = gtk_file_dialog_open_finish(dlg, res, &err); break;
    case ENGINE_FILE_OPEN_MULTIPLE: many = gtk_file_dialog_open_multiple_finish(dlg, res, &err); break;
    case ENGINE_FILE_FOLDER: one = gtk_file_dialog_select_folder_finish(dlg, res, &err); break;
    case ENGINE_FILE_SAVE: one = gtk_file_dialog_save_finish(dlg, res, &err); break;
  }
  if (err && g_getenv("VB_DEBUG")) g_printerr("file dialog: %s\n", err->message);
  g_clear_error(&err); /* cancelled: no files */
  GPtrArray *paths = g_ptr_array_new_with_free_func(g_free);
  if (one) {
    char *path = g_file_get_path(one);
    if (path) g_ptr_array_add(paths, path);
  }
  for (guint i = 0; many && i < g_list_model_get_n_items(many); i++) {
    GFile *f = g_list_model_get_item(many, i);
    char *path = g_file_get_path(f);
    if (path) g_ptr_array_add(paths, path);
    g_object_unref(f);
  }
  g_ptr_array_add(paths, NULL);
  engine_file_answer(r->id, (const char *const *)paths->pdata);
  g_ptr_array_free(paths, TRUE);
  if (one) g_object_unref(one);
  if (many) g_object_unref(many);
  g_free(r);
  g_object_unref(dlg);
}

void on_file_dialog(void *user, EngineView *v, EngineFileMode mode, const char *title, const char *def,
                           const char *const *exts, guint64 id) {
  (void)user; (void)v;
  if (g_getenv("VB_DEBUG")) g_printerr("file dialog requested (mode %d)\n", (int)mode);
  GtkFileDialog *dlg = gtk_file_dialog_new();
  if (title && *title) gtk_file_dialog_set_title(dlg, title);
  if (exts && *exts && mode != ENGINE_FILE_FOLDER) {
    GtkFileFilter *f = gtk_file_filter_new();
    gtk_file_filter_set_name(f, "Accepted files");
    for (const char *const *x = exts; *x; x++) {
      const char *e = *x + (**x == '.' ? 1 : 0);
      if (*e) gtk_file_filter_add_suffix(f, e);
    }
    GListStore *filters = g_list_store_new(GTK_TYPE_FILE_FILTER);
    g_list_store_append(filters, f);
    g_object_unref(f);
    gtk_file_dialog_set_filters(dlg, G_LIST_MODEL(filters));
    g_object_unref(filters);
  }
  if (mode == ENGINE_FILE_SAVE && def && *def) {
    char *base = g_path_get_basename(def);
    gtk_file_dialog_set_initial_name(dlg, base);
    g_free(base);
  }
  FileReq *r = g_new0(FileReq, 1);
  r->id = id;
  r->mode = mode;
  GtkWindow *parent = GTK_WINDOW(gtk_widget_get_root(panel));
  switch (mode) {
    case ENGINE_FILE_OPEN: gtk_file_dialog_open(dlg, parent, NULL, on_file_chosen, r); break;
    case ENGINE_FILE_OPEN_MULTIPLE: gtk_file_dialog_open_multiple(dlg, parent, NULL, on_file_chosen, r); break;
    case ENGINE_FILE_FOLDER: gtk_file_dialog_select_folder(dlg, parent, NULL, on_file_chosen, r); break;
    case ENGINE_FILE_SAVE: gtk_file_dialog_save(dlg, parent, NULL, on_file_chosen, r); break;
  }
}

/* ---- the page's right-click menu ---- */



void ctx_state_free(gpointer p) {
  CtxState *c = p;
  g_free(c->page_uri);
  g_free(c);
}

/* View source is the address view-source:URL in a new tab. */
void open_view_source(const char *uri, gboolean priv) {
  if (!uri || !*uri || uri_is_internal(uri)) return;
  char *src = g_strconcat("view-source:", uri, NULL);
  Tab *t = tab_new(src, priv, TRUE);
  if (t) t->source_uri = g_strdup(uri);
  g_free(src);
}

void on_ctx_item(GtkButton *b, gpointer d) {
  (void)d;
  CtxState *c = g_object_get_data(G_OBJECT(b), "ctx");
  int act = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "act"));
  const char *str = g_object_get_data(G_OBJECT(b), "str");
  GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
  if (pop) gtk_popover_popdown(GTK_POPOVER(pop));
  EngineView *v = c->view;
  GdkClipboard *cb = gtk_widget_get_clipboard(engine_view_widget(v));
  switch (act) {
    case CTX_BACK: engine_view_back(v); break;
    case CTX_FORWARD: engine_view_forward(v); break;
    case CTX_RELOAD: engine_view_reload(v); break;
    case CTX_OPEN_LINK:
    case CTX_OPEN_IMAGE: if (str) tab_new(str, c->priv, FALSE); break; /* in the background, as Chrome does */
    case CTX_COPY_LINK:
    case CTX_COPY_IMAGE: if (str) gdk_clipboard_set_text(cb, str); break;
    case CTX_SAVE_LINK:
    case CTX_SAVE_IMAGE: engine_view_download(v, str); break;
    case CTX_CUT: engine_view_edit(v, ENGINE_EDIT_CUT); break;
    case CTX_COPY: engine_view_edit(v, ENGINE_EDIT_COPY); break;
    case CTX_PASTE: engine_view_edit(v, ENGINE_EDIT_PASTE); break;
    case CTX_SELECT_ALL: engine_view_edit(v, ENGINE_EDIT_SELECT_ALL); break;
    case CTX_SEARCH: {
      if (!str) break;
      char *q = g_uri_escape_string(str, NULL, TRUE);
      char *url = g_strdup_printf(engine_template(), q);
      tab_new(url, c->priv, TRUE);
      g_free(url);
      g_free(q);
      break;
    }
    case CTX_SOURCE: open_view_source(c->page_uri, c->priv); break;
    case CTX_INSPECT: engine_view_devtools(v, c->x, c->y); break;
    default: break;
  }
}

void ctx_item(GtkWidget *box, CtxState *c, const char *label, int act, const char *str, gboolean enabled) {
  GtkWidget *b = gtk_button_new_with_label(label);
  GtkWidget *l = gtk_button_get_child(GTK_BUTTON(b));
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(l), 36);
  gtk_widget_add_css_class(b, "vb-menu-item");
  g_object_set_data(G_OBJECT(b), "ctx", c);
  g_object_set_data(G_OBJECT(b), "act", GINT_TO_POINTER(act));
  g_object_set_data_full(G_OBJECT(b), "str", g_strdup(str), g_free);
  gtk_widget_set_sensitive(b, enabled);
  g_signal_connect(b, "clicked", G_CALLBACK(on_ctx_item), NULL);
  gtk_box_append(GTK_BOX(box), b);
}

void ctx_sep(GtkWidget *box) {
  GtkWidget *s = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class(s, "vb-sep");
  gtk_box_append(GTK_BOX(box), s);
}

gboolean ctx_unparent_idle(gpointer data) {
  GtkWidget *w = data;
  if (gtk_widget_get_parent(w)) gtk_widget_unparent(w);
  g_object_unref(w);
  return G_SOURCE_REMOVE;
}

/* "closed" runs inside the popover's own signal: it goes away afterwards. */
void on_ctx_closed(GtkPopover *p, gpointer d) {
  (void)d;
  g_idle_add(ctx_unparent_idle, g_object_ref(p));
}

void on_context_menu(void *user, EngineView *v, const EngineContext *ctx) {
  Tab *t = user;
  if (!t || !ctx) return;
  CtxState *c = g_new0(CtxState, 1);
  c->view = v;
  c->priv = t->priv;
  c->page_uri = g_strdup(ctx->page_uri);
  c->x = ctx->x;
  c->y = ctx->y;
  GtkWidget *pop = gtk_popover_new();
  g_object_set_data_full(G_OBJECT(pop), "ctx", c, ctx_state_free);
  gtk_widget_add_css_class(pop, "vb-popover");
  gtk_popover_set_has_arrow(GTK_POPOVER(pop), FALSE);
  gtk_widget_set_halign(pop, GTK_ALIGN_START);
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_popover_set_child(GTK_POPOVER(pop), box);
  gtk_widget_set_parent(pop, engine_view_widget(v));
  GdkRectangle at = {(int)ctx->x, (int)ctx->y, 1, 1};
  gtk_popover_set_pointing_to(GTK_POPOVER(pop), &at);
  gboolean plain = !ctx->link_url && !ctx->image_url && !ctx->editable && !ctx->selection;
  if (ctx->link_url) {
    ctx_item(box, c, "Open link in new tab", CTX_OPEN_LINK, ctx->link_url, TRUE);
    ctx_item(box, c, "Copy link address", CTX_COPY_LINK, ctx->link_url, TRUE);
    ctx_item(box, c, "Save link as…", CTX_SAVE_LINK, ctx->link_url, TRUE);
    ctx_sep(box);
  }
  if (ctx->image_url) {
    ctx_item(box, c, "Open image in new tab", CTX_OPEN_IMAGE, ctx->image_url, TRUE);
    ctx_item(box, c, "Copy image address", CTX_COPY_IMAGE, ctx->image_url, TRUE);
    ctx_item(box, c, "Save image as…", CTX_SAVE_IMAGE, ctx->image_url, TRUE);
    ctx_sep(box);
  }
  if (ctx->editable) {
    ctx_item(box, c, "Cut", CTX_CUT, NULL, ctx->can_cut);
    ctx_item(box, c, "Copy", CTX_COPY, NULL, ctx->can_copy);
    ctx_item(box, c, "Paste", CTX_PASTE, NULL, ctx->can_paste);
    ctx_item(box, c, "Select all", CTX_SELECT_ALL, NULL, ctx->can_select_all);
    ctx_sep(box);
  } else if (ctx->selection) {
    ctx_item(box, c, "Copy", CTX_COPY, NULL, TRUE);
    char *short_sel = g_utf8_strlen(ctx->selection, -1) > 24
        ? g_strdup_printf("%.*s…", (int)(g_utf8_offset_to_pointer(ctx->selection, 24) - ctx->selection), ctx->selection)
        : g_strdup(ctx->selection);
    char *label = g_strdup_printf("Search for “%s”", short_sel);
    ctx_item(box, c, label, CTX_SEARCH, ctx->selection, TRUE);
    g_free(label);
    g_free(short_sel);
    ctx_sep(box);
  }
  if (plain) {
    ctx_item(box, c, "Back", CTX_BACK, NULL, engine_view_can_back(v));
    ctx_item(box, c, "Forward", CTX_FORWARD, NULL, engine_view_can_forward(v));
    ctx_item(box, c, "Reload", CTX_RELOAD, NULL, TRUE);
    ctx_sep(box);
  }
  gboolean internal = uri_is_internal(ctx->page_uri);
  ctx_item(box, c, "View page source", CTX_SOURCE, NULL, !internal);
  ctx_item(box, c, "Inspect", CTX_INSPECT, NULL, !internal);
  g_signal_connect(pop, "closed", G_CALLBACK(on_ctx_closed), NULL);
  gtk_popover_popup(GTK_POPOVER(pop));
}

/* ---- page full screen (a video's full screen button): the bars go, the page takes the panel ---- */

void set_bars_visible(gboolean on) {
  if (tabrow_widget) gtk_widget_set_visible(tabrow_widget, on);
  if (toolbar_widget) gtk_widget_set_visible(toolbar_widget, on);
  bm_apply();
  if (!on && find_bar) gtk_widget_set_visible(find_bar, FALSE);
}

void on_fullscreen_changed(void *user, EngineView *v, gboolean on) {
  Tab *t = user;
  if (on) {
    if (t != cur) { /* a page in the background cannot take the panel */
      engine_view_exit_fullscreen(v);
      return;
    }
    fullscreen_tab = t;
    set_bars_visible(FALSE);
  } else if (fullscreen_tab == t) {
    fullscreen_tab = NULL;
    set_bars_visible(TRUE);
  }
}

