/* The pattern tokens and the glob matcher of the url-filter rules. */
#include "blocker_internal.h"


/* ---- buffers ---- */

void ensure_buf(char **buf, size_t *cap, size_t need) {
  if (need > *cap) {
    size_t n = need * 2 > 1024 ? need * 2 : 1024;
    *buf = g_realloc(*buf, n);
    *cap = n;
  }
}

uint32_t spool_add(const char *s, size_t n, gboolean lower) {
  uint32_t off = (uint32_t)spool->len;
  g_byte_array_set_size(spool, off + n + 1);
  guint8 *d = spool->data + off;
  for (size_t i = 0; i < n; i++)
    d[i] = lower ? (guint8)g_ascii_tolower(s[i]) : (guint8)s[i];
  d[n] = 0;
  return off;
}

/* ---- tokens ---- */

void tok_byte(guint8 b) {
  g_byte_array_append(tpool, &b, 1);
}

gboolean tok_lit(unsigned char c) {
  if (c < TK_LIT)
    return FALSE;
  tok_byte((guint8)g_ascii_tolower(c));
  return TRUE;
}

/* Compiles a regex fragment in the converter's subset. Sets *end_anch for a trailing "$". */
gboolean tokenize(const char *s, size_t n, gboolean *end_anch) {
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
gboolean compile_url(const char *s, size_t n, RuleTmp *t) {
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

gboolean is_word(unsigned char c) {
  return g_ascii_isalnum(c) || c == '_' || c == '.' || c == '%' || c == '-';
}

gboolean seg_at(const guint8 *seg, uint32_t sl, const char *s, size_t slen, size_t pos) {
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
gboolean glob_match(const guint8 *tok, uint32_t ntok, const char *s, size_t slen, gboolean start_anch,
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
