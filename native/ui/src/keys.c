#define _POSIX_C_SOURCE 200809L
#include "keys.h"

#include <glib.h>

#include "json.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_RULES 256

typedef struct {
    char key[64];     /* canonical: "ctrl+shift+left", or a chord "ctrl+k ctrl+t" */
    char command[48]; /* "-name" removes the rules of that command */
    char when[192];
    int user;
} Rule;

static Rule g_rules[MAX_RULES];
static int g_rule_count;
static char g_problem[256];
static char g_pending[96]; /* the first press of a chord, canonical, or "" */

/* The built-in rules. Later rules win over earlier ones, and the user's file comes after all of these. */
static const struct { const char *key, *command, *when; } DEFAULTS[] = {
    {"ctrl+shift+p", "commandPalette", ""},
    {"ctrl+shift+r", "noop", ""}, /* the focused panel takes it (the browser: reload without cache); reloadApp is in the palette */
    {"ctrl+shift+escape", "processTree", ""},
    {"f5", "noop", ""},
    {"ctrl+r", "noop", "!terminalFocus"},
    {"ctrl+k ctrl+t", "theme", ""},
    {"ctrl+k ctrl+p", "toggleMenu", ""},
    {"ctrl+k ctrl+s", "keyboardShortcuts", ""},
    {"ctrl+shift+x", "viewPlugins", ""},
    {"f11", "fullscreen", ""},
    {"alt+shift+left", "miniAppPrev", ""},
    {"alt+shift+right", "miniAppNext", ""},
    {"ctrl+k ctrl+d", "agentPane:claude", ""},
    {"ctrl+k ctrl+v", "agentPaneDown:claude", ""},
    {"ctrl+k ctrl+l", "movePanelLeft", ""},
    {"ctrl+k ctrl+r", "movePanelRight", ""},
};

/* ---- keys ---- */

/* The modifier-and-key text, lowercase, with the aliases the rules may use. */
static const char *alias(const char *k) {
    static const struct { const char *from, *to; } A[] = {
        {"esc", "escape"}, {"return", "enter"}, {"del", "delete"}, {"ins", "insert"},
        {"arrowleft", "left"}, {"arrowright", "right"}, {"arrowup", "up"}, {"arrowdown", "down"},
        {"backtick", "`"}, {"plus", "="}, {"control", "ctrl"}, {"option", "alt"},
    };
    for (size_t i = 0; i < sizeof A / sizeof A[0]; i++) {
        if (!strcmp(k, A[i].from)) return A[i].to;
    }
    return k;
}

/* "Ctrl+Shift+P" or "ctrl+shift+p" -> "ctrl+shift+p", or NULL when the text is not a key press. */
static int canon_press(const char *text, char *out, size_t cap) {
    char buf[96];
    size_t n = strlen(text);
    if (n == 0 || n >= sizeof buf) return 0;
    for (size_t i = 0; i < n; i++) buf[i] = (char)tolower((unsigned char)text[i]);
    buf[n] = 0;
    int ctrl = 0, shift = 0, alt = 0;
    char *save = NULL;
    char *last = NULL;
    char *tok = strtok_r(buf, "+", &save);
    while (tok) {
        const char *t = alias(tok);
        char *next = strtok_r(NULL, "+", &save);
        if (!next) {
            last = (char *)t;
            break;
        }
        if (!strcmp(t, "ctrl")) ctrl = 1;
        else if (!strcmp(t, "shift")) shift = 1;
        else if (!strcmp(t, "alt")) alt = 1;
        else return 0;
        tok = next;
    }
    if (!last || !*last) return 0;
    snprintf(out, cap, "%s%s%s%s", ctrl ? "ctrl+" : "", shift ? "shift+" : "", alt ? "alt+" : "", last);
    return 1;
}

/* "ctrl+k ctrl+t": two presses at most, each canonical. */
static int canon_key(const char *text, char *out, size_t cap) {
    char copy[128];
    if (strlen(text) >= sizeof copy) return 0;
    strcpy(copy, text);
    char *save = NULL;
    int count = 0;
    out[0] = 0;
    for (char *p = strtok_r(copy, " \t", &save); p; p = strtok_r(NULL, " \t", &save)) {
        char one[64];
        if (!canon_press(p, one, sizeof one)) return 0;
        if (count++) strncat(out, " ", cap - strlen(out) - 1);
        strncat(out, one, cap - strlen(out) - 1);
    }
    return count >= 1 && count <= 2;
}

/* ---- when ---- */

/* A recursive reader over `when` text: || and && (no precedence beyond that: && binds tighter), ! and ==/!=. */
typedef struct {
    const char *p;
    const KeyContext *ctx;
    int ok;
} Expr;

static void skip(Expr *e) {
    while (*e->p == ' ' || *e->p == '\t') e->p++;
}

static const KeyContextVar *lookup(const KeyContext *ctx, const char *name, size_t len) {
    for (int i = 0; i < ctx->count; i++) {
        if (!strncmp(ctx->vars[i].name, name, len) && ctx->vars[i].name[len] == 0) return &ctx->vars[i];
    }
    return NULL;
}

static int term(Expr *e);

static int primary(Expr *e) {
    skip(e);
    if (*e->p == '!') {
        e->p++;
        return !primary(e);
    }
    if (*e->p == '(') {
        e->p++;
        int v = term(e);
        skip(e);
        if (*e->p != ')') e->ok = 0;
        else e->p++;
        return v;
    }
    if (!isalpha((unsigned char)*e->p) && *e->p != '_') {
        e->ok = 0;
        return 0;
    }
    const char *start = e->p;
    while (isalnum((unsigned char)*e->p) || *e->p == '_') e->p++;
    size_t len = (size_t)(e->p - start);
    char name[64];
    if (len >= sizeof name) { e->ok = 0; return 0; }
    memcpy(name, start, len);
    name[len] = 0;
    skip(e);
    const KeyContextVar *var = lookup(e->ctx, name, len);
    int is_eq = !strncmp(e->p, "==", 2), is_ne = !strncmp(e->p, "!=", 2);
    if (is_eq || is_ne) {
        e->p += 2;
        skip(e);
        char want[128];
        size_t w = 0;
        if (*e->p == '\'' || *e->p == '"') {
            char quote = *e->p++;
            while (*e->p && *e->p != quote && w < sizeof want - 1) want[w++] = *e->p++;
            if (*e->p != quote) { e->ok = 0; return 0; }
            e->p++;
        } else {
            while (*e->p && *e->p != ' ' && *e->p != ')' && *e->p != '&' && *e->p != '|' && w < sizeof want - 1) want[w++] = *e->p++;
        }
        want[w] = 0;
        if (w == 0) { e->ok = 0; return 0; }
        const char *have = (var && !var->is_bool && var->text) ? var->text : "";
        int same = !strcmp(have, want);
        return is_eq ? same : !same;
    }
    if (!var) return 0; /* an unknown name is false, as in VS Code */
    return var->is_bool ? var->boolean : (var->text && *var->text);
}

static int conjunction(Expr *e) {
    int v = primary(e);
    for (;;) {
        skip(e);
        if (strncmp(e->p, "&&", 2)) return v;
        e->p += 2;
        int rhs = primary(e);
        v = v && rhs;
    }
}

static int term(Expr *e) {
    int v = conjunction(e);
    for (;;) {
        skip(e);
        if (strncmp(e->p, "||", 2)) return v;
        e->p += 2;
        int rhs = conjunction(e);
        v = v || rhs;
    }
}

int keys_when(const char *expr, const KeyContext *ctx) {
    if (!expr || !*expr) return 1;
    Expr e = {expr, ctx, 1};
    int v = term(&e);
    skip(&e);
    if (!e.ok || *e.p) return -1;
    return v;
}

/* ---- rules ---- */

static void add_rule(const char *key, const char *command, const char *when, int user) {
    if (g_rule_count >= MAX_RULES) return;
    Rule *r = &g_rules[g_rule_count++];
    snprintf(r->key, sizeof r->key, "%s", key);
    snprintf(r->command, sizeof r->command, "%s", command);
    snprintf(r->when, sizeof r->when, "%s", when ? when : "");
    r->user = user;
}

/* Removes the comments of JSONC text (line comments and block comments), outside strings. */
static char *strip_comments(const char *text) {
    size_t n = strlen(text);
    char *out = malloc(n + 1);
    size_t o = 0;
    int in_str = 0;
    for (size_t i = 0; i < n; i++) {
        char c = text[i];
        if (in_str) {
            out[o++] = c;
            if (c == '\\' && i + 1 < n) out[o++] = text[++i];
            else if (c == '"') in_str = 0;
            continue;
        }
        if (c == '"') { in_str = 1; out[o++] = c; continue; }
        if (c == '/' && i + 1 < n && text[i + 1] == '/') {
            while (i < n && text[i] != '\n') i++;
            if (i < n) out[o++] = '\n';
            continue;
        }
        if (c == '/' && i + 1 < n && text[i + 1] == '*') {
            i += 2;
            while (i + 1 < n && !(text[i] == '*' && text[i + 1] == '/')) i++;
            i++;
            out[o++] = ' ';
            continue;
        }
        out[o++] = c;
    }
    out[o] = 0;
    return out;
}

/* Removes the rules a "-command" user rule names: the same command, and the same key and when if the rule gives them. */
static void remove_rules(const char *command, const char *key, const char *when) {
    int w = 0;
    for (int r = 0; r < g_rule_count; r++) {
        int match = !strcmp(g_rules[r].command, command) && (!key || !*key || !strcmp(g_rules[r].key, key)) &&
                    (!when || !*when || !strcmp(g_rules[r].when, when));
        if (!match) g_rules[w++] = g_rules[r];
    }
    g_rule_count = w;
}

/* Adds the user's rules from the file text (a JSON array of { key, command, when }). Returns 0 when the text is read. */
static int read_user_rules(const char *text) {
    char *clean = strip_comments(text);
    JVal *root = json_parse(clean);
    free(clean);
    if (!root || root->type != J_ARRAY) {
        snprintf(g_problem, sizeof g_problem, "keybindings.json is not a JSON array (no trailing commas, one array of rules)");
        json_free(root);
        return -1;
    }
    for (size_t i = 0; i < root->count; i++) {
        const JVal *rule = json_at(root, i);
        const char *command = json_str(rule, "command");
        const char *key_text = json_str(rule, "key");
        const char *when = json_str(rule, "when");
        if (!*command) continue;
        if (command[0] == '-') {
            char key[64] = "";
            if (*key_text && !canon_key(key_text, key, sizeof key)) continue;
            remove_rules(command + 1, key, when);
            continue;
        }
        char key[64];
        if (!canon_key(key_text, key, sizeof key)) {
            snprintf(g_problem, sizeof g_problem, "a rule has a key that cannot be read: %s", key_text);
            continue;
        }
        add_rule(key, command, when, 1);
    }
    json_free(root);
    return 0;
}

int keys_load(const char *user_text) {
    g_problem[0] = 0;
    g_pending[0] = 0;
    g_rule_count = 0;
    for (size_t i = 0; i < sizeof DEFAULTS / sizeof DEFAULTS[0]; i++) {
        char key[64];
        if (!canon_key(DEFAULTS[i].key, key, sizeof key)) continue;
        add_rule(key, DEFAULTS[i].command, DEFAULTS[i].when, 0);
    }
    if (user_text && *user_text) return read_user_rules(user_text);
    return 0;
}

const char *keys_problem(void) { return g_problem; }

void keys_reset_chord(void) { g_pending[0] = 0; }

/* The last rule for `press` whose when holds, or -1. */
static int find_rule(const char *press, const KeyContext *ctx) {
    for (int r = g_rule_count - 1; r >= 0; r--) {
        if (strcmp(g_rules[r].key, press)) continue;
        if (keys_when(g_rules[r].when, ctx) == 1) return r;
    }
    return -1;
}

/* Whether some rule starts a chord with `press`. */
static int starts_chord(const char *press) {
    size_t n = strlen(press);
    for (int r = 0; r < g_rule_count; r++) {
        if (!strncmp(g_rules[r].key, press, n) && g_rules[r].key[n] == ' ') return 1;
    }
    return 0;
}

KeyResult keys_press(int ctrl, int shift, int alt, const char *keyname, const KeyContext *ctx, char *command, size_t cap) {
    char name[64];
    snprintf(name, sizeof name, "%s", keyname ? keyname : "");
    for (char *c = name; *c; c++) *c = (char)tolower((unsigned char)*c);
    if (!*name) return KEY_NONE;
    /* a modifier on its own is not a key press: it must not end a chord that waits for its second key */
    static const char *const MODIFIERS[] = {"control_l", "control_r", "shift_l", "shift_r", "alt_l", "alt_r",
                                            "super_l", "super_r", "meta_l", "meta_r", "iso_level3_shift"};
    for (size_t i = 0; i < sizeof MODIFIERS / sizeof MODIFIERS[0]; i++) {
        if (!strcmp(name, MODIFIERS[i])) return KEY_NONE;
    }
    char press[80];
    snprintf(press, sizeof press, "%s%s%s%s", ctrl ? "ctrl+" : "", shift ? "shift+" : "", alt ? "alt+" : "", alias(name));

    if (g_pending[0]) {
        char seq[256];
        snprintf(seq, sizeof seq, "%s %s", g_pending, press);
        g_pending[0] = 0;
        int r = find_rule(seq, ctx);
        if (r < 0) return KEY_NONE;
        snprintf(command, cap, "%s", g_rules[r].command);
        return KEY_RUN;
    }
    int r = find_rule(press, ctx);
    if (r >= 0) {
        snprintf(command, cap, "%s", g_rules[r].command);
        return KEY_RUN;
    }
    if (starts_chord(press)) {
        snprintf(g_pending, sizeof g_pending, "%s", press);
        return KEY_PENDING;
    }
    return KEY_NONE;
}

const char *keys_for(const char *command, char *out, size_t cap) {
    if (cap) out[0] = 0;
    for (int r = g_rule_count - 1; r >= 0; r--) {
        if (!strcmp(g_rules[r].command, command)) {
            snprintf(out, cap, "%s", g_rules[r].key);
            break;
        }
    }
    return out;
}

/* The keys in force, one entry per key: the rule that wins for it (the last one with that key). "noop" rules are
 * left out: they only swallow a press. Returns the number of entries. */
int keys_list_count(void) {
    int n = 0;
    for (int r = 0; r < g_rule_count; r++) {
        if (!strcmp(g_rules[r].command, "noop")) continue;
        int last = 1;
        for (int q = r + 1; q < g_rule_count; q++) {
            if (!strcmp(g_rules[q].key, g_rules[r].key)) { last = 0; break; }
        }
        if (last) n++;
    }
    return n;
}

int keys_list_at(int index, char *command, size_t cc, char *key, size_t ck, char *when, size_t cw) {
    int n = 0;
    for (int r = 0; r < g_rule_count; r++) {
        if (!strcmp(g_rules[r].command, "noop")) continue;
        int last = 1;
        for (int q = r + 1; q < g_rule_count; q++) {
            if (!strcmp(g_rules[q].key, g_rules[r].key)) { last = 0; break; }
        }
        if (!last) continue;
        if (n++ == index) {
            snprintf(command, cc, "%s", g_rules[r].command);
            snprintf(key, ck, "%s", g_rules[r].key);
            snprintf(when, cw, "%s", g_rules[r].when);
            return 0;
        }
    }
    return -1;
}

/* ---- the file, as rules (for the shortcuts editor) ---- */

/* The rules of a keybindings.json text, in order (comments allowed; a "-command" rule is kept as it is). Returns
 * their count, or -1 when the text is not a JSON array. */
int keys_parse_file(const char *text, KeyEntry *out, int max) {
    if (!text || !*text) return 0;
    char *clean = strip_comments(text);
    JVal *root = json_parse(clean);
    free(clean);
    if (!root || root->type != J_ARRAY) {
        json_free(root);
        return -1;
    }
    int n = 0;
    for (size_t i = 0; i < root->count && n < max; i++) {
        const JVal *rule = json_at(root, i);
        snprintf(out[n].command, sizeof out[n].command, "%s", json_str(rule, "command"));
        snprintf(out[n].key, sizeof out[n].key, "%s", json_str(rule, "key"));
        snprintf(out[n].when, sizeof out[n].when, "%s", json_str(rule, "when"));
        n++;
    }
    json_free(root);
    return n;
}

/* The rules as keybindings.json text (plain JSON, one rule per line). Free with g_free. */
char *keys_format_file(const KeyEntry *entries, int count) {
    GString *out = g_string_new("[\n");
    for (int i = 0; i < count; i++) {
        g_string_append(out, "  { \"key\": ");
        json_append_string(out, entries[i].key);
        g_string_append(out, ", \"command\": ");
        json_append_string(out, entries[i].command);
        if (entries[i].when[0]) {
            g_string_append(out, ", \"when\": ");
            json_append_string(out, entries[i].when);
        }
        g_string_append(out, i + 1 < count ? " },\n" : " }\n");
    }
    g_string_append(out, "]\n");
    return g_string_free(out, FALSE);
}

/* 1 when the key text is a key or chord that can be read, else 0. */
int keys_check_key(const char *text) {
    char key[96];
    return canon_key(text, key, sizeof key);
}

/* 1 when two key texts name the same key or chord ("Ctrl+Shift+P" and "ctrl+shift+p"), else 0. */
int keys_same_key(const char *a, const char *b) {
    char ca[96], cb[96];
    if (!canon_key(a, ca, sizeof ca) || !canon_key(b, cb, sizeof cb)) return 0;
    return !strcmp(ca, cb);
}

/* 1 when a `when` clause reads (an empty one always does), else 0. */
int keys_check_when(const char *text) {
    KeyContext ctx = {0, NULL};
    return keys_when(text, &ctx) != -1;
}

/* Every rule in force, defaults and the user's, in order: how many, and entry i (user set when it came from the file). */
int keys_rule_count(void) { return g_rule_count; }

int keys_rule_at(int index, char *command, size_t cc, char *key, size_t ck, char *when, size_t cw, int *user) {
    if (index < 0 || index >= g_rule_count) return -1;
    snprintf(command, cc, "%s", g_rules[index].command);
    snprintf(key, ck, "%s", g_rules[index].key);
    snprintf(when, cw, "%s", g_rules[index].when);
    if (user) *user = g_rules[index].user;
    return 0;
}
