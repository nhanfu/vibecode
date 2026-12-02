/* Private storage of the Browser plugin, in its data folder (ABI 2 data_dir): settings, history, bookmarks. */
#ifndef BROWSER_STORE_H
#define BROWSER_STORE_H

#include <glib.h>

typedef struct {
  gint64 when; /* unix seconds; 0 for bookmarks */
  char *url;
  char *title;
  char *key;   /* casefolded url and title, for suggestions; computed once */
} Item;

void store_init(const char *dir);

char *setting_string(const char *key, const char *def);
void setting_set_string(const char *key, const char *value);
gboolean setting_bool(const char *key, gboolean def);
void setting_set_bool(const char *key, gboolean value);

/* Host lists kept in settings: "allowed-hosts" (ads allowed) and "nojs-hosts" (JavaScript off). */
gboolean host_list_has(const char *list, const char *host);
void host_list_set(const char *list, const char *host, gboolean on);
void host_list_clear(const char *list);
char **host_list_get(const char *list); /* a copy of the entries (NULL-terminated; g_strfreev), or NULL */

/* History, newest last. The array is owned by the store. */
void history_add(const char *url, const char *title);
GPtrArray *history_items(void);
void history_clear(void);

/* Bookmarks, in the order they were added. The array is owned by the store. */
gboolean bookmark_exists(const char *url);
void bookmark_toggle(const char *url, const char *title);
void bookmark_remove(const char *url);
void bookmark_move(guint from, guint to); /* to = the index it goes in front of, 0 .. n */
GPtrArray *bookmark_items(void);
/* The session: the tabs of the window at the last change, one line per tab (see plugin.c). NULL when none was saved. */
void session_write(const char *text);
char *session_read(void);
/* The pinned tabs' addresses of an earlier version, one per line (read once, to restore them; not written any more). */
char *pinned_load(void);

void item_free(gpointer p);

#endif
