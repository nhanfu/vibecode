/* The control socket that bin/browser-ctl (and Claude) use to drive the browser. */
#include "browser_internal.h"

/* ---- control socket: lets bin/browser-ctl (and Claude) drive the browser ----
 * A Unix socket in the plugin's data folder, owned by this user (mode 0600). One request per connection:
 *   request:  "<command> <argument, URL-encoded>\n"
 *   reply:    "ok <payload, URL-encoded>\n"  or  "err <message, URL-encoded>\n"
 * Commands: state, navigate, back, forward, reload, stop, text, eval, screenshot, tabs, newtab, closetab,
 * select, zoom, find, bookmark, history, and the rest of the list in bin/browser-ctl.
 * The page commands (see COMMANDS) act on the agent's own headless tab; the others act on the user's tabs.
 * Work runs on the GTK main loop: the JavaScript and the snapshot finish in callbacks, so nothing blocks. */

GSocketService *control = NULL;
char *control_path = NULL;


void client_free(Client *c) {
  g_object_unref(c->in);
  g_object_unref(c->conn);
  g_free(c);
}

void reply(Client *c, const char *status_word, const char *payload) {
  char *enc = g_uri_escape_string(payload ? payload : "", NULL, TRUE);
  char *line = g_strdup_printf("%s %s\n", status_word, enc);
  g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(c->conn)), line, strlen(line), NULL, NULL, NULL);
  g_free(line);
  g_free(enc);
  client_free(c);
}

void reply_err(Client *c, const char *message) { reply(c, "err", message); }

void on_js_done(void *user, const char *result, const char *error) {
  Client *c = user;
  if (error) reply_err(c, error);
  else reply(c, "ok", result ? result : "");
}

void on_snapshot_done(void *user, gboolean ok) {
  Client *c = user;
  char *path = g_object_get_data(G_OBJECT(c->conn), "snapshot-path");
  if (!ok) reply_err(c, "screenshot failed");
  else reply(c, "ok", path);
}

void vibe_plugin_set_theme(int dark);

/* The commands that work on a page: they go to the agent's headless tab, not to the tab the user reads. */
void cmd_state(Client *c, Tab *target, EngineView *v, const char *arg) {
  char *s = g_strdup_printf("%s\n%s\n%s\n%s\n%s", view_uri(v), view_title(v),
      engine_view_loading(v) ? "loading" : "idle",
      engine_view_can_back(v) ? "back" : "-", engine_view_can_forward(v) ? "forward" : "-");
  reply(c, "ok", s);
  g_free(s);
}

void cmd_navigate(Client *c, Tab *target, EngineView *v, const char *arg) {
  char *url = to_url(arg ? arg : "");
  if (!url) return reply_err(c, "empty address");
  tab_load(target, url);
  g_free(url);
  reply(c, "ok", "");
}

void cmd_back(Client *c, Tab *target, EngineView *v, const char *arg) {
  engine_view_back(v); reply(c, "ok", "");
}

void cmd_forward(Client *c, Tab *target, EngineView *v, const char *arg) {
  engine_view_forward(v); reply(c, "ok", "");
}

void cmd_reload(Client *c, Tab *target, EngineView *v, const char *arg) {
  engine_view_reload(v); reply(c, "ok", "");
}

void cmd_stop(Client *c, Tab *target, EngineView *v, const char *arg) {
  engine_view_stop(v); reply(c, "ok", "");
}

void cmd_text(Client *c, Tab *target, EngineView *v, const char *arg) {
  engine_view_eval(v, "document.body ? document.body.innerText : ''", on_js_done, c);
}

void cmd_eval(Client *c, Tab *target, EngineView *v, const char *arg) {
  engine_view_eval(v, arg ? arg : "", on_js_done, c);
}

void cmd_screenshot(Client *c, Tab *target, EngineView *v, const char *arg) {
  if (!arg || !*arg) return reply_err(c, "give a file path");
  g_object_set_data_full(G_OBJECT(c->conn), "snapshot-path", g_strdup(arg), g_free);
  engine_view_screenshot(v, arg, on_snapshot_done, c);
}

void cmd_tabs(Client *c, Tab *target, EngineView *v, const char *arg) {
  GString *o = g_string_new(NULL);
  for (guint i = 0; i < tabs->len; i++) {
    Tab *t = tab_at(i);
    char *title = title_or_url(t);
    g_string_append_printf(o, "%u\t%s\t%s\t%s\n", i, t == cur ? "*" : "-", tab_address(t), title);
    g_free(title);
  }
  reply(c, "ok", o->str);
  g_string_free(o, TRUE);
}

void cmd_newtab(Client *c, Tab *target, EngineView *v, const char *arg) {
  /* on the agent's tab: a new page there (the user's tabs are not touched; "privatetab" opens one for the user) */
  char *url = arg && *arg ? to_url(arg) : NULL;
  tab_load(target, url ? url : "vibe:newtab");
  g_free(url);
  reply(c, "ok", "");
}

void cmd_site(Client *c, Tab *target, EngineView *v, const char *arg) {
  /* "site ads on|off" blocks or allows ads here; "site js on|off" runs or stops JavaScript here. */
  char **w = g_strsplit(arg ? arg : "", " ", 2);
  char *h = host_of(view_uri(v));
  if (!w[0] || !w[1] || !h) {
    g_strfreev(w);
    g_free(h);
    return reply_err(c, "usage: site ads|js on|off (on a web page)");
  }
  gboolean on = g_strcmp0(w[1], "on") == 0;
  if (g_strcmp0(w[0], "ads") == 0) {
    host_list_set("allowed-hosts", h, !on);
  } else if (g_strcmp0(w[0], "js") == 0) {
    host_list_set("nojs-hosts", h, !on);
  } else {
    g_strfreev(w);
    g_free(h);
    return reply_err(c, "usage: site ads|js on|off");
  }
  g_strfreev(w);
  g_free(h);
  apply_site_all();
  engine_view_reload(v);
  sync_toolbar();
  reply(c, "ok", "");
}

void cmd_move(Client *c, Tab *target, EngineView *v, const char *arg) {
  /* "move FROM TO": the tab at FROM goes in front of the tab at TO (TO may equal the number of tabs) */
  char **w = g_strsplit(arg ? arg : "", " ", 2);
  guint from = w[0] ? (guint)g_ascii_strtoull(w[0], NULL, 10) : 0;
  guint to = w[0] && w[1] ? (guint)g_ascii_strtoull(w[1], NULL, 10) : 0;
  g_strfreev(w);
  if (from >= tabs->len || to > tabs->len) return reply_err(c, "no such tab");
  tab_move(tab_at(from), to);
  reply(c, "ok", "");
}

void cmd_privatetab(Client *c, Tab *target, EngineView *v, const char *arg) {
  char *url = arg && *arg ? to_url(arg) : NULL;
  tab_new(url, TRUE, TRUE);
  g_free(url);
  reply(c, "ok", "");
}

void cmd_closetab(Client *c, Tab *target, EngineView *v, const char *arg) {
  tab_close(cur);
  reply(c, "ok", "");
}

void cmd_select(Client *c, Tab *target, EngineView *v, const char *arg) {
  guint i = (guint)g_ascii_strtoull(arg ? arg : "", NULL, 10);
  if (i >= tabs->len) return reply_err(c, "no such tab");
  tab_select(tab_at(i));
  sync_toolbar();
  reply(c, "ok", "");
}

void cmd_zoom(Client *c, Tab *target, EngineView *v, const char *arg) {
  /* no argument only reports the level */
  gboolean change = TRUE;
  double delta = 0;
  if (g_strcmp0(arg, "in") == 0) delta = 0.1;
  else if (g_strcmp0(arg, "out") == 0) delta = -0.1;
  else if (g_strcmp0(arg, "reset") == 0) delta = 0;
  else change = FALSE;
  if (change) zoom_view(v, delta); /* the agent's page: no zoom button of the user changes */
  char *s = g_strdup_printf("%.2f", engine_view_zoom(v));
  reply(c, "ok", s);
  g_free(s);
}

/* the page's matches; the user's find bar is not touched */
void cmd_find(Client *c, Tab *target, EngineView *v, const char *arg) {
  engine_view_find(v, arg ? arg : "", TRUE);
  reply(c, "ok", "");
}

/* click X Y [right|middle], in page coordinates */
void cmd_click(Client *c, Tab *target, EngineView *v, const char *arg) {
  double x = 0, y = 0;
  char which[16] = "";
  if (!arg || sscanf(arg, "%lf %lf %15s", &x, &y, which) < 2) return reply_err(c, "usage: click X Y [right|middle]");
  engine_view_click(v, x, y, g_strcmp0(which, "right") == 0 ? 3 : g_strcmp0(which, "middle") == 0 ? 2 : 1);
  reply(c, "ok", "");
}

/* theme light|dark: as the app's theme setting would say */
void cmd_theme(Client *c, Tab *target, EngineView *v, const char *arg) {
  if (g_strcmp0(arg, "dark") != 0 && g_strcmp0(arg, "light") != 0) return reply_err(c, "usage: theme light|dark");
  vibe_plugin_set_theme(g_strcmp0(arg, "dark") == 0);
  reply(c, "ok", "");
}

/* type TEXT: as typed in the address bar, one character at a time */
void cmd_type(Client *c, Tab *target, EngineView *v, const char *arg) {
  gtk_widget_grab_focus(entry);
  gtk_editable_delete_text(GTK_EDITABLE(entry), 0, -1);
  bar_typing = TRUE;
  for (const char *p = arg ? arg : ""; *p; p = g_utf8_next_char(p)) {
    int pos = -1;
    gtk_editable_delete_selection(GTK_EDITABLE(entry));
    pos = gtk_editable_get_position(GTK_EDITABLE(entry));
    gtk_editable_insert_text(GTK_EDITABLE(entry), p, (int)(g_utf8_next_char(p) - p), &pos);
    gtk_editable_set_position(GTK_EDITABLE(entry), pos);
  }
  reply(c, "ok", "");
}

void cmd_devtools(Client *c, Tab *target, EngineView *v, const char *arg) {
  engine_view_devtools(v, 0, 0);
  reply(c, "ok", "");
}

void cmd_print(Client *c, Tab *target, EngineView *v, const char *arg) {
  print_page(target);
  reply(c, "ok", "");
}

/* the source shows on the agent's page, not in a new tab */
void cmd_viewsource(Client *c, Tab *target, EngineView *v, const char *arg) {
  char *src = g_strconcat("view-source:", view_uri(v), NULL);
  tab_load(target, src);
  g_free(src);
  reply(c, "ok", "");
}

/* the user's own page */
void cmd_bookmark(Client *c, Tab *target, EngineView *v, const char *arg) {
  on_star(NULL, NULL);
  reply(c, "ok", bookmark_exists(view_uri(cur->view)) ? "bookmarked" : "removed");
}

void cmd_history(Client *c, Tab *target, EngineView *v, const char *arg) {
  GString *o = g_string_new(NULL);
  GPtrArray *h = history_items();
  for (guint i = h->len; i-- > 0 && h->len - i <= 50;) {
    Item *it = g_ptr_array_index(h, i);
    g_string_append_printf(o, "%s\t%s\n", it->url, it->title);
  }
  reply(c, "ok", o->str);
  g_string_free(o, TRUE);
}

/* The commands the socket answers. A page command acts on the agent's own tab; the others on the user's tab. */
static const struct { const char *name; gboolean page; CommandFn run; } COMMANDS[] = {
    {"state", TRUE, cmd_state},
    {"navigate", TRUE, cmd_navigate},
    {"back", TRUE, cmd_back},
    {"forward", TRUE, cmd_forward},
    {"reload", TRUE, cmd_reload},
    {"stop", TRUE, cmd_stop},
    {"text", TRUE, cmd_text},
    {"eval", TRUE, cmd_eval},
    {"screenshot", TRUE, cmd_screenshot},
    {"tabs", FALSE, cmd_tabs},
    {"newtab", TRUE, cmd_newtab},
    {"site", TRUE, cmd_site},
    {"move", FALSE, cmd_move},
    {"privatetab", FALSE, cmd_privatetab},
    {"closetab", FALSE, cmd_closetab},
    {"select", FALSE, cmd_select},
    {"zoom", TRUE, cmd_zoom},
    {"find", TRUE, cmd_find},
    {"click", TRUE, cmd_click},
    {"theme", FALSE, cmd_theme},
    {"type", FALSE, cmd_type},
    {"devtools", TRUE, cmd_devtools},
    {"print", TRUE, cmd_print},
    {"viewsource", TRUE, cmd_viewsource},
    {"bookmark", FALSE, cmd_bookmark},
    {"history", FALSE, cmd_history},
};

void run_command(Client *c, const char *cmd, const char *arg) {
  for (size_t i = 0; i < sizeof COMMANDS / sizeof COMMANDS[0]; i++) {
    if (g_strcmp0(cmd, COMMANDS[i].name) != 0) continue;
    Tab *target = COMMANDS[i].page ? agent_tab() : cur;
    if (!target) return reply_err(c, "the browser is not open");
    COMMANDS[i].run(c, target, target->view, arg);
    return;
  }
  if (!cur) return reply_err(c, "the browser is not open");
  reply_err(c, "unknown command");
}

void on_line(GObject *src, GAsyncResult *res, gpointer data) {
  Client *c = data;
  GError *err = NULL;
  gsize len = 0;
  char *line = g_data_input_stream_read_line_finish(G_DATA_INPUT_STREAM(src), res, &len, &err);
  if (!line) {
    g_clear_error(&err);
    client_free(c);
    return;
  }
  char *sp = strchr(line, ' ');
  char *cmd = sp ? g_strndup(line, sp - line) : g_strdup(line);
  char *arg = sp ? g_uri_unescape_string(sp + 1, NULL) : g_strdup("");
  g_free(line);
  run_command(c, cmd, arg);
  g_free(cmd);
  g_free(arg);
}

gboolean on_incoming(GSocketService *service, GSocketConnection *conn, GObject *source, gpointer data) {
  (void)service; (void)source; (void)data;
  Client *c = g_new0(Client, 1);
  c->conn = g_object_ref(conn);
  c->in = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(conn)));
  g_data_input_stream_read_line_async(c->in, G_PRIORITY_DEFAULT, NULL, on_line, c);
  return TRUE;
}

void start_control(void) {
  const char *dir = browser_data_dir();
  if (!dir || control) return;
  control_path = g_build_filename(dir, "control.sock", NULL);
  unlink(control_path); /* a socket left by an earlier run */
  GSocketAddress *addr = g_unix_socket_address_new(control_path);
  control = g_socket_service_new();
  GError *err = NULL;
  if (!g_socket_listener_add_address(G_SOCKET_LISTENER(control), addr, G_SOCKET_TYPE_STREAM,
        G_SOCKET_PROTOCOL_DEFAULT, NULL, NULL, &err)) {
    fprintf(stderr, "browser: control socket not started: %s\n", err ? err->message : "?");
    g_clear_error(&err);
    g_object_unref(control);
    control = NULL;
  } else {
    chmod(control_path, 0600);
    g_signal_connect(control, "incoming", G_CALLBACK(on_incoming), NULL);
    g_socket_service_start(control);
  }
  g_object_unref(addr);
}

