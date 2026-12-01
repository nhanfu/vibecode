/* The JSON reader and the parser of the filter files (ABP and uBlock Origin rules). */
#include "blocker_internal.h"


/* ---- JSON reader (only the shapes in the filter files; strings are decoded on demand) ---- */

void skip_ws(Cur *c) {
  while (c->s < c->end && (*c->s == ' ' || *c->s == '\t' || *c->s == '\n' || *c->s == '\r'))
    c->s++;
}

gboolean eat(Cur *c, char ch) {
  skip_ws(c);
  if (c->s < c->end && *c->s == ch) {
    c->s++;
    return TRUE;
  }
  return FALSE;
}

int peek(Cur *c) {
  skip_ws(c);
  return c->s < c->end ? (unsigned char)*c->s : -1;
}

gboolean hexval(char ch, unsigned *v) {
  if (ch >= '0' && ch <= '9') *v = (unsigned)(ch - '0');
  else if (ch >= 'a' && ch <= 'f') *v = (unsigned)(ch - 'a' + 10);
  else if (ch >= 'A' && ch <= 'F') *v = (unsigned)(ch - 'A' + 10);
  else return FALSE;
  return TRUE;
}

/* Reads a string. Without escapes, *out points into the file; with escapes, into the scratch buffer (valid until
 * the next call). */
gboolean parse_str(Cur *c, const char **out, size_t *outn) {
  const char *p, *start;
  skip_ws(c);
  if (c->s >= c->end || *c->s != '"')
    return FALSE;
  p = start = c->s + 1;
  while (p < c->end && *p != '"' && *p != '\\')
    p++;
  if (p >= c->end)
    return FALSE;
  if (*p == '"') {
    *out = start;
    *outn = (size_t)(p - start);
    c->s = p + 1;
    return TRUE;
  }
  g_string_truncate(scratch, 0);
  g_string_append_len(scratch, start, p - start);
  while (p < c->end) {
    char ch = *p;
    if (ch == '"') {
      c->s = p + 1;
      *out = scratch->str;
      *outn = scratch->len;
      return TRUE;
    }
    if (ch != '\\') {
      g_string_append_c(scratch, ch);
      p++;
      continue;
    }
    if (p + 1 >= c->end)
      return FALSE;
    char e = p[1];
    p += 2;
    switch (e) {
      case '"': case '\\': case '/': g_string_append_c(scratch, e); break;
      case 'b': g_string_append_c(scratch, '\b'); break;
      case 'f': g_string_append_c(scratch, '\f'); break;
      case 'n': g_string_append_c(scratch, '\n'); break;
      case 'r': g_string_append_c(scratch, '\r'); break;
      case 't': g_string_append_c(scratch, '\t'); break;
      case 'u': {
        unsigned cp = 0, v;
        if (c->end - p < 4)
          return FALSE;
        for (int i = 0; i < 4; i++) {
          if (!hexval(p[i], &v))
            return FALSE;
          cp = cp * 16 + v;
        }
        p += 4;
        if (cp < 0x80) {
          g_string_append_c(scratch, (char)cp);
        } else if (cp < 0x800) {
          g_string_append_c(scratch, (char)(0xC0 | (cp >> 6)));
          g_string_append_c(scratch, (char)(0x80 | (cp & 0x3F)));
        } else {
          g_string_append_c(scratch, (char)(0xE0 | (cp >> 12)));
          g_string_append_c(scratch, (char)(0x80 | ((cp >> 6) & 0x3F)));
          g_string_append_c(scratch, (char)(0x80 | (cp & 0x3F)));
        }
        break;
      }
      default:
        return FALSE;
    }
  }
  return FALSE;
}

gboolean skip_value(Cur *c, int depth) {
  int ch;
  if (depth > 32)
    return FALSE;
  ch = peek(c);
  if (ch < 0)
    return FALSE;
  if (ch == '"') {
    const char *s;
    size_t n;
    return parse_str(c, &s, &n);
  }
  if (ch == '{' || ch == '[') {
    char close = ch == '{' ? '}' : ']';
    c->s++;
    if (eat(c, close))
      return TRUE;
    for (;;) {
      if (ch == '{') {
        const char *s;
        size_t n;
        if (!parse_str(c, &s, &n) || !eat(c, ':'))
          return FALSE;
      }
      if (!skip_value(c, depth + 1))
        return FALSE;
      if (eat(c, ','))
        continue;
      return eat(c, close);
    }
  }
  {
    const char *st = c->s;
    while (c->s < c->end && (g_ascii_isalnum(*c->s) || *c->s == '-' || *c->s == '+' || *c->s == '.'))
      c->s++;
    return c->s > st;
  }
}


uint32_t kind_bits(const char *s, size_t n) {
  if (KEY_IS(s, n, "script")) return 1u << BLK_SCRIPT;
  if (KEY_IS(s, n, "image")) return 1u << BLK_IMAGE;
  if (KEY_IS(s, n, "style-sheet")) return 1u << BLK_STYLESHEET;
  if (KEY_IS(s, n, "font")) return 1u << BLK_FONT;
  if (KEY_IS(s, n, "media")) return 1u << BLK_MEDIA;
  if (KEY_IS(s, n, "raw")) return (1u << BLK_XHR) | (1u << BLK_OTHER);
  if (KEY_IS(s, n, "document")) return (1u << BLK_DOCUMENT) | (1u << BLK_SUBDOCUMENT);
  return 0; /* svg-document, popup: no request kind here */
}


gboolean parse_str_array(Cur *c, int which, RuleTmp *t) {
  uint32_t start = (uint32_t)dlist->len;
  if (!eat(c, '['))
    return FALSE;
  if (eat(c, ']'))
    goto done;
  for (;;) {
    const char *s;
    size_t n;
    if (!parse_str(c, &s, &n))
      return FALSE;
    switch (which) {
      case AR_RT: t->rt_bits |= kind_bits(s, n); break;
      case AR_LT:
        if (KEY_IS(s, n, "first-party")) t->first = TRUE;
        else if (KEY_IS(s, n, "third-party")) t->third = TRUE;
        else t->bad = TRUE;
        break;
      default: /* domain lists: lowercase copy, '*' prefix kept */
        if (n == 0 || memchr(s, 0, n)) {
          t->bad = TRUE;
        } else {
          uint32_t off = spool_add(s, n, TRUE);
          g_array_append_val(dlist, off);
        }
        break;
    }
    if (eat(c, ','))
      continue;
    if (eat(c, ']'))
      break;
    return FALSE;
  }
done:
  if (which == AR_IF) {
    t->if_off = start;
    t->if_n = (uint32_t)dlist->len - start;
  } else if (which == AR_UNL) {
    t->unl_off = start;
    t->unl_n = (uint32_t)dlist->len - start;
  }
  return TRUE;
}

gboolean parse_trigger(Cur *c, RuleTmp *t) {
  if (!eat(c, '{'))
    return FALSE;
  if (eat(c, '}'))
    return TRUE;
  for (;;) {
    const char *k;
    size_t kn;
    if (!parse_str(c, &k, &kn) || !eat(c, ':'))
      return FALSE;
    if (KEY_IS(k, kn, "url-filter")) {
      const char *s;
      size_t n;
      if (!parse_str(c, &s, &n))
        return FALSE;
      t->has_url = TRUE;
      if (!compile_url(s, n, t))
        t->bad = TRUE;
    } else if (KEY_IS(k, kn, "resource-type")) {
      t->has_rt = TRUE;
      if (!parse_str_array(c, AR_RT, t)) return FALSE;
    } else if (KEY_IS(k, kn, "load-type")) {
      if (!parse_str_array(c, AR_LT, t)) return FALSE;
    } else if (KEY_IS(k, kn, "if-domain")) {
      if (!parse_str_array(c, AR_IF, t)) return FALSE;
    } else if (KEY_IS(k, kn, "unless-domain")) {
      if (!parse_str_array(c, AR_UNL, t)) return FALSE;
    } else {
      if (!skip_value(c, 1))
        return FALSE;
    }
    if (eat(c, ','))
      continue;
    return eat(c, '}');
  }
}

/* Returns 1 for a block, 2 for an exception, 0 for an unknown action. */
int parse_action(Cur *c) {
  int type = 0;
  if (!eat(c, '{'))
    return -1;
  if (eat(c, '}'))
    return -1;
  for (;;) {
    const char *k, *v;
    size_t kn, vn;
    if (!parse_str(c, &k, &kn) || !eat(c, ':'))
      return -1;
    if (KEY_IS(k, kn, "type")) {
      if (!parse_str(c, &v, &vn))
        return -1;
      if (KEY_IS(v, vn, "block")) type = 1;
      else if (KEY_IS(v, vn, "ignore-previous-rules")) type = 2;
      else type = 0;
    } else if (!skip_value(c, 1)) {
      return -1;
    }
    if (eat(c, ','))
      continue;
    if (!eat(c, '}'))
      return -1;
    return type;
  }
}

/* Parses one rule. Returns 1 when accepted, 0 when skipped, -1 on a syntax error. */
int parse_rule(Cur *c) {
  size_t tok0 = tpool->len, sp0 = spool->len, dl0 = dlist->len;
  RuleTmp t;
  int action = 0;
  Rule r;

  memset(&t, 0, sizeof t);
  if (!eat(c, '{'))
    return -1;
  for (;;) {
    const char *k;
    size_t kn;
    if (!parse_str(c, &k, &kn) || !eat(c, ':'))
      return -1;
    if (KEY_IS(k, kn, "trigger")) {
      if (!parse_trigger(c, &t))
        return -1;
    } else if (KEY_IS(k, kn, "action")) {
      action = parse_action(c);
      if (action < 0)
        return -1;
    } else if (!skip_value(c, 1)) {
      return -1;
    }
    if (eat(c, ','))
      continue;
    if (!eat(c, '}'))
      return -1;
    break;
  }

  {
    uint32_t mask = t.has_rt ? t.rt_bits : ALL_KINDS;
    gboolean ok = t.has_url && !t.bad && action != 0 && mask != 0;
    if (!ok) {
      g_byte_array_set_size(tpool, tok0);
      g_byte_array_set_size(spool, sp0);
      g_array_set_size(dlist, dl0);
      n_skipped++;
      return 0;
    }
    memset(&r, 0, sizeof r);
    r.tok_off = t.tok_off;
    r.tok_len = t.tok_len;
    r.host_off = t.host_off;
    r.if_off = t.if_off;
    r.if_n = t.if_n;
    r.unl_off = t.unl_off;
    r.unl_n = t.unl_n;
    r.mask = (uint16_t)mask;
    r.load = (t.first && t.third) ? 0 : t.first ? 1 : t.third ? 2 : 0;
    r.flags = (uint8_t)((action == 2 ? RF_EXC : 0) | (t.domain ? RF_DOMAIN : 0) | (t.start ? RF_START : 0) |
                        (t.end ? RF_END : 0));
    g_array_append_val(rules, r);
  }
  return 1;
}

int parse_file(const char *data, size_t len) {
  Cur c = {data, data + len};
  int n = 0;
  if (!eat(&c, '['))
    return -1;
  if (eat(&c, ']'))
    return 0;
  for (;;) {
    int r = parse_rule(&c);
    if (r < 0)
      return -1;
    n += r;
    if (eat(&c, ','))
      continue;
    return eat(&c, ']') ? n : -1;
  }
}
