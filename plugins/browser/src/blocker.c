#include "blocker_internal.h"

/*
 * blocker.c: request blocking from the WebKit content-rule files of the adblock plugin's filters/ (see blocker.h).
 *
 * The JSON is read directly by a small parser for this shape (no DOM, no allocation per rule). Each url-filter is
 * compiled into tokens: literal bytes (lowercase), TK_STAR for ".*", TK_SEP for "[^a-zA-Z0-9_.%-]", and a flag for
 * a trailing "$". Rules of the form "^[^:/?#]+://([^/?#]*\.)?HOST" + tail go into a hash table keyed by HOST; a
 * request looks up its host and each parent domain. Other rules go into an index keyed by the first four bytes of
 * their longest literal run, looked up at each position of the lowercased URL. Rules that cannot be compiled
 * exactly are skipped (counted in the load message, logged with G_MESSAGES_DEBUG=all).
 *
 * Semantics: a request is blocked when a block rule matches and no exception (ignore-previous-rules) rule matches
 * it. Exceptions are global, as in the Adblock lists these files come from. url-filter matching is
 * case-insensitive, as in WebKit. Load-type "third-party" means the registrable domain of the request host differs
 * from the page host's; a small built-in list covers common two-label suffixes (co.uk, com.au, ...). With an
 * unknown page host (""), requests count as third-party, except document loads, which use the request host.
 */








gboolean loaded;
GArray *rules;       /* Rule */
GByteArray *tpool;   /* token bytes */
GByteArray *spool;   /* NUL-terminated strings: hosts and if/unless entries */
GArray *dlist;       /* uint32 offsets into spool: if/unless entries */
GArray *dom_idx;     /* uint32 rule indexes of domain rules, sorted by host */
GHashTable *dom_ht;  /* host -> (start << 32 | count) into dom_idx */
/* Pattern rules are indexed by a 4-byte or an 8-byte literal (the first bytes of their longest literal run). */
PatIndex pidx[2];   /* [0]: width 4, [1]: width 8 */
GArray *always;      /* uint32 rule indexes without a usable literal */
uint32_t stamp_now;
uint32_t n_skipped;
GString *scratch;    /* decoded JSON strings with escapes */

char *lbuf;
size_t lcap;   /* lowercased URL */
char *hbuf;
size_t hcap;   /* lowercased request host */
char *pbuf;
size_t pcap;   /* lowercased page host */


/* Two-label public suffixes (registrable domain = three labels under them). Not exhaustive. */
static const char *const SLD[] = {
  "co.uk", "org.uk", "ac.uk", "gov.uk", "me.uk", "net.uk", "com.au", "net.au", "org.au", "edu.au", "gov.au",
  "co.jp", "ne.jp", "or.jp", "ac.jp", "co.nz", "net.nz", "org.nz", "co.kr", "or.kr", "com.br", "net.br",
  "com.cn", "net.cn", "org.cn", "com.mx", "com.tr", "com.tw", "com.hk", "com.sg", "com.ar", "co.in", "net.in",
  "org.in", "co.za", "com.co", "co.il", "com.pl",
};

/* ---- index ---- */

int cmp_dom(const void *a, const void *b) {
  const Rule *ra = RULE_AT(*(const uint32_t *)a), *rb = RULE_AT(*(const uint32_t *)b);
  return strcmp((const char *)spool->data + ra->host_off, (const char *)spool->data + rb->host_off);
}

/* Key from the longest literal run: its first 8 bytes when the run has 8, else its first 4. Returns the width, 0 if
 * the run is shorter than 4 bytes. */
uint32_t pattern_key(const Rule *r, uint64_t *key) {
  const guint8 *t;
  uint32_t best_len = 0, best_at = 0, run_len = 0, run_at = 0;
  if (r->tok_len == 0)
    return 0;
  t = tpool->data + r->tok_off;
  for (uint32_t i = 0; i <= r->tok_len; i++) {
    if (i < r->tok_len && t[i] >= TK_LIT) {
      if (run_len == 0)
        run_at = i;
      run_len++;
      continue;
    }
    if (run_len > best_len) {
      best_len = run_len;
      best_at = run_at;
    }
    run_len = 0;
  }
  if (best_len < 4)
    return 0;
  *key = 0;
  memcpy(key, t + best_at, best_len >= 8 ? 8 : 4);
  return best_len >= 8 ? 8 : 4;
}

uint32_t pat_hash(uint64_t k) {
  return (uint32_t)((k * 0x9E3779B97F4A7C15ull) >> (64 - KEY_BITS));
}

void build_index(void) {
  uint32_t n = rules->len;
  dom_idx = g_array_new(FALSE, FALSE, sizeof(uint32_t));
  for (uint32_t i = 0; i < n; i++)
    if (RULE_AT(i)->flags & RF_DOMAIN)
      g_array_append_val(dom_idx, i);
  qsort(dom_idx->data, dom_idx->len, sizeof(uint32_t), cmp_dom);

  dom_ht = g_hash_table_new(g_str_hash, g_str_equal);
  {
    const uint32_t *di = (const uint32_t *)dom_idx->data;
    uint32_t i = 0, m = dom_idx->len;
    while (i < m) {
      const char *host = (const char *)spool->data + RULE_AT(di[i])->host_off;
      uint32_t j = i + 1;
      while (j < m && strcmp((const char *)spool->data + RULE_AT(di[j])->host_off, host) == 0)
        j++;
      g_hash_table_insert(dom_ht, (gpointer)host, GSIZE_TO_POINTER(((gsize)i << 32) | (j - i)));
      i = j;
    }
  }

  always = g_array_new(FALSE, FALSE, sizeof(uint32_t));
  for (int w = 0; w < 2; w++) {
    PatIndex *ix = &pidx[w];
    uint32_t nkeyed = 0;
    ix->width = w ? 8 : 4;
    ix->off = g_new0(uint32_t, KEY_BUCKETS + 1);
    for (uint32_t i = 0; i < n; i++) {
      uint64_t k;
      if (RULE_AT(i)->flags & RF_DOMAIN)
        continue;
      uint32_t kw = pattern_key(RULE_AT(i), &k);
      if (kw == ix->width) {
        ix->off[pat_hash(k) + 1]++;
        nkeyed++;
      } else if (kw == 0 && w == 0) {
        g_array_append_val(always, i);
      }
    }
    for (uint32_t b = 0; b < KEY_BUCKETS; b++)
      ix->off[b + 1] += ix->off[b];
    ix->val = g_new(uint64_t, nkeyed + 1);
    ix->rule = g_new(uint32_t, nkeyed + 1);
    uint32_t *cur = g_new(uint32_t, KEY_BUCKETS);
    memcpy(cur, ix->off, sizeof(uint32_t) * KEY_BUCKETS);
    for (uint32_t i = 0; i < n; i++) {
      uint64_t k;
      if (RULE_AT(i)->flags & RF_DOMAIN)
        continue;
      if (pattern_key(RULE_AT(i), &k) != ix->width)
        continue;
      uint32_t pos = cur[pat_hash(k)]++;
      ix->val[pos] = k;
      ix->rule[pos] = i;
    }
    g_free(cur);
  }
}

void blocker_unload(void) {
  loaded = FALSE;
  if (dom_ht) g_hash_table_destroy(dom_ht);
  dom_ht = NULL;
  if (dom_idx) g_array_free(dom_idx, TRUE);
  dom_idx = NULL;
  if (always) g_array_free(always, TRUE);
  always = NULL;
  for (int w = 0; w < 2; w++) {
    g_free(pidx[w].off); pidx[w].off = NULL;
    g_free(pidx[w].val); pidx[w].val = NULL;
    g_free(pidx[w].rule); pidx[w].rule = NULL;
  }
  if (rules) g_array_free(rules, TRUE);
  rules = NULL;
  if (tpool) g_byte_array_free(tpool, TRUE);
  tpool = NULL;
  if (spool) g_byte_array_free(spool, TRUE);
  spool = NULL;
  if (dlist) g_array_free(dlist, TRUE);
  dlist = NULL;
  n_skipped = 0;
}

int blocker_load(const char *dir) {
  gchar *lpath, *text = NULL;
  gchar **lines = NULL;
  gsize tlen = 0;
  int files = 0;
  int ok = 0;

  blocker_unload();
  if (!dir)
    return -1;
  if (!scratch)
    scratch = g_string_new(NULL);
  rules = g_array_new(FALSE, FALSE, sizeof(Rule));
  tpool = g_byte_array_new();
  spool = g_byte_array_new();
  dlist = g_array_new(FALSE, FALSE, sizeof(uint32_t));

  lpath = g_build_filename(dir, "lists.txt", NULL);
  if (g_file_get_contents(lpath, &text, &tlen, NULL)) {
    lines = g_strsplit_set(text, "\r\n", -1);
    for (gchar **ln = lines; *ln; ln++) {
      gchar *name = g_strstrip(*ln);
      gchar *jpath;
      GMappedFile *mf;
      int n;
      if (!*name)
        continue;
      jpath = g_build_filename(dir, name, NULL);
      /* name.json is added by the caller's list convention */
      {
        gchar *full = g_strconcat(jpath, ".json", NULL);
        g_free(jpath);
        jpath = full;
      }
      mf = g_mapped_file_new(jpath, FALSE, NULL);
      if (!mf) {
        g_free(jpath);
        goto out;
      }
      n = parse_file(g_mapped_file_get_contents(mf), g_mapped_file_get_length(mf));
      g_mapped_file_unref(mf);
      g_free(jpath);
      if (n < 0)
        goto out;
      files++;
    }
    build_index();
    loaded = TRUE;
    ok = 1;
  }

out:
  g_strfreev(lines);
  g_free(text);
  g_free(lpath);
  if (!ok) {
    blocker_unload();
    return -1;
  }
  g_debug("blocker: %u rules from %d lists, %u skipped (unsupported)", rules->len, files, n_skipped);
  return (int)rules->len;
}

/* ---- matching ---- */

gboolean list_has(const char *ph, uint32_t off, uint32_t n) {
  const uint32_t *offs = (const uint32_t *)dlist->data + off;
  size_t pl = strlen(ph);
  if (pl == 0)
    return FALSE;
  for (uint32_t i = 0; i < n; i++) {
    const char *e = (const char *)spool->data + offs[i];
    if (e[0] == '*') {
      const char *d = e + 1;
      size_t dl = strlen(d);
      if (pl == dl && memcmp(ph, d, dl) == 0)
        return TRUE;
      if (pl > dl && ph[pl - dl - 1] == '.' && memcmp(ph + pl - dl, d, dl) == 0)
        return TRUE;
    } else if (strcmp(e, ph) == 0) {
      return TRUE;
    }
  }
  return FALSE;
}

/* The registrable domain of h (a pointer into h). */
const char *reg_domain(const char *h) {
  const char *last = strrchr(h, '.'), *d2, *d3;
  const char *q;
  gboolean numeric = TRUE;
  if (!last || !last[1])
    return h;
  for (q = last + 1; *q; q++)
    if (!g_ascii_isdigit(*q)) {
      numeric = FALSE;
      break;
    }
  if (numeric)
    return h;
  d2 = last - 1;
  while (d2 >= h && *d2 != '.')
    d2--;
  if (d2 < h)
    return h;
  for (size_t i = 0; i < sizeof SLD / sizeof SLD[0]; i++) {
    if (strcmp(d2 + 1, SLD[i]) == 0) {
      d3 = d2 - 1;
      while (d3 >= h && *d3 != '.')
        d3--;
      return d3 < h ? h : d3 + 1;
    }
  }
  return d2 + 1;
}

gboolean is_third(Ctx *cx) {
  if (!cx->load) {
    gboolean third = cx->host_len == 0 || cx->ph[0] == 0 ||
                     strcmp(reg_domain(cx->host), reg_domain(cx->ph)) != 0;
    cx->load = third ? 2 : 1;
  }
  return cx->load == 2;
}

gboolean rule_matches(const Rule *r, Ctx *cx) {
  const guint8 *tok;
  gboolean end = (r->flags & RF_END) != 0;
  if (!(r->mask & cx->kbit))
    return FALSE;
  if (r->load) {
    gboolean third = is_third(cx);
    if (r->load == 1 && third)
      return FALSE;
    if (r->load == 2 && !third)
      return FALSE;
  }
  if (r->if_n && !list_has(cx->ph, r->if_off, r->if_n))
    return FALSE;
  if (r->unl_n && list_has(cx->ph, r->unl_off, r->unl_n))
    return FALSE;
  tok = r->tok_len ? tpool->data + r->tok_off : NULL;
  if (r->flags & RF_DOMAIN)
    return glob_match(tok, r->tok_len, cx->lurl + cx->host_end, cx->len - cx->host_end, TRUE, end);
  return glob_match(tok, r->tok_len, cx->lurl, cx->len, (r->flags & RF_START) != 0, end);
}

int scheme_ok(const char *s) {
  /* "scheme://" with a scheme made of characters other than :/?# */
  const char *colon = strchr(s, ':');
  if (!colon || colon == s || colon[1] != '/' || colon[2] != '/')
    return 0;
  for (const char *p = s; p < colon; p++)
    if (*p == '/' || *p == '?' || *p == '#')
      return 0;
  return 1;
}

uint32_t stamp_next(void) {
  if (++stamp_now == 0) {
    for (uint32_t i = 0; i < rules->len; i++)
      RULE_AT(i)->stamp = 0;
    stamp_now = 1;
  }
  return stamp_now;
}

gboolean blocker_match(const char *url, const char *page_host, BlockerKind kind) {
  Ctx cx;
  size_t len, host_len = 0;
  gboolean hit = FALSE;
  uint32_t st;

  if (!loaded || !url || !*url)
    return FALSE;

  len = strlen(url);
  ensure_buf(&lbuf, &lcap, len + 1);
  for (size_t i = 0; i < len; i++)
    lbuf[i] = (char)g_ascii_tolower((unsigned char)url[i]);
  lbuf[len] = 0;

  memset(&cx, 0, sizeof cx);
  cx.lurl = lbuf;
  cx.len = len;
  cx.kbit = 1u << ((unsigned)kind <= BLK_SUBDOCUMENT ? (unsigned)kind : BLK_OTHER);
  cx.host = "";
  cx.ph = "";

  if (scheme_ok(lbuf)) {
    const char *hs = strstr(lbuf, "://") + 3;
    const char *ae = hs + strcspn(hs, "/?#");
    const char *he;
    for (const char *q = ae; q > hs; q--)
      if (q[-1] == '@') {
        hs = q;
        break;
      }
    he = hs;
    while (he < ae && *he != ':')
      he++;
    host_len = (size_t)(he - hs);
    if (host_len) {
      ensure_buf(&hbuf, &hcap, host_len + 1);
      memcpy(hbuf, hs, host_len);
      hbuf[host_len] = 0;
      cx.host = hbuf;
      cx.host_len = host_len;
      cx.host_end = (size_t)(he - lbuf);
    }
  }

  if (page_host && *page_host) {
    size_t pl = strlen(page_host);
    while (pl > 1 && page_host[pl - 1] == '.')
      pl--;
    ensure_buf(&pbuf, &pcap, pl + 1);
    for (size_t i = 0; i < pl; i++)
      pbuf[i] = (char)g_ascii_tolower((unsigned char)page_host[i]);
    pbuf[pl] = 0;
    cx.ph = pbuf;
  } else if (kind == BLK_DOCUMENT && host_len) {
    cx.ph = hbuf;
  }

  st = stamp_next();

  /* Host-anchored rules: the request host and each parent domain. */
  if (host_len) {
    const char *p = hbuf;
    for (;;) {
      gpointer v = g_hash_table_lookup(dom_ht, p);
      if (v) {
        gsize pk = GPOINTER_TO_SIZE(v);
        uint32_t start = (uint32_t)(pk >> 32), cnt = (uint32_t)pk;
        const uint32_t *di = (const uint32_t *)dom_idx->data + start;
        for (uint32_t k = 0; k < cnt; k++) {
          Rule *r = RULE_AT(di[k]);
          if (rule_matches(r, &cx)) {
            if (r->flags & RF_EXC)
              return FALSE;
            hit = TRUE;
          }
        }
      }
      p = strchr(p, '.');
      if (!p || !p[1])
        break;
      p++;
    }
  }

  /* Other rules: candidates from the literal key at each URL position. */
  for (size_t q = 0; q + 4 <= len; q++) {
    for (int w = 0; w < 2; w++) {
      const PatIndex *ix = &pidx[w];
      uint64_t k = 0;
      uint32_t b;
      if (q + ix->width > len)
        continue;
      memcpy(&k, lbuf + q, ix->width);
      b = pat_hash(k);
      for (uint32_t e = ix->off[b]; e < ix->off[b + 1]; e++) {
        Rule *r;
        if (ix->val[e] != k)
          continue;
        r = RULE_AT(ix->rule[e]);
        if (r->stamp == st)
          continue;
        r->stamp = st;
        if (rule_matches(r, &cx)) {
          if (r->flags & RF_EXC)
            return FALSE;
          hit = TRUE;
        }
      }
    }
  }
  for (uint32_t i = 0; always && i < always->len; i++) {
    Rule *r = RULE_AT(((const uint32_t *)always->data)[i]);
    if (r->stamp == st)
      continue;
    r->stamp = st;
    if (rule_matches(r, &cx)) {
      if (r->flags & RF_EXC)
        return FALSE;
      hit = TRUE;
    }
  }
  return hit;
}

