/* The tab shapes: drawn with cairo, so the active tab joins the toolbar. */
#include "browser_internal.h"

/* ---- tab shapes: drawn with cairo, so the active tab joins the toolbar with concave feet ---- */

void set_hex_a(cairo_t *cr, const char *hex, double a) {
  unsigned r = 0, g = 0, b = 0;
  if (sscanf(hex + 1, "%2x%2x%2x", &r, &g, &b) == 3) cairo_set_source_rgba(cr, r / 255.0, g / 255.0, b / 255.0, a);
}

void set_hex(cairo_t *cr, const char *hex) {
  unsigned r = 0, g = 0, b = 0;
  if (sscanf(hex + 1, "%2x%2x%2x", &r, &g, &b) == 3) cairo_set_source_rgb(cr, r / 255.0, g / 255.0, b / 255.0);
}

const char *tab_color(const char *light, const char *dark) { return look_dark ? dark : light; }

gboolean tab_fade_step(GtkWidget *widget, GdkFrameClock *clock, gpointer data) {
  (void)clock;
  Tab *t = data;
  double target = t->active ? 1.0 : 0.0;
  double step = 16.0 / 120.0; /* about 120 ms at 60 frames per second */
  if (t->sel_mix < target) t->sel_mix = MIN(target, t->sel_mix + step);
  else if (t->sel_mix > target) t->sel_mix = MAX(target, t->sel_mix - step);
  gtk_widget_queue_draw(widget);
  if (t->sel_mix == target) {
    t->sel_tick = 0;
    return G_SOURCE_REMOVE;
  }
  return G_SOURCE_CONTINUE;
}

void tab_start_fade(Tab *t) {
  if (t->sel_tick == 0) t->sel_tick = gtk_widget_add_tick_callback(t->shape, tab_fade_step, t, NULL);
}

void draw_tab(GtkDrawingArea *area, cairo_t *cr, int w, int h, gpointer data) {
  (void)area;
  Tab *t = data;
  /* A narrow tab (a pinned one, or many tabs) scales the shape down so the curves still fit. The feet take a tenth of
   * the width each (not a fifth): a pinned tab of 36 px keeps a body of about 30 px, not 22. */
  const double f = MIN((double)tab_foot, w * 0.1);
  const double r = MIN((double)tab_radius, (w - 2 * f) / 2.0);
  if (t->sel_mix > 0.0) {
    set_hex_a(cr, tab_color("#ffffff", "#35363a"), t->sel_mix);
    cairo_move_to(cr, 0, h);
    cairo_arc_negative(cr, 0, h - f, f, 0.5 * M_PI, 0);            /* left foot: a concave quarter circle */
    cairo_line_to(cr, f, r);
    cairo_arc(cr, f + r, r, r, M_PI, 1.5 * M_PI);                  /* top left corner */
    cairo_line_to(cr, w - f - r, 0);
    cairo_arc(cr, w - f - r, r, r, 1.5 * M_PI, 2 * M_PI);          /* top right corner */
    cairo_line_to(cr, w - f, h - f);
    cairo_arc_negative(cr, w, h - f, f, M_PI, 0.5 * M_PI);         /* right foot */
    cairo_close_path(cr);
    cairo_fill(cr);
  }
  if (t->hovered && t->sel_mix < 1.0) { /* the same body without the feet */
    set_hex_a(cr, tab_color("#d2d6dc", "#2d2e31"), 1.0 - t->sel_mix);
    cairo_new_sub_path(cr);
    cairo_arc(cr, f + r, r, r, M_PI, 1.5 * M_PI);
    cairo_arc(cr, w - f - r, r, r, 1.5 * M_PI, 2 * M_PI);
    cairo_line_to(cr, w - f, h);
    cairo_line_to(cr, f, h);
    cairo_close_path(cr);
    cairo_fill(cr);
  }
  if (t->drop_edge) { /* where the dragged tab would go */
    set_hex(cr, tab_color("#1a73e8", "#8ab4f8"));
    cairo_rectangle(cr, t->drop_edge == 1 ? 0 : w - 3, h * 0.18, 3, h * 0.64);
    cairo_fill(cr);
  }
  if (t->sep_right) {
    set_hex(cr, tab_color("#c4c7cc", "#5f6368"));
    cairo_rectangle(cr, w - 1, h * 0.28, 1, h * 0.44);
    cairo_fill(cr);
  }
}

void tab_redraw_all(void) {
  for (guint i = 0; tabs && i < tabs->len; i++) gtk_widget_queue_draw(tab_at(i)->shape);
}

/* Which tabs are active or hovered decides the separators: none next to an active or hovered tab. */
void refresh_tab_flags(void) {
  for (guint i = 0; tabs && i < tabs->len; i++) {
    Tab *t = tab_at(i);
    gboolean was = t->active;
    t->active = (t == cur);
    if (t->active != was) tab_start_fade(t);
    gtk_widget_set_opacity(t->close_btn, !t->pinned && (t->active || t->hovered) ? 1.0 : 0.0);
    if (t->active) gtk_widget_add_css_class(t->tabw, "vb-tab-active");
    else gtk_widget_remove_css_class(t->tabw, "vb-tab-active");
  }
  for (guint i = 0; tabs && i < tabs->len; i++) {
    Tab *t = tab_at(i);
    gboolean next_hot = FALSE;
    if (i + 1 < tabs->len) {
      Tab *n = tab_at(i + 1);
      next_hot = n->active || n->hovered;
    }
    t->sep_right = i + 1 < tabs->len && !(t->active || t->hovered || next_hot);
  }
  tab_redraw_all();
}

/* Tabs share the strip's width: each is between 80 and 240 px, and the strip scrolls when they do not fit. */
void relayout_tabs(void) {
  if (!tabrow_widget || !tabs || tabs->len == 0) return;
  int avail = gtk_widget_get_width(tabrow_widget) - tab_space;
  if (avail <= 0) return;
  int pinned = 0;
  for (guint i = 0; i < tabs->len; i++) if (tab_at(i)->pinned) pinned++;
  int rest = (int)tabs->len - pinned;
  int w = rest > 0 ? (avail - pinned * pin_width) / rest : 0;
  if (w > 240) w = 240;
  if (w < 40) w = 40; /* icon-only tabs: the strip keeps every tab in view until about 40 px */
  for (guint i = 0; i < tabs->len; i++) {
    Tab *t = tab_at(i);
    gtk_widget_set_size_request(t->shape, t->pinned ? pin_width : w, 32);
    gtk_widget_set_visible(t->toggle_label, !t->pinned && w >= 110);
    if (!t->pinned) { /* a narrow tab keeps its icon alone, centred, and has no room for a close button */
      gboolean narrow = w < 80;
      gtk_widget_set_halign(t->strip_box, narrow ? GTK_ALIGN_CENTER : GTK_ALIGN_FILL);
      gtk_widget_set_margin_start(t->strip_box, narrow ? 0 : tab_pad);
      gtk_widget_set_margin_end(t->strip_box, narrow ? 0 : tab_pad);
      gtk_widget_set_visible(t->close_btn, !narrow);
    }
  }
}

void on_tab_enter(GtkEventControllerMotion *m, double x, double y, gpointer data) {
  (void)m; (void)x; (void)y;
  Tab *t = data;
  t->hovered = TRUE;
  refresh_tab_flags();
}

void on_tab_leave(GtkEventControllerMotion *m, gpointer data) {
  (void)m;
  Tab *t = data;
  t->hovered = FALSE;
  refresh_tab_flags();
}

/* Loading: the spinner replaces the favicon while the page loads. */
void tab_update_loading(Tab *t) {
  gboolean loading = engine_view_loading(t->view);
  gtk_widget_set_visible(t->icon, !loading);
  gtk_widget_set_visible(t->spinner, loading);
  gtk_spinner_set_spinning(GTK_SPINNER(t->spinner), loading);
}

GdkContentProvider *tab_drag_prepare(GtkDragSource *src, double x, double y, gpointer data) {
  (void)src; (void)x; (void)y;
  Tab *t = data;
  GValue v = G_VALUE_INIT;
  g_value_init(&v, G_TYPE_STRING);
  g_value_take_string(&v, g_strdup_printf("%p", (void *)t));
  GdkContentProvider *p = gdk_content_provider_new_for_value(&v);
  g_value_unset(&v);
  return p;
}

gboolean tab_valid(Tab *t) {
  for (guint i = 0; tabs && i < tabs->len; i++) if (tab_at(i) == t) return TRUE;
  return FALSE;
}

/* `to` is the insertion index in the current list (0 .. n): the tab goes in front of tabs[to]. Pinned tabs stay in
 * front of the others: a pinned tab cannot go past them, and another tab cannot go in among them. */
void tab_move(Tab *t, guint to) {
  guint from = 0, pinned = 0;
  for (guint i = 0; i < tabs->len; i++) {
    if (tab_at(i) == t) from = i;
    if (tab_at(i)->pinned) pinned++;
  }
  if (t->pinned) { if (to > pinned) to = pinned; }
  else if (to < pinned) to = pinned;
  if (from == to || from + 1 == to) return;
  if (to > from) to--;
  g_ptr_array_remove_index(tabs, from);
  g_ptr_array_insert(tabs, (gint)to, t);
  GtkWidget *before = to == 0 ? NULL : tab_at(to - 1)->tabw;
  gtk_box_reorder_child_after(GTK_BOX(strip), t->tabw, before);
  refresh_tab_flags();
}

/* The index a tab dropped at x (in the tab row's coordinates) would take. */
guint strip_target_at(double x, double y) {
  graphene_point_t at = GRAPHENE_POINT_INIT((float)x, (float)y), at_strip;
  if (gtk_widget_compute_point(tabrow_widget, strip, &at, &at_strip)) x = at_strip.x;
  guint target = 0;
  for (guint i = 0; i < tabs->len; i++) {
    GtkWidget *w = tab_at(i)->tabw;
    graphene_point_t p = GRAPHENE_POINT_INIT(0, 0), out;
    if (gtk_widget_compute_point(w, strip, &p, &out) && x > out.x + gtk_widget_get_width(w) / 2.0) target = i + 1;
  }
  return target;
}

void drop_marker_clear(void) {
  for (guint i = 0; tabs && i < tabs->len; i++) {
    Tab *t = tab_at(i);
    if (t->drop_edge) { t->drop_edge = 0; if (t->shape) gtk_widget_queue_draw(t->shape); }
  }
}

GdkDragAction on_strip_motion(GtkDropTarget *dt, double x, double y, gpointer data) {
  (void)dt; (void)data;
  if (!tabs || tabs->len == 0) return 0;
  guint target = strip_target_at(x, y);
  drop_marker_clear();
  Tab *m = target < tabs->len ? tab_at(target) : tab_at(tabs->len - 1);
  m->drop_edge = target < tabs->len ? 1 : 2;
  if (m->shape) gtk_widget_queue_draw(m->shape);
  return GDK_ACTION_MOVE;
}

void on_strip_leave(GtkDropTarget *dt, gpointer data) { (void)dt; (void)data; drop_marker_clear(); }

void tab_drag_begin(GtkDragSource *src, GdkDrag *drag, gpointer data) {
  (void)drag;
  Tab *t = data;
  GdkPaintable *pt = gtk_widget_paintable_new(t->tabw); /* the tab itself follows the pointer */
  gtk_drag_source_set_icon(src, pt, gtk_widget_get_width(t->tabw) / 2, gtk_widget_get_height(t->tabw) / 2);
  g_object_unref(pt);
}

gboolean on_strip_drop(GtkDropTarget *dt, const GValue *value, double x, double y, gpointer data) {
  (void)dt; (void)y; (void)data;
  if (!G_VALUE_HOLDS_STRING(value)) return FALSE;
  /* Any text can be dropped here (a selection from a page, a link): only the address of one of our tabs counts. */
  Tab *t = (Tab *)(gsize)g_ascii_strtoull(g_value_get_string(value), NULL, 16);
  if (!tab_valid(t)) return FALSE;
  drop_marker_clear();
  tab_move(t, strip_target_at(x, y));
  return TRUE;
}

/* target=_blank and window.open: the page's new window opens as a tab. */
gboolean popup_note_clear(gpointer data) {
  (void)data;
  if (status && g_str_has_prefix(gtk_label_get_text(GTK_LABEL(status)), "Popup blocked")) set_status("");
  return G_SOURCE_REMOVE;
}

/* A new window opens as a tab only when a click asked for it. A page that opens windows by itself (an ad on load,
 * on a timer) is blocked, and the status bubble says so for a few seconds. */
void on_new_view(void *user, EngineView *v, const char *uri, gboolean user_gesture) {
  (void)v;
  Tab *t = user;
  if (!uri || !*uri || uri_is_internal(uri)) return;
  if (!user_gesture) {
    char *h = host_of(uri);
    char *msg = g_strdup_printf("Popup blocked: %s", h ? h : uri);
    set_status(msg);
    g_free(msg);
    g_free(h);
    g_timeout_add_seconds(4, popup_note_clear, NULL);
    return;
  }
  if (t->headless) { /* the agent's tab stays hidden: its new window is its own page */
    tab_load(t, uri);
    return;
  }
  tab_new(uri, t->priv, TRUE);
}

/* A tab with its widgets and page, not yet in the window and loading nothing. */
Tab *tab_create(gboolean priv) {
  Tab *t = g_new0(Tab, 1);
  t->priv = priv;
  t->name = g_strdup_printf("tab-%p", (void *)t);

  t->tabw = gtk_overlay_new();
  gtk_widget_add_css_class(t->tabw, "vb-tab");
  gtk_widget_set_focusable(t->tabw, TRUE);
  GtkEventController *tab_keys = gtk_event_controller_key_new();
  g_signal_connect(tab_keys, "key-pressed", G_CALLBACK(on_tab_key), t);
  gtk_widget_add_controller(t->tabw, tab_keys);
  t->shape = gtk_drawing_area_new();
  gtk_widget_set_size_request(t->shape, 160, 32); /* the width is set by relayout_tabs */
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(t->shape), draw_tab, t, NULL);
  gtk_overlay_set_child(GTK_OVERLAY(t->tabw), t->shape);

  t->strip_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
  gtk_widget_add_css_class(t->strip_box, "vb-tab-content");
  gtk_widget_set_valign(t->strip_box, GTK_ALIGN_CENTER);
  gtk_widget_set_margin_start(t->strip_box, tab_pad);
  gtk_widget_set_margin_end(t->strip_box, tab_pad);
  t->icon = gtk_image_new_from_icon_name("text-x-generic-symbolic");
  gtk_image_set_pixel_size(GTK_IMAGE(t->icon), 16);
  t->priv_icon = gtk_image_new_from_icon_name("security-high-symbolic");
  gtk_image_set_pixel_size(GTK_IMAGE(t->priv_icon), 16);
  gtk_widget_set_visible(t->priv_icon, FALSE);
  t->spinner = gtk_spinner_new();
  gtk_widget_set_size_request(t->spinner, 16, 16);
  gtk_widget_set_visible(t->spinner, FALSE);
  t->toggle_label = gtk_label_new("New tab");
  gtk_label_set_xalign(GTK_LABEL(t->toggle_label), 0);
  gtk_label_set_ellipsize(GTK_LABEL(t->toggle_label), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(t->toggle_label), 24);
  gtk_widget_set_hexpand(t->toggle_label, TRUE);
  t->close_btn = gtk_button_new_from_icon_name("vb-close-symbolic");
  gtk_widget_add_css_class(t->close_btn, "vb-tab-close");
  gtk_widget_set_opacity(t->close_btn, 0.0);
  g_signal_connect(t->close_btn, "clicked", G_CALLBACK(on_tab_close), t);
  gtk_box_append(GTK_BOX(t->strip_box), t->icon);
  gtk_box_append(GTK_BOX(t->strip_box), t->priv_icon);
  gtk_box_append(GTK_BOX(t->strip_box), t->spinner);
  gtk_box_append(GTK_BOX(t->strip_box), t->toggle_label);
  gtk_box_append(GTK_BOX(t->strip_box), t->close_btn);
  gtk_overlay_add_overlay(GTK_OVERLAY(t->tabw), t->strip_box);

  GtkEventController *motion = gtk_event_controller_motion_new();
  g_signal_connect(motion, "enter", G_CALLBACK(on_tab_enter), t);
  g_signal_connect(motion, "leave", G_CALLBACK(on_tab_leave), t);
  gtk_widget_add_controller(t->tabw, motion);
  GtkGesture *click = gtk_gesture_click_new();
  g_signal_connect(click, "pressed", G_CALLBACK(on_tab_pressed), t);
  gtk_widget_add_controller(t->tabw, GTK_EVENT_CONTROLLER(click));
  GtkGesture *middle = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(middle), GDK_BUTTON_MIDDLE);
  g_signal_connect(middle, "pressed", G_CALLBACK(on_tab_middle), t);
  gtk_widget_add_controller(t->tabw, GTK_EVENT_CONTROLLER(middle));
  GtkGesture *context = gtk_gesture_click_new();
  gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(context), GDK_BUTTON_SECONDARY);
  g_signal_connect(context, "pressed", G_CALLBACK(on_tab_context), t);
  gtk_widget_add_controller(t->tabw, GTK_EVENT_CONTROLLER(context));
  GtkDragSource *drag = gtk_drag_source_new();
  gtk_drag_source_set_actions(drag, GDK_ACTION_MOVE);
  g_signal_connect(drag, "prepare", G_CALLBACK(tab_drag_prepare), t);
  g_signal_connect(drag, "drag-begin", G_CALLBACK(tab_drag_begin), t);
  gtk_widget_add_controller(t->tabw, GTK_EVENT_CONTROLLER(drag));

  t->events = (EngineEvents){
      .user = t,
      .load_changed = on_load_changed,
      .address_changed = on_address_changed,
      .title_changed = on_title_changed,
      .link_hover = on_link_hover,
      .new_view_request = on_new_view,
      .find_result = on_find_result,
      .permission_request = on_permission,
      .permission_cancelled = on_permission_cancelled,
      .tls_error = on_tls_error,
      .download_started = on_download_started,
      .download_progress = on_download_progress,
      .download_done = on_download_done,
      .favicon = on_favicon,
      .js_dialog = on_js_dialog,
      .file_dialog = on_file_dialog,
      .context_menu = on_context_menu,
      .fullscreen_changed = on_fullscreen_changed,
      .notification = on_notification,
  };
  t->view = engine_view_new(&t->events, priv, "about:blank");
  engine_view_set_hidden(t->view, TRUE); /* until it is selected */
  return t;
}

/* Puts a tab into the window: its tab in the strip, its page in the stack, and the list of tabs. */
void tab_attach(Tab *t) {
  if (!tabs) tabs = g_ptr_array_new();
  g_ptr_array_add(tabs, t);
  gtk_box_append(GTK_BOX(strip), t->tabw);
  gtk_stack_add_named(GTK_STACK(stack), engine_view_widget(t->view), t->name);
  relayout_tabs();
  refresh_tab_flags();
}

Tab *tab_new(const char *uri, gboolean priv, gboolean select) {
  Tab *t = tab_create(priv);
  tab_attach(t);
  tab_load(t, uri && *uri ? uri : "vibe:newtab");
  tab_refresh_strip(t);
  if (select) {
    tab_select(t);
    sync_toolbar();
  }
  session_save();
  return t;
}

/* A tab of the last run: it is listed now, and its address loads when it is first shown (see tab_select). */
Tab *tab_restore(const char *uri) {
  Tab *t = tab_create(FALSE);
  t->pending = g_strdup(uri && *uri ? uri : "vibe:newtab");
  tab_attach(t);
  tab_refresh_strip(t);
  return t;
}

/* The agent's own page: the control socket's page commands act on it, so an agent never changes the tab the user
 * reads. It is not in the strip, not shown, and kept out of the history and the session. Made on first use; it
 * shares the profile's cookies (the logins work) and keeps painting, so screenshots and the page's timers work. */
Tab *agent = NULL;

Tab *agent_tab(void) {
  if (!agent) {
    agent = tab_create(FALSE);
    agent->headless = TRUE;
    engine_view_set_hidden(agent->view, FALSE);
  }
  return agent;
}

void tab_close(Tab *t) {
  if (!t || !tabs) return;
  const char *uri = tab_address(t);
  if (*uri && !t->priv && !t->headless && !uri_is_internal(uri)) {
    g_queue_push_head(&closed, g_strdup(uri));
    while (g_queue_get_length(&closed) > MAX_CLOSED) g_free(g_queue_pop_tail(&closed));
  }
  guint index = 0;
  for (guint i = 0; i < tabs->len; i++) if (tab_at(i) == t) index = i;
  gboolean was_cur = (t == cur);
  if (t->menu_pop) { /* an open right-click menu hangs on the tab's widget */
    GtkWidget *p = t->menu_pop;
    t->menu_pop = NULL;
    g_signal_handlers_disconnect_by_data(p, t);
    gtk_widget_unparent(p);
  }
  if (fullscreen_tab == t) {
    fullscreen_tab = NULL;
    set_bars_visible(TRUE);
  }
  gtk_box_remove(GTK_BOX(strip), t->tabw);
  gtk_stack_remove(GTK_STACK(stack), engine_view_widget(t->view));
  g_ptr_array_remove_index(tabs, index);
  session_save();
  engine_view_destroy(t->view); /* a private tab's cookies and storage go with the last private view */
  g_free(t->tls_uri);
  g_free(t->tls_host);
  g_free(t->source_uri);
  g_free(t->pending);
  g_free(t->site_host);
  g_free(t->name);
  g_free(t);
  if (tabs->len == 0) {
    cur = NULL;
    tab_new(NULL, FALSE, TRUE);
    return;
  }
  if (was_cur) tab_select(tab_at(index > 0 ? index - 1 : 0));
  relayout_tabs();
  refresh_tab_flags();
  sync_toolbar();
}

Tab *current(void) { return cur; }

