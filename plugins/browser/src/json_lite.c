/*
 * json_lite.c: a small JSON reader for the answers of the app's commands (plugin_list, plugin_registry). The whole
 * text is read into a tree; strings are decoded (escapes and \u surrogate pairs become UTF-8). Numbers are not
 * kept: the answers this reader gets have none it needs. A malformed text gives NULL.
 */
#include "json_lite.h"

#include <stdlib.h>
#include <string.h>

struct JNode {
  JType type;
  gboolean b;
  char *s;
  GPtrArray *items; /* arrays: the values; objects: the values, in the order of keys */
  GPtrArray *keys;  /* objects: the keys (char *) */
};

static JNode *node_new(JType type) {
  JNode *n = g_new0(JNode, 1);
  n->type = type;
  return n;
}

static void skip_ws(const char **p) {
  while (**p == ' ' || **p == '\t' || **p == '\n' || **p == '\r') (*p)++;
}

static int hex4(const char *p, unsigned *out) {
  unsigned v = 0;
  for (int i = 0; i < 4; i++) {
    char c = p[i];
    v <<= 4;
    if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
    else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
    else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
    else return 0;
  }
  *out = v;
  return 1;
}

/* A JSON string at *p (on its opening quote). Returns the decoded text (free it), or NULL. */
static char *parse_string(const char **p) {
  if (**p != '"') return NULL;
  (*p)++;
  GString *out = g_string_new(NULL);
  while (**p && **p != '"') {
    if (**p != '\\') {
      g_string_append_c(out, **p);
      (*p)++;
      continue;
    }
    (*p)++;
    char e = **p;
    if (!e) break;
    (*p)++;
    switch (e) {
      case '"': g_string_append_c(out, '"'); break;
      case '\\': g_string_append_c(out, '\\'); break;
      case '/': g_string_append_c(out, '/'); break;
      case 'b': g_string_append_c(out, '\b'); break;
      case 'f': g_string_append_c(out, '\f'); break;
      case 'n': g_string_append_c(out, '\n'); break;
      case 'r': g_string_append_c(out, '\r'); break;
      case 't': g_string_append_c(out, '\t'); break;
      case 'u': {
        unsigned cp;
        if (!hex4(*p, &cp)) goto bad;
        *p += 4;
        if (cp >= 0xD800 && cp < 0xDC00 && (*p)[0] == '\\' && (*p)[1] == 'u') {
          unsigned lo;
          if (hex4(*p + 2, &lo) && lo >= 0xDC00 && lo < 0xE000) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            *p += 6;
          }
        }
        char utf8[8];
        int n = g_unichar_to_utf8(cp, utf8);
        g_string_append_len(out, utf8, n);
        break;
      }
      default: goto bad;
    }
  }
  if (**p != '"') goto bad;
  (*p)++;
  return g_string_free(out, FALSE);
bad:
  g_string_free(out, TRUE);
  return NULL;
}

static JNode *parse_value(const char **p, int depth);

static JNode *parse_value(const char **p, int depth) {
  skip_ws(p);
  if (depth > 64) return NULL;
  char c = **p;
  if (c == '"') {
    char *s = parse_string(p);
    if (!s) return NULL;
    JNode *n = node_new(JN_STRING);
    n->s = s;
    return n;
  }
  if (c == '{' || c == '[') {
    gboolean obj = c == '{';
    JNode *n = node_new(obj ? JN_OBJECT : JN_ARRAY);
    n->items = g_ptr_array_new();
    if (obj) n->keys = g_ptr_array_new();
    (*p)++;
    skip_ws(p);
    if (**p == (obj ? '}' : ']')) {
      (*p)++;
      return n;
    }
    for (;;) {
      if (obj) {
        skip_ws(p);
        char *key = parse_string(p);
        if (!key) goto fail;
        skip_ws(p);
        if (**p != ':') {
          g_free(key);
          goto fail;
        }
        (*p)++;
        g_ptr_array_add(n->keys, key);
      }
      JNode *v = parse_value(p, depth + 1);
      if (!v) goto fail;
      g_ptr_array_add(n->items, v);
      skip_ws(p);
      if (**p == ',') {
        (*p)++;
        continue;
      }
      if (**p == (obj ? '}' : ']')) {
        (*p)++;
        return n;
      }
      goto fail;
    }
  fail:
    json_free(n);
    return NULL;
  }
  if (strncmp(*p, "true", 4) == 0 || strncmp(*p, "false", 5) == 0) {
    JNode *n = node_new(JN_BOOL);
    n->b = **p == 't';
    *p += n->b ? 4 : 5;
    return n;
  }
  if (strncmp(*p, "null", 4) == 0) {
    *p += 4;
    return node_new(JN_NULL);
  }
  if (c == '-' || (c >= '0' && c <= '9')) {
    while ((**p >= '0' && **p <= '9') || **p == '-' || **p == '+' || **p == '.' || **p == 'e' || **p == 'E') (*p)++;
    return node_new(JN_NUMBER);
  }
  return NULL;
}

JNode *json_parse(const char *text) {
  if (!text) return NULL;
  const char *p = text;
  JNode *root = parse_value(&p, 0);
  if (!root) return NULL;
  skip_ws(&p);
  if (*p) {
    json_free(root);
    return NULL;
  }
  return root;
}

void json_free(JNode *n) {
  if (!n) return;
  if (n->items) {
    for (guint i = 0; i < n->items->len; i++) json_free(g_ptr_array_index(n->items, i));
    g_ptr_array_free(n->items, TRUE);
  }
  if (n->keys) {
    for (guint i = 0; i < n->keys->len; i++) g_free(g_ptr_array_index(n->keys, i));
    g_ptr_array_free(n->keys, TRUE);
  }
  g_free(n->s);
  g_free(n);
}

JType json_type(const JNode *n) { return n ? n->type : JN_NULL; }

const JNode *json_get(const JNode *obj, const char *key) {
  if (!obj || obj->type != JN_OBJECT || !key) return NULL;
  for (guint i = 0; i < obj->keys->len; i++) {
    if (strcmp(g_ptr_array_index(obj->keys, i), key) == 0) return g_ptr_array_index(obj->items, i);
  }
  return NULL;
}

const char *json_str(const JNode *n) { return n && n->type == JN_STRING ? n->s : NULL; }

gboolean json_bool(const JNode *n, gboolean fallback) {
  return n && n->type == JN_BOOL ? n->b : fallback;
}

guint json_len(const JNode *n) { return n && n->items ? n->items->len : 0; }

const JNode *json_at(const JNode *arr, guint i) {
  if (!arr || !arr->items || arr->type != JN_ARRAY || i >= arr->items->len) return NULL;
  return g_ptr_array_index(arr->items, i);
}

char *json_quote(const char *s) {
  GString *out = g_string_new("\"");
  for (const char *p = s ? s : ""; *p; p++) {
    unsigned char c = (unsigned char)*p;
    switch (c) {
      case '"': g_string_append(out, "\\\""); break;
      case '\\': g_string_append(out, "\\\\"); break;
      case '\n': g_string_append(out, "\\n"); break;
      case '\r': g_string_append(out, "\\r"); break;
      case '\t': g_string_append(out, "\\t"); break;
      default:
        if (c < 0x20) g_string_append_printf(out, "\\u%04x", c);
        else g_string_append_c(out, (char)c);
    }
  }
  g_string_append_c(out, '"');
  return g_string_free(out, FALSE);
}
