/*
 * Browser plugin (native, ABI 2): tabs, address bar, find, zoom, history, bookmarks, ad and tracker blocking,
 * per-site JavaScript, private tabs, downloads, permission prompts and a TLS warning page. The page engine is
 * behind src/engine.h (Chromium through CEF, drawn off-screen into GTK); this file uses only that API.
 *
 * Internal pages use the vibe: scheme (vibe:newtab, vibe:history, vibe:bookmarks, vibe:settings). Actions
 * (clear history, bookmark, per-site switches) are navigations to vibe:action?do=... that the navigation
 * policy catches; they only run when the page that asks is itself an internal page.
 */
#define _GNU_SOURCE
#include <dlfcn.h>
#include <gtk/gtk.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <cairo.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "blocker.h"
#include "engine.h"
#include "store.h"
#include "vibe_plugin.h"

#define MAX_CLOSED 20

static const vibe_host *host = NULL;
static void *app_overlay(void) { return host ? host->app_overlay() : NULL; }
static void app_eval(const char *script) { if (host) host->app_eval(script); }

const char *browser_data_dir(void) { return host && host->abi >= 2 ? host->data_dir : NULL; }

/* ---- state ---- */

typedef struct Tab {
  char *name;                       /* the stack child name */
  EngineView *view;
  EngineEvents events;              /* the callbacks of this view; user is the Tab */
  gboolean priv;
  /* The site state last applied to the view (see tab_apply_site): the host and its switches. */
  gboolean site_known, site_ads, site_js, site_domain;
  char *site_host;
  GtkWidget *strip_box;             /* the box in the tab strip: toggle + close */
  GtkWidget *toggle;                /* unused: the tab is strip_box */
  GtkWidget *toggle_label;
  GtkWidget *priv_icon;             /* shield shown for private tabs */
  GtkWidget *icon;                  /* the favicon */
  GtkWidget *tabw;                  /* the tab: overlay of the drawn shape and the content */
  GtkWidget *shape;                 /* drawing area: the tab shape */
  GtkWidget *close_btn;
  GtkWidget *spinner;
  gboolean active, hovered, sep_right, pinned;
  double sel_mix;                   /* 0 = inactive look, 1 = active look; eased by a tick callback */
  guint sel_tick;                   /* the tick callback id while the fade runs, else 0 */
  int drop_edge;                    /* a tab is being dragged over the strip: 1 = marker at this tab's left edge, 2 = right */
  gboolean was_loading;             /* the load state last seen: a progress tick does not change it */
  GtkWidget *menu_pop;              /* the open right-click menu of this tab, or NULL */
  char *tls_uri;                    /* the page that failed TLS, for "Continue anyway" */
  char *tls_host;
  int theme_mode;                   /* the page theme of this tab: 0 follows the app, 1 dark, 2 light (the button in the toolbar) */
  char *source_uri;                 /* a view-source tab: the page it shows (the engine reports that address) */
  gboolean headless;                /* the agent's tab: not in the strip, not in the history, not kept in the session */
  char *pending;                    /* a tab of the last run: the address it loads when it is first shown, else NULL */
} Tab;

static GPtrArray *tabs = NULL;
static Tab *cur = NULL;
static GQueue closed = G_QUEUE_INIT;
static gboolean strip_busy = FALSE;

/* Element hiding, shared by every tab: filters/cosmetic-generic.css, and filters/cosmetic-domains.tsv
 * (domain -> CSS rules, looked up per host). */
static char *generic_css = NULL;
static GHashTable *cosmetic_table = NULL;
static char *css_for_host(const char *host);
/* The "block ads and trackers" setting, read once and kept in step with it (the block filter runs per request). */
static gboolean ads_on = TRUE;

static GtkWidget *panel = NULL;
static GtkWidget *overlay = NULL;
static GtkWidget *stack = NULL;
static GtkWidget *strip = NULL;
static GtkWidget *entry = NULL;
static GtkWidget *back_btn = NULL, *forward_btn = NULL, *reload_btn = NULL;
static GtkWidget *lock_btn = NULL, *star_btn = NULL;
static GtkWidget *shield_pop = NULL, *shield_ads = NULL, *shield_js = NULL, *shield_ignore = NULL, *shield_conn = NULL;
static GtkWidget *progress = NULL;
static GtkWidget *find_bar = NULL, *find_entry = NULL, *find_status = NULL;
static GtkWidget *suggest_pop = NULL, *suggest_box = NULL;
static GtkWidget *downloads_box = NULL;
static GtkWidget *menu_pop = NULL;
static GtkWidget *zoom_label = NULL;
static gboolean bar_typing = FALSE;   /* the user is typing in the address bar (not the page) */
static GtkWidget *tabrow_widget = NULL, *strip_scroll = NULL;
static const int tab_space = 56; /* the new-tab button and the strip padding */
/* The shape of a tab: concave feet of radius tab_foot join it to the toolbar, its top corners have radius tab_radius,
 * and its content keeps tab_pad from the sides (the foot and 8 px more, so the close button never touches the curve). */
static const int tab_foot = 10, tab_radius = 12, tab_pad = 18;
static gint host_theme = 0; /* the app's theme as it told us: 0 not told yet, 1 light, 2 dark */
static gboolean look_dark = FALSE;
static void refresh_tab_flags(void);
static void relayout_tabs(void);
static void tab_redraw_all(void);
static void tab_update_loading(Tab *t);
static GtkWidget *status = NULL;
static GtkWidget *bm_holder = NULL, *bm_probe = NULL, *bm_more = NULL, *bm_more_box = NULL; /* the bar's frame, its width probe, the ">>" button and its list */
static GtkWidget *bm_bar = NULL;             /* the bookmarks bar under the toolbar */
static GtkWidget *toolbar_widget = NULL;     /* the navigation bar */
static Tab *fullscreen_tab = NULL;           /* the tab whose page is full screen: the bars are hidden meanwhile */
static gboolean panel_shown = FALSE;          /* the panel is on screen: only then does a page paint */
static void set_bars_visible(gboolean on);
static void refresh_bookmarks_bar(void);
static void bm_apply(void);
static void session_save(void);
static void on_tab_context(GtkGestureClick *g, int n, double x, double y, gpointer data);
static const int pin_width = 36;             /* a pinned tab: its icon only */
/* A download that finished this session, for the Downloads page (newest last). */
typedef struct { char *name; char *path; gboolean ok; gint64 when; } DoneDl;
static GPtrArray *done_downloads = NULL;

/* ---- helpers ---- */

static gboolean uri_is_internal(const char *uri) { return uri && g_str_has_prefix(uri, "vibe:"); }

/* The failed address of a vibe:error page: shown in the address bar, and loaded again by Reload. NULL for other pages. */
static char *error_page_url(const char *uri) {
  if (!uri || !g_str_has_prefix(uri, "vibe:error?")) return NULL;
  GHashTable *p = g_uri_parse_params(uri + strlen("vibe:error?"), -1, "&", G_URI_PARAMS_NONE, NULL);
  const char *u = p ? g_hash_table_lookup(p, "url") : NULL;
  char *out = u && *u ? g_strdup(u) : NULL;
  if (p) g_hash_table_unref(p);
  return out;
}

static char *host_of(const char *uri) {
  if (!uri) return NULL;
  GUri *u = g_uri_parse(uri, G_URI_FLAGS_NONE, NULL);
  if (!u) return NULL;
  const char *h = g_uri_get_host(u);
  char *out = h && *h ? g_strdup(h) : NULL;
  g_uri_unref(u);
  return out;
}

/* The placeholder of the address bar names the search engine in use. */
static void update_placeholder(void) {
  char *e = setting_string("search-engine", "google");
  const char *name = g_strcmp0(e, "duckduckgo") == 0 ? "DuckDuckGo" : g_strcmp0(e, "bing") == 0 ? "Bing" : "Google";
  g_free(e);
  char *txt = g_strdup_printf("Search %s or type a URL", name);
  if (entry) gtk_entry_set_placeholder_text(GTK_ENTRY(entry), txt);
  g_free(txt);
}

static const char *engine_template(void) {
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
static gboolean looks_like_address(const char *t, gboolean *local) {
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
static char *to_url(const char *text) {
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

static Tab *tab_at(guint i) { return g_ptr_array_index(tabs, i); }
Tab *tab_new(const char *uri, gboolean priv, gboolean select);

static Tab *tab_of_view(EngineView *v) {
  for (guint i = 0; tabs && i < tabs->len; i++) {
    Tab *t = tab_at(i);
    if (t->view == v) return t;
  }
  return NULL;
}

/* The engine returns NULL or a string valid until its next call on the view; these never return NULL. */
static const char *view_uri(EngineView *v) {
  const char *u = engine_view_uri(v);
  return u ? u : "";
}

static const char *view_title(EngineView *v) {
  const char *s = engine_view_title(v);
  return s ? s : "";
}

static void set_status(const char *text) {
  if (!status) return;
  gtk_label_set_text(GTK_LABEL(status), text ? text : "");
  gtk_widget_set_visible(status, text && *text);
}

/* The address a tab shows, or the one it loads when it is first shown (a tab of the last run). */
static const char *tab_address(Tab *t) { return t->pending ? t->pending : view_uri(t->view); }

static char *title_or_url(Tab *t) {
  const char *title = view_title(t->view);
  const char *uri = view_uri(t->view);
  if (t->pending) return g_strdup(strcmp(t->pending, "vibe:newtab") == 0 ? "New tab" : t->pending);
  if (title && *title) return g_strdup(title);
  if (uri && strcmp(uri, "about:blank") != 0 && *uri) return g_strdup(uri);
  return g_strdup("New tab");
}

/* ---- blocking and per-site state ---- */

static char *plugin_root(void) {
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
static GMutex block_mu;
static gboolean on_block(void *user, const char *url, const char *page_host, int kind) {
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
static void tab_apply_site(Tab *t, const char *uri) {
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
static void tab_load(Tab *t, const char *uri) {
  tab_apply_site(t, uri);
  engine_view_load(t->view, uri);
}

static void apply_site_all(void) {
  for (guint i = 0; tabs && i < tabs->len; i++) {
    Tab *t = tab_at(i);
    tab_apply_site(t, view_uri(t->view));
  }
}

/* The CSS rules for a host: the rules of the host and of each parent domain (ABP applies a domain's rules to
 * its subdomains). Returns NULL when there are none. */
static char *css_for_host(const char *host) {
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

static void load_cosmetic(void) {
  char *root = plugin_root();
  if (!root) return;
  char *css_path = g_build_filename(root, "filters", "cosmetic-generic.css", NULL);
  char *table_path = g_build_filename(root, "filters", "cosmetic-domains.tsv", NULL);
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
  g_free(root);
}

/* The request blocker reads the rule files of filters/ once; the engine asks it for each request. */
static void blocklist_start(void) {
  char *root = plugin_root();
  char *dir = root ? g_build_filename(root, "filters", NULL) : NULL;
  g_free(root);
  if (!dir || blocker_load(dir) < 0) fprintf(stderr, "browser: no filter lists (%s)\n", dir ? dir : "?");
  g_free(dir);
  engine_set_block_filter(on_block, NULL);
}

/* ---- internal pages ---- */

static void append_escaped(GString *out, const char *s) {
  char *e = g_markup_escape_text(s ? s : "", -1);
  g_string_append(out, e);
  g_free(e);
}

static const char *PAGE_STYLE =
  ":root{--bg:#ffffff;--fg:#202124;--mut:#5f6368;--line:#dadce0;--acc:#1a73e8;--hover:#f1f3f4;--card:#f1f3f4;color-scheme:light}\n"
  ":root[data-theme=dark]{--bg:#202124;--fg:#e8eaed;--mut:#9aa0a6;--line:#3c4043;"
  "--acc:#8ab4f8;--hover:#303134;--card:#303134;color-scheme:dark}\n"
  "*{box-sizing:border-box}\n"
  "html,body{margin:0;background:var(--bg);color:var(--fg);font:14px/1.45 system-ui,sans-serif}\n"
  ".wrap{max-width:760px;margin:0 auto;padding:48px 24px 64px}\n"
  ".wide{max-width:980px}\n"
  ".ntp{padding-top:12vh;max-width:820px}\n"
  "h1{font-size:22px;font-weight:400;margin:0 0 20px}\n"
  "h2{font-size:13px;font-weight:500;color:var(--mut);margin:28px 0 10px}\n"
  "a{color:var(--fg);text-decoration:none}\n"
  ".search{display:flex;align-items:center;height:46px;border-radius:23px;background:var(--hover);\n"
  "  padding:0 20px;max-width:584px;margin:0 auto;box-shadow:0 1px 6px rgba(0,0,0,.18)}\n"
  ".search input,.filter{flex:1;border:0;background:transparent;font-size:15px;color:var(--fg);outline:none;\n"
  "  font-family:inherit;padding:8px 4px}\n"
  ".filter{border-radius:18px;background:var(--hover);padding:9px 16px;max-width:360px}\n"
  ".tiles{display:flex;flex-wrap:wrap;gap:16px;justify-content:center;margin:40px auto 0;max-width:760px}\n"
  ".tilew{position:relative}\n"
  ".tilew .x{position:absolute;top:6px;right:6px;width:22px;height:22px;line-height:22px;text-align:center;border-radius:50%;\n"
  "  background:rgba(0,0,0,.55);color:#fff;font-size:15px;opacity:0}\n"
  ".tilew:hover .x{opacity:1}.tilew .x:hover{background:rgba(0,0,0,.8)}\n"
  ".tile{display:block;width:168px;padding:8px;border-radius:12px;background:var(--card);text-align:center}\n"
  ".logo{text-align:center;font:500 76px/1 'Product Sans',Arial,sans-serif;letter-spacing:-2px;margin:0 0 30px}\n"
  ".logo i{font-style:normal}\n"
  ".shot{display:flex;align-items:center;justify-content:center;width:100%;height:104px;border-radius:8px;overflow:hidden;\n"
  "  background:var(--line);margin-bottom:8px}\n"
  ".shot img{width:100%;height:100%;object-fit:cover;object-position:top}\n"
  ".tile:hover{background:var(--line)}\n"
  ".addurl{width:100%;border:0;background:transparent;color:var(--fg);text-align:center;font:inherit;font-size:13px;outline:none}\n"
  ".tile.add{margin:0}\n"
  ".ava{display:inline-flex;align-items:center;justify-content:center;width:48px;height:48px;border-radius:50%;\n"
  "  background:var(--hover);font-size:20px;font-weight:500}\n"
  ".tt{display:block;white-space:nowrap;overflow:hidden;text-overflow:ellipsis;font-size:13px}\n"
  ".list{list-style:none;padding:0;margin:0 0 8px;border-top:1px solid var(--line)}\n"
  ".list li{display:flex;align-items:center;gap:12px;padding:10px 8px;border-bottom:1px solid var(--line)}\n"
  ".list li:hover{background:var(--hover)}\n"
  ".list .main{flex:1;min-width:0}\n"
  ".list .ttl{display:block;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}\n"
  ".list small{display:block;color:var(--mut);white-space:nowrap;overflow:hidden;text-overflow:ellipsis}\n"
  ".pill{display:inline-block;padding:7px 16px;border-radius:18px;background:var(--hover);color:var(--acc);\n"
  "  font-weight:500;margin:4px 8px 4px 0;border:1px solid transparent}\n"
  ".pill:hover{border-color:var(--line)}\n"
  ".pill.on{background:var(--acc);color:var(--bg)}\n"
  ".pill.danger{color:#d93025}\n"
  ".row{display:flex;align-items:center;justify-content:space-between;gap:16px;padding:14px 0;\n"
  "  border-bottom:1px solid var(--line)}\n"
  ".row .note{display:block;color:var(--mut);font-size:12px}\n"
  ".layout{display:flex;gap:32px}\n"
  ".side{width:200px;flex:none}\n"
  ".side a{display:block;padding:9px 14px;border-radius:18px;margin-bottom:4px}\n"
  ".side a:hover{background:var(--hover)}\n"
  ".main{flex:1;min-width:0}\n"
  "section{scroll-margin-top:24px}\n"
  ".err{max-width:600px;margin:12vh auto 0}\n"
  ".err .ico{color:var(--mut);margin-bottom:12px}\n"
  ".err p{color:var(--fg)}\n"
  ".err .code{color:var(--mut);font-size:12px;margin-top:-6px}\n"
  "details{margin-top:24px;border-top:1px solid var(--line);padding-top:14px}\n"
  "summary{cursor:pointer;color:var(--acc);font-weight:500}\n"
  ".empty{color:var(--mut);padding:12px 8px}\n"
  "a:focus-visible,summary:focus-visible,button:focus-visible{outline:2px solid var(--acc);outline-offset:2px;border-radius:8px}\n"
  ".search:focus-within,.filter:focus{box-shadow:0 0 0 2px var(--acc)}\n"
  "@media (prefers-reduced-motion:reduce){*{transition:none!important;animation:none!important}}\n";

/* "Today", "Yesterday" or the full date, for grouping the history list. */
static char *day_label(gint64 when) {
  GDateTime *dt = g_date_time_new_from_unix_local(when);
  GDateTime *now = g_date_time_new_now_local();
  GDateTime *yest = g_date_time_add_days(now, -1);
  char *out;
  if (!dt) out = g_strdup("Earlier");
  else if (g_date_time_get_year(dt) == g_date_time_get_year(now) && g_date_time_get_day_of_year(dt) == g_date_time_get_day_of_year(now))
    out = g_strdup("Today");
  else if (yest && g_date_time_get_year(dt) == g_date_time_get_year(yest) && g_date_time_get_day_of_year(dt) == g_date_time_get_day_of_year(yest))
    out = g_strdup("Yesterday");
  else out = g_date_time_format(dt, "%A, %e %B %Y");
  if (yest) g_date_time_unref(yest);
  if (now) g_date_time_unref(now);
  if (dt) g_date_time_unref(dt);
  return out ? out : g_strdup("Earlier");
}

/* The start and end (unix seconds) of the local calendar day that `when` falls in. */
static void day_bounds(gint64 when, gint64 *lo, gint64 *hi) {
  GDateTime *dt = g_date_time_new_from_unix_local(when);
  GDateTime *start = dt ? g_date_time_new_local(g_date_time_get_year(dt), g_date_time_get_month(dt),
                                                g_date_time_get_day_of_month(dt), 0, 0, 0) : NULL;
  GDateTime *next = start ? g_date_time_add_days(start, 1) : NULL;
  *lo = start ? g_date_time_to_unix(start) : when;
  *hi = next ? g_date_time_to_unix(next) : when + 1;
  if (next) g_date_time_unref(next);
  if (start) g_date_time_unref(start);
  if (dt) g_date_time_unref(dt);
}

static void append_link_row(GString *o, Item *it, const char *extra) {
  g_string_append(o, "<li data-t='");
  char *lower = g_utf8_strdown(it->title[0] ? it->title : it->url, -1);
  char *lu = g_utf8_strdown(it->url, -1);
  append_escaped(o, lower);
  g_string_append(o, " ");
  append_escaped(o, lu);
  g_free(lower);
  g_free(lu);
  g_string_append(o, "'><div class='main'><a class='ttl' href='");
  append_escaped(o, it->url);
  g_string_append(o, "'>");
  append_escaped(o, it->title[0] ? it->title : it->url);
  g_string_append(o, "</a><small>");
  append_escaped(o, it->url);
  g_string_append(o, "</small></div>");
  if (extra) g_string_append(o, extra);
  g_string_append(o, "</li>");
}

static gboolean tab_valid(Tab *t);

/* ---- thumbnails of the sites visited most, for the New Tab page ----
 * After a page has loaded (not in a private tab) its picture is kept, small, in the data folder: one per site. */

static char *thumb_path(const char *host) {
  const char *dir = browser_data_dir();
  if (!dir || !host) return NULL;
  char *sum = g_compute_checksum_for_string(G_CHECKSUM_SHA1, host, -1);
  char *p = g_strdup_printf("%s/thumbs/%s.jpg", dir, sum);
  g_free(sum);
  return p;
}

typedef struct { Tab *tab; char *uri; char *host; char *png; } ThumbReq;

static void thumb_free(ThumbReq *r) {
  g_free(r->uri); g_free(r->host); g_free(r->png);
  g_free(r);
}

static void thumb_done(void *user, gboolean ok) {
  ThumbReq *r = user;
  char *dst = ok ? thumb_path(r->host) : NULL;
  if (dst) {
    GdkPixbuf *pb = gdk_pixbuf_new_from_file_at_scale(r->png, 320, -1, TRUE, NULL);
    if (pb) {
      char *dir = g_path_get_dirname(dst);
      g_mkdir_with_parents(dir, 0700);
      g_free(dir);
      if (!gdk_pixbuf_save(pb, dst, "jpeg", NULL, "quality", "70", NULL)) g_remove(dst);
      g_object_unref(pb);
    }
  }
  g_free(dst);
  g_remove(r->png);
  thumb_free(r);
}

/* The page must still be there, and the same, a moment after it loaded (it is drawn by then). */
static gboolean thumb_timeout(gpointer data) {
  ThumbReq *r = data;
  if (!tab_valid(r->tab) || r->tab != cur || r->tab->priv || g_strcmp0(view_uri(r->tab->view), r->uri) != 0 || !panel_shown) {
    thumb_free(r);
    return G_SOURCE_REMOVE;
  }
  const char *dir = browser_data_dir();
  r->png = dir ? g_strdup_printf("%s/thumb-%u.png", dir, g_random_int()) : NULL;
  if (!r->png) { thumb_free(r); return G_SOURCE_REMOVE; }
  engine_view_screenshot(r->tab->view, r->png, thumb_done, r);
  return G_SOURCE_REMOVE;
}

static void thumb_schedule(Tab *t, const char *uri) {
  if (t->priv || !(g_str_has_prefix(uri, "http://") || g_str_has_prefix(uri, "https://"))) return;
  char *host = host_of(uri);
  char *path = thumb_path(host);
  gboolean fresh = FALSE;
  if (path) {
    GStatBuf st;
    fresh = g_stat(path, &st) == 0 && g_get_real_time() / G_USEC_PER_SEC - st.st_mtime < 24 * 3600; /* once a day is enough */
    g_free(path);
  }
  if (!host || fresh) { g_free(host); return; }
  ThumbReq *r = g_new0(ThumbReq, 1);
  r->tab = t; r->uri = g_strdup(uri); r->host = host;
  g_timeout_add(1800, thumb_timeout, r);
}

typedef struct { char *host, *url, *title; int n; } Site;
static void site_free(gpointer p) { Site *s = p; g_free(s->host); g_free(s->url); g_free(s->title); g_free(s); }
static gint site_cmp(gconstpointer a, gconstpointer b) { return (*(Site *const *)b)->n - (*(Site *const *)a)->n; }

/* The sites visited most, over the last part of the history: at most max, the most visited first. */
static GPtrArray *most_visited(guint max) {
  GHashTable *by = g_hash_table_new(g_str_hash, g_str_equal);
  GPtrArray *all = g_ptr_array_new_with_free_func(site_free);
  { /* the shortcuts the user added come first */
    char **custom = host_list_get("ntp-custom");
    for (int i = 0; custom && custom[i]; i++) {
      char *host = host_of(custom[i]);
      if (!host || g_hash_table_contains(by, host) || host_list_has("ntp-hidden", host)) { g_free(host); continue; }
      Site *s = g_new0(Site, 1);
      s->host = host; s->n = 1000000 - i;
      s->url = g_strdup(custom[i]);
      s->title = g_strdup(host);
      g_hash_table_insert(by, s->host, s);
      g_ptr_array_add(all, s);
    }
    g_strfreev(custom);
  }
  GPtrArray *h = history_items();
  guint from = h->len > 4000 ? h->len - 4000 : 0;
  for (guint i = h->len; i-- > from;) {
    Item *it = g_ptr_array_index(h, i);
    if (!(g_str_has_prefix(it->url, "http://") || g_str_has_prefix(it->url, "https://"))) continue;
    char *host = host_of(it->url);
    if (!host) continue;
    if (host_list_has("ntp-hidden", host)) { g_free(host); continue; } /* removed from the start page by the user */
    Site *s = g_hash_table_lookup(by, host);
    if (s) { s->n++; g_free(host); continue; }
    s = g_new0(Site, 1);
    s->host = host; s->n = 1;
    const char *sl = strstr(it->url, "://") + 3;
    s->url = g_strndup(it->url, (gsize)(sl + strcspn(sl, "/?#") - it->url)); /* the site's front page */
    s->title = g_strdup(it->title && it->title[0] ? it->title : host);
    g_hash_table_insert(by, s->host, s);
    g_ptr_array_add(all, s);
  }
  g_hash_table_destroy(by);
  g_ptr_array_sort(all, site_cmp);
  if (all->len > max) g_ptr_array_set_size(all, max);
  return all;
}

static char *thumb_data_uri(const char *host) {
  char *path = thumb_path(host), *data = NULL;
  gsize len = 0;
  char *uri = NULL;
  if (path && g_file_get_contents(path, &data, &len, NULL) && len > 0) {
    char *b64 = g_base64_encode((const guchar *)data, len);
    uri = g_strconcat("data:image/jpeg;base64,", b64, NULL);
    g_free(b64);
  }
  g_free(data);
  g_free(path);
  return uri;
}

/* ---- the pictures behind the New Tab page (Bing's daily pictures: the last eight are kept, a different one each time) ----
 * <data>/ntp-bg/<yyyymmdd>.jpg with the caption in <yyyymmdd>.txt; renewed twice a day, older ones removed. */

#define BG_KEEP 8

static char *bg_dir(void) {
  const char *dir = browser_data_dir();
  return dir ? g_strdup_printf("%s/ntp-bg", dir) : NULL;
}

typedef struct { char *date, *url, *copy; } BgItem;
static void bg_item_free(gpointer p) { BgItem *i = p; g_free(i->date); g_free(i->url); g_free(i->copy); g_free(i); }
static GQueue bg_jobs = G_QUEUE_INIT;   /* BgItem: pictures still to download */
static gboolean bg_first = FALSE;       /* nothing was cached when this round began: the open New Tab is reloaded at once */

static void bg_next(void);
static gint name_cmp(gconstpointer a, gconstpointer b) { return strcmp(*(char *const *)a, *(char *const *)b); }

static void bg_img_done(void *user, const char *data, gsize len) {
  BgItem *it = user;
  char *dir = bg_dir();
  if (dir && data && len > 1000) {
    g_mkdir_with_parents(dir, 0700);
    char *img = g_strdup_printf("%s/%s.jpg", dir, it->date), *txt = g_strdup_printf("%s/%s.txt", dir, it->date);
    if (g_file_set_contents(img, data, (gssize)len, NULL)) {
      g_file_set_contents(txt, it->copy ? it->copy : "", -1, NULL);
      if (bg_first) { /* the first picture: show it now */
        bg_first = FALSE;
        if (cur && g_strcmp0(view_uri(cur->view), "vibe:newtab") == 0) engine_view_reload(cur->view);
      }
    }
    g_free(img); g_free(txt);
  }
  g_free(dir);
  bg_item_free(it);
  bg_next();
}

static void bg_next(void) {
  BgItem *it = g_queue_pop_head(&bg_jobs);
  if (!it) {
    /* all fetched: keep the newest BG_KEEP */
    char *dir = bg_dir();
    GDir *d = dir ? g_dir_open(dir, 0, NULL) : NULL;
    if (d) {
      GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
      const char *n;
      while ((n = g_dir_read_name(d))) if (g_str_has_suffix(n, ".jpg") && strlen(n) == 12) g_ptr_array_add(names, g_strndup(n, 8));
      g_dir_close(d);
      g_ptr_array_sort(names, name_cmp); /* by date: oldest first */
      for (guint i = 0; names->len > BG_KEEP && i < names->len - BG_KEEP; i++) {
        char *a = g_strdup_printf("%s/%s.jpg", dir, (char *)names->pdata[i]), *b = g_strdup_printf("%s/%s.txt", dir, (char *)names->pdata[i]);
        g_remove(a); g_remove(b);
        g_free(a); g_free(b);
      }
      g_ptr_array_free(names, TRUE);
    }
    g_free(dir);
    return;
  }
  char *full = g_strconcat("https://www.bing.com", it->url, NULL);
  engine_fetch(full, bg_img_done, it);
  g_free(full);
}

/* The answer is JSON: for each picture its date, the address of the 1920x1080 file and its caption. */
static char *json_next(const char **pos, const char *key) {
  char *pat = g_strdup_printf("\"%s\":\"", key);
  const char *p = strstr(*pos, pat);
  g_free(pat);
  if (!p) return NULL;
  p = strchr(p, ':') + 2;
  const char *e = p;
  while (*e && !(*e == '"' && e[-1] != '\\')) e++;
  *pos = e;
  return g_strndup(p, (gsize)(e - p));
}

static void bg_json_done(void *user, const char *data, gsize len) {
  (void)user;
  if (!data) return;
  char *json = g_strndup(data, len);
  const char *pos = json;
  char *dir = bg_dir();
  gboolean any_cached = FALSE;
  if (dir) { GDir *d = g_dir_open(dir, 0, NULL); if (d) { any_cached = g_dir_read_name(d) != NULL; g_dir_close(d); } }
  g_free(dir);
  bg_first = !any_cached;
  for (;;) {
    char *date = json_next(&pos, "startdate"), *url = json_next(&pos, "url"), *copy = json_next(&pos, "copyright");
    if (!date || !url || strlen(date) != 8 || url[0] != '/' || !strstr(url, "id=OHR")) { g_free(date); g_free(url); g_free(copy); break; }
    char *d = bg_dir(), *img = d ? g_strdup_printf("%s/%s.jpg", d, date) : NULL;
    gboolean have = img && g_file_test(img, G_FILE_TEST_EXISTS);
    g_free(d); g_free(img);
    if (have) { g_free(date); g_free(url); g_free(copy); continue; }
    BgItem *it = g_new0(BgItem, 1);
    it->date = date; it->url = url; it->copy = copy;
    g_queue_push_tail(&bg_jobs, it);
  }
  g_free(json);
  bg_next();
}

static gboolean bg_refresh_timeout(gpointer d) {
  (void)d;
  if (!setting_bool("ntp-bg", TRUE) || !g_queue_is_empty(&bg_jobs)) return G_SOURCE_REMOVE;
  char *dir = bg_dir();
  gint64 newest = 0;
  GDir *dd = dir ? g_dir_open(dir, 0, NULL) : NULL;
  if (dd) {
    const char *n;
    while ((n = g_dir_read_name(dd))) {
      char *f = g_build_filename(dir, n, NULL);
      GStatBuf st;
      /* only <yyyymmdd>.jpg counts: an old bg.jpg from a previous version must not delay the next fetch */
      if (g_str_has_suffix(n, ".jpg") && strlen(n) == 12 && g_stat(f, &st) == 0 && st.st_mtime > newest) newest = st.st_mtime;
      g_free(f);
    }
    g_dir_close(dd);
  }
  g_free(dir);
  if (g_get_real_time() / G_USEC_PER_SEC - newest >= 12 * 3600)
    engine_fetch("https://www.bing.com/HPImageArchive.aspx?format=js&idx=0&n=8&mkt=en-US", bg_json_done, NULL);
  return G_SOURCE_REMOVE;
}

/* One of the kept pictures, at random but not the one shown last: the data address and its caption. */
static char *bg_data_uri(char **caption) {
  static char last[16] = "";
  *caption = NULL;
  if (!setting_bool("ntp-bg", TRUE)) return NULL;
  char *dir = bg_dir();
  GDir *d = dir ? g_dir_open(dir, 0, NULL) : NULL;
  GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
  if (d) {
    const char *n;
    while ((n = g_dir_read_name(d))) if (g_str_has_suffix(n, ".jpg") && strlen(n) == 12) g_ptr_array_add(names, g_strndup(n, 8));
    g_dir_close(d);
  }
  char *uri = NULL;
  if (names->len) {
    guint pick = (guint)g_random_int_range(0, (gint)names->len);
    if (names->len > 1 && g_strcmp0(names->pdata[pick], last) == 0) pick = (pick + 1) % names->len;
    const char *date = names->pdata[pick];
    char *img = g_strdup_printf("%s/%s.jpg", dir, date), *txt = g_strdup_printf("%s/%s.txt", dir, date), *data = NULL;
    gsize len = 0;
    if (g_file_get_contents(img, &data, &len, NULL) && len > 1000) {
      char *b64 = g_base64_encode((const guchar *)data, len);
      uri = g_strconcat("data:image/jpeg;base64,", b64, NULL);
      g_free(b64);
      g_file_get_contents(txt, caption, NULL, NULL);
      g_strlcpy(last, date, sizeof last);
    }
    g_free(data); g_free(img); g_free(txt);
  }
  g_ptr_array_free(names, TRUE);
  g_free(dir);
  return uri;
}

static char *page_html(const char *name, const char *query) {
  GString *o = g_string_new(look_dark ? "<!doctype html><html lang='en' data-theme='dark'><head><meta charset='utf-8'>"
                                        "<meta name='viewport' content='width=device-width,initial-scale=1'><meta name='color-scheme' content='light dark'>"
                            : "<!doctype html><html lang='en' data-theme='light'><head><meta charset='utf-8'>"
                              "<meta name='viewport' content='width=device-width,initial-scale=1'><meta name='color-scheme' content='light dark'>");
  const char *title_text = g_strcmp0(name, "newtab") == 0 ? "New Tab"
      : g_strcmp0(name, "history") == 0 ? "History"
      : g_strcmp0(name, "bookmarks") == 0 ? "Bookmarks"
      : g_strcmp0(name, "settings") == 0 ? "Settings"
      : g_strcmp0(name, "downloads") == 0 ? "Downloads"
      : g_strcmp0(name, "tls") == 0 ? "Privacy error" : "Browser";
  const char *wrap = g_strcmp0(name, "newtab") == 0 ? "wrap ntp"
      : g_strcmp0(name, "settings") == 0 || g_strcmp0(name, "history") == 0 || g_strcmp0(name, "downloads") == 0 ? "wrap wide" : "wrap";
  g_string_append(o, "<script>(function(){var m=matchMedia('(prefers-color-scheme: dark)');function a(){document.documentElement.setAttribute('data-theme',m.matches?'dark':'light')}a();m.addEventListener('change',a)})()</script>"); /* the tab's own theme, when it has one */
  g_string_append_printf(o, "<title>%s</title><style>%s</style></head><body><div class='%s'>", title_text, PAGE_STYLE, wrap);

  if (g_strcmp0(name, "newtab") == 0) {
    char *bgcap = NULL;
    char *bg = bg_data_uri(&bgcap);
    if (bg) {
      g_string_append_printf(o, "<style>html,body{background:transparent!important}body::before{content:'';position:fixed;inset:0;z-index:-1;background:linear-gradient(rgba(0,0,0,.18),rgba(0,0,0,.5)),url(%s) center/cover no-repeat}"
                                ".ntp .tile{background:rgba(32,33,36,.55);backdrop-filter:blur(12px);color:#fff}"
                                ".ntp .tile:hover{background:rgba(32,33,36,.75)}.ntp .tt{color:#fff}"
                                ".ntp .logo{text-shadow:0 2px 12px rgba(0,0,0,.45)}"
                                ".ntp .search{background:rgba(255,255,255,.92);box-shadow:0 2px 14px rgba(0,0,0,.35)}"
                                ".ntp .search input{color:#202124}.ntp .search input::placeholder{color:#5f6368}"
                                ".credit{position:fixed;left:16px;bottom:10px;color:rgba(255,255,255,.85);font-size:12px;text-shadow:0 1px 3px rgba(0,0,0,.6)}</style>", bg);
      if (bgcap && *bgcap) {
        g_string_append(o, "<div class='credit'>");
        append_escaped(o, bgcap);
        g_string_append(o, "</div>");
      }
    }
    g_free(bg); g_free(bgcap);
    char *eng = setting_string("search-engine", "google");
    const char *engname = g_strcmp0(eng, "duckduckgo") == 0 ? "DuckDuckGo" : g_strcmp0(eng, "bing") == 0 ? "Bing" : "Google";
    g_free(eng);
    if (strcmp(engname, "Google") == 0) { /* the word, in the four colours, as the start page of Google has it */
      g_string_append(o, "<div class='logo'><i style='color:#4285f4'>G</i><i style='color:#ea4335'>o</i><i style='color:#fbbc05'>o</i>"
                         "<i style='color:#4285f4'>g</i><i style='color:#34a853'>l</i><i style='color:#ea4335'>e</i></div>");
    } else {
      g_string_append_printf(o, "<div class='logo'><i>%s</i></div>", engname);
    }
    g_string_append_printf(o, "<form class='search' action='vibe:search' method='get'>"
                       "<input type='text' name='q' placeholder='Search %s or type a URL'></form>", engname);
    GPtrArray *sites = most_visited(8);
    if (sites->len == 0) { /* nothing visited yet: the bookmarks */
      GPtrArray *bm = bookmark_items();
      for (guint i = bm->len; i-- > 0 && sites->len < 8;) {
        Item *it = g_ptr_array_index(bm, i);
        Site *st = g_new0(Site, 1);
        char *host = host_of(it->url);
        st->host = host ? host : g_strdup(it->url);
        st->url = g_strdup(it->url);
        st->title = g_strdup(it->title[0] ? it->title : it->url);
        g_ptr_array_add(sites, st);
      }
    }
    {
      g_string_append(o, "<div class='tiles'>");
      for (guint i = 0; i < sites->len; i++) {
        Site *st = g_ptr_array_index(sites, i);
        char *first = g_utf8_substring(st->title, 0, 1);
        char *up = g_utf8_strup(first, -1);
        char *img = thumb_data_uri(st->host);
        g_string_append(o, "<div class='tilew'><a class='tile' href='");
        append_escaped(o, st->url);
        g_string_append(o, "'><span class='shot'>");
        if (img) {
          g_string_append_printf(o, "<img src='%s' alt=''>", img);
        } else {
          g_string_append(o, "<span class='ava'>");
          append_escaped(o, up);
          g_string_append(o, "</span>");
        }
        g_string_append(o, "</span><span class='tt'>");
        append_escaped(o, st->title);
        char *eh = g_uri_escape_string(st->host, NULL, TRUE);
        g_string_append_printf(o, "</span></a><a class='x' title='Remove' href='vibe:action?do=ntp-hide&then=newtab&url=%s'>&times;</a></div>", eh);
        g_free(eh);
        g_free(img); g_free(first); g_free(up);
      }
      g_string_append(o, "<div class='tilew'><form class='tile add' action='vibe:action' method='get'>"
                         "<input type='hidden' name='do' value='ntp-add'><input type='hidden' name='then' value='newtab'>"
                         "<span class='shot'><span class='ava'>+</span></span>"
                         "<input class='addurl' type='text' name='url' placeholder='Add shortcut' aria-label='Add shortcut: type an address'></form></div>");
      g_string_append(o, "</div>");
    }
    g_ptr_array_free(sites, TRUE);
  } else if (g_strcmp0(name, "downloads") == 0) {
    g_string_append(o, "<h1>Downloads</h1>");
    if (!done_downloads || done_downloads->len == 0) {
      g_string_append(o, "<p style='color:var(--mut)'>No downloads finished in this session.</p>");
    } else {
      for (guint i = done_downloads->len; i-- > 0;) {
        DoneDl *d = g_ptr_array_index(done_downloads, i);
        g_string_append(o, "<div class='row'><div><span>");
        append_escaped(o, d->name);
        g_string_append(o, d->ok ? "</span><br><span style='color:var(--mut);font-size:12px'>" : "</span><br><span style='color:var(--mut);font-size:12px'>Failed · ");
        append_escaped(o, d->path ? d->path : "");
        g_string_append(o, "</span></div></div>");
      }
    }
  } else if (g_strcmp0(name, "history") == 0) {
    g_string_append(o, "<h1>History</h1><div class='row' style='border:0;padding:0 0 12px'>"
                       "<input class='filter' id='q' placeholder='Search history' autofocus>"
                       "<a class='pill danger' href='vibe:action?do=clear-history&then=history'>Clear browsing data</a></div>");
    GPtrArray *h = history_items();
    gint64 day_lo = 0, day_hi = 0;
    gboolean open = FALSE;
    for (guint i = h->len; i-- > 0;) {
      Item *it = g_ptr_array_index(h, i);
      if (!open || it->when < day_lo || it->when >= day_hi) { /* a new day: only now is its heading made */
        char *day = day_label(it->when);
        day_bounds(it->when, &day_lo, &day_hi);
        if (open) g_string_append(o, "</ul>");
        g_string_append(o, "<h2>");
        append_escaped(o, day);
        g_string_append(o, "</h2><ul class='list'>");
        open = TRUE;
        g_free(day);
      }
      append_link_row(o, it, NULL);
      if (h->len - i >= 500) break;
    }
    if (open) g_string_append(o, "</ul>");
    else g_string_append(o, "<p class='empty'>No history yet.</p>");
    g_string_append(o, "<script>document.getElementById('q').addEventListener('input',function(e){"
                       "var v=e.target.value.toLowerCase();document.querySelectorAll('li[data-t]').forEach(function(li){"
                       "li.style.display=li.getAttribute('data-t').indexOf(v)>=0?'':'none';});});</script>");
  } else if (g_strcmp0(name, "bookmarks") == 0) {
    g_string_append(o, "<h1>Bookmarks</h1><ul class='list'>");
    GPtrArray *bm = bookmark_items();
    for (guint i = bm->len; i-- > 0;) {
      Item *it = g_ptr_array_index(bm, i);
      char *u = g_uri_escape_string(it->url, NULL, TRUE);
      char *extra = g_strdup_printf("<a class='pill danger' href='vibe:action?do=unbookmark&then=bookmarks&url=%s'>Remove</a>", u);
      append_link_row(o, it, extra);
      g_free(extra);
      g_free(u);
    }
    if (bm->len == 0) g_string_append(o, "<li class='empty'>No bookmarks yet. Press Ctrl+D on a page to add one.</li>");
    g_string_append(o, "</ul>");
  } else if (g_strcmp0(name, "settings") == 0) {
    char *eng = setting_string("search-engine", "google");
    gboolean ads = setting_bool("block-ads", TRUE);
    g_string_append(o, "<h1>Settings</h1><div class='layout'><nav class='side'>"
                       "<a href='#search'>Search engine</a><a href='#ads'>Ads and trackers</a><a href='#newtab'>New tab</a>"
                       "<a href='#data'>Browsing data</a></nav><div class='main'>");
    g_string_append(o, "<section id='search'><h2>Search engine</h2><div class='row' style='border:0'><span>Used for addresses that are not URLs</span><div>");
    const char *engines[] = {"google", "duckduckgo", "bing"};
    for (int i = 0; i < 3; i++) {
      g_string_append_printf(o, "<a class='pill%s' href='vibe:action?do=engine&value=%s&then=settings'>%s</a>",
          g_strcmp0(eng, engines[i]) == 0 ? " on" : "", engines[i], engines[i]);
    }
    g_string_append(o, "</div></div></section>");
    g_string_append_printf(o, "<section id='ads'><h2>Ads and trackers</h2><div class='row' style='border:0'><div><span>Block ads and trackers</span>"
                              "<span class='note'>EasyList, EasyPrivacy and uBlock Origin rules, plus element hiding</span></div>"
                              "<div><a class='pill%s' href='vibe:action?do=block-ads&value=%d&then=settings'>%s</a></div></div></section>",
        ads ? " on" : "", ads ? 0 : 1, ads ? "On" : "Off");
    {
      gboolean bgon = setting_bool("ntp-bg", TRUE);
      g_string_append_printf(o, "<section id='newtab'><h2>New tab</h2><div class='row' style='border:0'><div><span>Background pictures</span>"
                                "<span class='note'>A different one of Bing's last eight daily pictures behind each New Tab page; downloaded from bing.com</span></div>"
                                "<div><a class='pill%s' href='vibe:action?do=ntp-bg&value=%d&then=settings'>%s</a></div></div>"
                                "<div class='row' style='border:0'><div><span>Shortcuts</span><span class='note'>Bring back the sites removed from the New Tab page</span></div>"
                                "<div><a class='pill' href='vibe:action?do=ntp-reset&then=settings'>Restore</a></div></div></section>",
          bgon ? " on" : "", bgon ? 0 : 1, bgon ? "On" : "Off");
    }
    g_string_append(o, "<section id='data'><h2>Browsing data</h2><div class='row' style='border:0'><div><span>Clear history</span>"
                       "<span class='note'>Removes the history list. Bookmarks stay.</span></div>"
                       "<div><a class='pill danger' href='vibe:action?do=clear-history&then=settings'>Clear history</a></div></div></section>");
    g_string_append(o, "</div></div>");
    g_free(eng);
  } else if (g_strcmp0(name, "tls") == 0) {
    g_string_append(o, "<div class='err'>"
        "<svg class='ico' width='64' height='64' viewBox='0 0 24 24' fill='none' stroke='currentColor' stroke-width='1.6'>"
        "<path d='M12 3 L22 20 L2 20 Z' stroke-linejoin='round'/><path d='M12 10 V14' stroke-linecap='round'/>"
        "<circle cx='12' cy='17' r='0.6' fill='currentColor'/></svg>"
        "<h1>Your connection is not private</h1><p>Attackers might be trying to steal your information from <b>");
    append_escaped(o, query && *query ? query : "this site");
    g_string_append(o, "</b> (for example, passwords, messages or credit cards).</p>"
                       "<div class='code'>The certificate could not be verified.</div>"
                       "<p><a class='pill on' href='vibe:newtab'>Back to safety</a></p>"
                       "<details><summary>Advanced</summary><p>This site's certificate is not trusted by this browser. "
                       "Continuing sends your information to a server whose identity is not confirmed.</p>"
                       "<a class='pill danger' href='vibe:action?do=tls-allow'>Proceed to this site (unsafe)</a></details></div>");
  } else {
    g_string_append(o, "<h1>Page not found</h1>");
  }
  g_string_append(o, "</div></body></html>");
  return g_string_free(o, FALSE);
}

/* The page for a load error (?code=-105&text=ERR_NAME_NOT_RESOLVED&url=...) or a crashed page (?kind=crash&url=...):
 * what happened in words, a Reload button for the address, and the error name under Details. */
static char *error_page_html(const char *query_raw) {
  GHashTable *p = query_raw ? g_uri_parse_params(query_raw, -1, "&", G_URI_PARAMS_NONE, NULL) : NULL;
  const char *code_s = p ? g_hash_table_lookup(p, "code") : NULL;
  const char *text = p ? g_hash_table_lookup(p, "text") : NULL;
  const char *url = p ? g_hash_table_lookup(p, "url") : NULL;
  const char *kind = p ? g_hash_table_lookup(p, "kind") : NULL;
  int code = code_s ? atoi(code_s) : 0;
  gboolean crash = g_strcmp0(kind, "crash") == 0;
  char *host = url ? host_of(url) : NULL;
  const char *title = "This site can\xe2\x80\x99t be reached";
  GString *msg = g_string_new(NULL);
  const char *tail = " could not be loaded.";
  gboolean with_host = TRUE;
  if (crash) {
    title = "Aw, Snap!";
    g_string_append(msg, "Something went wrong while displaying this page.");
    with_host = FALSE;
  } else if (code == -106) {
    title = "No internet";
    g_string_append(msg, "Check your network connection and try again.");
    with_host = FALSE;
  } else if (code == -101) {
    g_string_append(msg, "The connection was reset.");
    with_host = FALSE;
  } else if (code == -20) {
    title = "This page was blocked";
    g_string_append(msg, "The ad and tracker filter blocked this page. Open the lock menu to allow this site.");
    with_host = FALSE;
  } else if (code == -105) {
    tail = "\xe2\x80\x99s server IP address could not be found.";
  } else if (code == -102) {
    tail = " refused to connect.";
  } else if (code == -118) {
    tail = " took too long to respond.";
  } else if (code == -100) {
    tail = " unexpectedly closed the connection.";
  } else if (code == -107) {
    tail = " sent an invalid response.";
  }
  if (with_host) {
    g_string_append(msg, "<b>");
    append_escaped(msg, host ? host : "This page");
    g_string_append(msg, "</b>");
    g_string_append(msg, tail);
  }
  gboolean can_retry = url && (g_str_has_prefix(url, "http:") || g_str_has_prefix(url, "https:") ||
                               g_str_has_prefix(url, "file:") || g_str_has_prefix(url, "ftp:"));
  GString *o = g_string_new(NULL);
  g_string_append_printf(o, "<!doctype html><html data-theme='%s'><head><meta charset='utf-8'>"
                            "<meta name='viewport' content='width=device-width,initial-scale=1'><meta name='color-scheme' content='light dark'>"
                            "<title>%s</title><style>%s</style></head><body><div class='wrap'><div class='err'>",
                         look_dark ? "dark" : "light", title, PAGE_STYLE);
  g_string_append(o, "<svg class='ico' width='64' height='64' viewBox='0 0 24 24' fill='none' stroke='currentColor' "
                     "stroke-width='1.6'><path d='M6 3h8l4 4v14H6z' stroke-linejoin='round'/><path d='M14 3v4h4'/>"
                     "<path d='M9.5 16c.9-1 4.1-1 5 0' stroke-linecap='round'/><circle cx='10' cy='12' r='.7' fill='currentColor'/>"
                     "<circle cx='14' cy='12' r='.7' fill='currentColor'/></svg><h1>");
  g_string_append(o, title);
  g_string_append(o, "</h1><p>");
  g_string_append(o, msg->str);
  g_string_append(o, "</p><p><a class='pill on' href='");
  append_escaped(o, can_retry ? url : "vibe:newtab");
  g_string_append(o, can_retry || crash ? "'>Reload</a>" : "'>New tab</a>");
  if (text && *text) {
    g_string_append(o, "</p><details><summary>Details</summary><p class='code'>");
    append_escaped(o, text);
    g_string_append(o, "</p></details>");
  } else {
    g_string_append(o, "</p>");
  }
  g_string_append(o, "</div></div></body></html>");
  g_string_free(msg, TRUE);
  g_free(host);
  if (p) g_hash_table_unref(p);
  return g_string_free(o, FALSE);
}

/* The engine asks for the HTML of vibe:PATH?QUERY; the query is still percent-encoded. */
static char *on_page(void *user, const char *path, const char *query_raw) {
  (void)user;
  if (g_strcmp0(path, "error") == 0) return error_page_html(query_raw);
  char *query = query_raw ? g_uri_unescape_string(query_raw, NULL) : NULL;
  /* the TLS page takes the host name from ?host=... */
  const char *arg = query && strncmp(query, "host=", 5) == 0 ? query + 5 : query;
  char *html = page_html(path ? path : "", arg);
  g_free(query);
  return html;
}

/* ---- downloads ---- */

typedef struct {
  GtkWidget *row;
  GtkWidget *label;
  GtkWidget *bar;
  GtkWidget *cancel_btn, *open_btn, *folder_btn;
  guint64 id;          /* the engine's download id; the key in downloads */
  char *path;          /* the saved file, once done */
  gboolean cancelled;
} DlRow;

static GHashTable *downloads = NULL; /* download id -> DlRow, for the rows still shown */

static void dl_row_update(DlRow *r, const char *text, double fraction) {
  gtk_label_set_text(GTK_LABEL(r->label), text);
  if (fraction >= 0) gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(r->bar), fraction);
}

static DlRow *dl_row_for(guint64 id) { return downloads ? g_hash_table_lookup(downloads, &id) : NULL; }

/* The engine saves the file into the download folder; the row stays until the user closes it. */
static void on_dl_close(GtkButton *b, gpointer data) {
  (void)b;
  DlRow *r = data;
  if (!r->path) engine_download_cancel(r->id); /* closing a running download stops it */
  g_hash_table_remove(downloads, &r->id);
  gtk_box_remove(GTK_BOX(downloads_box), r->row);
  g_free(r->path);
  g_free(r);
  if (!gtk_widget_get_first_child(downloads_box)) gtk_widget_set_visible(downloads_box, FALSE); /* no bubble without rows */
}

static void on_dl_cancel(GtkButton *b, gpointer data) {
  (void)b;
  DlRow *r = data;
  r->cancelled = TRUE;
  engine_download_cancel(r->id);
}

static void dl_launch(const char *path, gboolean folder) {
  char *target = folder ? g_path_get_dirname(path) : g_strdup(path);
  char *uri = g_filename_to_uri(target, NULL, NULL);
  if (uri) g_app_info_launch_default_for_uri(uri, NULL, NULL);
  g_free(uri);
  g_free(target);
}

static void on_dl_open(GtkButton *b, gpointer data) { (void)b; DlRow *r = data; if (r->path) dl_launch(r->path, FALSE); }
static void on_dl_folder(GtkButton *b, gpointer data) { (void)b; DlRow *r = data; if (r->path) dl_launch(r->path, TRUE); }

static void on_download_started(void *user, guint64 id, const char *file_name) {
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

static void on_download_progress(void *user, guint64 id, gint64 received, gint64 total, const char *path) {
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

static void done_dl_free(gpointer p) {
  DoneDl *d = p;
  g_free(d->name);
  g_free(d->path);
  g_free(d);
}

static void on_download_done(void *user, guint64 id, gboolean ok, const char *path) {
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
static char *origin_host(const char *origin) {
  if (!origin || !*origin) return NULL;
  return strstr(origin, "://") ? host_of(origin) : g_strdup(origin);
}

/* A permission prompt is a bubble under the padlock, one at a time; "Remember" keeps the choice for the site. */
typedef struct { guint64 id; EnginePermission kind; char *host; char *what; } PermReq;
static GQueue perm_queue = G_QUEUE_INIT;
static PermReq *perm_cur = NULL;
static GtkWidget *perm_pop = NULL, *perm_label = NULL, *perm_remember = NULL;

static void perm_free(PermReq *r) { g_free(r->host); g_free(r->what); g_free(r); }

static char *perm_list(const char *verb, EnginePermission kind) {
  return g_strdup_printf("perm-%s-%d", verb, (int)kind);
}

static void perm_show_next(void) {
  if (perm_cur || g_queue_is_empty(&perm_queue) || !perm_pop) return;
  perm_cur = g_queue_pop_head(&perm_queue);
  char *msg = g_strdup_printf("%s wants to %s", perm_cur->host ? perm_cur->host : "This site", perm_cur->what);
  gtk_label_set_text(GTK_LABEL(perm_label), msg);
  g_free(msg);
  gtk_check_button_set_active(GTK_CHECK_BUTTON(perm_remember), FALSE);
  gtk_popover_popup(GTK_POPOVER(perm_pop));
}

static void perm_answer(gboolean allow) {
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
static void on_perm_allow(GtkButton *b, gpointer d) { (void)b; (void)d; perm_answer(TRUE); }
static void on_perm_block(GtkButton *b, gpointer d) { (void)b; (void)d; perm_answer(FALSE); }

static void perm_build(void) {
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
static void on_notification(void *user, EngineView *v, const char *title, const char *body) {
  (void)user; (void)v;
  GApplication *app = g_application_get_default();
  if (!app) return;
  GNotification *n = g_notification_new(title && *title ? title : "Browser");
  if (body && *body) g_notification_set_body(n, body);
  g_application_send_notification(app, NULL, n);
  g_object_unref(n);
}

static void on_permission(void *user, EngineView *v, EnginePermission kind, const char *origin, guint64 request_id) {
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
static void on_permission_cancelled(void *user, EngineView *v, guint64 request_id) {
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

typedef struct { guint64 id; EngineDialogKind kind; } DialogReq;

static void on_dialog_answer(GObject *src, GAsyncResult *res, gpointer data) {
  DialogReq *r = data;
  GError *err = NULL;
  int choice = gtk_alert_dialog_choose_finish(GTK_ALERT_DIALOG(src), res, &err);
  g_clear_error(&err);
  engine_dialog_answer(r->id, r->kind == ENGINE_DIALOG_ALERT ? TRUE : choice == 1, NULL);
  g_free(r);
  g_object_unref(src);
}

/* prompt(): a small window with the message, an entry and Cancel / OK. */
typedef struct { guint64 id; GtkWidget *win; GtkWidget *entry; gboolean answered; } PromptReq;

static void prompt_finish(PromptReq *r, gboolean ok) {
  if (r->answered) return;
  r->answered = TRUE;
  engine_dialog_answer(r->id, ok, ok ? gtk_editable_get_text(GTK_EDITABLE(r->entry)) : NULL);
  gtk_window_destroy(GTK_WINDOW(r->win));
}
static void on_prompt_ok(GtkButton *b, gpointer d) { (void)b; prompt_finish(d, TRUE); }
static void on_prompt_entry(GtkEntry *e, gpointer d) { (void)e; prompt_finish(d, TRUE); }
static void on_prompt_cancel(GtkButton *b, gpointer d) { (void)b; prompt_finish(d, FALSE); }
static gboolean on_prompt_close(GtkWindow *w, gpointer d) { (void)w; prompt_finish(d, FALSE); return TRUE; }
static void on_prompt_destroy(GtkWidget *w, gpointer d) { (void)w; g_free(d); }

static void show_prompt(const char *title, const char *message, const char *def, guint64 id) {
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
static void on_js_dialog(void *user, EngineView *v, EngineDialogKind kind, const char *origin, const char *message,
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

typedef struct { guint64 id; EngineFileMode mode; } FileReq;

static void on_file_chosen(GObject *src, GAsyncResult *res, gpointer data) {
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

static void on_file_dialog(void *user, EngineView *v, EngineFileMode mode, const char *title, const char *def,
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

enum { CTX_BACK = 1, CTX_FORWARD, CTX_RELOAD, CTX_OPEN_LINK, CTX_COPY_LINK, CTX_SAVE_LINK, CTX_OPEN_IMAGE,
       CTX_COPY_IMAGE, CTX_SAVE_IMAGE, CTX_CUT, CTX_COPY, CTX_PASTE, CTX_SELECT_ALL, CTX_SEARCH, CTX_SOURCE, CTX_INSPECT };

typedef struct { EngineView *view; gboolean priv; double x, y; char *page_uri; } CtxState; /* freed with the popover */

static void ctx_state_free(gpointer p) {
  CtxState *c = p;
  g_free(c->page_uri);
  g_free(c);
}

/* View source is the address view-source:URL in a new tab. */
static void open_view_source(const char *uri, gboolean priv) {
  if (!uri || !*uri || uri_is_internal(uri)) return;
  char *src = g_strconcat("view-source:", uri, NULL);
  Tab *t = tab_new(src, priv, TRUE);
  if (t) t->source_uri = g_strdup(uri);
  g_free(src);
}

static void on_ctx_item(GtkButton *b, gpointer d) {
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

static void ctx_item(GtkWidget *box, CtxState *c, const char *label, int act, const char *str, gboolean enabled) {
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

static void ctx_sep(GtkWidget *box) {
  GtkWidget *s = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class(s, "vb-sep");
  gtk_box_append(GTK_BOX(box), s);
}

static gboolean ctx_unparent_idle(gpointer data) {
  GtkWidget *w = data;
  if (gtk_widget_get_parent(w)) gtk_widget_unparent(w);
  g_object_unref(w);
  return G_SOURCE_REMOVE;
}

/* "closed" runs inside the popover's own signal: it goes away afterwards. */
static void on_ctx_closed(GtkPopover *p, gpointer d) {
  (void)d;
  g_idle_add(ctx_unparent_idle, g_object_ref(p));
}

static void on_context_menu(void *user, EngineView *v, const EngineContext *ctx) {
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

static void set_bars_visible(gboolean on) {
  if (tabrow_widget) gtk_widget_set_visible(tabrow_widget, on);
  if (toolbar_widget) gtk_widget_set_visible(toolbar_widget, on);
  bm_apply();
  if (!on && find_bar) gtk_widget_set_visible(find_bar, FALSE);
}

static void on_fullscreen_changed(void *user, EngineView *v, gboolean on) {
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

/* ---- tabs ---- */

static void tab_refresh_strip(Tab *t) {
  char *text = title_or_url(t);
  gtk_label_set_text(GTK_LABEL(t->toggle_label), text);
  gtk_widget_set_visible(t->priv_icon, t->priv);
  gtk_widget_set_tooltip_text(t->strip_box, t->priv ? "Private" : text);
  gtk_accessible_update_property(GTK_ACCESSIBLE(t->tabw), GTK_ACCESSIBLE_PROPERTY_LABEL, text, -1);
  g_free(text);
}

static void tab_select(Tab *t) {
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

static void sync_toolbar(void);
static void decorate_entry(void);
static void zoom_indicator(void);
static void theme_btn_update(void);

static void on_tab_pressed(GtkGestureClick *g, int n, double x, double y, gpointer data) {
  (void)g; (void)n; (void)x; (void)y;
  Tab *t = data;
  if (t != cur) {
    tab_select(t);
    sync_toolbar();
  }
}

static void tab_close(Tab *t);
static gboolean on_tab_key(GtkEventControllerKey *c, guint keyval, guint code, GdkModifierType st, gpointer data);

static void on_tab_close(GtkButton *b, gpointer data) {
  (void)b;
  tab_close(data);
}

/* Middle-click on a tab closes it, after the click is over (the tab's widgets are freed). */
static gboolean close_tab_idle(gpointer data) {
  for (guint i = 0; tabs && i < tabs->len; i++)
    if (tab_at(i) == data) {
      tab_close(data);
      break;
    }
  return G_SOURCE_REMOVE;
}

static void on_tab_middle(GtkGestureClick *g, int n, double x, double y, gpointer data) {
  (void)g; (void)n; (void)x; (void)y;
  g_idle_add(close_tab_idle, data);
}

/* ---- engine events of a tab (user is the Tab) ---- */

static void on_load_changed(void *user, EngineView *v, gboolean loading, double fraction) {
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

static void on_address_changed(void *user, EngineView *v, const char *uri) {
  (void)v;
  Tab *t = user;
  if (uri && *uri) tab_apply_site(t, uri); /* a redirect may have changed the host */
  tab_refresh_strip(t);
  if (t == cur) sync_toolbar();
  session_save(); /* a page's own address change (pushState) is kept too */
}

static void on_title_changed(void *user, EngineView *v, const char *title) {
  (void)v; (void)title;
  tab_refresh_strip(user);
}

static void on_favicon(void *user, EngineView *v, GdkTexture *tex) {
  (void)v;
  Tab *t = user;
  if (!t->icon) return;
  if (tex) gtk_image_set_from_paintable(GTK_IMAGE(t->icon), GDK_PAINTABLE(tex));
  else gtk_image_set_from_icon_name(GTK_IMAGE(t->icon), "text-x-generic-symbolic");
}

static void on_find_result(void *user, EngineView *v, int matches, int active) {
  (void)user;
  if (!cur || v != cur->view) return;
  const char *text = gtk_editable_get_text(GTK_EDITABLE(find_entry));
  char *s = !text || !*text ? g_strdup("") : matches <= 0 ? g_strdup("0/0") : g_strdup_printf("%d/%d", active > 0 ? active : 1, matches);
  gtk_label_set_text(GTK_LABEL(find_status), s);
  g_free(s);
}

/* The page's certificate is not trusted: the warning page opens in its place, with the page's address kept. */
static void on_tls_error(void *user, EngineView *v, const char *uri, const char *host, const char *error) {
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

static void on_link_hover(void *user, EngineView *v, const char *uri) {
  (void)user; (void)v;
  const char *want = uri ? uri : "";
  if (g_strcmp0(gtk_label_get_text(GTK_LABEL(status)), want) != 0) set_status(want);
}

/* Before each navigation: internal actions and searches are handled here (the engine cancels them), file links
 * from web pages are refused, and the site state of a page's address is applied before it loads. */
static gboolean on_nav(void *user, EngineView *v, const char *uri, gboolean user_gesture, gboolean main_frame) {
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
    if (g_strcmp0(act, "clear-history") == 0) {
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

/* ---- tab shapes: drawn with cairo, so the active tab joins the toolbar with concave feet ---- */

static void set_hex_a(cairo_t *cr, const char *hex, double a) {
  unsigned r = 0, g = 0, b = 0;
  if (sscanf(hex + 1, "%2x%2x%2x", &r, &g, &b) == 3) cairo_set_source_rgba(cr, r / 255.0, g / 255.0, b / 255.0, a);
}

static void set_hex(cairo_t *cr, const char *hex) {
  unsigned r = 0, g = 0, b = 0;
  if (sscanf(hex + 1, "%2x%2x%2x", &r, &g, &b) == 3) cairo_set_source_rgb(cr, r / 255.0, g / 255.0, b / 255.0);
}

static const char *tab_color(const char *light, const char *dark) { return look_dark ? dark : light; }

static gboolean tab_fade_step(GtkWidget *widget, GdkFrameClock *clock, gpointer data) {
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

static void tab_start_fade(Tab *t) {
  if (t->sel_tick == 0) t->sel_tick = gtk_widget_add_tick_callback(t->shape, tab_fade_step, t, NULL);
}

static void draw_tab(GtkDrawingArea *area, cairo_t *cr, int w, int h, gpointer data) {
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

static void tab_redraw_all(void) {
  for (guint i = 0; tabs && i < tabs->len; i++) gtk_widget_queue_draw(tab_at(i)->shape);
}

/* Which tabs are active or hovered decides the separators: none next to an active or hovered tab. */
static void refresh_tab_flags(void) {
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
static void relayout_tabs(void) {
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

static void on_tab_enter(GtkEventControllerMotion *m, double x, double y, gpointer data) {
  (void)m; (void)x; (void)y;
  Tab *t = data;
  t->hovered = TRUE;
  refresh_tab_flags();
}

static void on_tab_leave(GtkEventControllerMotion *m, gpointer data) {
  (void)m;
  Tab *t = data;
  t->hovered = FALSE;
  refresh_tab_flags();
}

/* Loading: the spinner replaces the favicon while the page loads. */
static void tab_update_loading(Tab *t) {
  gboolean loading = engine_view_loading(t->view);
  gtk_widget_set_visible(t->icon, !loading);
  gtk_widget_set_visible(t->spinner, loading);
  gtk_spinner_set_spinning(GTK_SPINNER(t->spinner), loading);
}

static GdkContentProvider *tab_drag_prepare(GtkDragSource *src, double x, double y, gpointer data) {
  (void)src; (void)x; (void)y;
  Tab *t = data;
  GValue v = G_VALUE_INIT;
  g_value_init(&v, G_TYPE_STRING);
  g_value_take_string(&v, g_strdup_printf("%p", (void *)t));
  GdkContentProvider *p = gdk_content_provider_new_for_value(&v);
  g_value_unset(&v);
  return p;
}

static gboolean tab_valid(Tab *t) {
  for (guint i = 0; tabs && i < tabs->len; i++) if (tab_at(i) == t) return TRUE;
  return FALSE;
}

/* `to` is the insertion index in the current list (0 .. n): the tab goes in front of tabs[to]. Pinned tabs stay in
 * front of the others: a pinned tab cannot go past them, and another tab cannot go in among them. */
static void tab_move(Tab *t, guint to) {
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
static guint strip_target_at(double x, double y) {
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

static void drop_marker_clear(void) {
  for (guint i = 0; tabs && i < tabs->len; i++) {
    Tab *t = tab_at(i);
    if (t->drop_edge) { t->drop_edge = 0; if (t->shape) gtk_widget_queue_draw(t->shape); }
  }
}

static GdkDragAction on_strip_motion(GtkDropTarget *dt, double x, double y, gpointer data) {
  (void)dt; (void)data;
  if (!tabs || tabs->len == 0) return 0;
  guint target = strip_target_at(x, y);
  drop_marker_clear();
  Tab *m = target < tabs->len ? tab_at(target) : tab_at(tabs->len - 1);
  m->drop_edge = target < tabs->len ? 1 : 2;
  if (m->shape) gtk_widget_queue_draw(m->shape);
  return GDK_ACTION_MOVE;
}

static void on_strip_leave(GtkDropTarget *dt, gpointer data) { (void)dt; (void)data; drop_marker_clear(); }

static void tab_drag_begin(GtkDragSource *src, GdkDrag *drag, gpointer data) {
  (void)drag;
  Tab *t = data;
  GdkPaintable *pt = gtk_widget_paintable_new(t->tabw); /* the tab itself follows the pointer */
  gtk_drag_source_set_icon(src, pt, gtk_widget_get_width(t->tabw) / 2, gtk_widget_get_height(t->tabw) / 2);
  g_object_unref(pt);
}

static gboolean on_strip_drop(GtkDropTarget *dt, const GValue *value, double x, double y, gpointer data) {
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
static gboolean popup_note_clear(gpointer data) {
  (void)data;
  if (status && g_str_has_prefix(gtk_label_get_text(GTK_LABEL(status)), "Popup blocked")) set_status("");
  return G_SOURCE_REMOVE;
}

/* A new window opens as a tab only when a click asked for it. A page that opens windows by itself (an ad on load,
 * on a timer) is blocked, and the status bubble says so for a few seconds. */
static void on_new_view(void *user, EngineView *v, const char *uri, gboolean user_gesture) {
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
static Tab *tab_create(gboolean priv) {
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
static void tab_attach(Tab *t) {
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
static Tab *tab_restore(const char *uri) {
  Tab *t = tab_create(FALSE);
  t->pending = g_strdup(uri && *uri ? uri : "vibe:newtab");
  tab_attach(t);
  tab_refresh_strip(t);
  return t;
}

/* The agent's own page: the control socket's page commands act on it, so an agent never changes the tab the user
 * reads. It is not in the strip, not shown, and kept out of the history and the session. Made on first use; it
 * shares the profile's cookies (the logins work) and keeps painting, so screenshots and the page's timers work. */
static Tab *agent = NULL;

static Tab *agent_tab(void) {
  if (!agent) {
    agent = tab_create(FALSE);
    agent->headless = TRUE;
    engine_view_set_hidden(agent->view, FALSE);
  }
  return agent;
}

static void tab_close(Tab *t) {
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

static Tab *current(void) { return cur; }

/* ---- toolbar ---- */

static GtkWidget *theme_btn = NULL; /* in the toolbar: the theme of the current tab's pages, a click switches it */

static void theme_btn_update(void) {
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
static void on_theme_tab(GtkButton *b, gpointer d) {
  (void)b; (void)d;
  if (!cur) return;
  int dark = engine_view_dark(cur->view);
  cur->theme_mode = dark ? 2 : 1;
  engine_view_set_dark(cur->view, dark ? 0 : 1);
  theme_btn_update();
}

static void sync_toolbar(void) {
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

static void on_back(GtkButton *b, gpointer d) { (void)b; (void)d; if (cur) engine_view_back(cur->view); }
static void on_forward(GtkButton *b, gpointer d) { (void)b; (void)d; if (cur) engine_view_forward(cur->view); }
static void on_reload(GtkButton *b, gpointer d) {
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

static void on_entry_pressed(GtkGestureClick *g, int n, double x, double y, gpointer d) {
  (void)n; (void)x; (void)y; (void)d;
  if (gtk_widget_has_focus(gtk_widget_get_first_child(entry)) || gtk_widget_has_focus(entry)) return;
  gtk_widget_grab_focus(entry);
  gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1);
  gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
}

static GPtrArray *suggest_rows = NULL; /* the rows of the dropdown, in order */
static int suggest_sel = -1;           /* the row the arrow keys chose, -1 for none */

static void suggest_set_sel(int i) {
  if (!suggest_rows) return;
  for (guint k = 0; k < suggest_rows->len; k++) {
    GtkWidget *b = g_ptr_array_index(suggest_rows, k);
    if ((int)k == i) gtk_widget_add_css_class(b, "vb-sel");
    else gtk_widget_remove_css_class(b, "vb-sel");
  }
  suggest_sel = i;
}

static void open_from_bar(const char *url) {
  if (url && cur) tab_load(cur, url);
  gtk_popover_popdown(GTK_POPOVER(suggest_pop));
  if (cur) engine_view_focus(cur->view);
}

/* Not editing: the host in the normal colour and bold, the rest of the address dimmed, as in Chrome. */
static gboolean entry_focused = FALSE;
static void decorate_entry(void) {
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

static void on_entry_bar_entered(GtkEventControllerFocus *f, gpointer d) {
  (void)f; (void)d;
  entry_focused = TRUE;
  decorate_entry();
}

static void on_entry_bar_left(GtkEventControllerFocus *f, gpointer d) {
  (void)f; (void)d;
  entry_focused = FALSE;
  decorate_entry();
  bar_typing = FALSE;
  gtk_popover_popdown(GTK_POPOVER(suggest_pop));
}

static void on_entry_activate(GtkEntry *e, gpointer d) {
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

static void suggest_pick(GtkButton *b, gpointer d) {
  (void)d;
  open_from_bar(g_object_get_data(G_OBJECT(b), "url"));
}

/* Arrow keys move through the dropdown while it is open. */
static gboolean on_entry_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer d) {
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
static void markup_match(GString *out, const char *text, const char *needle) {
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

static GtkWidget *suggest_row_ex(const char *icon, const char *title_text, const char *sub, const char *target, const char *typed) {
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

static GtkWidget *suggest_row(Item *it, gboolean bookmark, const char *typed) {
  return suggest_row_ex(bookmark ? "vb-star-symbolic" : "document-open-recent-symbolic",
                        it->title[0] ? it->title : it->url, it->url, it->url, typed);
}

/* An address without its scheme, "www." and closing slash: what two entries are compared by, and what is completed. */
static char *plain_address(const char *u) {
  const char *p = strstr(u, "://");
  p = p ? p + 3 : u;
  if (g_str_has_prefix(p, "www.")) p += 4;
  char *r = g_strdup(p);
  size_t n = strlen(r);
  if (n > 0 && r[n - 1] == '/') r[n - 1] = 0;
  return r;
}

static GtkWidget *omni_widget = NULL; /* the rounded address bar: the dropdown is as wide as it is */
static gboolean completing = FALSE;   /* the bar's text is being set by the inline completion */
static int typed_len = 0;             /* the length of the text at the last change: completion only when it grows */

static void suggest_place(void) {
  if (!omni_widget || !entry) return;
  graphene_point_t in = GRAPHENE_POINT_INIT(0, 0), out;
  int ow = gtk_widget_get_width(omni_widget), ew = gtk_widget_get_width(entry);
  if (!gtk_widget_compute_point(omni_widget, entry, &in, &out)) return;
  gtk_widget_set_size_request(suggest_box, ow > 200 ? ow - 16 : 560, -1);
  gtk_popover_set_offset(GTK_POPOVER(suggest_pop), (int)(out.x + ow / 2.0 - ew / 2.0), 6);
}

/* Suggestions: the newest bookmark and history matches for the text being typed (at most six). */
typedef struct { char *typed, *full; } CompleteReq;

/* After the edit has finished (inside it the toolkit would drop the selection again). Only if nothing was typed since. */
static gboolean complete_idle(gpointer data) {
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

static void on_entry_changed(GtkEditable *e, gpointer d) {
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

static void on_star(GtkButton *b, gpointer d) {
  (void)b; (void)d;
  if (!cur) return;
  const char *uri = view_uri(cur->view);
  if (!*uri || uri_is_internal(uri) || strcmp(uri, "about:blank") == 0) return;
  bookmark_toggle(uri, view_title(cur->view));
  refresh_bookmarks_bar();
  sync_toolbar();
}

static void on_shield_ads(GtkCheckButton *c, gpointer d) {
  (void)d;
  if (strip_busy || !cur) return;
  char *h = host_of(view_uri(cur->view));
  host_list_set("allowed-hosts", h, !gtk_check_button_get_active(c));
  apply_site_all();
  engine_view_reload(cur->view);
  g_free(h);
}

static void on_shield_js(GtkCheckButton *c, gpointer d) {
  (void)d;
  if (strip_busy || !cur) return;
  char *h = host_of(view_uri(cur->view));
  host_list_set("nojs-hosts", h, !gtk_check_button_get_active(c));
  tab_apply_site(cur, view_uri(cur->view));
  engine_view_reload(cur->view);
  g_free(h);
}

static void find_show(gboolean on) {
  gtk_widget_set_visible(find_bar, on);
  if (on) gtk_widget_grab_focus(find_entry);
  else if (cur) engine_view_find_stop(cur->view);
}

/* An empty search clears the page's matches (the engine's find with "" clears it). */
static void on_find_changed(GtkEditable *e, gpointer d) {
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

static void find_step(gboolean forward) {
  if (!cur) return;
  const char *text = gtk_editable_get_text(GTK_EDITABLE(find_entry));
  if (text && *text) engine_view_find(cur->view, text, forward);
}

static gboolean on_find_key(GtkEventControllerKey *c, guint keyval, guint code, GdkModifierType st, gpointer d) {
  (void)c; (void)code; (void)d;
  if ((keyval == GDK_KEY_Return || keyval == GDK_KEY_KP_Enter) && (st & GDK_SHIFT_MASK)) { find_step(FALSE); return TRUE; }
  return FALSE;
}

static void on_find_next(GtkButton *b, gpointer d) { (void)b; (void)d; find_step(TRUE); }
static void on_find_prev(GtkButton *b, gpointer d) { (void)b; (void)d; find_step(FALSE); }

static void on_find_close(GtkButton *b, gpointer d) {
  (void)b; (void)d;
  find_show(FALSE);
}

static GtkWidget *zoom_ind = NULL; /* in the address bar: shown while the page is not at 100% */
static void zoom_indicator(void) {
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
static double zoom_view(EngineView *v, double delta) {
  double z = engine_view_zoom(v);
  if (delta == 0) z = 1.0;
  else z += delta;
  if (z < 0.3) z = 0.3;
  if (z > 3.0) z = 3.0;
  engine_view_set_zoom(v, z);
  return z;
}

static void zoom(double delta) {
  if (!cur) return;
  double z = zoom_view(cur->view, delta);
  zoom_indicator();
  if (zoom_label) {
    char *s = g_strdup_printf("%.0f%%", z * 100.0);
    gtk_button_set_label(GTK_BUTTON(zoom_label), s);
    g_free(s);
  }
}

static void open_internal(const char *page) {
  if (!cur) return;
  char *u = g_strconcat("vibe:", page, NULL);
  engine_view_load(cur->view, u);
  g_free(u);
}

/* Ctrl+1..8 select that tab; Ctrl+9 selects the last one (Chrome). A missing tab selects nothing. */
/* Arrow keys on a focused tab go to its neighbours (Home and End to the ends); Enter or Space opens it; Delete closes it. */
static gboolean on_tab_key(GtkEventControllerKey *c, guint keyval, guint code, GdkModifierType st, gpointer data) {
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
static char *downloads_dir(void);
typedef struct { guint64 id; char *path; } PrintReq;
static guint64 next_print_id = (guint64)1 << 62;

static void print_done(void *user, gboolean ok) {
  PrintReq *r = user;
  on_download_done(NULL, r->id, ok, ok ? r->path : NULL);
  g_free(r->path);
  g_free(r);
}

static void print_page(Tab *t) {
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

static void select_tab_at(guint i) {
  if (!tabs || tabs->len == 0) return;
  if (i >= tabs->len) i = tabs->len - 1;
  tab_select(tab_at(i));
  sync_toolbar();
}

static void next_tab(int step) {
  if (!tabs || tabs->len < 2 || !cur) return;
  guint i = 0;
  for (guint k = 0; k < tabs->len; k++) if (tab_at(k) == cur) i = k;
  i = (i + tabs->len + step) % tabs->len;
  tab_select(tab_at(i));
  sync_toolbar();
}

static void reopen_closed(void) {
  char *u = g_queue_pop_head(&closed);
  if (!u) return;
  tab_new(u, FALSE, TRUE);
  g_free(u);
}

/* Keys the app uses (F11 full screen, Ctrl+Shift+arrows to move between mini-apps, Ctrl+Shift+R reload):
   the page must not take them, so they are dispatched to the app's page as key events. */
static void pass_to_app(guint keyval, GdkModifierType state) {
  const char *key = NULL;
  const char *code = NULL;
  char letter[2] = {0, 0};
  if (keyval == GDK_KEY_F11) { key = "F11"; code = "F11"; }
  else if (keyval == GDK_KEY_Left) { key = "ArrowLeft"; code = "ArrowLeft"; }
  else if (keyval == GDK_KEY_Right) { key = "ArrowRight"; code = "ArrowRight"; }
  else {
    letter[0] = (keyval == GDK_KEY_R) ? 'R' : 'r';
    key = letter;
    code = "KeyR";
  }
  char script[512];
  snprintf(script, sizeof script,
    "window.dispatchEvent(new KeyboardEvent('keydown',{key:'%s',code:'%s',ctrlKey:%s,shiftKey:%s,altKey:false,metaKey:false,bubbles:true,cancelable:true}));",
    key, code, (state & GDK_CONTROL_MASK) ? "true" : "false", (state & GDK_SHIFT_MASK) ? "true" : "false");
  app_eval(script);
}

static gboolean is_app_key(guint keyval, GdkModifierType state) {
  if (keyval == GDK_KEY_F11) return TRUE;
  const GdkModifierType need = GDK_CONTROL_MASK | GDK_SHIFT_MASK;
  if ((state & need) != need || (state & GDK_ALT_MASK)) return FALSE;
  return keyval == GDK_KEY_Left || keyval == GDK_KEY_Right || keyval == GDK_KEY_r || keyval == GDK_KEY_R;
}

/* The app learns that the browser has the keyboard, so the mini-app commands act on it. */
static void on_focus_enter(GtkEventControllerFocus *f, gpointer data) {
  (void)f;
  (void)data;
  app_eval("window.__vibeFocusPanel&&window.__vibeFocusPanel('plugin:browser')");
}

/* The Latin letter of a key as on a US layout, so Ctrl+T and the others work whatever layout is active (Cyrillic,
 * Greek, ...): when the active layout gives no Latin letter, the key's first layout is asked. */
static guint latin_key(guint keyval, guint keycode) {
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

static gboolean on_key(GtkEventControllerKey *c, guint keyval, guint keycode, GdkModifierType state, gpointer d) {
  (void)c; (void)d;
  gboolean ctrl = (state & GDK_CONTROL_MASK) != 0;
  gboolean shift = (state & GDK_SHIFT_MASK) != 0;
  gboolean alt = (state & GDK_ALT_MASK) != 0;
  guint k = latin_key(keyval, keycode);
  if (is_app_key(keyval, state)) {
    pass_to_app(keyval, state);
    return TRUE;
  }
  if (keyval == GDK_KEY_Escape) {
    bar_typing = FALSE;
    if (fullscreen_tab) { engine_view_exit_fullscreen(fullscreen_tab->view); return TRUE; }
    if (gtk_widget_get_visible(find_bar)) { find_show(FALSE); return TRUE; }
    if (gtk_widget_get_visible(GTK_WIDGET(suggest_pop))) { gtk_popover_popdown(GTK_POPOVER(suggest_pop)); return TRUE; }
    if (cur && engine_view_loading(cur->view)) { engine_view_stop(cur->view); return TRUE; }
    return FALSE;
  }
  if (alt && keyval == GDK_KEY_Left) { on_back(NULL, NULL); return TRUE; }
  if (alt && keyval == GDK_KEY_Right) { on_forward(NULL, NULL); return TRUE; }
  if (keyval == GDK_KEY_F5) { on_reload(NULL, NULL); return TRUE; }
  if (keyval == GDK_KEY_F6 || (alt && k == 'd')) { gtk_widget_grab_focus(entry); gtk_editable_select_region(GTK_EDITABLE(entry), 0, -1); return TRUE; }
  if (alt && keyval == GDK_KEY_Home) { if (cur) tab_load(cur, "vibe:newtab"); return TRUE; }
  if (keyval == GDK_KEY_F12) { if (cur && !uri_is_internal(view_uri(cur->view))) engine_view_devtools(cur->view, 0, 0); return TRUE; }
  if (!ctrl) return FALSE;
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
  if (shift) return FALSE;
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

/* ---- look: Chrome-like, light or dark (the system's color scheme) ----
 * The rules are scoped to .vb-browser, so they do not reach the app's own widgets. */

static const char *LIGHT_COLORS =
  "@define-color vb_strip #dee1e6;\n"
  "@define-color vb_strip_hover #d2d6dc;\n"
  "@define-color vb_toolbar #ffffff;\n"
  "@define-color vb_fg #202124;\n"
  "@define-color vb_muted #5f6368;\n"
  "@define-color vb_hover #f1f3f4;\n"
  "@define-color vb_omni #f1f3f4;\n"
  "@define-color vb_line #dadce0;\n"
  "@define-color vb_accent #1a73e8;\n";

static const char *DARK_COLORS =
  "@define-color vb_strip #202124;\n"
  "@define-color vb_strip_hover #2d2e31;\n"
  "@define-color vb_toolbar #35363a;\n"
  "@define-color vb_fg #e8eaed;\n"
  "@define-color vb_muted #9aa0a6;\n"
  "@define-color vb_hover #44464a;\n"
  "@define-color vb_omni #303134;\n"
  "@define-color vb_line #5f6368;\n"
  "@define-color vb_accent #8ab4f8;\n";

static const char *LOOK_RULES =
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

static GtkCssProvider *look_provider = NULL;
static GSettings *scheme_settings = NULL;

static gboolean system_prefers_dark(void) {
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

static void apply_look(void) {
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

static void on_scheme_changed(GSettings *s, const char *key, gpointer data) {
  (void)s; (void)key; (void)data;
  if (g_atomic_int_get(&host_theme)) return; /* the app has said which theme it has: that one counts */
  look_dark = system_prefers_dark();
  engine_set_dark(look_dark);
  apply_look();
}

/* ---- the panel's widgets ---- */

/* GTK 4 widgets have no "width" property to watch, so the strip checks its width each frame and lays the tabs out
 * again when it changed: at the start, when the tabs were made before the window had a width, and on every resize. */
static int strip_width = -1;
static gboolean on_tabrow_tick(GtkWidget *row, GdkFrameClock *clock, gpointer d) {
  (void)clock; (void)d;
  int width = gtk_widget_get_width(row);
  if (width != strip_width) {
    strip_width = width;
    relayout_tabs();
  }
  return G_SOURCE_CONTINUE;
}

static GtkWidget *icon_button(const char *icon, const char *tip, GCallback cb, gpointer data) {
  GtkWidget *b = gtk_button_new_from_icon_name(icon);
  gtk_widget_add_css_class(b, "vb-icon");
  gtk_widget_set_tooltip_text(b, tip);
  gtk_accessible_update_property(GTK_ACCESSIBLE(b), GTK_ACCESSIBLE_PROPERTY_LABEL, tip, -1); /* what a screen reader says */
  if (cb) g_signal_connect(b, "clicked", cb, data);
  return b;
}

static void on_plus(GtkButton *b, gpointer d) { (void)b; (void)d; tab_new(NULL, FALSE, TRUE); }

enum { ACT_NEWTAB = 1, ACT_PRIVATE, ACT_HISTORY, ACT_BOOKMARKS, ACT_SETTINGS, ACT_FIND, ACT_REOPEN, ACT_DOWNLOADS, ACT_PRINT };

static void menu_act(GtkButton *b, gpointer d) {
  (void)d;
  gtk_popover_popdown(GTK_POPOVER(menu_pop));
  switch (GPOINTER_TO_INT(g_object_get_data(G_OBJECT(b), "act"))) {
    case ACT_NEWTAB: tab_new(NULL, FALSE, TRUE); break;
    case ACT_PRIVATE: tab_new(NULL, TRUE, TRUE); break;
    case ACT_HISTORY: open_internal("history"); break;
    case ACT_DOWNLOADS: open_internal("downloads"); break;
    case ACT_BOOKMARKS: open_internal("bookmarks"); break;
    case ACT_SETTINGS: open_internal("settings"); break;
    case ACT_FIND: find_show(TRUE); break;
    case ACT_PRINT: print_page(cur); break;
    case ACT_REOPEN: reopen_closed(); break;
    default: break;
  }
}

static GtkWidget *menu_item(const char *label, const char *accel, const char *icon, int act) {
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

static void on_zoom_in(GtkButton *b, gpointer d) { (void)b; (void)d; zoom(0.1); }
static void on_zoom_out(GtkButton *b, gpointer d) { (void)b; (void)d; zoom(-0.1); }
static void on_zoom_reset(GtkButton *b, gpointer d) { (void)b; (void)d; zoom(0); }

/* Zoom row of the menu: minus, the current level, plus. */
static GtkWidget *zoom_row(void) {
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

static void on_menu_show(GtkPopover *p, gpointer d) {
  (void)p; (void)d;
  if (cur && zoom_label) {
    char *s = g_strdup_printf("%.0f%%", engine_view_zoom(cur->view) * 100.0);
    gtk_button_set_label(GTK_BUTTON(zoom_label), s);
    g_free(s);
  }
}

static GtkWidget *menu_sep(void) {
  GtkWidget *s = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
  gtk_widget_add_css_class(s, "vb-sep");
  return s;
}

/* Three vertical dots, the menu icon of the Chrome toolbar (the icon theme has no vertical version). */
static GtkWidget *dots_icon(void) {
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
static void tab_place(Tab *t, guint at) {
  g_ptr_array_remove(tabs, t);
  g_ptr_array_insert(tabs, (gint)at, t);
  GtkWidget *before = at == 0 ? NULL : tab_at(at - 1)->tabw;
  gtk_box_reorder_child_after(GTK_BOX(strip), t->tabw, before);
  session_save();
}

static void tab_set_pinned(Tab *t, gboolean on) {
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

static void on_tab_menu_pin(GtkButton *b, gpointer data) {
  Tab *t = data;
  GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
  if (pop) gtk_popover_popdown(GTK_POPOVER(pop));
  tab_set_pinned(t, !t->pinned);
}

static void on_tab_menu_close(GtkButton *b, gpointer data) {
  GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
  if (pop) gtk_popover_popdown(GTK_POPOVER(pop));
  g_idle_add(close_tab_idle, data); /* after the menu is gone: closing the tab frees the widget the menu hangs on */
}

/* "closed" runs inside the popover's own signal, so it is unparented afterwards. */
static void on_tab_menu_closed(GtkPopover *p, gpointer data) {
  Tab *t = data;
  if (t && t->menu_pop == GTK_WIDGET(p)) t->menu_pop = NULL;
  g_idle_add(ctx_unparent_idle, g_object_ref(p));
}

/* Right-click on a tab: Chrome's tab menu (pin or unpin, close). */
static void on_tab_context(GtkGestureClick *g, int n, double x, double y, gpointer data) {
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
static void on_bm_open(GtkButton *b, gpointer data) {
  (void)b;
  const char *url = data;
  if (cur) engine_view_load(cur->view, url);
  else tab_new(url, FALSE, TRUE);
}

/* The bar is shown when there is something on it, the user has not hidden it (Ctrl+Shift+B), and no page is full screen:
   an empty bar would only take 40 px under the toolbar. */
static void bm_apply(void) {
  if (!bm_bar || !bm_holder) return;
  GPtrArray *it = bookmark_items();
  gboolean any = it && it->len > 0;
  gtk_widget_set_visible(bm_holder, any && !fullscreen_tab && setting_bool("bookmarks-bar", TRUE));
}

/* Right click on a bookmark: open in a new tab, open in a private tab, or remove it. */
static gboolean bm_remove_idle(gpointer data) { /* after the menu is unparented from the button that is about to go */
  bookmark_remove(data);
  g_free(data);
  refresh_bookmarks_bar();
  sync_toolbar();
  return G_SOURCE_REMOVE;
}

static void bm_menu_act(GtkButton *b, gpointer d) {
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

static void on_bm_popover_closed(GtkPopover *p, gpointer d) {
  (void)d;
  g_idle_add(ctx_unparent_idle, g_object_ref(p));
}

static void on_bm_right(GtkGestureClick *g, int n, double x, double y, gpointer url) {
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

static GdkContentProvider *bm_drag_prepare(GtkDragSource *src, double x, double y, gpointer data) {
  (void)src; (void)x; (void)y;
  GValue v = G_VALUE_INIT;
  g_value_init(&v, G_TYPE_STRING);
  g_value_take_string(&v, g_strdup_printf("bm:%u", GPOINTER_TO_UINT(data)));
  GdkContentProvider *p = gdk_content_provider_new_for_value(&v);
  g_value_unset(&v);
  return p;
}

static void refresh_bookmarks_bar(void);

/* What does not fit in the bar goes behind a ">>" button, as in Chrome. */
static void bm_layout(int width) {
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

static void on_bm_probe_resize(GtkDrawingArea *a, int w, int h, gpointer d) { (void)a; (void)h; (void)d; bm_layout(w); }

/* Dropping a dragged bookmark on the bar: it goes where the pointer is. */
static gboolean on_bm_drop(GtkDropTarget *dt, const GValue *value, double x, double y, gpointer d) {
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
static void refresh_bookmarks_bar(void) {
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
static gboolean restoring = FALSE;
static char *session_last = NULL;

static void session_save(void) {
  if (restoring || !tabs) return;
  GString *out = g_string_new(NULL);
  for (guint i = 0; i < tabs->len; i++) {
    Tab *t = tab_at(i);
    const char *uri = tab_address(t);
    if (t->priv) continue;
    if (strcmp(uri, "about:blank") == 0 || strcmp(uri, "vibe:newtab") == 0) uri = "";
    else if (uri_is_internal(uri) || strchr(uri, '\n') || strchr(uri, '\t')) continue;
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
static void session_restore(void) {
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
static void on_strip_click(GtkGestureClick *g, int n, double x, double y, gpointer data) {
  (void)g; (void)data;
  if (n != 2) return;
  GtkWidget *w = gtk_widget_pick(tabrow_widget, x, y, GTK_PICK_DEFAULT);
  for (GtkWidget *p = w; p && p != tabrow_widget; p = gtk_widget_get_parent(p))
    if (gtk_widget_has_css_class(p, "vb-tab") || GTK_IS_BUTTON(p) || GTK_IS_SCROLLBAR(p)) return;
  tab_new(NULL, FALSE, TRUE);
}

static GtkWidget *build_ui(void) {
  GtkWidget *root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
  gtk_widget_add_css_class(root, "vb-browser");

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
  gtk_widget_add_tick_callback(tabrow, on_tabrow_tick, NULL, NULL);
  GtkWidget *newtab = icon_button("vb-add-symbolic", "New tab (Ctrl+T)", G_CALLBACK(on_plus), NULL);
  gtk_widget_add_css_class(newtab, "vb-newtab");
  gtk_box_append(GTK_BOX(tabrow), newtab);
  GtkWidget *spacer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0); /* the rest of the row: a double-click here opens a tab */
  gtk_widget_set_hexpand(spacer, TRUE);
  gtk_box_append(GTK_BOX(tabrow), spacer);
  gtk_box_append(GTK_BOX(root), tabrow);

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

  /* downloads: chips at the bottom, shown while there are any */
  downloads_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
  gtk_widget_add_css_class(downloads_box, "vb-dl-bubble");
  gtk_widget_set_size_request(downloads_box, 340, -1);
  gtk_widget_set_halign(downloads_box, GTK_ALIGN_END);
  gtk_widget_set_valign(downloads_box, GTK_ALIGN_END);
  gtk_widget_set_visible(downloads_box, FALSE);
  gtk_overlay_add_overlay(GTK_OVERLAY(content), downloads_box);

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
  gtk_box_append(GTK_BOX(menu_box), menu_item("Settings", "", "emblem-system-symbolic", ACT_SETTINGS));
  gtk_popover_set_child(GTK_POPOVER(menu_pop), menu_box);
  g_signal_connect(menu_pop, "show", G_CALLBACK(on_menu_show), NULL);
  gtk_menu_button_set_popover(GTK_MENU_BUTTON(menu_btn), menu_pop);
  gtk_widget_add_css_class(suggest_pop, "vb-popover");
  gtk_widget_add_css_class(shield_pop, "vb-popover");
  gtk_widget_add_css_class(menu_pop, "vb-popover");

  GtkEventController *key = gtk_event_controller_key_new();
  gtk_event_controller_set_propagation_phase(key, GTK_PHASE_CAPTURE);
  g_signal_connect(key, "key-pressed", G_CALLBACK(on_key), NULL);
  gtk_widget_add_controller(root, key);
  GtkEventController *focus = gtk_event_controller_focus_new();
  g_signal_connect(focus, "enter", G_CALLBACK(on_focus_enter), NULL);
  gtk_widget_add_controller(root, focus);
  return root;
}

/* ---- control socket: lets bin/browser-ctl (and Claude) drive the browser ----
 * A Unix socket in the plugin's data folder, owned by this user (mode 0600). One request per connection:
 *   request:  "<command> <argument, URL-encoded>\n"
 *   reply:    "ok <payload, URL-encoded>\n"  or  "err <message, URL-encoded>\n"
 * Commands: state, navigate, back, forward, reload, stop, text, eval, screenshot, tabs, newtab, closetab,
 * select, zoom, find, bookmark, history, and the rest of the list in bin/browser-ctl.
 * The page commands (see is_page_command) act on the agent's own headless tab; the others act on the user's tabs.
 * Work runs on the GTK main loop: the JavaScript and the snapshot finish in callbacks, so nothing blocks. */

static GSocketService *control = NULL;
static char *control_path = NULL;

typedef struct {
  GSocketConnection *conn;
  GDataInputStream *in;
} Client;

static void client_free(Client *c) {
  g_object_unref(c->in);
  g_object_unref(c->conn);
  g_free(c);
}

static void reply(Client *c, const char *status_word, const char *payload) {
  char *enc = g_uri_escape_string(payload ? payload : "", NULL, TRUE);
  char *line = g_strdup_printf("%s %s\n", status_word, enc);
  g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(c->conn)), line, strlen(line), NULL, NULL, NULL);
  g_free(line);
  g_free(enc);
  client_free(c);
}

static void reply_err(Client *c, const char *message) { reply(c, "err", message); }

static void on_js_done(void *user, const char *result, const char *error) {
  Client *c = user;
  if (error) reply_err(c, error);
  else reply(c, "ok", result ? result : "");
}

static void on_snapshot_done(void *user, gboolean ok) {
  Client *c = user;
  char *path = g_object_get_data(G_OBJECT(c->conn), "snapshot-path");
  if (!ok) reply_err(c, "screenshot failed");
  else reply(c, "ok", path);
}

void vibe_plugin_set_theme(int dark);

/* The commands that work on a page: they go to the agent's headless tab, not to the tab the user reads. */
static gboolean is_page_command(const char *cmd) {
  static const char *const names[] = {"state", "navigate", "back", "forward", "reload", "stop", "text", "eval",
      "screenshot", "zoom", "find", "click", "devtools", "site", "print", "viewsource", "newtab", NULL};
  for (const char *const *n = names; *n; n++)
    if (g_strcmp0(cmd, *n) == 0) return TRUE;
  return FALSE;
}

static void run_command(Client *c, const char *cmd, const char *arg) {
  Tab *target;
  if (is_page_command(cmd)) target = agent_tab();
  else if (cur) target = cur;
  else return reply_err(c, "the browser is not open");
  EngineView *v = target->view;
  if (g_strcmp0(cmd, "state") == 0) {
    char *s = g_strdup_printf("%s\n%s\n%s\n%s\n%s", view_uri(v), view_title(v),
        engine_view_loading(v) ? "loading" : "idle",
        engine_view_can_back(v) ? "back" : "-", engine_view_can_forward(v) ? "forward" : "-");
    reply(c, "ok", s);
    g_free(s);
  } else if (g_strcmp0(cmd, "navigate") == 0) {
    char *url = to_url(arg ? arg : "");
    if (!url) return reply_err(c, "empty address");
    tab_load(target, url);
    g_free(url);
    reply(c, "ok", "");
  } else if (g_strcmp0(cmd, "back") == 0) {
    engine_view_back(v); reply(c, "ok", "");
  } else if (g_strcmp0(cmd, "forward") == 0) {
    engine_view_forward(v); reply(c, "ok", "");
  } else if (g_strcmp0(cmd, "reload") == 0) {
    engine_view_reload(v); reply(c, "ok", "");
  } else if (g_strcmp0(cmd, "stop") == 0) {
    engine_view_stop(v); reply(c, "ok", "");
  } else if (g_strcmp0(cmd, "text") == 0) {
    engine_view_eval(v, "document.body ? document.body.innerText : ''", on_js_done, c);
  } else if (g_strcmp0(cmd, "eval") == 0) {
    engine_view_eval(v, arg ? arg : "", on_js_done, c);
  } else if (g_strcmp0(cmd, "screenshot") == 0) {
    if (!arg || !*arg) return reply_err(c, "give a file path");
    g_object_set_data_full(G_OBJECT(c->conn), "snapshot-path", g_strdup(arg), g_free);
    engine_view_screenshot(v, arg, on_snapshot_done, c);
  } else if (g_strcmp0(cmd, "tabs") == 0) {
    GString *o = g_string_new(NULL);
    for (guint i = 0; i < tabs->len; i++) {
      Tab *t = tab_at(i);
      char *title = title_or_url(t);
      g_string_append_printf(o, "%u\t%s\t%s\t%s\n", i, t == cur ? "*" : "-", tab_address(t), title);
      g_free(title);
    }
    reply(c, "ok", o->str);
    g_string_free(o, TRUE);
  } else if (g_strcmp0(cmd, "newtab") == 0) {
    /* on the agent's tab: a new page there (the user's tabs are not touched; "privatetab" opens one for the user) */
    char *url = arg && *arg ? to_url(arg) : NULL;
    tab_load(target, url ? url : "vibe:newtab");
    g_free(url);
    reply(c, "ok", "");
  } else if (g_strcmp0(cmd, "site") == 0) {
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
  } else if (g_strcmp0(cmd, "move") == 0) {
    /* "move FROM TO": the tab at FROM goes in front of the tab at TO (TO may equal the number of tabs) */
    char **w = g_strsplit(arg ? arg : "", " ", 2);
    guint from = w[0] ? (guint)g_ascii_strtoull(w[0], NULL, 10) : 0;
    guint to = w[0] && w[1] ? (guint)g_ascii_strtoull(w[1], NULL, 10) : 0;
    g_strfreev(w);
    if (from >= tabs->len || to > tabs->len) return reply_err(c, "no such tab");
    tab_move(tab_at(from), to);
    reply(c, "ok", "");
  } else if (g_strcmp0(cmd, "privatetab") == 0) {
    char *url = arg && *arg ? to_url(arg) : NULL;
    tab_new(url, TRUE, TRUE);
    g_free(url);
    reply(c, "ok", "");
  } else if (g_strcmp0(cmd, "closetab") == 0) {
    tab_close(cur);
    reply(c, "ok", "");
  } else if (g_strcmp0(cmd, "select") == 0) {
    guint i = (guint)g_ascii_strtoull(arg ? arg : "", NULL, 10);
    if (i >= tabs->len) return reply_err(c, "no such tab");
    tab_select(tab_at(i));
    sync_toolbar();
    reply(c, "ok", "");
  } else if (g_strcmp0(cmd, "zoom") == 0) {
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
  } else if (g_strcmp0(cmd, "find") == 0) { /* the page's matches; the user's find bar is not touched */
    engine_view_find(v, arg ? arg : "", TRUE);
    reply(c, "ok", "");
  } else if (g_strcmp0(cmd, "click") == 0) { /* click X Y [right|middle], in page coordinates */
    double x = 0, y = 0;
    char which[16] = "";
    if (!arg || sscanf(arg, "%lf %lf %15s", &x, &y, which) < 2) return reply_err(c, "usage: click X Y [right|middle]");
    engine_view_click(v, x, y, g_strcmp0(which, "right") == 0 ? 3 : g_strcmp0(which, "middle") == 0 ? 2 : 1);
    reply(c, "ok", "");
  } else if (g_strcmp0(cmd, "theme") == 0) { /* theme light|dark: as the app's theme setting would say */
    if (g_strcmp0(arg, "dark") != 0 && g_strcmp0(arg, "light") != 0) return reply_err(c, "usage: theme light|dark");
    vibe_plugin_set_theme(g_strcmp0(arg, "dark") == 0);
    reply(c, "ok", "");
  } else if (g_strcmp0(cmd, "type") == 0) { /* type TEXT: as typed in the address bar, one character at a time */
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
  } else if (g_strcmp0(cmd, "devtools") == 0) {
    engine_view_devtools(v, 0, 0);
    reply(c, "ok", "");
  } else if (g_strcmp0(cmd, "print") == 0) {
    print_page(target);
    reply(c, "ok", "");
  } else if (g_strcmp0(cmd, "viewsource") == 0) { /* the source shows on the agent's page, not in a new tab */
    char *src = g_strconcat("view-source:", view_uri(v), NULL);
    tab_load(target, src);
    g_free(src);
    reply(c, "ok", "");
  } else if (g_strcmp0(cmd, "bookmark") == 0) { /* the user's own page */
    on_star(NULL, NULL);
    reply(c, "ok", bookmark_exists(view_uri(cur->view)) ? "bookmarked" : "removed");
  } else if (g_strcmp0(cmd, "history") == 0) {
    GString *o = g_string_new(NULL);
    GPtrArray *h = history_items();
    for (guint i = h->len; i-- > 0 && h->len - i <= 50;) {
      Item *it = g_ptr_array_index(h, i);
      g_string_append_printf(o, "%s\t%s\n", it->url, it->title);
    }
    reply(c, "ok", o->str);
    g_string_free(o, TRUE);
  } else {
    reply_err(c, "unknown command");
  }
}

static void on_line(GObject *src, GAsyncResult *res, gpointer data) {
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

static gboolean on_incoming(GSocketService *service, GSocketConnection *conn, GObject *source, gpointer data) {
  (void)service; (void)source; (void)data;
  Client *c = g_new0(Client, 1);
  c->conn = g_object_ref(conn);
  c->in = g_data_input_stream_new(g_io_stream_get_input_stream(G_IO_STREAM(conn)));
  g_data_input_stream_read_line_async(c->in, G_PRIORITY_DEFAULT, NULL, on_line, c);
  return TRUE;
}

static void start_control(void) {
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
static gboolean theme_idle(gpointer data) {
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
static char *downloads_dir(void) {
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
