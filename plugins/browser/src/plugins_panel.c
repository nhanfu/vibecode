/*
 * plugins_panel.c: the Plugins page of the browser (vibe:plugins), like the extensions page of other browsers. It
 * lists the plugins that belong to the browser (plugin.json "parent": "browser"): the installed ones, with a switch and
 * a remove, and the ones the registry offers, with an install. The app does the work through its commands
 * (host ABI 4, app_command): plugin_list, plugin_registry, plugin_set, plugin_install, plugin_uninstall.
 *
 * The page is drawn from a cache that is filled on the GTK thread. Commands that wait on the network (the registry,
 * an install) run on a thread of their own; their result is taken back on the GTK thread.
 */
#include "browser_internal.h"
#include "json_lite.h"

#define PARENT_ID "browser"
#define ANSWER_CAP (4 * 1024 * 1024)

static GMutex cache_mu;
static char *cache_installed = NULL; /* the answer of plugin_list */
static char *cache_registry = NULL;  /* the answer of plugin_registry */
static int registry_state = 0;       /* 0: not asked, 1: asking, 2: answered, 3: could not be reached */

/* Runs a command of the app. Returns its JSON answer (free it), or NULL when there is no app (the standalone
 * program) or the command failed. Call it off the GTK thread only for commands that wait on the network. */
char *app_command_json(const char *name, const char *payload) {
  if (!host || host->abi < 4 || !host->app_command) return NULL;
  char *out = g_malloc(ANSWER_CAP + 1);
  long n = host->app_command(name, payload ? payload : "{}", out, ANSWER_CAP);
  if (n < 0 || n > ANSWER_CAP) {
    g_free(out);
    return NULL;
  }
  out[n] = 0;
  return out;
}

static char *cache_get(char **slot) {
  g_mutex_lock(&cache_mu);
  char *copy = *slot ? g_strdup(*slot) : NULL;
  g_mutex_unlock(&cache_mu);
  return copy;
}

static void cache_set(char **slot, char *value) {
  g_mutex_lock(&cache_mu);
  g_free(*slot);
  *slot = value;
  g_mutex_unlock(&cache_mu);
}

/* The plugin with this id in plugin_list's answer, as a tree (free it with json_free). */
static const JNode *find_plugin(const JNode *list, const char *id) {
  for (guint i = 0; i < json_len(list); i++) {
    const JNode *p = json_at(list, i);
    if (g_strcmp0(json_str(json_get(p, "id")), id) == 0) return p;
  }
  return NULL;
}

/* Whether the ad blocker's plugin is enabled. Without the app (the standalone program) or without the plugin's entry,
 * it is taken as enabled: the folder decides whether it is there. */
gboolean adblock_enabled(void) {
  char *text = app_command_json("plugin_list", "{}");
  if (!text) return TRUE;
  JNode *list = json_parse(text);
  g_free(text);
  const JNode *p = find_plugin(list, "adblock");
  gboolean on = p ? json_bool(json_get(p, "enabled"), TRUE) : TRUE;
  json_free(list);
  return on;
}

/* Reloads the open Plugins pages, so they show what changed. */
static void reload_plugins_pages(void) {
  for (guint i = 0; tabs && i < tabs->len; i++) {
    Tab *t = g_ptr_array_index(tabs, i);
    if (t && t->view && g_strcmp0(view_uri(t->view), "vibe:plugins") == 0) engine_view_load(t->view, "vibe:plugins");
  }
}

static void installed_refresh(void) {
  cache_set(&cache_installed, app_command_json("plugin_list", "{}"));
}

typedef struct {
  char *name;
  char *payload;
  gboolean registry; /* the answer is the registry's (not a change to the plugins) */
} Job;

static gboolean job_done(gpointer data) {
  Job *j = data;
  if (!j->registry) { /* a change to the plugins: the list, and the ad blocker, follow it */
    installed_refresh();
    blocklist_restart();
  }
  reload_plugins_pages();
  g_free(j->name);
  g_free(j->payload);
  g_free(j);
  return G_SOURCE_REMOVE;
}

static gpointer job_run(gpointer data) {
  Job *j = data;
  char *answer = app_command_json(j->name, j->payload);
  if (j->registry) {
    g_mutex_lock(&cache_mu);
    g_free(cache_registry);
    cache_registry = answer;
    registry_state = answer ? 2 : 3;
    g_mutex_unlock(&cache_mu);
  } else {
    g_free(answer);
  }
  g_idle_add(job_done, j);
  return NULL;
}

static void job_start(const char *name, char *payload, gboolean registry) {
  Job *j = g_new0(Job, 1);
  j->name = g_strdup(name);
  j->payload = payload;
  j->registry = registry;
  GThread *th = g_thread_try_new("plugins-job", job_run, j, NULL);
  if (!th) {
    g_free(j->name);
    g_free(j->payload);
    g_free(j);
    return;
  }
  g_thread_unref(th);
}

/* Asks the registry for the plugins on offer, unless it is already being asked. */
void plugins_refresh_registry(void) {
  g_mutex_lock(&cache_mu);
  if (registry_state == 1) {
    g_mutex_unlock(&cache_mu);
    return;
  }
  registry_state = 1;
  g_mutex_unlock(&cache_mu);
  job_start("plugin_registry", g_strdup("{}"), TRUE);
}

static gboolean valid_id(const char *id) {
  if (!id || !*id) return FALSE;
  for (const char *p = id; *p; p++) {
    if (!(g_ascii_isalnum(*p) || *p == '-' || *p == '_' || *p == '.')) return FALSE;
  }
  return TRUE;
}

/* A switch or remove from the Plugins page (vibe:action?do=plugin-...). Only from that page, see on_nav. */
void plugins_action(const char *act, GHashTable *params) {
  const char *id = params ? g_hash_table_lookup(params, "id") : NULL;
  if (!valid_id(id)) return;
  if (g_strcmp0(act, "plugin-set") == 0) {
    const char *value = g_hash_table_lookup(params, "value");
    char *q = json_quote(id);
    job_start("plugin_set", g_strdup_printf("{\"id\":%s,\"enabled\":%s}", q, g_strcmp0(value, "1") == 0 ? "true" : "false"), FALSE);
    g_free(q);
  } else if (g_strcmp0(act, "plugin-remove") == 0) {
    char *q = json_quote(id);
    job_start("plugin_uninstall", g_strdup_printf("{\"id\":%s}", q), FALSE);
    g_free(q);
  } else if (g_strcmp0(act, "plugin-install") == 0) {
    /* the link and digest come from the registry's answer, which the page was drawn from */
    char *reg = cache_get(&cache_registry);
    JNode *root = reg ? json_parse(reg) : NULL;
    g_free(reg);
    const JNode *offer = NULL;
    for (guint i = 0; root && i < json_len(json_get(root, "entries")); i++) {
      const JNode *e = json_get(json_at(json_get(root, "entries"), i), "entry");
      if (g_strcmp0(json_str(json_get(e, "id")), id) == 0 && g_strcmp0(json_str(json_get(e, "parent")), PARENT_ID) == 0) {
        offer = e;
        break;
      }
    }
    const char *url = json_str(json_get(offer, "url"));
    const char *sha = json_str(json_get(offer, "sha256"));
    if (url && *url) {
      char *qu = json_quote(url), *qs = json_quote(sha ? sha : "");
      job_start("plugin_install", g_strdup_printf("{\"source\":%s,\"sha256\":%s}", qu, qs), FALSE);
      g_free(qu);
      g_free(qs);
    }
    json_free(root);
  } else if (g_strcmp0(act, "plugin-refresh") == 0) {
    plugins_refresh_registry();
  }
}

/* Called when the page is shown: its data is read now if the cache is empty. */
static void ensure_cache(void) {
  if (!cache_get(&cache_installed)) installed_refresh();
  g_mutex_lock(&cache_mu);
  int state = registry_state;
  g_mutex_unlock(&cache_mu);
  if (state == 0) plugins_refresh_registry();
}

static void row_plugin(GString *o, const JNode *p, gboolean installed, gboolean compatible, const char *name, const char *version, const char *desc, const char *id) {
  g_string_append(o, "<div class='row' style='border:0'><div><span>");
  append_escaped(o, name);
  if (version && *version) {
    g_string_append(o, " <span class='note'>");
    append_escaped(o, version);
    g_string_append(o, "</span>");
  }
  g_string_append(o, "</span>");
  if (desc && *desc) {
    g_string_append(o, "<span class='note'>");
    append_escaped(o, desc);
    g_string_append(o, "</span>");
  }
  if (installed && !json_bool(json_get(p, "available"), TRUE)) {
    g_string_append(o, "<span class='note'>This plugin cannot run here</span>");
  }
  if (!installed && !compatible) g_string_append(o, "<span class='note'>Needs a newer version of VIBE CODE</span>");
  g_string_append(o, "</div><div>");
  if (installed) {
    gboolean on = json_bool(json_get(p, "enabled"), TRUE);
    g_string_append_printf(o, "<a class='pill%s' href='vibe:action?do=plugin-set&id=%s&value=%d&then=plugins'>%s</a> ",
                           on ? " on" : "", id, on ? 0 : 1, on ? "On" : "Off");
    g_string_append_printf(o, "<a class='pill danger' href='vibe:action?do=plugin-remove&id=%s&then=plugins'>Remove</a>", id);
  } else if (compatible) {
    g_string_append_printf(o, "<a class='pill on' href='vibe:action?do=plugin-install&id=%s&then=plugins'>Install</a>", id);
  }
  g_string_append(o, "</div></div>");
}

/* The Plugins page: its part of the body. */
void page_plugins(GString *o, const char *query) {
  (void)query;
  ensure_cache();
  char *inst_text = cache_get(&cache_installed);
  char *reg_text = cache_get(&cache_registry);
  g_mutex_lock(&cache_mu);
  int state = registry_state;
  g_mutex_unlock(&cache_mu);
  JNode *installed = inst_text ? json_parse(inst_text) : NULL;
  JNode *registry = reg_text ? json_parse(reg_text) : NULL;
  g_free(inst_text);
  g_free(reg_text);

  g_string_append(o, "<h1>Plugins</h1><p class='note'>Plugins for this browser. They are installed with the browser and run in it.</p>");
  g_string_append(o, "<section id='installed'><h2>Installed</h2>");
  gboolean any = FALSE;
  for (guint i = 0; i < json_len(installed); i++) {
    const JNode *p = json_at(installed, i);
    if (g_strcmp0(json_str(json_get(p, "parent")), PARENT_ID) != 0) continue;
    const char *id = json_str(json_get(p, "id"));
    if (!valid_id(id)) continue;
    any = TRUE;
    row_plugin(o, p, TRUE, TRUE, json_str(json_get(p, "name")), json_str(json_get(p, "version")),
               json_str(json_get(p, "description")), id);
  }
  if (!any) g_string_append(o, "<div class='row' style='border:0'><span class='note'>No plugins installed.</span></div>");
  g_string_append(o, "</section>");

  g_string_append(o, "<section id='available'><h2>Available</h2>");
  if (state == 3) {
    g_string_append(o, "<div class='row' style='border:0'><span class='note'>Could not reach the plugin registry.</span></div>");
  } else if (state != 2) {
    g_string_append(o, "<div class='row' style='border:0'><span class='note'>Checking the registry…</span></div>");
  }
  any = FALSE;
  const JNode *entries = json_get(registry, "entries");
  for (guint i = 0; i < json_len(entries); i++) {
    const JNode *item = json_at(entries, i);
    const JNode *e = json_get(item, "entry");
    if (g_strcmp0(json_str(json_get(e, "parent")), PARENT_ID) != 0) continue;
    const char *id = json_str(json_get(e, "id"));
    if (!valid_id(id)) continue;
    gboolean have = FALSE;
    for (guint k = 0; k < json_len(installed); k++) {
      if (g_strcmp0(json_str(json_get(json_at(installed, k), "id")), id) == 0) have = TRUE;
    }
    if (have) continue;
    any = TRUE;
    row_plugin(o, e, FALSE, json_bool(json_get(item, "compatible"), FALSE), json_str(json_get(e, "name")),
               json_str(json_get(e, "version")), json_str(json_get(e, "description")), id);
  }
  if (state == 2 && !any) g_string_append(o, "<div class='row' style='border:0'><span class='note'>Nothing else is offered.</span></div>");
  g_string_append(o, "<div class='row' style='border:0'><div></div><div><a class='pill' href='vibe:action?do=plugin-refresh&then=plugins'>Check again</a></div></div>");
  g_string_append(o, "</section>");

  json_free(installed);
  json_free(registry);
}
