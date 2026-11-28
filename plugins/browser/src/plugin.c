/*
 * Browser plugin: a web page in a panel, drawn by the system's WebKitGTK engine (webkitgtk-6.0), inside the
 * app's process, the same way the Ghostty terminal plugin draws its panel. It has an address bar and back,
 * forward and reload buttons. It keeps no history, bookmarks, tabs or extensions, and adds no page bridge.
 */
#include <gtk/gtk.h>
#include <webkit/webkit.h>
#include <stdio.h>
#include <string.h>

#include "vibe_plugin.h"

static const vibe_host *host = NULL;
static void *app_overlay(void) { return host ? host->app_overlay() : NULL; }

static GtkWidget *panel = NULL;   // the box holding the toolbar and the page
static GtkWidget *overlay = NULL;
static GtkWidget *entry = NULL;   // the address bar
static GtkWidget *web = NULL;     // the WebKit view
static GtkWidget *back_btn = NULL, *forward_btn = NULL;

int vibe_plugin_init(const vibe_host *h) {
  if (!h || h->abi != VIBE_NATIVE_ABI) return -1;
  host = h;
  return 0;
}

// What the user typed becomes a URL: a scheme is kept, anything else gets https://.
static char *to_url(const char *text) {
  while (*text == ' ' || *text == '\t') text++;
  size_t n = strlen(text);
  while (n > 0 && (text[n - 1] == ' ' || text[n - 1] == '\t')) n--;
  if (n == 0) return NULL;
  char *trimmed = g_strndup(text, n);
  char *url = NULL;
  if (strstr(trimmed, "://") || g_str_has_prefix(trimmed, "about:")) url = g_strdup(trimmed);
  else url = g_strconcat("https://", trimmed, NULL);
  g_free(trimmed);
  return url;
}

static void on_activate(GtkEntry *e, gpointer data) {
  (void)data;
  char *url = to_url(gtk_editable_get_text(GTK_EDITABLE(e)));
  if (url) {
    webkit_web_view_load_uri(WEBKIT_WEB_VIEW(web), url);
    g_free(url);
  }
  gtk_widget_grab_focus(web);
}

static void on_back(GtkButton *b, gpointer data) { (void)b; (void)data; webkit_web_view_go_back(WEBKIT_WEB_VIEW(web)); }
static void on_forward(GtkButton *b, gpointer data) { (void)b; (void)data; webkit_web_view_go_forward(WEBKIT_WEB_VIEW(web)); }
static void on_reload(GtkButton *b, gpointer data) { (void)b; (void)data; webkit_web_view_reload(WEBKIT_WEB_VIEW(web)); }

// Keeps the address bar and the buttons in step with the page that is shown.
static void on_uri_changed(WebKitWebView *v, GParamSpec *p, gpointer data) {
  (void)p; (void)data;
  const char *uri = webkit_web_view_get_uri(v);
  if (uri && strcmp(uri, "about:blank") != 0) gtk_editable_set_text(GTK_EDITABLE(entry), uri);
  gtk_widget_set_sensitive(back_btn, webkit_web_view_can_go_back(v));
  gtk_widget_set_sensitive(forward_btn, webkit_web_view_can_go_forward(v));
}

static void on_load_changed(WebKitWebView *v, WebKitLoadEvent ev, gpointer data) {
  (void)data;
  if (ev == WEBKIT_LOAD_COMMITTED || ev == WEBKIT_LOAD_FINISHED) on_uri_changed(v, NULL, NULL);
}

// Links that ask for a new window are not opened: the browser has no tabs or windows.
static gboolean on_create(WebKitWebView *v, WebKitNavigationAction *a, gpointer data) {
  (void)v; (void)a; (void)data;
  return FALSE;
}

/* ---- the API the app calls ---- */

int vibe_panel_open(char **argv) {
  (void)argv; // the browser has no command to run
  if (panel) return 0;
  overlay = app_overlay();
  if (!overlay) return -1;

  GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_widget_set_margin_start(bar, 6);
  gtk_widget_set_margin_end(bar, 6);
  gtk_widget_set_margin_top(bar, 4);
  gtk_widget_set_margin_bottom(bar, 4);

  back_btn = gtk_button_new_from_icon_name("go-previous-symbolic");
  forward_btn = gtk_button_new_from_icon_name("go-next-symbolic");
  GtkWidget *reload_btn = gtk_button_new_from_icon_name("view-refresh-symbolic");
  gtk_widget_set_sensitive(back_btn, FALSE);
  gtk_widget_set_sensitive(forward_btn, FALSE);
  g_signal_connect(back_btn, "clicked", G_CALLBACK(on_back), NULL);
  g_signal_connect(forward_btn, "clicked", G_CALLBACK(on_forward), NULL);
  g_signal_connect(reload_btn, "clicked", G_CALLBACK(on_reload), NULL);

  entry = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(entry), "Type an address, e.g. example.com");
  gtk_widget_set_hexpand(entry, TRUE);
  g_signal_connect(entry, "activate", G_CALLBACK(on_activate), NULL);

  gtk_box_append(GTK_BOX(bar), back_btn);
  gtk_box_append(GTK_BOX(bar), forward_btn);
  gtk_box_append(GTK_BOX(bar), reload_btn);
  gtk_box_append(GTK_BOX(bar), entry);

  web = webkit_web_view_new();
  gtk_widget_set_hexpand(web, TRUE);
  gtk_widget_set_vexpand(web, TRUE);
  g_signal_connect(web, "notify::uri", G_CALLBACK(on_uri_changed), NULL);
  g_signal_connect(web, "load-changed", G_CALLBACK(on_load_changed), NULL);
  g_signal_connect(web, "create", G_CALLBACK(on_create), NULL);

  panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_box_append(GTK_BOX(panel), bar);
  gtk_box_append(GTK_BOX(panel), web);
  gtk_widget_set_halign(panel, GTK_ALIGN_START);
  gtk_widget_set_valign(panel, GTK_ALIGN_START);
  gtk_overlay_add_overlay(GTK_OVERLAY(overlay), panel);
  gtk_widget_set_visible(panel, FALSE);
  return 0;
}

/* Places the panel over the window at (x, y) with the size, in CSS pixels; hidden when not visible. */
void vibe_panel_frame(double x, double y, double w, double h, int visible) {
  if (!panel) return;
  if (!visible || w < 1 || h < 1 || x < 0 || y < 0) {
    gtk_widget_set_visible(panel, FALSE);
    return;
  }
  gtk_widget_set_margin_start(panel, (int)x);
  gtk_widget_set_margin_top(panel, (int)y);
  gtk_widget_set_size_request(panel, (int)w, (int)h);
  gtk_widget_set_visible(panel, TRUE);
}
