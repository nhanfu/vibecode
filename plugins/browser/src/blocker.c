/*
 * blocker.c: request blocking from the WebKit content-rule files in filters/ (see blocker.h).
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
#include "blocker.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { TK_STAR = 0, TK_SEP = 1, TK_LIT = 3 };
enum { RF_EXC = 1, RF_DOMAIN = 2, RF_START = 4, RF_END = 8 };

#define KEY_BITS 14
#define KEY_BUCKETS (1u << KEY_BITS)
#define SEP_CLASS "[^a-zA-Z0-9_.%-]"
#define SEP_LEN (sizeof(SEP_CLASS) - 1)
#define DOM_PREFIX "^[^:/?#]+://([^/?#]*\\.)?"
#define ALL_KINDS 0x1FFu

typedef struct {
  uint32_t tok_off, tok_len; /* tokens in tpool */
  uint32_t host_off;         /* RF_DOMAIN: host string in spool */
  uint32_t if_off, if_n;     /* if-domain entries: dlist[if_off..if_off+if_n) = spool offsets */
  uint32_t unl_off, unl_n;   /* unless-domain entries */
  uint32_t stamp;            /* last match call that evaluated this rule */
  uint16_t mask;             /* kinds (1 << BlockerKind) this rule applies to */
  uint8_t load;              /* 0 any, 1 first-party only, 2 third-party only */
  uint8_t flags;             /* RF_* */
} Rule;

typedef struct {
  gboolean has_url, bad, domain, start, end;
  uint32_t tok_off, tok_len, host_off;
  gboolean has_rt, first, third;
  uint32_t rt_bits;
  uint32_t if_off, if_n, unl_off, unl_n;
} RuleTmp;

typedef struct {
  const char *s, *end;
} Cur;

typedef struct {
  const char *lurl;   /* lowercased URL */
  size_t len;
  const char *host;   /* lowercased request host, NUL terminated */
  size_t host_len;
  size_t host_end;    /* offset in lurl just after the host */
  const char *ph;     /* lowercased page host ("" when unknown) */
  uint32_t kbit;
  int load;           /* 0 unknown, 1 first-party, 2 third-party */
} Ctx;

static gboolean loaded;
static GArray *rules;       /* Rule */
static GByteArray *tpool;   /* token bytes */
static GByteArray *spool;   /* NUL-terminated strings: hosts and if/unless entries */
static GArray *dlist;       /* uint32 offsets into spool: if/unless entries */
static GArray *dom_idx;     /* uint32 rule indexes of domain rules, sorted by host */
static GHashTable *dom_ht;  /* host -> (start << 32 | count) into dom_idx */
/* Pattern rules are indexed by a 4-byte or an 8-byte literal (the first bytes of their longest literal run). */
typedef struct {
  uint32_t width;     /* 4 or 8 */
  uint32_t *off;      /* KEY_BUCKETS + 1: entries of bucket b are off[b]..off[b+1] */
  uint64_t *val;      /* key per entry */
  uint32_t *rule;     /* rule index per entry */
} PatIndex;
static PatIndex pidx[2];   /* [0]: width 4, [1]: width 8 */
static GArray *always;      /* uint32 rule indexes without a usable literal */
static uint32_t stamp_now;
static uint32_t n_skipped;
static GString *scratch;    /* decoded JSON strings with escapes */

static char *lbuf;   static size_t lcap;   /* lowercased URL */
static char *hbuf;   static size_t hcap;   /* lowercased request host */
static char *pbuf;   static size_t pcap;   /* lowercased page host */

#define RULE_AT(i) (&((Rule *)rules->data)[i])

/* Two-label public suffixes (registrable domain = three labels under them). Not exhaustive. */
static const char *const SLD[] = {
  "co.uk", "org.uk", "ac.uk", "gov.uk", "me.uk", "net.uk", "com.au", "net.au", "org.au", "edu.au", "gov.au",
  "co.jp", "ne.jp", "or.jp", "ac.jp", "co.nz", "net.nz", "org.nz", "co.kr", "or.kr", "com.br", "net.br",
  "com.cn", "net.cn", "org.cn", "com.mx", "com.tr", "com.tw", "com.hk", "com.sg", "com.ar", "co.in", "net.in",
  "org.in", "co.za", "com.co", "co.il", "com.pl",
};

/* ---- buffers ---- */

static void ensure_buf(char **buf, size_t *cap, size_t need) {
  if (need > *cap) {
    size_t n = need * 2 > 1024 ? need * 2 : 1024;
    *buf = g_realloc(*buf, n);
    *cap = n;
  }
}

static uint32_t spool_add(const char *s, size_t n, gboolean lower) {
  uint32_t off = (uint32_t)spool->len;
  g_byte_array_set_size(spool, off + n + 1);
  guint8 *d = spool->data + off;
  for (size_t i = 0; i < n; i++)
    d[i] = lower ? (guint8)g_ascii_tolower(s[i]) : (guint8)s[i];
  d[n] = 0;
  return off;
}

/* ---- tokens ---- */

static void tok_byte(guint8 b) {
  g_byte_array_append(tpool, &b, 1);
}

static gboolean tok_lit(unsigned char c) {
  if (c < TK_LIT)
    return FALSE;
  tok_byte((guint8)g_ascii_tolower(c));
  return TRUE;
}

/* Compiles a regex fragment in the converter's subset. Sets *end_anch for a trailing "$". */
static gboolean tokenize(const char *s, size_t n, gboolean *end_anch) {
  size_t i = 0;
  *end_anch = FALSE;
  while (i < n) {
    unsigned char c = (unsigned char)s[i];
    if (c == 0)
      return FALSE;
    if (c == '\\') {
      if (i + 1 >= n || !tok_lit((unsigned char)s[i + 1]))
        return FALSE;
      i += 2;
    } else if (c == '[' && n - i >= SEP_LEN && memcmp(s + i, SEP_CLASS, SEP_LEN) == 0) {
      tok_byte(TK_SEP);
      i += SEP_LEN;
    } else if (c == '.' && i + 1 < n && s[i + 1] == '*') {
      tok_byte(TK_STAR);
      i += 2;
    } else if (c == '$' && i + 1 == n) {
      *end_anch = TRUE;
      i++;
    } else if (strchr("+?()[]{}|$^.*", c)) {
      return FALSE;
    } else {
      if (!tok_lit(c))
        return FALSE;
      i++;
    }
  }
  return TRUE;
}

/* Compiles url-filter s into tokens (appended to tpool) and sets the RuleTmp fields. */
static gboolean compile_url(const char *s, size_t n, RuleTmp *t) {
  const size_t plen = sizeof(DOM_PREFIX) - 1;
  t->tok_off = (uint32_t)tpool->len;
  t->domain = FALSE;
  t->start = FALSE;
  if (n >= plen && memcmp(s, DOM_PREFIX, plen) == 0) {
    char host[256];
    size_t hl = 0, i = plen;
    while (i < n) {
      unsigned char c = (unsigned char)s[i];
      if (g_ascii_isalnum(c) || c == '-' || c == '_') {
        if (hl >= sizeof host - 1)
          return FALSE;
        host[hl++] = (char)g_ascii_tolower(c);
        i++;
      } else if (c == '\\' && i + 1 < n && s[i + 1] == '.') {
        if (hl >= sizeof host - 1)
          return FALSE;
        host[hl++] = '.';
        i += 2;
      } else {
        break;
      }
    }
    if (hl == 0)
      return FALSE;
    /* A host followed by more name characters or a wildcard would not be a suffix match: skip such rules. */
    if (i < n) {
      unsigned char c = (unsigned char)s[i];
      if (g_ascii_isalnum(c) || c == '-' || c == '_' || c == '.' || c == '%' || c == '*')
        return FALSE;
    }
    t->host_off = spool_add(host, hl, FALSE);
    if (!tokenize(s + i, n - i, &t->end))
      return FALSE;
    t->domain = TRUE;
    t->start = TRUE;
  } else {
    size_t i = 0;
    if (n >= 1 + SEP_LEN && s[0] == '^' && memcmp(s + 1, SEP_CLASS, SEP_LEN) != 0) {
      t->start = TRUE;
      i = 1;
    } else if (n >= 1 && s[0] == '^' && n < 1 + SEP_LEN) {
      t->start = TRUE;
      i = 1;
    }
    if (!tokenize(s + i, n - i, &t->end))
      return FALSE;
  }
  t->tok_len = (uint32_t)(tpool->len - t->tok_off);
  return TRUE;
}

/* ---- glob matching over tokens ---- */

static gboolean is_word(unsigned char c) {
  return g_ascii_isalnum(c) || c == '_' || c == '.' || c == '%' || c == '-';
}

static gboolean seg_at(const guint8 *seg, uint32_t sl, const char *s, size_t slen, size_t pos) {
  if (pos > slen || slen - pos < sl)
    return FALSE;
  for (uint32_t i = 0; i < sl; i++) {
    unsigned char ch = (unsigned char)s[pos + i];
    if (seg[i] == TK_SEP) {
      if (is_word(ch))
        return FALSE;
    } else if (seg[i] != ch) {
      return FALSE;
    }
  }
  return TRUE;
}

/* Matches tokens against s. Unanchored search unless start_anch; end_anch requires the match to reach the end. */
static gboolean glob_match(const guint8 *tok, uint32_t ntok, const char *s, size_t slen, gboolean start_anch,
                           gboolean end_anch) {
  size_t pos = 0;
  uint32_t a = 0;
  gboolean first = TRUE;
  for (;;) {
    uint32_t b = a;
    while (b < ntok && tok[b] != TK_STAR)
      b++;
    gboolean last = (b == ntok);
    const guint8 *seg = tok + a;
    uint32_t sl = b - a;
    if (first && start_anch) {
      if (!seg_at(seg, sl, s, slen, 0))
        return FALSE;
      pos = sl;
    } else if (last && end_anch) {
      if (slen < pos + sl || !seg_at(seg, sl, s, slen, slen - sl))
        return FALSE;
      pos = slen;
    } else {
      size_t i = pos;
      while (i + sl <= slen && !seg_at(seg, sl, s, slen, i))
        i++;
      if (i + sl > slen)
        return FALSE;
      pos = i + sl;
    }
    if (last)
      break;
    a = b + 1;
    first = FALSE;
  }
  return !end_anch || pos == slen;
}

/* ---- JSON reader (only the shapes in the filter files; strings are decoded on demand) ---- */

static void skip_ws(Cur *c) {
  while (c->s < c->end && (*c->s == ' ' || *c->s == '\t' || *c->s == '\n' || *c->s == '\r'))
    c->s++;
}

static gboolean eat(Cur *c, char ch) {
  skip_ws(c);
  if (c->s < c->end && *c->s == ch) {
    c->s++;
    return TRUE;
  }
  return FALSE;
}

static int peek(Cur *c) {
  skip_ws(c);
  return c->s < c->end ? (unsigned char)*c->s : -1;
}

static gboolean hexval(char ch, unsigned *v) {
  if (ch >= '0' && ch <= '9') *v = (unsigned)(ch - '0');
  else if (ch >= 'a' && ch <= 'f') *v = (unsigned)(ch - 'a' + 10);
  else if (ch >= 'A' && ch <= 'F') *v = (unsigned)(ch - 'A' + 10);
  else return FALSE;
  return TRUE;
}

/* Reads a string. Without escapes, *out points into the file; with escapes, into the scratch buffer (valid until
 * the next call). */
static gboolean parse_str(Cur *c, const char **out, size_t *outn) {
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

static gboolean skip_value(Cur *c, int depth) {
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

#define KEY_IS(k, n, lit) ((n) == sizeof(lit) - 1 && memcmp((k), (lit), (n)) == 0)

static uint32_t kind_bits(const char *s, size_t n) {
  if (KEY_IS(s, n, "script")) return 1u << BLK_SCRIPT;
  if (KEY_IS(s, n, "image")) return 1u << BLK_IMAGE;
  if (KEY_IS(s, n, "style-sheet")) return 1u << BLK_STYLESHEET;
  if (KEY_IS(s, n, "font")) return 1u << BLK_FONT;
  if (KEY_IS(s, n, "media")) return 1u << BLK_MEDIA;
  if (KEY_IS(s, n, "raw")) return (1u << BLK_XHR) | (1u << BLK_OTHER);
  if (KEY_IS(s, n, "document")) return (1u << BLK_DOCUMENT) | (1u << BLK_SUBDOCUMENT);
  return 0; /* svg-document, popup: no request kind here */
}

enum { AR_RT, AR_LT, AR_IF, AR_UNL };

static gboolean parse_str_array(Cur *c, int which, RuleTmp *t) {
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

static gboolean parse_trigger(Cur *c, RuleTmp *t) {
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
static int parse_action(Cur *c) {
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
static int parse_rule(Cur *c) {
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

static int parse_file(const char *data, size_t len) {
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

/* ---- index ---- */

static int cmp_dom(const void *a, const void *b) {
  const Rule *ra = RULE_AT(*(const uint32_t *)a), *rb = RULE_AT(*(const uint32_t *)b);
  return strcmp((const char *)spool->data + ra->host_off, (const char *)spool->data + rb->host_off);
}

/* Key from the longest literal run: its first 8 bytes when the run has 8, else its first 4. Returns the width, 0 if
 * the run is shorter than 4 bytes. */
static uint32_t pattern_key(const Rule *r, uint64_t *key) {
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

static uint32_t pat_hash(uint64_t k) {
  return (uint32_t)((k * 0x9E3779B97F4A7C15ull) >> (64 - KEY_BITS));
}

static void build_index(void) {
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

static void blocker_unload(void) {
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

static gboolean list_has(const char *ph, uint32_t off, uint32_t n) {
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
static const char *reg_domain(const char *h) {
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

static gboolean is_third(Ctx *cx) {
  if (!cx->load) {
    gboolean third = cx->host_len == 0 || cx->ph[0] == 0 ||
                     strcmp(reg_domain(cx->host), reg_domain(cx->ph)) != 0;
    cx->load = third ? 2 : 1;
  }
  return cx->load == 2;
}

static gboolean rule_matches(const Rule *r, Ctx *cx) {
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

static int scheme_ok(const char *s) {
  /* "scheme://" with a scheme made of characters other than :/?# */
  const char *colon = strchr(s, ':');
  if (!colon || colon == s || colon[1] != '/' || colon[2] != '/')
    return 0;
  for (const char *p = s; p < colon; p++)
    if (*p == '/' || *p == '?' || *p == '#')
      return 0;
  return 1;
}

static uint32_t stamp_next(void) {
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
