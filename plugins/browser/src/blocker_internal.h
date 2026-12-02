#ifndef VB_BLOCKER_INTERNAL_H
#define VB_BLOCKER_INTERNAL_H

/* Shared by the blocker's sources (the rule parser, the glob matcher and the index). Its functions and variables
 * have hidden visibility; blocker_* functions in blocker.h stay exported. */
#define VB_HIDDEN __attribute__((visibility("hidden")))
#define VB_UNUSED __attribute__((unused))

#include "blocker.h"
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#define KEY_BITS 14
#define KEY_BUCKETS (1u << KEY_BITS)
#define SEP_CLASS "[^a-zA-Z0-9_.%-]"
#define SEP_LEN (sizeof(SEP_CLASS) - 1)
#define DOM_PREFIX "^[^:/?#]+://([^/?#]*\\.)?"
#define ALL_KINDS 0x1FFu
#define RULE_AT(i) (&((Rule *)rules->data)[i])
#define KEY_IS(k, n, lit) ((n) == sizeof(lit) - 1 && memcmp((k), (lit), (n)) == 0)

enum { TK_STAR = 0, TK_SEP = 1, TK_LIT = 3 };
enum { RF_EXC = 1, RF_DOMAIN = 2, RF_START = 4, RF_END = 8 };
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
VB_HIDDEN extern gboolean loaded;
VB_HIDDEN extern GArray *rules;       /* Rule */
VB_HIDDEN extern GByteArray *tpool;   /* token bytes */
VB_HIDDEN extern GByteArray *spool;   /* NUL-terminated strings: hosts and if/unless entries */
VB_HIDDEN extern GArray *dlist;       /* uint32 offsets into spool: if/unless entries */
VB_HIDDEN extern GArray *dom_idx;     /* uint32 rule indexes of domain rules, sorted by host */
VB_HIDDEN extern GHashTable *dom_ht;  /* host -> (start << 32 | count) into dom_idx */
typedef struct {
  uint32_t width;     /* 4 or 8 */
  uint32_t *off;      /* KEY_BUCKETS + 1: entries of bucket b are off[b]..off[b+1] */
  uint64_t *val;      /* key per entry */
  uint32_t *rule;     /* rule index per entry */
} PatIndex;
VB_HIDDEN extern PatIndex pidx[2];   /* [0]: width 4, [1]: width 8 */
VB_HIDDEN extern GArray *always;      /* uint32 rule indexes without a usable literal */
VB_HIDDEN extern uint32_t stamp_now;
VB_HIDDEN extern uint32_t n_skipped;
VB_HIDDEN extern GString *scratch;    /* decoded JSON strings with escapes */
VB_HIDDEN extern char *lbuf;
VB_HIDDEN extern size_t lcap;   /* lowercased URL */
VB_HIDDEN extern char *hbuf;
VB_HIDDEN extern size_t hcap;   /* lowercased request host */
VB_HIDDEN extern char *pbuf;
VB_HIDDEN extern size_t pcap;   /* lowercased page host */
VB_HIDDEN void ensure_buf(char **buf, size_t *cap, size_t need);
VB_HIDDEN uint32_t spool_add(const char *s, size_t n, gboolean lower);
VB_HIDDEN void tok_byte(guint8 b);
VB_HIDDEN gboolean tok_lit(unsigned char c);
VB_HIDDEN gboolean tokenize(const char *s, size_t n, gboolean *end_anch);
VB_HIDDEN gboolean compile_url(const char *s, size_t n, RuleTmp *t);
VB_HIDDEN gboolean is_word(unsigned char c);
VB_HIDDEN gboolean seg_at(const guint8 *seg, uint32_t sl, const char *s, size_t slen, size_t pos);
VB_HIDDEN gboolean glob_match(const guint8 *tok, uint32_t ntok, const char *s, size_t slen, gboolean start_anch,
                           gboolean end_anch);
VB_HIDDEN void skip_ws(Cur *c);
VB_HIDDEN gboolean eat(Cur *c, char ch);
VB_HIDDEN int peek(Cur *c);
VB_HIDDEN gboolean hexval(char ch, unsigned *v);
VB_HIDDEN gboolean parse_str(Cur *c, const char **out, size_t *outn);
VB_HIDDEN gboolean skip_value(Cur *c, int depth);
VB_HIDDEN uint32_t kind_bits(const char *s, size_t n);
enum { AR_RT, AR_LT, AR_IF, AR_UNL };
VB_HIDDEN gboolean parse_str_array(Cur *c, int which, RuleTmp *t);
VB_HIDDEN gboolean parse_trigger(Cur *c, RuleTmp *t);
VB_HIDDEN int parse_action(Cur *c);
VB_HIDDEN int parse_rule(Cur *c);
VB_HIDDEN int parse_file(const char *data, size_t len);
VB_HIDDEN int cmp_dom(const void *a, const void *b);
VB_HIDDEN uint32_t pattern_key(const Rule *r, uint64_t *key);
VB_HIDDEN uint32_t pat_hash(uint64_t k);
VB_HIDDEN void build_index(void);
VB_HIDDEN void blocker_unload(void);
int blocker_load(const char *dir);
VB_HIDDEN gboolean list_has(const char *ph, uint32_t off, uint32_t n);
VB_HIDDEN const char *reg_domain(const char *h);
VB_HIDDEN gboolean is_third(Ctx *cx);
VB_HIDDEN gboolean rule_matches(const Rule *r, Ctx *cx);
VB_HIDDEN int scheme_ok(const char *s);
VB_HIDDEN uint32_t stamp_next(void);
gboolean blocker_match(const char *url, const char *page_host, BlockerKind kind);

#endif
