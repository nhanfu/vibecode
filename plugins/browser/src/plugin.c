#include "browser_internal.h"

/*
 * Browser plugin (native, ABI 2): tabs, address bar, find, zoom, history, bookmarks, ad and tracker blocking,
 * per-site JavaScript, private tabs, downloads, permission prompts and a TLS warning page. The page engine is
 * behind src/engine.h (Chromium through CEF, drawn off-screen into GTK); this file uses only that API.
 *
 * Internal pages use the vibe: scheme (vibe:newtab, vibe:history, vibe:bookmarks, vibe:settings). Actions
 * (clear history, bookmark, per-site switches) are navigations to vibe:action?do=... that the navigation
 * policy catches; they only run when the page that asks is itself an internal page.
 */



const vibe_host *host = NULL;
void *app_overlay(void) { return host ? host->app_overlay() : NULL; }
void app_eval(const char *script) { if (host) host->app_eval(script); }

const char *browser_data_dir(void) { return host && host->abi >= 2 ? host->data_dir : NULL; }

/* ---- state ---- */


GPtrArray *tabs = NULL;
Tab *cur = NULL;
GQueue closed = G_QUEUE_INIT;
gboolean strip_busy = FALSE;

/* Element hiding, shared by every tab: the adblock plugin's cosmetic-generic.css, and cosmetic-domains.tsv
 * (domain -> CSS rules, looked up per host). */
char *generic_css = NULL;
GHashTable *cosmetic_table = NULL;
/* The "block ads and trackers" setting, read once and kept in step with it (the block filter runs per request). */
gboolean ads_on = TRUE;

GtkWidget *panel = NULL;
GtkWidget *overlay = NULL;
GtkWidget *stack = NULL;
GtkWidget *strip = NULL;
GtkWidget *entry = NULL;
GtkWidget *back_btn = NULL, *forward_btn = NULL, *reload_btn = NULL;
GtkWidget *lock_btn = NULL, *star_btn = NULL;
GtkWidget *shield_pop = NULL, *shield_ads = NULL, *shield_js = NULL, *shield_ignore = NULL, *shield_conn = NULL;
GtkWidget *progress = NULL;
GtkWidget *find_bar = NULL, *find_entry = NULL, *find_status = NULL;
GtkWidget *suggest_pop = NULL, *suggest_box = NULL;
GtkWidget *downloads_box = NULL;
GtkWidget *menu_pop = NULL;
GtkWidget *zoom_label = NULL;
gboolean bar_typing = FALSE;   /* the user is typing in the address bar (not the page) */
GtkWidget *tabrow_widget = NULL, *strip_scroll = NULL;
/* The shape of a tab: concave feet of radius tab_foot join it to the toolbar, its top corners have radius tab_radius,
 * and its content keeps tab_pad from the sides (the foot and 8 px more, so the close button never touches the curve). */
gint host_theme = 0; /* the app's theme as it told us: 0 not told yet, 1 light, 2 dark */
gboolean look_dark = FALSE;
GtkWidget *status = NULL;
GtkWidget *bm_holder = NULL, *bm_probe = NULL, *bm_more = NULL, *bm_more_box = NULL; /* the bar's frame, its width probe, the ">>" button and its list */
GtkWidget *bm_bar = NULL;             /* the bookmarks bar under the toolbar */
GtkWidget *toolbar_widget = NULL;     /* the navigation bar */
Tab *fullscreen_tab = NULL;           /* the tab whose page is full screen: the bars are hidden meanwhile */
gboolean panel_shown = FALSE;          /* the panel is on screen: only then does a page paint */
/* A download that finished this session, for the Downloads page (newest last). */
GPtrArray *done_downloads = NULL;

/* ---- helpers ---- */

gboolean uri_is_internal(const char *uri) { return uri && g_str_has_prefix(uri, "vibe:"); }

/* The failed address of a vibe:error page: shown in the address bar, and loaded again by Reload. NULL for other pages. */
char *error_page_url(const char *uri) {
  if (!uri || !g_str_has_prefix(uri, "vibe:error?")) return NULL;
  GHashTable *p = g_uri_parse_params(uri + strlen("vibe:error?"), -1, "&", G_URI_PARAMS_NONE, NULL);
  const char *u = p ? g_hash_table_lookup(p, "url") : NULL;
  char *out = u && *u ? g_strdup(u) : NULL;
  if (p) g_hash_table_unref(p);
  return out;
}

/* The pages that open again by their name (vibe:settings and the like). The new-tab page and the error pages are
 * handled apart, and any other internal page is not kept. */
gboolean restorable_page(const char *uri) {
  return strcmp(uri, "vibe:settings") == 0 || strcmp(uri, "vibe:history") == 0 ||
         strcmp(uri, "vibe:downloads") == 0 || strcmp(uri, "vibe:bookmarks") == 0;
}

char *host_of(const char *uri) {
  if (!uri) return NULL;
  GUri *u = g_uri_parse(uri, G_URI_FLAGS_NONE, NULL);
  if (!u) return NULL;
  const char *h = g_uri_get_host(u);
  char *out = h && *h ? g_strdup(h) : NULL;
  g_uri_unref(u);
  return out;
}

/* The placeholder of the address bar names the search engine in use. */
void update_placeholder(void) {
  char *e = setting_string("search-engine", "google");
  const char *name = g_strcmp0(e, "duckduckgo") == 0 ? "DuckDuckGo" : g_strcmp0(e, "bing") == 0 ? "Bing" : "Google";
  g_free(e);
  char *txt = g_strdup_printf("Search %s or type a URL", name);
  if (entry) gtk_entry_set_placeholder_text(GTK_ENTRY(entry), txt);
  g_free(txt);
}

const char *engine_template(void) {
  char *e = setting_string("search-engine", "google");
  const char *t = "https://www.google.com/search?q=%s";
  if (g_strcmp0(e, "duckduckgo") == 0) t = "https://duckduckgo.com/?q=%s";
  else if (g_strcmp0(e, "bing") == 0) t = "https://www.bing.com/search?q=%s";
  g_free(e);
  return t;
}

/* Text typed as host[:port][/path] is a web address when the host is a dotted name, localhost, an IPv4 or [IPv6]
 * address, or any name with a port (localhost:3000, myhost:8080). local is set for the hosts served over plain
 * http (localhost and IP addresses): the others get https. */
gboolean looks_like_address(const char *t, gboolean *local) {
  *local = FALSE;
  if (strchr(t, ' ')) return FALSE;
  char *hp = g_strndup(t, strcspn(t, "/?#"));
  gboolean ok = FALSE;
  if (hp[0] == '[') {
    ok = strchr(hp, ']') != NULL;
    *local = ok;
  } else {
    gboolean has_port = FALSE;
    char *colon = strrchr(hp, ':');
    if (colon) {
      *colon = '\0';
      const char *port = colon + 1;
      has_port = *port && strspn(port, "0123456789") == strlen(port);
      if (!has_port) {
        g_free(hp);
        return FALSE;
      }
    }
    if (*hp) {
      gboolean ipv4 = strchr(hp, '.') && strspn(hp, "0123456789.") == strlen(hp);
      gboolean localhost = g_ascii_strcasecmp(hp, "localhost") == 0 || g_str_has_suffix(hp, ".localhost");
      ok = ipv4 || localhost || strchr(hp, '.') != NULL || has_port;
      *local = ipv4 || localhost;
    }
  }
  g_free(hp);
  return ok;
}

/* What the user typed becomes an address: a URL when it looks like one, otherwise a search. */
char *to_url(const char *text) {
  while (*text == ' ' || *text == '\t') text++;
  size_t n = strlen(text);
  while (n > 0 && (text[n - 1] == ' ' || text[n - 1] == '\t')) n--;
  if (n == 0) return NULL;
  char *t = g_strndup(text, n);
  char *url;
  gboolean local = FALSE;
  if (strstr(t, "://") || g_str_has_prefix(t, "about:") || g_str_has_prefix(t, "vibe:") ||
      g_str_has_prefix(t, "view-source:")) {
    url = g_strdup(t);
  } else if (looks_like_address(t, &local)) {
    url = g_strconcat(local ? "http://" : "https://", t, NULL);
  } else {
    char *q = g_uri_escape_string(t, NULL, TRUE);
    url = g_strdup_printf(engine_template(), q);
    g_free(q);
  }
  g_free(t);
  return url;
}

Tab *tab_at(guint i) { return g_ptr_array_index(tabs, i); }
Tab *tab_new(const char *uri, gboolean priv, gboolean select);

Tab *tab_of_view(EngineView *v) {
  for (guint i = 0; tabs && i < tabs->len; i++) {
    Tab *t = tab_at(i);
    if (t->view == v) return t;
  }
  return NULL;
}

/* The engine returns NULL or a string valid until its next call on the view; these never return NULL. */
const char *view_uri(EngineView *v) {
  const char *u = engine_view_uri(v);
  return u ? u : "";
}

const char *view_title(EngineView *v) {
  const char *s = engine_view_title(v);
  return s ? s : "";
}

void set_status(const char *text) {
  if (!status) return;
  gtk_label_set_text(GTK_LABEL(status), text ? text : "");
  gtk_widget_set_visible(status, text && *text);
}

/* The address a tab shows, or the one it loads when it is first shown (a tab of the last run). */
const char *tab_address(Tab *t) { return t->pending ? t->pending : view_uri(t->view); }

char *title_or_url(Tab *t) {
  const char *title = view_title(t->view);
  const char *uri = view_uri(t->view);
  if (t->pending) return g_strdup(strcmp(t->pending, "vibe:newtab") == 0 ? "New tab" : t->pending);
  if (title && *title) return g_strdup(title);
  if (uri && strcmp(uri, "about:blank") != 0 && *uri) return g_strdup(uri);
  return g_strdup("New tab");
}

/* ---- blocking and per-site state ---- */

char *plugin_root(void) {
  Dl_info info;
  if (!dladdr((void *)plugin_root, &info) || !info.dli_fname) return NULL;
  char *bin = g_path_get_dirname(info.dli_fname); /* .../bin */
  char *root = g_path_get_dirname(bin);           /* the plugin folder */
  g_free(bin);
  return root;
}

/* Called by the engine for each request of a page, on its network thread (not the GTK thread): the rules decide
 * first, and the site's allowed list only when they match. blocker_match keeps scratch buffers, so one request at a
 * time uses it; host_list_has reads a hash set under a lock. */
GMutex block_mu;
gboolean on_block(void *user, const char *url, const char *page_host, int kind) {
  (void)user;
  if (!g_atomic_int_get(&ads_on)) return FALSE;
  g_mutex_lock(&block_mu);
  gboolean hit = blocker_match(url, page_host ? page_host : "", (BlockerKind)kind);
  g_mutex_unlock(&block_mu);
  if (!hit) return FALSE;
  return !host_list_has("allowed-hosts", page_host);
}

/* The site state of a tab for the page at uri: element hiding when ads are blocked here, and JavaScript unless
 * it is turned off here. The engine applies both from the next navigation, so this runs before each one, when a
 * page commits, and when a site switch changes. Nothing goes to the engine when the state is unchanged. */
void tab_apply_site(Tab *t, const char *uri) {
  char *h = host_of(uri);
  gboolean ads = ads_on && !host_list_has("allowed-hosts", h);
  gboolean js = !host_list_has("nojs-hosts", h);
  if (!t->site_known || js != t->site_js) engine_view_set_js(t->view, js);
  char *domain = ads ? css_for_host(h) : NULL;
  if (!t->site_known || ads != t->site_ads ||
      (ads && (domain || t->site_domain) && g_strcmp0(h, t->site_host) != 0)) {
    char *css = NULL;
    if (ads && domain) css = g_strconcat(generic_css ? generic_css : "", domain, NULL);
    engine_view_set_css(t->view, ads ? (css ? css : generic_css) : NULL);
    g_free(css);
  }
  t->site_known = TRUE;
  t->site_ads = ads;
  t->site_js = js;
  t->site_domain = domain != NULL;
  g_free(domain);
  if (g_strcmp0(h, t->site_host) != 0) {
    g_free(t->site_host);
    t->site_host = h;
  } else {
    g_free(h);
  }
}

/* A load in this tab: the site state of its address first, then the load. */
void tab_load(Tab *t, const char *uri) {
  tab_apply_site(t, uri);
  engine_view_load(t->view, uri);
}

void apply_site_all(void) {
  for (guint i = 0; tabs && i < tabs->len; i++) {
    Tab *t = tab_at(i);
    tab_apply_site(t, view_uri(t->view));
  }
}

/* The CSS rules for a host: the rules of the host and of each parent domain (ABP applies a domain's rules to
 * its subdomains). Returns NULL when there are none. */
char *css_for_host(const char *host) {
  if (!host || !*host || !cosmetic_table) return NULL;
  char *h = g_ascii_strdown(host, -1);
  GString *out = g_string_new(NULL);
  for (const char *p = h; p && *p; p = strchr(p, '.') ? strchr(p, '.') + 1 : NULL) {
    const char *rules = g_hash_table_lookup(cosmetic_table, p);
    if (rules) g_string_append(out, rules);
  }
  g_free(h);
  if (out->len == 0) {
    g_string_free(out, TRUE);
    return NULL;
  }
  return g_string_free(out, FALSE);
}

/* The filter lists are the adblock plugin's filters/ folder. It is looked for where the app looks for plugins: the
 * user's folder first (<userData>/plugins/adblock, where the Plugins page installs it), then next to this plugin's
 * folder. The browser works without it, with no blocking. Returns the folder (free it), or NULL when the plugin is not
 * installed or is off. */
static gboolean has_lists(const char *dir) {
  char *probe = g_build_filename(dir, "lists.txt", NULL);
  gboolean found = g_file_test(probe, G_FILE_TEST_IS_REGULAR);
  g_free(probe);
  return found;
}

char *adblock_filters_dir(void) {
  char *dir = NULL;
  const char *data = browser_data_dir(); /* <userData>/plugin-data/browser */
  if (data) {
    char *plugin_data = g_path_get_dirname(data);
    char *user_data = g_path_get_dirname(plugin_data);
    char *candidate = g_build_filename(user_data, "plugins", "adblock", "filters", NULL);
    if (has_lists(candidate)) dir = candidate;
    else g_free(candidate);
    g_free(plugin_data);
    g_free(user_data);
  }
  if (!dir) {
    char *root = plugin_root();
    if (root) {
      char *plugins = g_path_get_dirname(root);
      char *candidate = g_build_filename(plugins, "adblock", "filters", NULL);
      if (has_lists(candidate)) dir = candidate;
      else g_free(candidate);
      g_free(plugins);
      g_free(root);
    }
  }
  if (!dir || !adblock_enabled()) {
    g_free(dir);
    return NULL;
  }
  return dir;
}

/* Loads the element hiding from the folder's cosmetic lists. */
static void load_cosmetic_from(const char *dir) {
  char *css_path = g_build_filename(dir, "cosmetic-generic.css", NULL);
  char *table_path = g_build_filename(dir, "cosmetic-domains.tsv", NULL);
  char *table = NULL;
  if (!g_file_get_contents(css_path, &generic_css, NULL, NULL)) generic_css = NULL;
  if (g_file_get_contents(table_path, &table, NULL, NULL)) {
    cosmetic_table = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    char **lines = g_strsplit(table, "\n", -1);
    for (char **l = lines; *l; l++) {
      char *tab = strchr(*l, '\t');
      if (!tab || tab == *l) continue;
      *tab = 0;
      g_hash_table_insert(cosmetic_table, g_strdup(*l), g_strdup(tab + 1));
    }
    g_strfreev(lines);
  }
  g_free(css_path);
  g_free(table_path);
  g_free(table);
}

static void unload_cosmetic(void) {
  g_free(generic_css);
  generic_css = NULL;
  if (cosmetic_table) g_hash_table_unref(cosmetic_table);
  cosmetic_table = NULL;
}

void load_cosmetic(void) {
  char *dir = adblock_filters_dir();
  if (dir) load_cosmetic_from(dir);
  g_free(dir);
}

/* The request blocker reads the rule files of the adblock plugin once; the engine asks it for each request. Without
 * the plugin (or with it disabled) the blocker stays unloaded and lets every request through. */
void blocklist_start(void) {
  char *dir = adblock_filters_dir();
  if (!dir) fprintf(stderr, "browser: the adblock plugin is not installed or is off: no ad blocking\n");
  else if (blocker_load(dir) < 0) fprintf(stderr, "browser: no filter lists (%s)\n", dir);
  g_free(dir);
  engine_set_block_filter(on_block, NULL);
}

/* After the plugins changed: the ad blocker and its element hiding are unloaded, then loaded again from the adblock
 * plugin when it is installed and on. The request blocker is locked against the engine's requests while it changes. */
void blocklist_restart(void) {
  g_mutex_lock(&block_mu);
  blocker_load(NULL);
  g_mutex_unlock(&block_mu);
  unload_cosmetic();
  char *dir = adblock_filters_dir();
  if (dir) {
    g_mutex_lock(&block_mu);
    blocker_load(dir);
    g_mutex_unlock(&block_mu);
    load_cosmetic_from(dir);
  }
  g_free(dir);
}

/* ---- tabs ---- */

void tab_refresh_strip(Tab *t) {
  char *text = title_or_url(t);
  gtk_label_set_text(GTK_LABEL(t->toggle_label), text);
  gtk_widget_set_visible(t->priv_icon, t->priv);
  gtk_widget_set_tooltip_text(t->strip_box, t->priv ? "Private" : text);
  gtk_accessible_update_property(GTK_ACCESSIBLE(t->tabw), GTK_ACCESSIBLE_PROPERTY_LABEL, text, -1);
  g_free(text);
}

void tab_select(Tab *t) {
  if (!t) return;
  if (fullscreen_tab && fullscreen_tab != t) {
    Tab *f = fullscreen_tab;
    fullscreen_tab = NULL;
    set_bars_visible(TRUE);
    engine_view_exit_fullscreen(f->view);
  }
  cur = t;
  if (t->pending) { /* a tab of the last run loads now, when it is first shown */
    char *u = t->pending;
    t->pending = NULL;
    tab_load(t, u);
    g_free(u);
  }
  for (guint i = 0; tabs && i < tabs->len; i++) /* only the shown tab of a shown panel paints */
    engine_view_set_hidden(tab_at(i)->view, tab_at(i) != t || !panel_shown);
  gtk_stack_set_visible_child_name(GTK_STACK(stack), t->name);
  refresh_tab_flags();
  relayout_tabs(); /* the title shows only when a tab is wide enough; new tabs start with it shown */
  /* Bring the selected tab into view when the strip scrolls (many tabs). */
  if (strip_scroll && t->tabw) {
    graphene_point_t p = GRAPHENE_POINT_INIT(0, 0), out;
    if (gtk_widget_compute_point(t->tabw, strip, &p, &out)) {
      GtkAdjustment *adj = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(strip_scroll));
      double left = out.x, right = out.x + gtk_widget_get_width(t->tabw);
      double value = gtk_adjustment_get_value(adj), page = gtk_adjustment_get_page_size(adj);
      if (left < value) gtk_adjustment_set_value(adj, left);
      else if (right > value + page) gtk_adjustment_set_value(adj, right - page);
    }
  }
  /* A new tab starts in the address bar, as in Chrome; the page does not take the keyboard. */
  const char *u = view_uri(t->view);
  if (!u || !*u || strcmp(u, "about:blank") == 0 || strcmp(u, "vibe:newtab") == 0) gtk_widget_grab_focus(entry);
  else engine_view_focus(t->view);
  session_save(); /* the shown tab is part of the session */
}


void on_tab_pressed(GtkGestureClick *g, int n, double x, double y, gpointer data) {
  (void)g; (void)n; (void)x; (void)y;
  Tab *t = data;
  if (t != cur) {
    tab_select(t);
    sync_toolbar();
  }
}


void on_tab_close(GtkButton *b, gpointer data) {
  (void)b;
  tab_close(data);
}

/* Middle-click on a tab closes it, after the click is over (the tab's widgets are freed). */
gboolean close_tab_idle(gpointer data) {
  for (guint i = 0; tabs && i < tabs->len; i++)
    if (tab_at(i) == data) {
      tab_close(data);
      break;
    }
  return G_SOURCE_REMOVE;
}

void on_tab_middle(GtkGestureClick *g, int n, double x, double y, gpointer data) {
  (void)g; (void)n; (void)x; (void)y;
  g_idle_add(close_tab_idle, data);
}

/* ---- engine events of a tab (user is the Tab) ---- */

void on_load_changed(void *user, EngineView *v, gboolean loading, double fraction) {
  Tab *t = user;
  gboolean flipped = loading != t->was_loading;
  t->was_loading = loading;
  if (t == cur && progress) {
    gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(progress), loading ? fraction : 1.0);
    gtk_widget_set_visible(progress, loading && fraction < 1.0);
  }
  if (!flipped) return; /* a progress tick: only the bar above changes (the rest ran when the load started) */
  tab_update_loading(t);
  if (!loading) {
    const char *uri = view_uri(v);
    if (!t->priv && !t->headless && *uri && !uri_is_internal(uri) && strcmp(uri, "about:blank") != 0)
      history_add(uri, view_title(v));
    if (!t->priv && *uri && t == cur) thumb_schedule(t, uri);
    session_save();
  }
  tab_refresh_strip(t);
  if (t == cur) sync_toolbar();
}

void on_address_changed(void *user, EngineView *v, const char *uri) {
  (void)v;
  Tab *t = user;
  if (uri && *uri) tab_apply_site(t, uri); /* a redirect may have changed the host */
  tab_refresh_strip(t);
  if (t == cur) sync_toolbar();
  session_save_soon(); /* a page's own address change (pushState) is kept too, written once the changes settle */
}

void on_title_changed(void *user, EngineView *v, const char *title) {
  (void)v; (void)title;
  tab_refresh_strip(user);
}

void on_favicon(void *user, EngineView *v, GdkTexture *tex) {
  (void)v;
  Tab *t = user;
  if (!t->icon) return;
  if (tex) gtk_image_set_from_paintable(GTK_IMAGE(t->icon), GDK_PAINTABLE(tex));
  else gtk_image_set_from_icon_name(GTK_IMAGE(t->icon), "text-x-generic-symbolic");
}

void on_find_result(void *user, EngineView *v, int matches, int active) {
  (void)user;
  if (!cur || v != cur->view) return;
  const char *text = gtk_editable_get_text(GTK_EDITABLE(find_entry));
  char *s = !text || !*text ? g_strdup("") : matches <= 0 ? g_strdup("0/0") : g_strdup_printf("%d/%d", active > 0 ? active : 1, matches);
  gtk_label_set_text(GTK_LABEL(find_status), s);
  g_free(s);
}

/* The page's certificate is not trusted: the warning page opens in its place, with the page's address kept. */
void on_tls_error(void *user, EngineView *v, const char *uri, const char *host, const char *error) {
  (void)v; (void)error;
  Tab *t = user;
  g_free(t->tls_uri);
  t->tls_uri = g_strdup(uri ? uri : "");
  g_free(t->tls_host);
  t->tls_host = g_strdup(host ? host : "");
  char *target = g_strdup_printf("vibe:tls?host=%s", t->tls_host);
  tab_load(t, target);
  g_free(target);
}

void on_link_hover(void *user, EngineView *v, const char *uri) {
  (void)user; (void)v;
  const char *want = uri ? uri : "";
  if (g_strcmp0(gtk_label_get_text(GTK_LABEL(status)), want) != 0) set_status(want);
}

/* Before each navigation: internal actions and searches are handled here (the engine cancels them), file links
 * from web pages are refused, and the site state of a page's address is applied before it loads. */
gboolean on_nav(void *user, EngineView *v, const char *uri, gboolean user_gesture, gboolean main_frame) {
  (void)user; (void)user_gesture;
  if (!uri) return FALSE;
  Tab *t = tab_of_view(v);
  const char *current = view_uri(v);

  /* Internal actions: only from an internal page, never from a web page. */
  if (g_str_has_prefix(uri, "vibe:action?")) {
    if (!uri_is_internal(current)) return TRUE;
    GUri *u = g_uri_parse(uri, G_URI_FLAGS_NONE, NULL);
    GHashTable *p = u ? g_uri_parse_params(g_uri_get_query(u), -1, "&", G_URI_PARAMS_NONE, NULL) : NULL;
    const char *act = p ? g_hash_table_lookup(p, "do") : NULL;
    const char *val = p ? g_hash_table_lookup(p, "value") : NULL;
    const char *then = p ? g_hash_table_lookup(p, "then") : NULL;
    const char *url = p ? g_hash_table_lookup(p, "url") : NULL;
    if (act && g_str_has_prefix(act, "plugin-")) {
      plugins_action(act, p); /* the Plugins page: switch, remove, install, check */
    } else if (g_strcmp0(act, "clear-history") == 0) {
      history_clear();
    } else if (g_strcmp0(act, "engine") == 0 && val) {
      setting_set_string("search-engine", val);
      update_placeholder();
    } else if (g_strcmp0(act, "ntp-reset") == 0) {
      host_list_clear("ntp-hidden");
    } else if (g_strcmp0(act, "ntp-add") == 0 && url && *url) {
      char *full = to_url(url);
      char *h = full ? host_of(full) : NULL;
      if (h && (g_str_has_prefix(full, "http://") || g_str_has_prefix(full, "https://"))) {
        host_list_set("ntp-hidden", h, FALSE); /* bring it back if it was removed */
        host_list_set("ntp-custom", full, TRUE);
      }
      g_free(h); g_free(full);
    } else if (g_strcmp0(act, "ntp-hide") == 0 && url) {
      host_list_set("ntp-hidden", url, TRUE);
      char **custom = host_list_get("ntp-custom"); /* a shortcut of the user's goes for good */
      for (int i = 0; custom && custom[i]; i++) {
        char *h = host_of(custom[i]);
        if (g_strcmp0(h, url) == 0) host_list_set("ntp-custom", custom[i], FALSE);
        g_free(h);
      }
      g_strfreev(custom);
    } else if (g_strcmp0(act, "ntp-bg") == 0 && val) {
      setting_set_bool("ntp-bg", g_strcmp0(val, "1") == 0);
      if (g_strcmp0(val, "1") == 0) g_timeout_add(100, bg_refresh_timeout, NULL);
    } else if (g_strcmp0(act, "block-ads") == 0 && val) {
      setting_set_bool("block-ads", g_strcmp0(val, "1") == 0);
      g_atomic_int_set(&ads_on, setting_bool("block-ads", TRUE));
      apply_site_all();
    } else if (g_strcmp0(act, "unbookmark") == 0 && url) {
      bookmark_remove(url);
      refresh_bookmarks_bar();
    } else if (g_strcmp0(act, "tls-allow") == 0 && t && t->tls_uri && t->tls_host) {
      engine_allow_certificate(t->tls_host);
      tab_load(t, t->tls_uri);
      if (p) g_hash_table_unref(p);
      if (u) g_uri_unref(u);
      return TRUE;
    }
    if (then) {
      char *target = g_strconcat("vibe:", then, NULL);
      engine_view_load(v, target);
      g_free(target);
    }
    if (p) g_hash_table_unref(p);
    if (u) g_uri_unref(u);
    return TRUE;
  }
  /* Search from an internal page: the form sends vibe:search?q=... */
  if (g_str_has_prefix(uri, "vibe:search?")) {
    GUri *u = g_uri_parse(uri, G_URI_FLAGS_NONE, NULL);
    GHashTable *p = u ? g_uri_parse_params(g_uri_get_query(u), -1, "&", G_URI_PARAMS_NONE, NULL) : NULL;
    const char *q = p ? g_hash_table_lookup(p, "q") : NULL;
    char *target = q ? to_url(q) : NULL;
    if (target && t) tab_load(t, target);
    g_free(target);
    if (p) g_hash_table_unref(p);
    if (u) g_uri_unref(u);
    return TRUE;
  }
  /* Web pages may not open local files. */
  if (g_str_has_prefix(uri, "file:") && *current && !uri_is_internal(current) && !g_str_has_prefix(current, "file:")) {
    set_status("Blocked a link to a local file");
    return TRUE;
  }
  if (main_frame && t) tab_apply_site(t, uri);
  return FALSE;
}

/* ---- toolbar ---- */

GtkWidget *theme_btn = NULL; /* in the toolbar: the theme of the current tab's pages, a click switches it */

void theme_btn_update(void) {
  if (!theme_btn) return;
  int dark = cur ? engine_view_dark(cur->view) : look_dark;
  const char *own = cur && cur->theme_mode ? " (this tab only)" : "";
  gtk_button_set_icon_name(GTK_BUTTON(theme_btn), dark ? "vb-moon-symbolic" : "vb-sun-symbolic");
  char *tip = g_strdup_printf("%s theme for this tab%s: switch to %s", dark ? "Dark" : "Light", own, dark ? "light" : "dark");
  gtk_widget_set_tooltip_text(theme_btn, tip);
  gtk_accessible_update_property(GTK_ACCESSIBLE(theme_btn), GTK_ACCESSIBLE_PROPERTY_LABEL, tip, -1);
  g_free(tip);
}

/* Switches the theme of this tab's pages alone (the other tabs and the app keep theirs). */
void on_theme_tab(GtkButton *b, gpointer d) {
  (void)b; (void)d;
  if (!cur) return;
  int dark = engine_view_dark(cur->view);
  cur->theme_mode = dark ? 2 : 1;
  engine_view_set_dark(cur->view, dark ? 0 : 1);
  theme_btn_update();
}

void sync_toolbar(void) {
  Tab *t = current();
  if (!t) return;
  const char *uri = view_uri(t->view);
  if (!bar_typing) {
    char *failed = error_page_url(uri);
    char *vs = t->source_uri && g_strcmp0(uri, t->source_uri) == 0 ? g_strconcat("view-source:", uri, NULL) : NULL;
    const char *shown = vs ? vs : failed ? failed : *uri && strcmp(uri, "about:blank") != 0 && !uri_is_internal(uri) ? uri : "";
    gtk_editable_set_text(GTK_EDITABLE(entry), shown);
    decorate_entry();
    g_free(vs);
    g_free(failed);
  }
  /* A button that turns insensitive while it has the keyboard loses focus to the window's first control;
     hand the focus to Reload instead, so Tab goes on from the toolbar as in Chrome. */
  gboolean can_back = engine_view_can_back(t->view), can_fwd = engine_view_can_forward(t->view);
  if (!can_back && gtk_widget_has_focus(back_btn)) gtk_widget_grab_focus(reload_btn);
  if (!can_fwd && gtk_widget_has_focus(forward_btn)) gtk_widget_grab_focus(reload_btn);
  gtk_widget_set_sensitive(back_btn, can_back);
  gtk_widget_set_sensitive(forward_btn, can_fwd);
  gtk_widget_set_sensitive(reload_btn, TRUE);
  gboolean busy = engine_view_loading(t->view); /* while a page loads, the button stops it, as in Chrome */
  gtk_button_set_icon_name(GTK_BUTTON(reload_btn), busy ? "vb-close-symbolic" : "vb-reload-symbolic");
  gtk_widget_set_tooltip_text(reload_btn, busy ? "Stop loading (Esc)" : "Reload (Ctrl+R)");
  gboolean secure = g_str_has_prefix(uri, "https:");
  gboolean neutral = (t->source_uri && g_strcmp0(uri, t->source_uri) == 0) || !*uri || uri_is_internal(uri) || g_str_has_prefix(uri, "about:") || g_str_has_prefix(uri, "view-source:");
  const char *conn = neutral ? "This is a page of the browser" : secure ? "Connection is secure" : "Connection is not secure";
  gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(lock_btn), neutral ? "dialog-information-symbolic" : secure ? "channel-secure-symbolic" : "channel-insecure-symbolic");
  gtk_widget_set_tooltip_text(lock_btn, conn);
  gtk_label_set_text(GTK_LABEL(shield_conn), conn);
  gboolean marked = bookmark_exists(uri);
  gtk_button_set_icon_name(GTK_BUTTON(star_btn), marked ? "vb-star-symbolic" : "vb-star-border-symbolic");
  if (marked) gtk_widget_add_css_class(star_btn, "vb-starred");
  else gtk_widget_remove_css_class(star_btn, "vb-starred");
  /* Shield menu: this site's switches. */
  char *h = host_of(uri);
  gboolean allowed = host_list_has("allowed-hosts", h);
  gboolean nojs = host_list_has("nojs-hosts", h);
  strip_busy = TRUE; /* the checks are set from the state, not from the user */
  gtk_check_button_set_active(GTK_CHECK_BUTTON(shield_ads), !allowed);
  gtk_check_button_set_active(GTK_CHECK_BUTTON(shield_js), !nojs);
  strip_busy = FALSE;
  gtk_widget_set_sensitive(shield_ads, h != NULL);
  gtk_widget_set_sensitive(shield_js, h != NULL);
  gtk_label_set_text(GTK_LABEL(shield_ignore), h ? h : "Open a site to set its options");
  g_free(h);
  if (progress) gtk_widget_set_visible(progress, engine_view_loading(t->view));
  zoom_indicator();
  theme_btn_update();
}

void on_back(GtkButton *b, gpointer d) { (void)b; (void)d; if (cur) engine_view_back(cur->view); }
void on_forward(GtkButton *b, gpointer d) { (void)b; (void)d; if (cur) engine_view_forward(cur->view); }
void on_reload(GtkButton *b, gpointer d) {
  (void)b; (void)d;
  if (!cur) return;
  if (engine_view_loading(cur->view)) {
    engine_view_stop(cur->view);
    return;
  }
  char *failed = error_page_url(view_uri(cur->view)); /* an error page: try the address again */
  if (failed) tab_load(cur, failed);
  else engine_view_reload(cur->view);
  g_free(failed);
}

void on_entry_pressed(GtkGestureClick *g, int n, double x, double y, gpointer d) {
  (void)n; (void)x; (void)y; (void)d;
  if (gtk_widget_has_focus(gtk_widget_get_first_child(entry)) || gtk_widget_has_focus(entry)) return;
  gtk_widget_grab_focus(entry);
  gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1);
  gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
}

GPtrArray *suggest_rows = NULL; /* the rows of the dropdown, in order */
int suggest_sel = -1;           /* the row the arrow keys chose, -1 for none */

void suggest_set_sel(int i) {
  if (!suggest_rows) return;
  for (guint k = 0; k < suggest_rows->len; k++) {
    GtkWidget *b = g_ptr_array_index(suggest_rows, k);
    if ((int)k == i) gtk_widget_add_css_class(b, "vb-sel");
    else gtk_widget_remove_css_class(b, "vb-sel");
  }
  suggest_sel = i;
}

void open_from_bar(const char *url) {
  if (url && cur) tab_load(cur, url);
  gtk_popover_popdown(GTK_POPOVER(suggest_pop));
  if (cur) engine_view_focus(cur->view);
}

/* Not editing: the host in the normal colour and bold, the rest of the address dimmed, as in Chrome. */
gboolean entry_focused = FALSE;
void decorate_entry(void) {
  if (!entry) return;
  const char *text = gtk_editable_get_text(GTK_EDITABLE(entry));
  PangoAttrList *al = NULL;
  if (!entry_focused && text && (g_str_has_prefix(text, "https://") || g_str_has_prefix(text, "http://"))) {
    const char *h = strstr(text, "://") + 3;
    const char *e = h + strcspn(h, "/?#");
    guint hs = (guint)(h - text), he = (guint)(e - text);
    al = pango_attr_list_new();
    PangoAttribute *dim = pango_attr_foreground_alpha_new(0x9000);
    dim->start_index = 0; dim->end_index = hs;
    pango_attr_list_insert(al, dim);
    PangoAttribute *dim2 = pango_attr_foreground_alpha_new(0x9000);
    dim2->start_index = he; dim2->end_index = G_MAXUINT;
    pango_attr_list_insert(al, dim2);
    PangoAttribute *b = pango_attr_weight_new(PANGO_WEIGHT_SEMIBOLD);
    b->start_index = hs; b->end_index = he;
    pango_attr_list_insert(al, b);
  }
  gtk_entry_set_attributes(GTK_ENTRY(entry), al);
  if (al) pango_attr_list_unref(al);
}

void on_entry_bar_entered(GtkEventControllerFocus *f, gpointer d) {
  (void)f; (void)d;
  entry_focused = TRUE;
  decorate_entry();
}

void on_entry_bar_left(GtkEventControllerFocus *f, gpointer d) {
  (void)f; (void)d;
  entry_focused = FALSE;
  decorate_entry();
  bar_typing = FALSE;
  gtk_popover_popdown(GTK_POPOVER(suggest_pop));
}

void on_entry_activate(GtkEntry *e, gpointer d) {
  (void)d;
  bar_typing = FALSE;
  if (suggest_rows && suggest_sel >= 0 && (guint)suggest_sel < suggest_rows->len) {
    GtkWidget *b = g_ptr_array_index(suggest_rows, suggest_sel);
    open_from_bar(g_object_get_data(G_OBJECT(b), "url"));
    return;
  }
  char *url = to_url(gtk_editable_get_text(GTK_EDITABLE(e)));
  open_from_bar(url);
  g_free(url);
}

void suggest_pick(GtkButton *b, gpointer d) {
  (void)d;
  open_from_bar(g_object_get_data(G_OBJECT(b), "url"));
}

/* Arrow keys move through the dropdown while it is open. */
gboolean on_entry_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer d) {
  (void)c; (void)keycode; (void)state; (void)d;
  if (keyval != GDK_KEY_Up && keyval != GDK_KEY_Down && keyval != GDK_KEY_Return) bar_typing = TRUE;
  if (!suggest_rows || suggest_rows->len == 0) return FALSE;
  if (keyval == GDK_KEY_Down) {
    suggest_set_sel(suggest_sel + 1 >= (int)suggest_rows->len ? 0 : suggest_sel + 1);
    return TRUE;
  }
  if (keyval == GDK_KEY_Up) {
    suggest_set_sel(suggest_sel <= 0 ? (int)suggest_rows->len - 1 : suggest_sel - 1);
    return TRUE;
  }
  return FALSE;
}

/* The matched part of a title is bold, as in Chrome's dropdown. */
void markup_match(GString *out, const char *text, const char *needle) {
  size_t nl = needle ? strlen(needle) : 0;
  const char *p = text;
  while (*p) {
    if (nl && g_ascii_strncasecmp(p, needle, nl) == 0) {
      char *seg = g_markup_escape_text(p, (gssize)nl);
      g_string_append_printf(out, "<b>%s</b>", seg);
      g_free(seg);
      p += nl;
    } else {
      const char *n = g_utf8_next_char(p);
      char *seg = g_markup_escape_text(p, n - p);
      g_string_append(out, seg);
      g_free(seg);
      p = n;
    }
  }
}

GtkWidget *suggest_row_ex(const char *icon, const char *title_text, const char *sub, const char *target, const char *typed) {
  GtkWidget *b = gtk_button_new();
  gtk_widget_add_css_class(b, "vb-suggest");
  gtk_widget_set_focusable(b, FALSE); /* the arrow keys move through the rows, not the focus */
  GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
  GtkWidget *ic = gtk_image_new_from_icon_name(icon);
  gtk_image_set_pixel_size(GTK_IMAGE(ic), 16);
  gtk_widget_add_css_class(ic, "vb-muted");
  GtkWidget *col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_set_hexpand(col, TRUE);
  GString *m = g_string_new(NULL);
  markup_match(m, title_text, typed);
  GtkWidget *title = gtk_label_new(NULL);
  gtk_label_set_markup(GTK_LABEL(title), m->str);
  g_string_free(m, TRUE);
  gtk_label_set_xalign(GTK_LABEL(title), 0);
  gtk_label_set_ellipsize(GTK_LABEL(title), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(title), 60);
  GtkWidget *url = gtk_label_new(sub);
  gtk_widget_add_css_class(url, "vb-suggest-url");
  gtk_label_set_xalign(GTK_LABEL(url), 0);
  gtk_label_set_ellipsize(GTK_LABEL(url), PANGO_ELLIPSIZE_END);
  gtk_label_set_max_width_chars(GTK_LABEL(url), 60);
  gtk_box_append(GTK_BOX(col), title);
  gtk_box_append(GTK_BOX(col), url);
  gtk_box_append(GTK_BOX(row), ic);
  gtk_box_append(GTK_BOX(row), col);
  gtk_button_set_child(GTK_BUTTON(b), row);
  g_object_set_data_full(G_OBJECT(b), "url", g_strdup(target), g_free);
  g_signal_connect(b, "clicked", G_CALLBACK(suggest_pick), NULL);
  return b;
}

GtkWidget *suggest_row(Item *it, gboolean bookmark, const char *typed) {
  return suggest_row_ex(bookmark ? "vb-star-symbolic" : "document-open-recent-symbolic",
                        it->title[0] ? it->title : it->url, it->url, it->url, typed);
}

/* An address without its scheme, "www." and closing slash: what two entries are compared by, and what is completed. */
char *plain_address(const char *u) {
  const char *p = strstr(u, "://");
  p = p ? p + 3 : u;
  if (g_str_has_prefix(p, "www.")) p += 4;
  char *r = g_strdup(p);
  size_t n = strlen(r);
  if (n > 0 && r[n - 1] == '/') r[n - 1] = 0;
  return r;
}

GtkWidget *omni_widget = NULL; /* the rounded address bar: the dropdown is as wide as it is */
gboolean completing = FALSE;   /* the bar's text is being set by the inline completion */
int typed_len = 0;             /* the length of the text at the last change: completion only when it grows */

void suggest_place(void) {
  if (!omni_widget || !entry) return;
  graphene_point_t in = GRAPHENE_POINT_INIT(0, 0), out;
  int ow = gtk_widget_get_width(omni_widget), ew = gtk_widget_get_width(entry);
  if (!gtk_widget_compute_point(omni_widget, entry, &in, &out)) return;
  gtk_widget_set_size_request(suggest_box, ow > 200 ? ow - 16 : 560, -1);
  gtk_popover_set_offset(GTK_POPOVER(suggest_pop), (int)(out.x + ow / 2.0 - ew / 2.0), 6);
}

/* Suggestions: the newest bookmark and history matches for the text being typed (at most six). */

/* After the edit has finished (inside it the toolkit would drop the selection again). Only if nothing was typed since. */
gboolean complete_idle(gpointer data) {
  CompleteReq *r = data;
  if (entry && bar_typing && g_strcmp0(gtk_editable_get_text(GTK_EDITABLE(entry)), r->typed) == 0) {
    int len = (int)g_utf8_strlen(r->typed, -1);
    completing = TRUE;
    gtk_editable_set_text(GTK_EDITABLE(entry), r->full);
    gtk_editable_select_region(GTK_EDITABLE(entry), len, -1);
    completing = FALSE;
    typed_len = (int)strlen(r->typed);
  }
  g_free(r->typed);
  g_free(r->full);
  g_free(r);
  return G_SOURCE_REMOVE;
}

void on_entry_changed(GtkEditable *e, gpointer d) {
  (void)d;
  if (completing) return;
  const char *text = gtk_editable_get_text(e);
  int len = text ? (int)strlen(text) : 0;
  gboolean grew = len > typed_len;
  typed_len = len;
  if (!suggest_rows) suggest_rows = g_ptr_array_new();
  while (gtk_widget_get_first_child(suggest_box)) gtk_box_remove(GTK_BOX(suggest_box), gtk_widget_get_first_child(suggest_box));
  g_ptr_array_set_size(suggest_rows, 0);
  suggest_sel = -1;
  /* Only what the user types: the address bar is also set by the page it shows. */
  if (!bar_typing || !text || strlen(text) < 1) {
    gtk_popover_popdown(GTK_POPOVER(suggest_pop));
    return;
  }
  /* First row: what was typed, to search for or to open. */
  {
    char *target = to_url(text);
    if (target) {
      gboolean local, addr = strstr(text, "://") || looks_like_address(text, &local);
      char *eng = setting_string("search-engine", "google");
      char *sub = addr ? g_strdup(target) : g_strdup_printf("%s search", g_strcmp0(eng, "duckduckgo") == 0 ? "DuckDuckGo" : g_strcmp0(eng, "bing") == 0 ? "Bing" : "Google");
      GtkWidget *row = suggest_row_ex(addr ? "vb-reload-symbolic" : "system-search-symbolic", text, sub, target, NULL);
      gtk_box_append(GTK_BOX(suggest_box), row);
      g_ptr_array_add(suggest_rows, row);
      g_free(sub); g_free(eng); g_free(target);
    }
  }
  guint fixed = suggest_rows->len;
  GHashTable *seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  char *needle = g_utf8_casefold(text, -1);
  char *complete = NULL;
  GPtrArray *sources[2] = {bookmark_items(), history_items()};
  for (int s = 0; s < 2 && suggest_rows->len < fixed + 6; s++) {
    GPtrArray *a = sources[s];
    for (guint i = a->len; i-- > 0 && suggest_rows->len < fixed + 6;) {
      Item *it = g_ptr_array_index(a, i);
      if (!strstr(it->key, needle)) continue; /* the key is casefolded once, when the item is stored */
      char *plain = plain_address(it->url);
      if (g_hash_table_contains(seen, plain)) { g_free(plain); continue; } /* a bookmark hides the same page in the history */
      if (!complete && !strchr(text, ' ') && g_ascii_strncasecmp(plain, text, strlen(text)) == 0 && strlen(plain) > strlen(text))
        complete = g_strdup(plain);
      g_hash_table_add(seen, plain);
      GtkWidget *row = suggest_row(it, s == 0, text);
      gtk_box_append(GTK_BOX(suggest_box), row);
      g_ptr_array_add(suggest_rows, row);
    }
  }
  g_hash_table_destroy(seen);
  g_free(needle);
  suggest_place();
  if (suggest_rows->len) gtk_popover_popup(GTK_POPOVER(suggest_pop));
  else gtk_popover_popdown(GTK_POPOVER(suggest_pop));
  /* Inline completion: the rest of the best address is added, selected, so that Enter takes it and Backspace removes it. */
  if (complete && grew) {
    CompleteReq *r = g_new0(CompleteReq, 1);
    r->typed = g_strdup(text);
    r->full = complete; /* owned by the request */
    g_idle_add(complete_idle, r);
  } else {
    g_free(complete);
  }
}

void on_star(GtkButton *b, gpointer d) {
  (void)b; (void)d;
  if (!cur) return;
  const char *uri = view_uri(cur->view);
  if (!*uri || uri_is_internal(uri) || strcmp(uri, "about:blank") == 0) return;
  bookmark_toggle(uri, view_title(cur->view));
  refresh_bookmarks_bar();
  sync_toolbar();
}

void on_shield_ads(GtkCheckButton *c, gpointer d) {
  (void)d;
  if (strip_busy || !cur) return;
  char *h = host_of(view_uri(cur->view));
  host_list_set("allowed-hosts", h, !gtk_check_button_get_active(c));
  apply_site_all();
  engine_view_reload(cur->view);
  g_free(h);
}

void on_shield_js(GtkCheckButton *c, gpointer d) {
  (void)d;
  if (strip_busy || !cur) return;
  char *h = host_of(view_uri(cur->view));
  host_list_set("nojs-hosts", h, !gtk_check_button_get_active(c));
  tab_apply_site(cur, view_uri(cur->view));
  engine_view_reload(cur->view);
  g_free(h);
}

void find_show(gboolean on) {
  gtk_widget_set_visible(find_bar, on);
  if (on) gtk_widget_grab_focus(find_entry);
  else if (cur) engine_view_find_stop(cur->view);
}

/* An empty search clears the page's matches (the engine's find with "" clears it). */
void on_find_changed(GtkEditable *e, gpointer d) {
  (void)d;
  if (!cur) return;
  const char *text = gtk_editable_get_text(e);
  if (!text || !*text) {
    engine_view_find(cur->view, "", TRUE);
    gtk_label_set_text(GTK_LABEL(find_status), "");
    return;
  }
  engine_view_find(cur->view, text, TRUE);
}

void find_step(gboolean forward) {
  if (!cur) return;
  const char *text = gtk_editable_get_text(GTK_EDITABLE(find_entry));
  if (text && *text) engine_view_find(cur->view, text, forward);
}

gboolean on_find_key(GtkEventControllerKey *c, guint keyval, guint code, GdkModifierType st, gpointer d) {
  (void)c; (void)code; (void)d;
  if ((keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) && (st & GDK_SHIFT_MASK)) { find_step(FALSE); return TRUE; }
  return FALSE;
}

void on_find_next(GtkButton *b, gpointer d) { (void)b; (void)d; find_step(TRUE); }
void on_find_prev(GtkButton *b, gpointer d) { (void)b; (void)d; find_step(FALSE); }

void on_find_close(GtkButton *b, gpointer d) {
  (void)b; (void)d;
  find_show(FALSE);
}

GtkWidget *zoom_ind = NULL; /* in the address bar: shown while the page is not at 100% */
void zoom_indicator(void) {
  if (!zoom_ind) return;
  double z = cur ? engine_view_zoom(cur->view) : 1.0;
  gboolean off = z > 0.995 && z < 1.005;
  gtk_widget_set_visible(zoom_ind, !off);
  if (!off) {
    char *s = g_strdup_printf("%.0f%%", z * 100.0);
    gtk_button_set_label(GTK_BUTTON(zoom_ind), s);
    g_free(s);
  }
}

/* The page zoom of one view by delta (0 resets to 100%); returns the new level. */
double zoom_view(EngineView *v, double delta) {
  double z = engine_view_zoom(v);
  if (delta == 0) z = 1.0;
  else z += delta;
  if (z < 0.3) z = 0.3;
  if (z > 3.0) z = 3.0;
  engine_view_set_zoom(v, z);
  return z;
}

void zoom(double delta) {
  if (!cur) return;
  double z = zoom_view(cur->view, delta);
  zoom_indicator();
  if (zoom_label) {
    char *s = g_strdup_printf("%.0f%%", z * 100.0);
    gtk_button_set_label(GTK_BUTTON(zoom_label), s);
    g_free(s);
  }
}

void open_internal(const char *page) {
  if (!cur) return;
  char *u = g_strconcat("vibe:", page, NULL);
  engine_view_load(cur->view, u);
  g_free(u);
}

/* Ctrl+1..8 select that tab; Ctrl+9 selects the last one (Chrome). A missing tab selects nothing. */
/* Arrow keys on a focused tab go to its neighbours (Home and End to the ends); Enter or Space opens it; Delete closes it. */
gboolean on_tab_key(GtkEventControllerKey *c, guint keyval, guint code, GdkModifierType st, gpointer data) {
  (void)c; (void)code;
  Tab *t = data;
  if (st & (GDK_CONTROL_MASK | GDK_ALT_MASK)) return FALSE;
  guint at = 0;
  for (guint i = 0; i < tabs->len; i++) if (tab_at(i) == t) at = i;
  guint to = at;
  switch (keyval) {
    case GDK_KEY_Left: to = at > 0 ? at - 1 : at; break;
    case GDK_KEY_Right: to = at + 1 < tabs->len ? at + 1 : at; break;
    case GDK_KEY_Home: to = 0; break;
    case GDK_KEY_End: to = tabs->len - 1; break;
    case GDK_KEY_Return: case GDK_KEY_space: case GDK_KEY_KP_Enter:
      tab_select(t);
      if (t->view) engine_view_focus(t->view);
      return TRUE;
    case GDK_KEY_Delete: tab_close(t); return TRUE;
    default: return FALSE;
  }
  Tab *n = tab_at(to);
  tab_select(n);
  gtk_widget_grab_focus(n->tabw);
  return TRUE;
}

/* Ctrl+P: the page is printed to a PDF in the download folder, and the downloads bubble offers to open it. */
guint64 next_print_id = (guint64)1 << 62;

void print_done(void *user, gboolean ok) {
  PrintReq *r = user;
  on_download_done(NULL, r->id, ok, ok ? r->path : NULL);
  g_free(r->path);
  g_free(r);
}

void print_page(Tab *t) {
  if (!t || uri_is_internal(view_uri(t->view))) return;
  char *dir = downloads_dir();
  const char *title = view_title(t->view);
  char *base = g_strdup(title && *title ? title : "page");
  for (char *c = base; *c; c++) if (*c == '/' || *c == '\\' || *c == ':') *c = '_';
  char *path = NULL;
  for (int n = 0; n < 1000; n++) {
    char *name = n ? g_strdup_printf("%s (%d).pdf", base, n) : g_strdup_printf("%s.pdf", base);
    path = g_build_filename(dir, name, NULL);
    g_free(name);
    if (!g_file_test(path, G_FILE_TEST_EXISTS)) break;
    g_free(path);
    path = NULL;
  }
  g_free(base); g_free(dir);
  if (!path) return;
  PrintReq *r = g_new0(PrintReq, 1);
  r->id = next_print_id++;
  r->path = path;
  char *name = g_path_get_basename(path);
  on_download_started(NULL, r->id, name);
  g_free(name);
  engine_view_print_pdf(t->view, path, print_done, r);
}

void select_tab_at(guint i) {
  if (!tabs || tabs->len == 0) return;
  if (i >= tabs->len) i = tabs->len - 1;
  tab_select(tab_at(i));
  sync_toolbar();
}

void next_tab(int step) {
  if (!tabs || tabs->len < 2 || !cur) return;
  guint i = 0;
  for (guint k = 0; k < tabs->len; k++) if (tab_at(k) == cur) i = k;
  i = (i + tabs->len + step) % tabs->len;
  tab_select(tab_at(i));
  sync_toolbar();
}

void reopen_closed(void) {
  char *u = g_queue_pop_head(&closed);
  if (!u) return;
  tab_new(u, FALSE, TRUE);
  g_free(u);
}

/* Keys the app uses (F11 full screen, Ctrl+Shift+arrows to move between mini-apps): the page must not take them,
   * so they are dispatched to the app's page as key events. */
void pass_to_app(guint keyval, GdkModifierType state) {
  const char *key = "ArrowRight";
  const char *code = "ArrowRight";
  if (keyval == GDK_KEY_F11) { key = "F11"; code = "F11"; }
  else if (keyval == GDK_KEY_Left) { key = "ArrowLeft"; code = "ArrowLeft"; }
  char script[512];
  snprintf(script, sizeof script,
    "window.dispatchEvent(new KeyboardEvent('keydown',{key:'%s',code:'%s',ctrlKey:%s,shiftKey:%s,altKey:false,metaKey:false,bubbles:true,cancelable:true}));",
    key, code, (state & GDK_CONTROL_MASK) ? "true" : "false", (state & GDK_SHIFT_MASK) ? "true" : "false");
  app_eval(script);
}

gboolean is_app_key(guint keyval, GdkModifierType state) {
  if (keyval == GDK_KEY_F11) return TRUE;
  const GdkModifierType need = GDK_CONTROL_MASK | GDK_SHIFT_MASK;
  if ((state & need) != need || (state & GDK_ALT_MASK)) return FALSE;
  return keyval == GDK_KEY_Left || keyval == GDK_KEY_Right;
}

/* The app learns that the browser has the keyboard, so the mini-app commands act on it. */
void on_focus_enter(GtkEventControllerFocus *f, gpointer data) {
  (void)f;
  (void)data;
  app_eval("window.__vibeFocusPanel&&window.__vibeFocusPanel('plugin:browser')");
}

/* The Latin letter of a key as on a US layout, so Ctrl+T and the others work whatever layout is active (Cyrillic,
 * Greek, ...): when the active layout gives no Latin letter, the key's first layout is asked. */
guint latin_key(guint keyval, guint keycode) {
  guint k = gdk_keyval_to_lower(keyval);
  if (k < 0x80) return k;
  GdkDisplay *display = gdk_display_get_default();
  GdkKeymapKey *keys = NULL;
  guint *vals = NULL;
  int n = 0;
  if (display && gdk_display_map_keycode(display, keycode, &keys, &vals, &n)) {
    for (int i = 0; i < n; i++)
      if (keys[i].level == 0 && vals[i] > 0x20 && vals[i] < 0x80) {
        k = gdk_keyval_to_lower(vals[i]);
        break;
      }
    g_free(keys);
    g_free(vals);
  }
  return k;
}

/* Escape: leaves full screen, closes the find bar and the suggestions, stops a load. FALSE when none of them applies,
 * so the page gets the key. */
static gboolean key_escape(void) {
  bar_typing = FALSE;
  if (fullscreen_tab) { engine_view_exit_fullscreen(fullscreen_tab->view); return TRUE; }
  if (gtk_widget_get_visible(find_bar)) { find_show(FALSE); return TRUE; }
  if (gtk_widget_get_visible(GTK_WIDGET(suggest_pop))) { gtk_popover_popdown(GTK_POPOVER(suggest_pop)); return TRUE; }
  if (cur && engine_view_loading(cur->view)) { engine_view_stop(cur->view); return TRUE; }
  return FALSE;
}

/* Ctrl+Shift+R: reloads the page without its cache, so a frontend under development shows its latest code. An error
 * page tries its address again, as Reload does. */
static void on_reload_hard(void) {
  if (!cur) return;
  char *failed = error_page_url(view_uri(cur->view));
  if (failed) tab_load(cur, failed);
  else engine_view_reload_ignore_cache(cur->view);
  g_free(failed);
}

/* Back, forward, reload, the address bar, the new tab page, the page's developer tools. */
static gboolean key_navigation(guint keyval, gboolean alt, guint k) {
  if (alt && keyval == GDK_KEY_Left) { on_back(NULL, NULL); return TRUE; }
  if (alt && keyval == GDK_KEY_Right) { on_forward(NULL, NULL); return TRUE; }
  if (keyval == GDK_KEY_F5) { on_reload(NULL, NULL); return TRUE; }
  if (keyval == GDK_KEY_F6 || (alt && k == 'd')) { gtk_widget_grab_focus(entry); gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1); return TRUE; }
  if (alt && keyval == GDK_KEY_Home) { if (cur) tab_load(cur, "vibe:newtab"); return TRUE; }
  if (keyval == GDK_KEY_F12) { if (cur && !uri_is_internal(view_uri(cur->view))) engine_view_devtools(cur->view, 0, 0); return TRUE; }
  return FALSE;
}

/* Ctrl+Page Up/Down, Ctrl+Tab, Ctrl+1..9, and the Ctrl+Shift keys that open a window or a page. */
static gboolean key_ctrl_tabs(guint keyval, gboolean shift, guint k) {
  if (keyval == GDK_KEY_Page_Down || keyval == GDK_KEY_Page_Up) {
    int dir = keyval == GDK_KEY_Page_Down ? 1 : -1;
    if (shift && cur) { /* Ctrl+Shift+PageUp/Down: move the tab */
      guint at = 0;
      for (guint i = 0; i < tabs->len; i++) if (tab_at(i) == cur) at = i;
      if (dir > 0 && at + 1 < tabs->len) tab_move(cur, at + 2);
      else if (dir < 0 && at > 0) tab_move(cur, at - 1);
    } else {
      next_tab(dir);
    }
    return TRUE;
  }
  if (keyval == GDK_KEY_Tab || keyval == GDK_KEY_ISO_Left_Tab) { next_tab(shift || keyval == GDK_KEY_ISO_Left_Tab ? -1 : 1); return TRUE; }
  if (shift && k == 'n') { tab_new(NULL, TRUE, TRUE); return TRUE; }
  if (shift && k == 't') { reopen_closed(); return TRUE; }
  if (shift && k == 'b' && bm_bar) { setting_set_bool("bookmarks-bar", !setting_bool("bookmarks-bar", TRUE)); bm_apply(); return TRUE; }
  if (shift && k == 'o') { open_internal("bookmarks"); return TRUE; }
  if (shift && keyval == GDK_KEY_Delete) { open_internal("history"); return TRUE; }
  if (!shift && k >= '1' && k <= '9') {
    select_tab_at(k == '9' ? (tabs && tabs->len ? tabs->len - 1 : 0) : (guint)(k - '1'));
    return TRUE;
  }
  return FALSE;
}

/* The Ctrl+letter keys: tabs, the address bar, find, bookmark, history, print, zoom. */
static gboolean key_ctrl_letters(guint k) {
  switch (k) {
    case 't': tab_new(NULL, FALSE, TRUE); return TRUE;
    case 'w': if (cur) tab_close(cur); return TRUE;
    case 'l': gtk_widget_grab_focus(entry); gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1); return TRUE;
    case 'f': find_show(TRUE); return TRUE;
    case 'd': on_star(NULL, NULL); return TRUE;
    case 'h': open_internal("history"); return TRUE;
    case 'j': open_internal("downloads"); return TRUE;
    case 'r': on_reload(NULL, NULL); return TRUE;
    case 'p': print_page(cur); return TRUE;
    case 'u': if (cur) open_view_source(view_uri(cur->view), cur->priv); return TRUE;
    case '=': case '+': case GDK_KEY_KP_Add: zoom(0.1); return TRUE;
    case '-': case GDK_KEY_KP_Subtract: zoom(-0.1); return TRUE;
    case '0': zoom(0); return TRUE;
    default: return FALSE;
  }
}

/* The key of the focused view's window: the app's keys first, then the page's own (through the view). */
gboolean on_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer d) {
  (void)c; (void)d;
  gboolean ctrl = (state & GDK_CONTROL_MASK) != 0;
  gboolean shift = (state & GDK_SHIFT_MASK) != 0;
  gboolean alt = (state & GDK_ALT_MASK) != 0;
  guint k = latin_key(keyval, keycode);
  if (is_app_key(keyval, state)) {
    pass_to_app(keyval, state);
    return TRUE;
  }
  if (keyval == GDK_KEY_Escape) return key_escape();
  if (key_navigation(keyval, alt, k)) return TRUE;
  if (!ctrl) return FALSE;
  if (shift && k == 'r') { on_reload_hard(); return TRUE; }
  if (key_ctrl_tabs(keyval, shift, k)) return TRUE;
  if (shift) return FALSE;
  return key_ctrl_letters(k);
}

/* ---- look: Chrome-like, light or dark (the system's color scheme) ----
 * The rules are scoped to .vb-browser, so they do not reach the app's own widgets. */

const char *LIGHT_COLORS =
  "@define-color vb_strip #dee1e6;\n"
  "@define-color vb_strip_hover #d2d6dc;\n"
  "@define-color vb_toolbar #ffffff;\n"
  "@define-color vb_fg #202124;\n"
  "@define-color vb_muted #5f6368;\n"
  "@define-color vb_hover #f1f3f4;\n"
  "@define-color vb_omni #f1f3f4;\n"
  "@define-color vb_line #dadce0;\n"
  "@define-color vb_accent #1a73e8;\n";

const char *DARK_COLORS =
  "@define-color vb_strip #202124;\n"
  "@define-color vb_strip_hover #2d2e31;\n"
  "@define-color vb_toolbar #35363a;\n"
  "@define-color vb_fg #e8eaed;\n"
  "@define-color vb_muted #9aa0a6;\n"
  "@define-color vb_hover #44464a;\n"
  "@define-color vb_omni #303134;\n"
  "@define-color vb_line #5f6368;\n"
  "@define-color vb_accent #8ab4f8;\n";

const char *LOOK_RULES =
  ".vb-browser { background-color: @vb_toolbar; color: @vb_fg; font-size: 13px; }\n"
  ".vb-browser .vb-strip { background-color: @vb_strip; padding: 8px 8px 0 8px; min-height: 40px; }\n"
  ".vb-browser .vb-tab { min-height: 32px; }\n"
  ".vb-browser .vb-tab-content label { color: @vb_muted; font-size: 13px; }\n"
  ".vb-browser .vb-tab-active .vb-tab-content label { color: @vb_fg; }\n"
  ".vb-browser .vb-tab-close { min-width: 16px; min-height: 16px; padding: 0; border: none;\n"
  "  box-shadow: none; background: transparent; border-radius: 50%; }\n"
  ".vb-browser .vb-tab-close { transition: background-color 100ms ease; }\n"
  ".vb-browser .vb-tab:focus-visible { outline: 2px solid @vb_accent; outline-offset: -4px; border-radius: 14px; }\n"
  ".vb-browser .vb-tab-close:hover { background-color: alpha(@vb_fg, 0.12); }\n"
  ".vb-browser .vb-tab-close image { -gtk-icon-size: 12px; }\n"
  ".vb-browser .vb-tab-close { color: @vb_muted; }\n"
  ".vb-browser .vb-tab-close:hover { color: @vb_fg; }\n"
  ".vb-browser .vb-icon image { -gtk-icon-size: 18px; }\n"
  ".vb-browser .vb-icon.vb-starred, .vb-browser .vb-icon.vb-starred image { color: @vb_accent; }\n"
  ".vb-browser .vb-icon { min-width: 32px; min-height: 32px; padding: 0; border: none; box-shadow: none;\n"
  "  background: transparent; border-radius: 50%; color: @vb_fg; transition: background-color 100ms ease; }\n"
  ".vb-browser .vb-icon:hover { background-color: @vb_hover; }\n"
  ".vb-browser .vb-icon:active { background-color: alpha(@vb_fg, 0.16); }\n"
  ".vb-browser .vb-icon:disabled { opacity: 0.38; }\n"
  ".vb-browser menubutton.vb-icon > button { min-width: 32px; min-height: 32px; padding: 0; border: none;\n"
  "  box-shadow: none; background: transparent; border-radius: 50%; color: @vb_fg; }\n"
  ".vb-browser menubutton.vb-icon > button:hover { background-color: @vb_hover; }\n"
  ".vb-browser menubutton.vb-icon > button:active { background-color: alpha(@vb_fg, 0.16); }\n"
  ".vb-browser .vb-omnibox menubutton.vb-icon > button { min-width: 28px; min-height: 28px; }\n"
  ".vb-browser .vb-newtab { min-width: 28px; min-height: 28px; margin: 2px 4px; }\n"
  ".vb-browser .vb-toolbar { background-color: @vb_toolbar; padding: 6px 8px; min-height: 46px; }\n"
  ".vb-browser .vb-bookmarks { background-color: @vb_toolbar; padding: 0 8px 4px 8px; min-height: 28px; }\n"
  ".vb-browser .vb-bm { min-height: 24px; padding: 2px 8px; border-radius: 12px; background: none; border: none; box-shadow: none; color: @vb_fg; font-size: 12.5px; }\n"
  ".vb-browser .vb-bm:hover { background-color: alpha(@vb_fg, 0.08); }\n"
  ".vb-browser .vb-omnibox { background-color: @vb_omni; border-radius: 17px; min-height: 34px;\n"
  "  margin: 0 8px; padding: 0 6px 0 4px; }\n"
  ".vb-browser .vb-omnibox:focus-within { background-color: @vb_toolbar; box-shadow: 0 1px 6px alpha(#000, 0.22); }\n"
  ".vb-browser .vb-omni-entry { background: transparent; border: none; box-shadow: none; min-height: 34px;\n"
  "  font-size: 14px; color: @vb_fg; padding: 0 6px; }\n"
  ".vb-browser .vb-omnibox entry, .vb-browser .vb-omnibox entry:focus, .vb-browser .vb-omnibox entry:focus-within {\n"
  "  outline: none; box-shadow: none; border: none; background: transparent; }\n"
  ".vb-browser .vb-omnibox .vb-icon { min-width: 28px; min-height: 28px; }\n"
  ".vb-browser .vb-omni-entry text, .vb-browser .vb-omni-entry placeholder { margin: 0; padding: 0; }\n"
  ".vb-browser .vb-loadbar trough { min-height: 2px; background: transparent; border: none; border-radius: 0; }\n"
  ".vb-browser .vb-loadbar progress { min-height: 2px; background-color: @vb_accent; border-radius: 0; }\n"
  ".vb-browser .vb-find { background-color: @vb_toolbar; border-radius: 10px; padding: 6px 8px;\n"
  "  margin: 12px 16px; box-shadow: 0 2px 10px alpha(#000, 0.25); }\n"
  ".vb-browser .vb-find entry { min-width: 220px; }\n"
  ".vb-browser .vb-bubble { background-color: @vb_toolbar; border-radius: 6px; padding: 4px 10px;\n"
  "  margin: 10px; box-shadow: 0 1px 4px alpha(#000, 0.25); color: @vb_muted; }\n"
  ".vb-browser .vb-dl-btn { min-height: 24px; padding: 0 10px; border-radius: 12px; border: none; box-shadow: none;\n"
  "  background: transparent; color: @vb_accent; font-size: 12.5px; }\n"
  ".vb-browser .vb-dl-btn:hover { background-color: alpha(@vb_accent, 0.14); }\n"
  ".vb-browser .vb-downloads { background-color: @vb_toolbar; border-top: 1px solid @vb_line; padding: 6px 10px; }\n"
  ".vb-browser .vb-dl { background-color: @vb_omni; border-radius: 10px; padding: 4px 6px 4px 12px; margin: 2px 6px 2px 0; }\n"
  ".vb-browser .vb-muted { color: @vb_muted; }\n"
  ".vb-browser .vb-dot { min-width: 4px; min-height: 4px; border-radius: 50%; background-color: @vb_fg; }\n"
  ".vb-browser popover > contents { background-color: @vb_toolbar; color: @vb_fg; border-radius: 12px;\n"
  "  padding: 6px; box-shadow: 0 4px 18px alpha(#000, 0.28); }\n"
  ".vb-browser .vb-menu-item { background: transparent; border: none; box-shadow: none; border-radius: 8px;\n"
  "  padding: 8px 12px; min-width: 240px; color: @vb_fg; transition: background-color 100ms ease; }\n"
  ".vb-browser .vb-menu-item:hover { background-color: @vb_hover; }\n"
  ".vb-browser .vb-menu-item label { font-size: 13px; }\n"
  ".vb-browser .vb-sep { min-height: 1px; background-color: @vb_line; margin: 6px 4px; }\n"
  ".vb-browser .vb-check { padding: 4px 6px; }\n"
  ".vb-browser .vb-suggest { background: transparent; border: none; box-shadow: none; border-radius: 8px;\n"
  "  padding: 8px 12px; color: @vb_fg; }\n"
  ".vb-browser .vb-suggest:hover, .vb-browser .vb-suggest.vb-sel { background-color: @vb_hover; }\n"
  ".vb-browser .vb-suggest label { font-size: 14px; }\n"
  ".vb-browser .vb-suggest-url { color: @vb_muted; font-size: 12px; }\n"
  ".vb-browser .vb-dl-bubble { background-color: @vb_toolbar; border-radius: 12px; padding: 10px;\n"
  "  margin: 12px; box-shadow: 0 2px 10px alpha(#000, 0.25); }\n"
  ".vb-browser .vb-zoom-row { padding: 4px 8px; }\n"
  ".vb-browser .vb-zoom-level { min-width: 56px; min-height: 28px; padding: 0 6px; border: none;\n"
  "  box-shadow: none; background: transparent; color: @vb_fg; }\n"
  ".vb-browser .vb-zoom-level:hover { background-color: @vb_hover; }\n"
  ".vb-browser button:focus-visible { outline: 2px solid @vb_accent; outline-offset: -2px; }\n";

GtkCssProvider *look_provider = NULL;
GSettings *scheme_settings = NULL;

gboolean system_prefers_dark(void) {
  const char *forced = g_getenv("VIBE_BROWSER_THEME"); /* "light" or "dark", for testing */
  if (forced) return g_strcmp0(forced, "dark") == 0;
  GSettingsSchemaSource *src = g_settings_schema_source_get_default();
  if (!src || !g_settings_schema_source_lookup(src, "org.gnome.desktop.interface", TRUE)) return FALSE;
  if (!scheme_settings) scheme_settings = g_settings_new("org.gnome.desktop.interface");
  char *scheme = g_settings_get_string(scheme_settings, "color-scheme");
  gboolean dark = g_strcmp0(scheme, "prefer-dark") == 0;
  g_free(scheme);
  return dark;
}

void apply_look(void) {
  GdkDisplay *display = gdk_display_get_default();
  if (!display) return;
  if (!look_provider) {
    look_provider = gtk_css_provider_new();
    gtk_style_context_add_provider_for_display(display, GTK_STYLE_PROVIDER(look_provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
  }
  char *css = g_strconcat(look_dark ? DARK_COLORS : LIGHT_COLORS, LOOK_RULES, NULL);
  gtk_css_provider_load_from_string(look_provider, css);
  g_free(css);
  tab_redraw_all();
}

void on_scheme_changed(GSettings *s, const char *key, gpointer data) {
  (void)s; (void)key; (void)data;
  if (g_atomic_int_get(&host_theme)) return; /* the app has said which theme it has: that one counts */
  look_dark = system_prefers_dark();
  engine_set_dark(look_dark);
  apply_look();
}

/* ---- the panel's widgets ---- */

/* GTK 4 widgets have no "width" property to watch. The spacer at the end of the tab row takes what is left of the row,
 * so its width changes with the row: its draw function runs when it is resized, and lays the tabs out again then (at
 * the start too, when the tabs were made before the window had a width). Nothing runs while the size stays the same. */
int strip_width = -1;
void draw_spacer(GtkDrawingArea *area, cairo_t *cr, int width, int height, gpointer data) {
  (void)area; (void)cr; (void)height; (void)data;
  if (width == strip_width) return;
  strip_width = width;
  relayout_tabs();
}

GtkWidget *icon_button(const char *icon, const char *tip, GCallback cb, gpointer data) {
  GtkWidget *b = gtk_button_new_from_icon_name(icon);
  gtk_widget_add_css_class(b, "vb-icon");
  gtk_widget_set_tooltip_text(b, tip);
  gtk_accessible_update_property(GTK_ACCESSIBLE(b), GTK_ACCESSIBLE_PROPERTY_LABEL, tip, -1); /* what a screen reader says */
  if (cb) g_signal_connect(b, "clicked", cb, data);
  return b;
}

void on_plus(GtkButton *b, gpointer d) { (void)b; (void)d; tab_new(NULL, FALSE, TRUE); }


void menu_act(GtkButton *b, gpointer d) {
  (void)d;
  gtk_popover_popdown(GTK_POPOVER(menu_pop));
  switch (GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "act"))) {
    case ACT_NEWTAB: tab_new(NULL, FALSE, TRUE); break;
    case ACT_PRIVATE: tab_new(NULL, TRUE, TRUE); break;
    case ACT_HISTORY: open_internal("history"); break;
    case ACT_DOWNLOADS: open_internal("downloads"); break;
    case ACT_BOOKMARKS: open_internal("bookmarks"); break;
    case ACT_SETTINGS: open_internal("settings"); break;
    case ACT_PLUGINS: open_internal("plugins"); break;
    case ACT_FIND: find_show(TRUE); break;
    case ACT_PRINT: print_page(cur); break;
    case ACT_REOPEN: reopen_closed(); break;
    default: break;
  }
}

GtkWidget *menu_item(const char *label, const char *accel, const char *icon, int act) {
  GtkWidget *b = gtk_button_new();
  GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
  GtkWidget *ic = gtk_image_new_from_icon_name(icon);
  gtk_image_set_pixel_size(GTK_IMAGE(ic), 16);
  GtkWidget *l = gtk_label_new(label);
  gtk_label_set_xalign(GTK_LABEL(l), 0);
  gtk_widget_set_hexpand(l, TRUE);
  GtkWidget *a = gtk_label_new(accel);
  gtk_widget_add_css_class(a, "vb-muted");
  gtk_box_append(GTK_BOX(row), ic);
  gtk_box_append(GTK_BOX(row), l);
  gtk_box_append(GTK_BOX(row), a);
  gtk_button_set_child(GTK_BUTTON(b), row);
  gtk_widget_add_css_class(b, "vb-menu-item");
  g_object_set_data(G_OBJECT(b), "act", GINT_TO_POINTER(act));
  g_signal_connect(b, "clicked", G_CALLBACK(menu_act), NULL);
  return b;
}

void on_zoom_in(GtkButton *b, gpointer d) { (void)b; (void)d; zoom(0.1); }
void on_zoom_out(GtkButton *b, gpointer d) { (void)b; (void)d; zoom(-0.1); }
void on_zoom_reset(GtkButton *b, gpointer d) { (void)b; (void)d; zoom(0); }

/* Zoom row of the menu: minus, the current level, plus. */
GtkWidget *zoom_row(void) {
  GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_widget_add_css_class(row, "vb-zoom-row");
  GtkWidget *name = gtk_label_new("Zoom");
  gtk_label_set_xalign(GTK_LABEL(name), 0);
  gtk_widget_set_hexpand(name, TRUE);
  GtkWidget *minus = icon_button("list-remove-symbolic", "Zoom out (Ctrl+-)", G_CALLBACK(on_zoom_out), NULL);
  zoom_label = gtk_button_new_with_label("100%");
  gtk_widget_add_css_class(zoom_label, "vb-zoom-level");
  gtk_widget_set_tooltip_text(zoom_label, "Reset zoom (Ctrl+0)");
  g_signal_connect(zoom_label, "clicked", G_CALLBACK(on_zoom_reset), NULL);
  GtkWidget *plus = icon_button("vb-add-symbolic", "Zoom in (Ctrl+=)", G_CALLBACK(on_zoom_in), NULL);
  gtk_box_append(GTK_BOX(row), name);
  gtk_box_append(GTK_BOX(row), minus);
  gtk_box_append(GTK_BOX(row), zoom_label);
  gtk_box_append(GTK_BOX(row), plus);
  return row;
}

void on_menu_show(GtkPopover *p, gpointer d) {
  (void)p; (void)d;
  if (cur && zoom_label) {
    char *s = g_strdup_printf("%.0f%%", engine_view_zoom(cur->view) * 100.0);
    gtk_button_set_label(GTK_BUTTON(zoom_label), s);
    g_free(s);
  }
}

GtkWidget *menu_sep(void) {
  GtkWidget *s = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class(s, "vb-sep");
  return s;
}

/* Three vertical dots, the menu icon of the Chrome toolbar (the icon theme has no vertical version). */
GtkWidget *dots_icon(void) {
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 3);
  gtk_widget_set_halign(box, GTK_ALIGN_CENTER);
  gtk_widget_set_valign(box, GTK_ALIGN_CENTER);
  for (int i = 0; i < 3; i++) {
    GtkWidget *d = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_widget_set_size_request(d, 4, 4);
    gtk_widget_add_css_class(d, "vb-dot");
    gtk_box_append(GTK_BOX(box), d);
  }
  return box;
}

/* A pinned tab moves to the front of the strip, after the other pinned tabs; unpinned, it stays
   right after them. Only the order and the flag change: the page is not reloaded. */
void tab_place(Tab *t, guint at) {
  g_ptr_array_remove(tabs, t);
  g_ptr_array_insert(tabs, (gint)at, t);
  GtkWidget *before = at == 0 ? NULL : tab_at(at - 1)->tabw;
  gtk_box_reorder_child_after(GTK_BOX(strip), t->tabw, before);
  session_save();
}

void tab_set_pinned(Tab *t, gboolean on) {
  if (t->pinned == on) return;
  guint others = 0;
  for (guint i = 0; i < tabs->len; i++) if (tab_at(i) != t && tab_at(i)->pinned) others++;
  t->pinned = on;
  gtk_widget_set_visible(t->toggle_label, !on);
  gtk_widget_set_visible(t->close_btn, !on);
  gtk_widget_set_halign(t->strip_box, on ? GTK_ALIGN_CENTER : GTK_ALIGN_FILL);
  gtk_widget_set_margin_start(t->strip_box, on ? 0 : tab_pad);
  gtk_widget_set_margin_end(t->strip_box, on ? 0 : tab_pad);
  tab_place(t, others);
  relayout_tabs();
  refresh_tab_flags();
  session_save();
}

void on_tab_menu_pin(GtkButton *b, gpointer data) {
  Tab *t = data;
  GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
  if (pop) gtk_popover_popdown(GTK_POPOVER(pop));
  tab_set_pinned(t, !t->pinned);
}

void on_tab_menu_close(GtkButton *b, gpointer data) {
  GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
  if (pop) gtk_popover_popdown(GTK_POPOVER(pop));
  g_idle_add(close_tab_idle, data); /* after the menu is gone: closing the tab frees the widget the menu hangs on */
}

/* "closed" runs inside the popover's own signal, so it is unparented afterwards. */
void on_tab_menu_closed(GtkPopover *p, gpointer data) {
  Tab *t = data;
  if (t && t->menu_pop == GTK_WIDGET(p)) t->menu_pop = NULL;
  g_idle_add(ctx_unparent_idle, g_object_ref(p));
}

/* Right-click on a tab: Chrome's tab menu (pin or unpin, close). */
void on_tab_context(GtkGestureClick *g, int n, double x, double y, gpointer data) {
  (void)g; (void)n; (void)x; (void)y;
  Tab *t = data;
  if (t->menu_pop) { /* one menu at a time */
    GtkWidget *old = t->menu_pop;
    t->menu_pop = NULL;
    g_signal_handlers_disconnect_by_data(old, t);
    gtk_widget_unparent(old);
  }
  GtkWidget *pop = gtk_popover_new();
  t->menu_pop = pop;
  gtk_widget_set_parent(pop, t->tabw);
  gtk_widget_add_css_class(pop, "vb-popover");
  gtk_popover_set_has_arrow(GTK_POPOVER(pop), FALSE);
  g_signal_connect(pop, "closed", G_CALLBACK(on_tab_menu_closed), t);
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_popover_set_child(GTK_POPOVER(pop), box);
  GtkWidget *pin = gtk_button_new_with_label(t->pinned ? "Unpin tab" : "Pin tab");
  gtk_widget_add_css_class(pin, "flat");
  g_signal_connect(pin, "clicked", G_CALLBACK(on_tab_menu_pin), t);
  GtkWidget *close = gtk_button_new_with_label("Close tab");
  gtk_widget_add_css_class(close, "flat");
  g_signal_connect(close, "clicked", G_CALLBACK(on_tab_menu_close), t);
  gtk_box_append(GTK_BOX(box), pin);
  gtk_box_append(GTK_BOX(box), close);
  gtk_popover_popup(GTK_POPOVER(pop));
}

/* A bookmark on the bar: opened in the current tab. */
void on_bm_open(GtkButton *b, gpointer data) {
  (void)b;
  const char *url = data;
  if (cur) engine_view_load(cur->view, url);
  else tab_new(url, FALSE, TRUE);
}

/* The bar is shown when there is something on it, the user has not hidden it (Ctrl+Shift+B), and no page is full screen:
   an empty bar would only take 40 px under the toolbar. */
void bm_apply(void) {
  if (!bm_bar || !bm_holder) return;
  GPtrArray *it = bookmark_items();
  gboolean any = it && it->len > 0;
  gtk_widget_set_visible(bm_holder, any && !fullscreen_tab && setting_bool("bookmarks-bar", TRUE));
}

/* Right click on a bookmark: open in a new tab, open in a private tab, or remove it. */
gboolean bm_remove_idle(gpointer data) { /* after the menu is unparented from the button that is about to go */
  bookmark_remove(data);
  g_free(data);
  refresh_bookmarks_bar();
  sync_toolbar();
  return G_SOURCE_REMOVE;
}

void bm_menu_act(GtkButton *b, gpointer d) {
  GtkWidget *pop = d;
  const char *url = g_object_get_data(G_OBJECT(pop), "url");
  int act = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "act"));
  char *u = g_strdup(url);
  gtk_popover_popdown(GTK_POPOVER(pop));
  if (act == 0) tab_new(u, FALSE, TRUE);
  else if (act == 1) tab_new(u, TRUE, TRUE);
  else g_idle_add_full(G_PRIORITY_LOW, bm_remove_idle, g_strdup(u), NULL);
  g_free(u);
}

void on_bm_popover_closed(GtkPopover *p, gpointer d) {
  (void)d;
  g_idle_add(ctx_unparent_idle, g_object_ref(p));
}

void on_bm_right(GtkGestureClick *g, int n, double x, double y, gpointer url) {
  (void)n;
  GtkWidget *btn = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
  GtkWidget *pop = gtk_popover_new();
  gtk_widget_add_css_class(pop, "vb-ctx");
  g_object_set_data_full(G_OBJECT(pop), "url", g_strdup(url), g_free);
  GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  const char *names[3] = {"Open in new tab", "Open in private tab", "Remove"};
  for (int i = 0; i < 3; i++) {
    GtkWidget *it = gtk_button_new_with_label(names[i]);
    gtk_button_set_has_frame(GTK_BUTTON(it), FALSE);
    gtk_widget_set_halign(gtk_button_get_child(GTK_BUTTON(it)), GTK_ALIGN_START);
    g_object_set_data(G_OBJECT(it), "act", GINT_TO_POINTER(i));
    g_signal_connect(it, "clicked", G_CALLBACK(bm_menu_act), pop);
    gtk_box_append(GTK_BOX(box), it);
  }
  gtk_popover_set_child(GTK_POPOVER(pop), box);
  gtk_widget_set_parent(pop, btn);
  g_signal_connect(pop, "closed", G_CALLBACK(on_bm_popover_closed), NULL);
  GdkRectangle r = {(int)x, (int)y, 1, 1};
  gtk_popover_set_pointing_to(GTK_POPOVER(pop), &r);
  gtk_popover_popup(GTK_POPOVER(pop));
  gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
}

GdkContentProvider *bm_drag_prepare(GtkDragSource *src, double x, double y, gpointer data) {
  (void)src; (void)x; (void)y;
  GValue v = G_VALUE_INIT;
  g_value_init(&v, G_TYPE_STRING);
  g_value_take_string(&v, g_strdup_printf("bm:%u", GPOINTER_TO_UINT(data)));
  GdkContentProvider *p = gdk_content_provider_new_for_value(&v);
  g_value_unset(&v);
  return p;
}


/* What does not fit in the bar goes behind a ">>" button, as in Chrome. */
void bm_layout(int width) {
  if (!bm_bar || !bm_more || width <= 0) return;
  int more_w = 0;
  gtk_widget_measure(bm_more, GTK_ORIENTATION_HORIZONTAL, -1, NULL, &more_w, NULL, NULL);
  guint n = 0;
  for (GtkWidget *c = gtk_widget_get_first_child(bm_bar); c && c != bm_more; c = gtk_widget_get_next_sibling(c)) n++;
  int used = 16; /* the bar's padding */
  guint fit = 0;
  GtkWidget *c = gtk_widget_get_first_child(bm_bar);
  int widths[512];
  for (guint i = 0; i < n && i < 512; i++, c = gtk_widget_get_next_sibling(c)) {
    gtk_widget_set_visible(c, TRUE); /* measured as it would be shown */
    gtk_widget_measure(c, GTK_ORIENTATION_HORIZONTAL, -1, NULL, &widths[i], NULL, NULL);
  }
  for (guint i = 0; i < n && i < 512; i++) {
    int need = used + widths[i] + 2 + (i + 1 < n ? more_w + 2 : 0);
    if (need > width) break;
    used += widths[i] + 2;
    fit++;
  }
  /* fit = how many show; if all fit no ">>" is needed */
  if (fit >= n) { fit = n; }
  c = gtk_widget_get_first_child(bm_bar);
  for (guint i = 0; i < n; i++, c = gtk_widget_get_next_sibling(c)) gtk_widget_set_visible(c, i < fit);
  gtk_widget_set_visible(bm_more, fit < n);
  /* the list behind ">>" */
  GtkWidget *k;
  while ((k = gtk_widget_get_first_child(bm_more_box))) gtk_box_remove(GTK_BOX(bm_more_box), k);
  GPtrArray *items = bookmark_items();
  for (guint i = fit; items && i < items->len; i++) {
    Item *it = g_ptr_array_index(items, i);
    GtkWidget *b = gtk_button_new_with_label(it->title && *it->title ? it->title : it->url);
    gtk_button_set_has_frame(GTK_BUTTON(b), FALSE);
    gtk_widget_set_halign(gtk_button_get_child(GTK_BUTTON(b)), GTK_ALIGN_START);
    gtk_label_set_ellipsize(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(b))), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(gtk_button_get_child(GTK_BUTTON(b))), 40);
    g_signal_connect(b, "clicked", G_CALLBACK(on_bm_open), it->url);
    gtk_box_append(GTK_BOX(bm_more_box), b);
  }
}

void on_bm_probe_resize(GtkDrawingArea *a, int w, int h, gpointer d) { (void)a; (void)h; (void)d; bm_layout(w); }

/* Dropping a dragged bookmark on the bar: it goes where the pointer is. */
gboolean on_bm_drop(GtkDropTarget *dt, const GValue *value, double x, double y, gpointer d) {
  (void)dt; (void)y; (void)d;
  if (!G_VALUE_HOLDS_STRING(value) || !g_str_has_prefix(g_value_get_string(value), "bm:")) return FALSE;
  guint from = (guint)g_ascii_strtoull(g_value_get_string(value) + 3, NULL, 10);
  guint target = 0, i = 0;
  for (GtkWidget *c = gtk_widget_get_first_child(bm_bar); c && c != bm_more; c = gtk_widget_get_next_sibling(c), i++) {
    graphene_point_t p = GRAPHENE_POINT_INIT(0, 0), out;
    if (gtk_widget_get_visible(c) && gtk_widget_compute_point(c, bm_bar, &p, &out) && x > out.x + gtk_widget_get_width(c) / 2.0)
      target = i + 1;
  }
  bookmark_move(from, target);
  refresh_bookmarks_bar();
  return TRUE;
}

/* One button per bookmark, in the order they were saved. Called after each change to the bookmarks. */
void refresh_bookmarks_bar(void) {
  if (!bm_bar) return;
  GtkWidget *child;
  while ((child = gtk_widget_get_first_child(bm_bar)) && child != bm_more) gtk_box_remove(GTK_BOX(bm_bar), child);
  GPtrArray *items = bookmark_items();
  for (guint i = 0; items && i < items->len; i++) {
    Item *it = g_ptr_array_index(items, i);
    GtkWidget *label = gtk_label_new(it->title && *it->title ? it->title : it->url);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 22);
    GtkWidget *btn = gtk_button_new();
    gtk_button_set_child(GTK_BUTTON(btn), label);
    gtk_widget_add_css_class(btn, "vb-bm");
    gtk_widget_set_tooltip_text(btn, it->url);
    g_signal_connect(btn, "clicked", G_CALLBACK(on_bm_open), it->url);
    GtkGesture *rc = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(rc), GDK_BUTTON_SECONDARY);
    g_signal_connect(rc, "pressed", G_CALLBACK(on_bm_right), it->url);
    gtk_widget_add_controller(btn, GTK_EVENT_CONTROLLER(rc));
    GtkDragSource *ds = gtk_drag_source_new(); /* drag to reorder */
    gtk_drag_source_set_actions(ds, GDK_ACTION_MOVE);
    g_signal_connect(ds, "prepare", G_CALLBACK(bm_drag_prepare), GUINT_TO_POINTER(i));
    gtk_widget_add_controller(btn, GTK_EVENT_CONTROLLER(ds));
    gtk_box_insert_child_after(GTK_BOX(bm_bar), btn, i == 0 ? NULL : gtk_widget_get_prev_sibling(bm_more));
  }
  bm_apply();
  bm_layout(bm_probe ? gtk_widget_get_width(bm_probe) : 0);
}

/* The session: the tabs of the window are kept across runs, in strip order, one line each: "<flags>\t<address>".
 * Flags: "p" for a pinned tab, "*" for the shown one. An empty address is a new tab. Private tabs, the agent's tab
 * and pages of the browser itself (errors, warnings) are not kept. Written whenever the tabs change, and only when
 * the text differs from the last one written; nothing is written while the session is being restored. */
gboolean restoring = FALSE;
char *session_last = NULL;

/* Address changes come in bursts (a single-page app updates the address on every step): the session is written
 * once, half a second after the last one. */
guint session_timer = 0;
gboolean session_timer_fire(gpointer data) {
  (void)data;
  session_timer = 0;
  session_save();
  return G_SOURCE_REMOVE;
}
void session_save_soon(void) {
  if (!session_timer) session_timer = g_timeout_add(500, session_timer_fire, NULL);
}

void session_save(void) {
  if (restoring || !tabs) return;
  GString *out = g_string_new(NULL);
  for (guint i = 0; i < tabs->len; i++) {
    Tab *t = tab_at(i);
    const char *uri = tab_address(t);
    if (t->priv) continue;
    g_autofree char *failed = error_page_url(uri);
    if (failed) uri = failed;
    if (strcmp(uri, "about:blank") == 0 || strcmp(uri, "vibe:newtab") == 0) uri = "";
    else if (uri_is_internal(uri) && !restorable_page(uri)) continue;
    else if (strchr(uri, '\n') || strchr(uri, '\t')) continue;
    g_string_append_printf(out, "%s%s\t%s\n", t->pinned ? "p" : "", t == cur ? "*" : "", uri);
  }
  if (!session_last || strcmp(session_last, out->str) != 0) {
    session_write(out->str);
    g_free(session_last);
    session_last = g_strdup(out->str);
  }
  g_string_free(out, TRUE);
}

/* The tabs of the last run open again in their order, pinned as they were, and the one that was shown is selected;
 * the others load when they are first shown. With no session, a new tab. */
void session_restore(void) {
  char *text = session_read();
  gboolean legacy = FALSE; /* an earlier version kept only the addresses of the pinned tabs, one per line */
  if (!text) {
    text = pinned_load();
    legacy = TRUE;
  }
  Tab *first = NULL, *shown = NULL;
  restoring = TRUE;
  if (text) {
    char **lines = g_strsplit(text, "\n", -1);
    for (char **p = lines; p && *p; p++) {
      if (!**p) continue;
      const char *addr = *p;
      gboolean pinned = legacy, is_shown = FALSE;
      char *tab = strchr(*p, '\t');
      if (tab) { /* "<flags>\t<address>" */
        addr = tab + 1;
        pinned = memchr(*p, 'p', tab - *p) != NULL;
        is_shown = memchr(*p, '*', tab - *p) != NULL;
      }
      Tab *t = tab_restore(addr);
      if (pinned) tab_set_pinned(t, TRUE);
      if (!first) first = t;
      if (is_shown) shown = t;
    }
    g_strfreev(lines);
  }
  g_free(text);
  restoring = FALSE;
  if (!first) {
    tab_new(NULL, FALSE, TRUE);
    return;
  }
  tab_select(shown ? shown : first);
  sync_toolbar();
  session_save(); /* the session in the new format, also after an earlier version's pinned tabs */
}

/* A double-click on the empty part of the tab strip opens a new tab, as in Chrome. */
void on_strip_click(GtkGestureClick *g, int n, double x, double y, gpointer data) {
  (void)g; (void)data;
  if (n != 2) return;
  GtkWidget *w = gtk_widget_pick(tabrow_widget, x, y, GTK_PICK_DEFAULT);
  for (GtkWidget *p = w; p && p != tabrow_widget; p = gtk_widget_get_parent(p))
    if (gtk_widget_has_css_class(p, "vb-tab") || GTK_IS_BUTTON(p) || GTK_IS_SCROLLBAR(p)) return;
  tab_new(NULL, FALSE, TRUE);
}

static void build_tab_strip(GtkWidget *root) {
  /* tab strip */
  strip = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  GtkDropTarget *drop_target = NULL;
  GtkDropTarget *drop = gtk_drop_target_new(G_TYPE_STRING, GDK_ACTION_MOVE);
  g_signal_connect(drop, "drop", G_CALLBACK(on_strip_drop), NULL);
  g_signal_connect(drop, "motion", G_CALLBACK(on_strip_motion), NULL);
  g_signal_connect(drop, "leave", G_CALLBACK(on_strip_leave), NULL);
  drop_target = drop;
  strip_scroll = gtk_scrolled_window_new();
  gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(strip_scroll), GTK_POLICY_AUTOMATIC, GTK_POLICY_NEVER);
  /* the strip is as wide as its tabs (and scrolls when they do not fit), so the "+" button sits right after the last tab */
  gtk_widget_set_hexpand(strip_scroll, FALSE);
  gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(strip_scroll), TRUE);
  gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(strip_scroll), strip);
  GtkWidget *tabrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_controller(tabrow, GTK_EVENT_CONTROLLER(drop_target));
  gtk_widget_add_css_class(tabrow, "vb-strip");
  tabrow_widget = tabrow;
  GtkGesture *strip_click = gtk_gesture_click_new();
  g_signal_connect(strip_click, "pressed", G_CALLBACK(on_strip_click), NULL);
  gtk_widget_add_controller(tabrow, GTK_EVENT_CONTROLLER(strip_click));
  gtk_box_append(GTK_BOX(tabrow), strip_scroll);
  GtkWidget *newtab = icon_button("vb-add-symbolic", "New tab (Ctrl+T)", G_CALLBACK(on_plus), NULL);
  gtk_widget_add_css_class(newtab, "vb-newtab");
  gtk_box_append(GTK_BOX(tabrow), newtab);
  GtkWidget *spacer = gtk_drawing_area_new(); /* the rest of the row: a double-click here opens a tab */
  gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(spacer), draw_spacer, NULL, NULL);
  gtk_widget_set_hexpand(spacer, TRUE);
  gtk_box_append(GTK_BOX(tabrow), spacer);
  gtk_box_append(GTK_BOX(root), tabrow);

}

static GtkWidget *build_toolbar(GtkWidget *root) {
  /* toolbar: navigation, the address bar with the site button and bookmark star, and the menu */
  GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
  gtk_widget_add_css_class(bar, "vb-toolbar");
  toolbar_widget = bar;
  back_btn = icon_button("vb-back-symbolic", "Back (Alt+Left)", G_CALLBACK(on_back), NULL);
  forward_btn = icon_button("vb-forward-symbolic", "Forward (Alt+Right)", G_CALLBACK(on_forward), NULL);
  reload_btn = icon_button("vb-reload-symbolic", "Reload (Ctrl+R)", G_CALLBACK(on_reload), NULL);

  GtkWidget *omni = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
  omni_widget = omni;
  gtk_widget_add_css_class(omni, "vb-omnibox");
  gtk_widget_set_hexpand(omni, TRUE);
  lock_btn = gtk_menu_button_new();
  gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(lock_btn), "channel-insecure-symbolic");
  gtk_widget_add_css_class(lock_btn, "vb-icon");
  gtk_widget_set_tooltip_text(lock_btn, "Site settings");
  perm_build();
  entry = gtk_entry_new();
  gtk_widget_add_css_class(entry, "vb-omni-entry");
  gtk_widget_set_valign(entry, GTK_ALIGN_CENTER);
  update_placeholder();
  gtk_widget_set_hexpand(entry, TRUE);
  g_signal_connect(entry, "activate", G_CALLBACK(on_entry_activate), NULL);
  g_signal_connect(entry, "changed", G_CALLBACK(on_entry_changed), NULL);
  GtkEventController *entry_keys = gtk_event_controller_key_new();
  g_signal_connect(entry_keys, "key-pressed", G_CALLBACK(on_entry_key), NULL);
  gtk_widget_add_controller(entry, entry_keys);
  /* The first click in the bar selects the address, as in Chrome; the next ones place the cursor. */
  GtkGesture *entry_click = gtk_gesture_click_new();
  gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(entry_click), GTK_PHASE_CAPTURE);
  g_signal_connect(entry_click, "pressed", G_CALLBACK(on_entry_pressed), NULL);
  gtk_widget_add_controller(entry, GTK_EVENT_CONTROLLER(entry_click));
  GtkEventController *entry_focus = gtk_event_controller_focus_new();
  g_signal_connect(entry_focus, "enter", G_CALLBACK(on_entry_bar_entered), NULL);
  g_signal_connect(entry_focus, "leave", G_CALLBACK(on_entry_bar_left), NULL);
  gtk_widget_add_controller(entry, entry_focus);
  star_btn = icon_button("vb-star-border-symbolic", "Bookmark this page (Ctrl+D)", G_CALLBACK(on_star), NULL);
  gtk_box_append(GTK_BOX(omni), lock_btn);
  gtk_box_append(GTK_BOX(omni), entry);
  zoom_ind = gtk_button_new_with_label("100%");
  gtk_widget_add_css_class(zoom_ind, "vb-zoom-level");
  gtk_widget_set_tooltip_text(zoom_ind, "Reset zoom (Ctrl+0)");
  gtk_widget_set_visible(zoom_ind, FALSE);
  g_signal_connect(zoom_ind, "clicked", G_CALLBACK(on_zoom_reset), NULL);
  gtk_box_append(GTK_BOX(omni), zoom_ind);
  gtk_box_append(GTK_BOX(omni), star_btn);

  GtkWidget *menu_btn = gtk_menu_button_new();
  gtk_menu_button_set_child(GTK_MENU_BUTTON(menu_btn), dots_icon());
  gtk_widget_add_css_class(menu_btn, "vb-icon");
  gtk_widget_set_tooltip_text(menu_btn, "Menu");

  gtk_box_append(GTK_BOX(bar), back_btn);
  gtk_box_append(GTK_BOX(bar), forward_btn);
  gtk_box_append(GTK_BOX(bar), reload_btn);
  gtk_box_append(GTK_BOX(bar), omni);
  theme_btn = icon_button("vb-sun-symbolic", "Theme of this tab", G_CALLBACK(on_theme_tab), NULL);
  gtk_box_append(GTK_BOX(bar), theme_btn);
  gtk_box_append(GTK_BOX(bar), menu_btn);
  gtk_box_append(GTK_BOX(root), bar);
  return menu_btn;
}

static void build_bookmarks_bar(GtkWidget *root) {
  bm_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
  gtk_widget_set_overflow(bm_bar, GTK_OVERFLOW_HIDDEN);
  gtk_widget_add_css_class(bm_bar, "vb-bookmarks");
  bm_more = gtk_menu_button_new();
  gtk_menu_button_set_child(GTK_MENU_BUTTON(bm_more), gtk_label_new("\302\273")); /* >> */
  gtk_widget_set_tooltip_text(bm_more, "More bookmarks");
  gtk_widget_add_css_class(bm_more, "vb-bm");
  gtk_widget_set_visible(bm_more, FALSE);
  GtkWidget *more_pop = gtk_popover_new();
  gtk_widget_add_css_class(more_pop, "vb-popover");
  bm_more_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_popover_set_child(GTK_POPOVER(more_pop), bm_more_box);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(bm_more), more_pop);
  gtk_box_append(GTK_BOX(bm_bar), bm_more);
  GtkDropTarget *bm_drop = gtk_drop_target_new(G_TYPE_STRING, GDK_ACTION_MOVE);
  g_signal_connect(bm_drop, "drop", G_CALLBACK(on_bm_drop), NULL);
  gtk_widget_add_controller(bm_bar, GTK_EVENT_CONTROLLER(bm_drop));
  /* the frame: an overlay with a zero-height drawing area whose width is the room the bar has */
  bm_holder = gtk_overlay_new();
  gtk_overlay_set_child(GTK_OVERLAY(bm_holder), bm_bar);
  bm_probe = gtk_drawing_area_new();
  gtk_widget_set_hexpand(bm_probe, TRUE);
  gtk_widget_set_can_target(bm_probe, FALSE);
  gtk_widget_set_valign(bm_probe, GTK_ALIGN_START);
  gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(bm_probe), 0);
  g_signal_connect(bm_probe, "resize", G_CALLBACK(on_bm_probe_resize), NULL);
  gtk_overlay_add_overlay(GTK_OVERLAY(bm_holder), bm_probe);
  gtk_box_append(GTK_BOX(root), bm_holder);
  refresh_bookmarks_bar();

}

static GtkWidget *build_page_area(GtkWidget *root) {
  progress = gtk_progress_bar_new();
  gtk_widget_add_css_class(progress, "vb-loadbar");
  gtk_widget_set_visible(progress, FALSE);
  gtk_box_append(GTK_BOX(root), progress);

  /* the page, with the find bar floating over its top right and the status bubble over its bottom left */
  stack = gtk_stack_new();
  gtk_stack_set_transition_type(GTK_STACK(stack), GTK_STACK_TRANSITION_TYPE_NONE);
  gtk_widget_set_hexpand(stack, TRUE);
  gtk_widget_set_vexpand(stack, TRUE);
  GtkWidget *content = gtk_overlay_new();
  gtk_overlay_set_child(GTK_OVERLAY(content), stack);
  gtk_widget_set_vexpand(content, TRUE);

  find_bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
  gtk_widget_add_css_class(find_bar, "vb-find");
  gtk_widget_set_halign(find_bar, GTK_ALIGN_END);
  gtk_widget_set_valign(find_bar, GTK_ALIGN_START);
  find_entry = gtk_entry_new();
  gtk_entry_set_placeholder_text(GTK_ENTRY(find_entry), "Find in page");
  g_signal_connect(find_entry, "changed", G_CALLBACK(on_find_changed), NULL);
  g_signal_connect(find_entry, "activate", G_CALLBACK(on_find_next), NULL);
  GtkEventController *find_keys = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(find_keys, GTK_PHASE_CAPTURE);
  g_signal_connect(find_keys, "key-pressed", G_CALLBACK(on_find_key), NULL);
  gtk_widget_add_controller(find_entry, find_keys);
  find_status = gtk_label_new("");
  gtk_widget_add_css_class(find_status, "vb-muted");
  gtk_box_append(GTK_BOX(find_bar), find_entry);
  gtk_box_append(GTK_BOX(find_bar), find_status);
  gtk_box_append(GTK_BOX(find_bar), icon_button("go-up-symbolic", "Previous match", G_CALLBACK(on_find_prev), NULL));
  gtk_box_append(GTK_BOX(find_bar), icon_button("go-down-symbolic", "Next match", G_CALLBACK(on_find_next), NULL));
  gtk_box_append(GTK_BOX(find_bar), icon_button("vb-close-symbolic", "Close (Esc)", G_CALLBACK(on_find_close), NULL));
  gtk_overlay_add_overlay(GTK_OVERLAY(content), find_bar);
  gtk_widget_set_visible(find_bar, FALSE);

  status = gtk_label_new("");
  gtk_widget_add_css_class(status, "vb-bubble");
  gtk_widget_set_halign(status, GTK_ALIGN_START);
  gtk_widget_set_valign(status, GTK_ALIGN_END);
  gtk_overlay_add_overlay(GTK_OVERLAY(content), status);
  gtk_widget_set_visible(status, FALSE);
  gtk_box_append(GTK_BOX(root), content);

  return content;
}

static void build_downloads_bubble(GtkWidget *content) {
  /* downloads: chips at the bottom, shown while there are any */
  downloads_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_add_css_class(downloads_box, "vb-dl-bubble");
  gtk_widget_set_size_request(downloads_box, 340, -1);
  gtk_widget_set_halign(downloads_box, GTK_ALIGN_END);
  gtk_widget_set_valign(downloads_box, GTK_ALIGN_END);
  gtk_widget_set_visible(downloads_box, FALSE);
  gtk_overlay_add_overlay(GTK_OVERLAY(content), downloads_box);

}

static void build_popovers(GtkWidget *menu_btn) {
  /* popovers: address suggestions under the address bar, site switches and the menu */
  suggest_pop = gtk_popover_new();
  gtk_widget_set_parent(suggest_pop, entry);
  gtk_popover_set_autohide(GTK_POPOVER(suggest_pop), FALSE); /* keeps the keyboard in the address bar; focus leave closes it */
  gtk_popover_set_has_arrow(GTK_POPOVER(suggest_pop), FALSE);
  suggest_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  gtk_widget_set_size_request(suggest_box, 560, -1);
  gtk_popover_set_child(GTK_POPOVER(suggest_pop), suggest_box);

  shield_pop = gtk_popover_new();
  GtkWidget *shield_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
  gtk_widget_set_margin_start(shield_box, 8);
  gtk_widget_set_margin_end(shield_box, 8);
  gtk_widget_set_margin_top(shield_box, 6);
  gtk_widget_set_margin_bottom(shield_box, 6);
  shield_conn = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(shield_conn), 0);
  gtk_widget_add_css_class(shield_conn, "vb-muted");
  shield_ignore = gtk_label_new("");
  gtk_label_set_xalign(GTK_LABEL(shield_ignore), 0);
  gtk_widget_add_css_class(shield_ignore, "vb-muted");
  shield_ads = gtk_check_button_new_with_label("Block ads and trackers here");
  shield_js = gtk_check_button_new_with_label("Run JavaScript here");
  gtk_widget_add_css_class(shield_ads, "vb-check");
  gtk_widget_add_css_class(shield_js, "vb-check");
  g_signal_connect(shield_ads, "toggled", G_CALLBACK(on_shield_ads), NULL);
  g_signal_connect(shield_js, "toggled", G_CALLBACK(on_shield_js), NULL);
  gtk_box_append(GTK_BOX(shield_box), shield_conn);
  gtk_box_append(GTK_BOX(shield_box), shield_ignore);
  gtk_box_append(GTK_BOX(shield_box), shield_ads);
  gtk_box_append(GTK_BOX(shield_box), shield_js);
  gtk_popover_set_child(GTK_POPOVER(shield_pop), shield_box);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(lock_btn), shield_pop);

  menu_pop = gtk_popover_new();
  GtkWidget *menu_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
  gtk_widget_set_margin_start(menu_box, 2);
  gtk_widget_set_margin_end(menu_box, 2);
  gtk_box_append(GTK_BOX(menu_box), menu_item("New tab", "Ctrl+T", "vb-add-symbolic", ACT_NEWTAB));
  gtk_box_append(GTK_BOX(menu_box), menu_item("New private tab", "Ctrl+Shift+N", "security-high-symbolic", ACT_PRIVATE));
  gtk_box_append(GTK_BOX(menu_box), menu_item("Reopen closed tab", "Ctrl+Shift+T", "document-revert-symbolic", ACT_REOPEN));
  gtk_box_append(GTK_BOX(menu_box), menu_sep());
  gtk_box_append(GTK_BOX(menu_box), menu_item("Find in page", "Ctrl+F", "edit-find-symbolic", ACT_FIND));
  gtk_box_append(GTK_BOX(menu_box), menu_item("History", "Ctrl+H", "document-open-recent-symbolic", ACT_HISTORY));
  gtk_box_append(GTK_BOX(menu_box), menu_item("Downloads", "Ctrl+J", "folder-download-symbolic", ACT_DOWNLOADS));
  gtk_box_append(GTK_BOX(menu_box), menu_item("Print\342\200\246 (save as PDF)", "Ctrl+P", "document-print-symbolic", ACT_PRINT));
  gtk_box_append(GTK_BOX(menu_box), menu_item("Bookmarks", "Ctrl+Shift+O", "user-bookmarks-symbolic", ACT_BOOKMARKS));
  gtk_box_append(GTK_BOX(menu_box), menu_sep());
  gtk_box_append(GTK_BOX(menu_box), zoom_row());
  gtk_box_append(GTK_BOX(menu_box), menu_sep());
  gtk_box_append(GTK_BOX(menu_box), menu_item("Plugins", "", "application-x-addon-symbolic", ACT_PLUGINS));
  gtk_box_append(GTK_BOX(menu_box), menu_item("Settings", "", "emblem-system-symbolic", ACT_SETTINGS));
  gtk_popover_set_child(GTK_POPOVER(menu_pop), menu_box);
  g_signal_connect(menu_pop, "show", G_CALLBACK(on_menu_show), NULL);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(menu_btn), menu_pop);
  gtk_widget_add_css_class(suggest_pop, "vb-popover");
  gtk_widget_add_css_class(shield_pop, "vb-popover");
  gtk_widget_add_css_class(menu_pop, "vb-popover");

}

static void build_shortcuts(GtkWidget *root) {
  GtkEventController *key = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(key, GTK_PHASE_CAPTURE);
  g_signal_connect(key, "key-pressed", G_CALLBACK(on_key), NULL);
  gtk_widget_add_controller(root, key);
  GtkEventController *focus = gtk_event_controller_focus_new();
  g_signal_connect(focus, "enter", G_CALLBACK(on_focus_enter), NULL);
  gtk_widget_add_controller(root, focus);
}

GtkWidget *build_ui(void) {
  GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_add_css_class(root, "vb-browser");

  build_tab_strip(root);
  GtkWidget *menu_btn = build_toolbar(root);
  build_bookmarks_bar(root);
  GtkWidget *content = build_page_area(root);
  build_downloads_bubble(content);
  build_popovers(menu_btn);
  build_shortcuts(root);
  return root;
}

/* ---- the API the app calls ---- */

/* A link from another panel (the terminal's links): a new tab for `url`, selected. Returns -1 while the panel is not
 * up. Called on the UI thread, like the other calls the app makes. */
int vibe_plugin_open_url(const char *url) {
  if (!overlay || !stack || !url || !*url) return -1;
  tab_new(url, FALSE, TRUE);
  return 0;
}

int vibe_plugin_init(const vibe_host *h) {
  if (!h || h->abi != VIBE_NATIVE_ABI) return -1;
  host = h;
  return 0;
}

/* Runs on the GTK thread: the panel and the pages take the theme the host named. The pages of the browser itself
 * (vibe:newtab, history, ...) are made in the theme's colours, so the open ones are loaded again. */
gboolean theme_idle(gpointer data) {
  (void)data;
  gboolean dark = g_atomic_int_get(&host_theme) == 2;
  engine_set_dark(dark);
  theme_btn_update();
  if (!panel || dark == look_dark) return G_SOURCE_REMOVE;
  look_dark = dark;
  apply_look();
  for (guint i = 0; tabs && i < tabs->len; i++)
    if (uri_is_internal(view_uri(tab_at(i)->view))) engine_view_reload(tab_at(i)->view);
  return G_SOURCE_REMOVE;
}

/* Optional entry point (the host looks it up; plugins without it just do not hear about the theme): the app's theme,
 * 1 for dark. May be called from any thread, before or after the panel is open. */
void vibe_plugin_set_theme(int dark) {
  g_atomic_int_set(&host_theme, dark ? 2 : 1);
  g_idle_add(theme_idle, NULL);
}

/* The setting downloads-dir, or the user's Downloads folder. */
char *downloads_dir(void) {
  char *dir = setting_string("downloads-dir", "");
  if (!*dir) {
    g_free(dir);
    const char *xdg = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
    dir = g_strdup(xdg ? xdg : g_get_home_dir());
  }
  return dir;
}

int vibe_panel_open(char **argv) {
  (void)argv; /* the browser has no command to run */
  if (panel) return 0;
  overlay = app_overlay();
  if (!overlay) return -1;
  const char *dir = browser_data_dir();
  if (!dir) return -1;
  store_init(dir);

  char *root = plugin_root();
  char *runtime = root ? g_build_filename(root, "bin", NULL) : NULL; /* libcef.so and its files */
  GdkDisplay *display = gdk_display_get_default();
  if (root && display) { /* the plugin's own thin icons (back, forward, reload, ...) */
    char *icons = g_build_filename(root, "icons", NULL);
    gtk_icon_theme_add_search_path(gtk_icon_theme_get_for_display(display), icons);
    g_free(icons);
  }
  g_free(root);
  int init = engine_init(runtime ? runtime : "", dir);
  g_free(runtime);
  if (init != 0) {
    fprintf(stderr, "browser: page engine not started (%d)\n", init);
    return -1;
  }
  engine_set_nav_filter(on_nav, NULL);
  engine_set_page_provider(on_page, NULL);
  char *dl = downloads_dir();
  g_mkdir_with_parents(dl, 0700);
  engine_set_download_dir(dl);
  g_free(dl);

  panel = build_ui();
  tabs = g_ptr_array_new();
  gtk_overlay_add_overlay(GTK_OVERLAY(overlay), panel);
  gtk_widget_set_halign(panel, GTK_ALIGN_START);
  gtk_widget_set_valign(panel, GTK_ALIGN_START);
  gtk_widget_set_visible(panel, FALSE);

  look_dark = g_atomic_int_get(&host_theme) ? g_atomic_int_get(&host_theme) == 2 : system_prefers_dark();
  engine_set_dark(look_dark);
  apply_look();
  if (scheme_settings) g_signal_connect(scheme_settings, "changed::color-scheme", G_CALLBACK(on_scheme_changed), NULL);
  g_atomic_int_set(&ads_on, setting_bool("block-ads", TRUE));
  load_cosmetic();
  blocklist_start();
  g_timeout_add(2000, bg_refresh_timeout, NULL); /* the picture of the day, once the engine is up */
  session_restore();
  start_control();
  return 0;
}

/* Places the panel over the window at (x, y) with the size, in CSS pixels; hidden when not visible. */
void vibe_panel_frame(double x, double y, double w, double h, int visible) {
  if (!panel) return;
  gboolean show = visible && w >= 1 && h >= 1 && x >= 0 && y >= 0;
  if (show != panel_shown) {
    panel_shown = show;
    if (cur) engine_view_set_hidden(cur->view, !show);
  }
  if (!show) {
    gtk_widget_set_visible(panel, FALSE);
    return;
  }
  gtk_widget_set_margin_start(panel, (int)x);
  gtk_widget_set_margin_top(panel, (int)y);
  gtk_widget_set_size_request(panel, (int)w, (int)h);
  gtk_widget_set_visible(panel, TRUE);
}

