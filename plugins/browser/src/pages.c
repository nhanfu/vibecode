/* Internal pages, the thumbnails of the New Tab page, and its daily pictures. */
#include "browser_internal.h"

/* ---- internal pages ---- */

void append_escaped(GString *out, const char *s) {
  char *e = g_markup_escape_text(s ? s : "", -1);
  g_string_append(out, e);
  g_free(e);
}

const char *PAGE_STYLE =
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
char *day_label(gint64 when) {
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
void day_bounds(gint64 when, gint64 *lo, gint64 *hi) {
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

void append_link_row(GString *o, Item *it, const char *extra) {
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


/* ---- thumbnails of the sites visited most, for the New Tab page ----
 * After a page has loaded (not in a private tab) its picture is kept, small, in the data folder: one per site. */

char *thumb_path(const char *host) {
  const char *dir = browser_data_dir();
  if (!dir || !host) return NULL;
  char *sum = g_compute_checksum_for_string(G_CHECKSUM_SHA1, host, -1);
  char *p = g_strdup_printf("%s/thumbs/%s.jpg", dir, sum);
  g_free(sum);
  return p;
}


void thumb_free(ThumbReq *r) {
  g_free(r->uri); g_free(r->host); g_free(r->png);
  g_free(r);
}

void thumb_done(void *user, gboolean ok) {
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
gboolean thumb_timeout(gpointer data) {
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

void thumb_schedule(Tab *t, const char *uri) {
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

void site_free(gpointer p) { Site *s = p; g_free(s->host); g_free(s->url); g_free(s->title); g_free(s); }
gint site_cmp(gconstpointer a, gconstpointer b) { return (*(Site *const *)b)->n - (*(Site *const *)a)->n; }

/* The sites visited most, over the last part of the history: at most max, the most visited first. */
GPtrArray *most_visited(guint max) {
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

char *thumb_data_uri(const char *host) {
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


char *bg_dir(void) {
  const char *dir = browser_data_dir();
  return dir ? g_strdup_printf("%s/ntp-bg", dir) : NULL;
}

void bg_item_free(gpointer p) { BgItem *i = p; g_free(i->date); g_free(i->url); g_free(i->copy); g_free(i); }
GQueue bg_jobs = G_QUEUE_INIT;   /* BgItem: pictures still to download */
gboolean bg_first = FALSE;       /* nothing was cached when this round began: the open New Tab is reloaded at once */

gint name_cmp(gconstpointer a, gconstpointer b) { return strcmp(*(char *const *)a, *(char *const *)b); }

void bg_img_done(void *user, const char *data, gsize len) {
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

void bg_next(void) {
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
char *json_next(const char **pos, const char *key) {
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

void bg_json_done(void *user, const char *data, gsize len) {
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

gboolean bg_refresh_timeout(gpointer d) {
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
char *bg_data_uri(char **caption) {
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

/* The newtab page: its part of the body. */
static void page_newtab(GString *o, const char *query) {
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
}

/* The downloads page: its part of the body. */
static void page_downloads(GString *o, const char *query) {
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
}

/* The history page: its part of the body. */
static void page_history(GString *o, const char *query) {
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
}

/* The bookmarks page: its part of the body. */
static void page_bookmarks(GString *o, const char *query) {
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
}

/* The settings page: its part of the body. */
static void page_settings(GString *o, const char *query) {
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
}

/* The tls page: its part of the body. */
static void page_tls(GString *o, const char *query) {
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
}

char *page_html(const char *name, const char *query) {
  GString *o = g_string_new(look_dark ? "<!doctype html><html lang='en' data-theme='dark'><head><meta charset='utf-8'>"
                                        "<meta name='viewport' content='width=device-width,initial-scale=1'><meta name='color-scheme' content='light dark'>"
                            : "<!doctype html><html lang='en' data-theme='light'><head><meta charset='utf-8'>"
                              "<meta name='viewport' content='width=device-width,initial-scale=1'><meta name='color-scheme' content='light dark'>");
  const char *title_text = g_strcmp0(name, "newtab") == 0 ? "New Tab"
      : g_strcmp0(name, "history") == 0 ? "History"
      : g_strcmp0(name, "bookmarks") == 0 ? "Bookmarks"
      : g_strcmp0(name, "settings") == 0 ? "Settings"
      : g_strcmp0(name, "plugins") == 0 ? "Plugins"
      : g_strcmp0(name, "downloads") == 0 ? "Downloads"
      : g_strcmp0(name, "tls") == 0 ? "Privacy error" : "Browser";
  const char *wrap = g_strcmp0(name, "newtab") == 0 ? "wrap ntp"
      : g_strcmp0(name, "settings") == 0 || g_strcmp0(name, "history") == 0 || g_strcmp0(name, "downloads") == 0 || g_strcmp0(name, "plugins") == 0 ? "wrap wide" : "wrap";
  g_string_append(o, "<script>(function(){var m=matchMedia('(prefers-color-scheme: dark)');function a(){document.documentElement.setAttribute('data-theme',m.matches?'dark':'light')}a();m.addEventListener('change',a)})()</script>"); /* the tab's own theme, when it has one */
  g_string_append_printf(o, "<title>%s</title><style>%s</style></head><body><div class='%s'>", title_text, PAGE_STYLE, wrap);

  if (g_strcmp0(name, "newtab") == 0) page_newtab(o, query);
  else if (g_strcmp0(name, "downloads") == 0) page_downloads(o, query);
  else if (g_strcmp0(name, "history") == 0) page_history(o, query);
  else if (g_strcmp0(name, "bookmarks") == 0) page_bookmarks(o, query);
  else if (g_strcmp0(name, "settings") == 0) page_settings(o, query);
  else if (g_strcmp0(name, "plugins") == 0) page_plugins(o, query);
  else if (g_strcmp0(name, "tls") == 0) page_tls(o, query);
  else {
  g_string_append(o, "<h1>Page not found</h1>");
  }
  g_string_append(o, "</div></body></html>");
  return g_string_free(o, FALSE);
}

/* The page for a load error (?code=-105&text=ERR_NAME_NOT_RESOLVED&url=...) or a crashed page (?kind=crash&url=...):
 * what happened in words, a Reload button for the address, and the error name under Details. */
char *error_page_html(const char *query_raw) {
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
char *on_page(void *user, const char *path, const char *query_raw) {
  (void)user;
  if (g_strcmp0(path, "error") == 0) return error_page_html(query_raw);
  char *query = query_raw ? g_uri_unescape_string(query_raw, NULL) : NULL;
  /* the TLS page takes the host name from ?host=... */
  const char *arg = query && strncmp(query, "host=", 5) == 0 ? query + 5 : query;
  char *html = page_html(path ? path : "", arg);
  g_free(query);
  return html;
}

