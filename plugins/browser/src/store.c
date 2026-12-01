#include "store.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static char *dir_path = NULL;
static GKeyFile *settings = NULL;
static GPtrArray *history = NULL;   /* Item *, newest last */
static GPtrArray *bookmarks = NULL; /* Item *, in order */

/* The per-site lists (allowed-hosts, nojs-hosts) as hash sets. host_list_has is asked for every blocked request on the
 * network thread, so it only reads these sets under a lock; the settings file is read when a set is built, which
 * happens at start and when a list changes (always on the GTK thread). */
static GMutex hosts_mu;
static GHashTable *host_sets = NULL; /* list name -> GHashTable (set of host names) */

/* The history keeps this many of the newest entries; older ones are dropped when the file is read. */
#define HISTORY_MAX 20000

void item_free(gpointer p) {
  Item *it = p;
  g_free(it->url);
  g_free(it->title);
  g_free(it->key);
  g_free(it);
}

static void item_make_key(Item *it) {
  g_free(it->key);
  char *both = g_strconcat(it->url, "\n", it->title, NULL);
  it->key = g_utf8_casefold(both, -1);
  g_free(both);
}

static char *path_of(const char *name) { return g_build_filename(dir_path, name, NULL); }

/* Tabs and newlines would break the one-line-per-record files. */
static char *clean(const char *s) {
  char *c = g_strdup(s ? s : "");
  for (char *p = c; *p; p++) if (*p == '\t' || *p == '\n' || *p == '\r') *p = ' ';
  return c;
}

static void save_settings(void) {
  char *path = path_of("settings.ini");
  gsize len = 0;
  char *data = g_key_file_to_data(settings, &len, NULL);
  g_file_set_contents(path, data, (gssize)len, NULL);
  g_free(data);
  g_free(path);
}

static void load_tsv(const char *name, GPtrArray *into, gboolean with_when) {
  char *path = path_of(name);
  char *text = NULL;
  if (g_file_get_contents(path, &text, NULL, NULL)) {
    char **lines = g_strsplit(text, "\n", -1);
    for (char **l = lines; *l; l++) {
      if (!**l) continue;
      char **f = g_strsplit(*l, "\t", 3);
      Item *it = g_new0(Item, 1);
      if (with_when) {
        it->when = g_ascii_strtoll(f[0] ? f[0] : "0", NULL, 10);
        it->url = g_strdup(f[1] ? f[1] : "");
        it->title = g_strdup(f[2] ? f[2] : "");
      } else {
        it->url = g_strdup(f[0] ? f[0] : "");
        it->title = g_strdup(f[1] ? f[1] : "");
      }
      if (it->url[0]) {
        item_make_key(it);
        g_ptr_array_add(into, it);
      }
      else item_free(it);
      g_strfreev(f);
    }
    g_strfreev(lines);
  }
  g_free(text);
  g_free(path);
}

/* Builds (or rebuilds) the set of a list from the settings. Call with hosts_mu held. */
static GHashTable *host_set_build(const char *list) {
  if (!host_sets) host_sets = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, (GDestroyNotify)g_hash_table_unref);
  GHashTable *set = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
  gsize n = 0;
  char **hosts = g_key_file_get_string_list(settings, "sites", list, &n, NULL);
  for (gsize i = 0; hosts && i < n; i++) g_hash_table_add(set, g_strdup(hosts[i]));
  g_strfreev(hosts);
  g_hash_table_replace(host_sets, g_strdup(list), set);
  return set;
}

static void save_history(void) {
  GString *out = g_string_new(NULL);
  for (guint i = 0; i < history->len; i++) {
    Item *it = g_ptr_array_index(history, i);
    char *u = clean(it->url), *t = clean(it->title);
    g_string_append_printf(out, "%" G_GINT64_FORMAT "\t%s\t%s\n", it->when, u, t);
    g_free(u);
    g_free(t);
  }
  char *path = path_of("history.tsv");
  g_file_set_contents(path, out->str, (gssize)out->len, NULL);
  g_free(path);
  g_string_free(out, TRUE);
}

static void save_bookmarks(void) {
  GString *out = g_string_new(NULL);
  for (guint i = 0; i < bookmarks->len; i++) {
    Item *it = g_ptr_array_index(bookmarks, i);
    char *u = clean(it->url), *t = clean(it->title);
    g_string_append_printf(out, "%s\t%s\n", u, t);
    g_free(u);
    g_free(t);
  }
  char *path = path_of("bookmarks.tsv");
  g_file_set_contents(path, out->str, (gssize)out->len, NULL);
  g_free(path);
  g_string_free(out, TRUE);
}

void store_init(const char *dir) {
  g_free(dir_path);
  dir_path = g_strdup(dir);
  g_mkdir_with_parents(dir_path, 0700);
  settings = g_key_file_new();
  char *sp = path_of("settings.ini");
  g_key_file_load_from_file(settings, sp, G_KEY_FILE_NONE, NULL);
  g_free(sp);
  history = g_ptr_array_new_with_free_func(item_free);
  bookmarks = g_ptr_array_new_with_free_func(item_free);
  load_tsv("history.tsv", history, TRUE);
  load_tsv("bookmarks.tsv", bookmarks, FALSE);
  if (history->len > HISTORY_MAX) { /* an old, long history: keep the newest, and write the shorter file once */
    g_ptr_array_remove_range(history, 0, history->len - HISTORY_MAX);
    save_history();
  }
  g_mutex_lock(&hosts_mu);
  host_set_build("allowed-hosts");
  host_set_build("nojs-hosts");
  g_mutex_unlock(&hosts_mu);
}

char *setting_string(const char *key, const char *def) {
  char *v = g_key_file_get_string(settings, "general", key, NULL);
  return v ? v : g_strdup(def);
}

void setting_set_string(const char *key, const char *value) {
  g_key_file_set_string(settings, "general", key, value ? value : "");
  save_settings();
}

gboolean setting_bool(const char *key, gboolean def) {
  return g_key_file_get_boolean(settings, "general", key, NULL) || (!g_key_file_has_key(settings, "general", key, NULL) && def);
}

void setting_set_bool(const char *key, gboolean value) {
  g_key_file_set_boolean(settings, "general", key, value);
  save_settings();
}

gboolean host_list_has(const char *list, const char *host) {
  if (!host || !*host) return FALSE;
  g_mutex_lock(&hosts_mu);
  GHashTable *set = host_sets ? g_hash_table_lookup(host_sets, list) : NULL;
  gboolean found = set && g_hash_table_contains(set, host);
  g_mutex_unlock(&hosts_mu);
  return found;
}

char **host_list_get(const char *list) {
  g_mutex_lock(&hosts_mu);
  char **v = g_key_file_get_string_list(settings, "sites", list, NULL, NULL);
  g_mutex_unlock(&hosts_mu);
  return v;
}

void host_list_clear(const char *list) {
  g_mutex_lock(&hosts_mu);
  g_key_file_remove_key(settings, "sites", list, NULL);
  host_set_build(list);
  g_mutex_unlock(&hosts_mu);
  save_settings();
}

void host_list_set(const char *list, const char *host, gboolean on) {
  if (!host || !*host) return;
  gsize n = 0;
  char **hosts = g_key_file_get_string_list(settings, "sites", list, &n, NULL);
  GPtrArray *keep = g_ptr_array_new();
  for (gsize i = 0; hosts && i < n; i++) if (g_strcmp0(hosts[i], host) != 0) g_ptr_array_add(keep, hosts[i]);
  if (on) g_ptr_array_add(keep, (gpointer)host);
  g_mutex_lock(&hosts_mu);
  g_key_file_set_string_list(settings, "sites", list, (const char *const *)keep->pdata, keep->len);
  host_set_build(list);
  g_mutex_unlock(&hosts_mu);
  g_ptr_array_free(keep, TRUE); /* the array only: its strings are still owned by hosts */
  g_strfreev(hosts);
  save_settings();
}

void history_add(const char *url, const char *title) {
  if (!url || !*url) return;
  Item *last = history->len ? g_ptr_array_index(history, history->len - 1) : NULL;
  if (last && strcmp(last->url, url) == 0) return; /* a reload of the same page */
  Item *it = g_new0(Item, 1);
  it->when = g_get_real_time() / 1000000;
  it->url = g_strdup(url);
  it->title = g_strdup(title ? title : "");
  item_make_key(it);
  g_ptr_array_add(history, it);
  if (history->len > HISTORY_MAX + 1000) { /* trimmed in steps, so the file is not rewritten for every page */
    g_ptr_array_remove_range(history, 0, history->len - HISTORY_MAX);
    save_history();
    return;
  }
  char *u = clean(it->url), *t = clean(it->title);
  char *line = g_strdup_printf("%" G_GINT64_FORMAT "\t%s\t%s\n", it->when, u, t);
  char *path = path_of("history.tsv");
  FILE *f = fopen(path, "a");
  if (f) {
    fputs(line, f);
    fclose(f);
  }
  g_free(path);
  g_free(line);
  g_free(u);
  g_free(t);
}

GPtrArray *history_items(void) { return history; }

void history_clear(void) {
  g_ptr_array_set_size(history, 0);
  char *path = path_of("history.tsv");
  unlink(path);
  g_free(path);
}

gboolean bookmark_exists(const char *url) {
  for (guint i = 0; url && i < bookmarks->len; i++) {
    Item *it = g_ptr_array_index(bookmarks, i);
    if (strcmp(it->url, url) == 0) return TRUE;
  }
  return FALSE;
}

void bookmark_toggle(const char *url, const char *title) {
  if (!url || !*url) return;
  if (bookmark_exists(url)) return bookmark_remove(url);
  Item *it = g_new0(Item, 1);
  it->url = g_strdup(url);
  it->title = g_strdup(title ? title : "");
  item_make_key(it);
  g_ptr_array_add(bookmarks, it);
  save_bookmarks();
}

void bookmark_remove(const char *url) {
  for (guint i = 0; url && i < bookmarks->len; i++) {
    Item *it = g_ptr_array_index(bookmarks, i);
    if (strcmp(it->url, url) == 0) {
      g_ptr_array_remove_index(bookmarks, i);
      save_bookmarks();
      return;
    }
  }
}

void bookmark_move(guint from, guint to) {
  guint n = bookmarks->len;
  if (from >= n || to > n || from == to || from + 1 == to) return;
  if (to > from) to--;
  Item *it = g_ptr_array_steal_index(bookmarks, from);
  g_ptr_array_insert(bookmarks, (gint)to, it);
  save_bookmarks();
}

GPtrArray *bookmark_items(void) { return bookmarks; }

void session_write(const char *text) {
  char *path = path_of("session-tabs.txt");
  g_file_set_contents(path, text, -1, NULL);
  g_free(path);
}

char *session_read(void) {
  char *path = path_of("session-tabs.txt");
  char *text = NULL;
  if (!g_file_get_contents(path, &text, NULL, NULL)) text = NULL;
  g_free(path);
  return text;
}

char *pinned_load(void) {
  char *path = path_of("pinned-tabs.txt");
  char *text = NULL;
  if (!g_file_get_contents(path, &text, NULL, NULL)) text = NULL;
  g_free(path);
  return text;
}
