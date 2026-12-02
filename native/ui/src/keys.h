/* Keyboard shortcuts, VS Code style: rules { key, command, when } from the built-in defaults, then the user's
 * keybindings.json. For a key press the last rule whose key matches and whose `when` holds wins. Chords ("ctrl+k
 * ctrl+t") take two presses. A user rule whose command starts with "-" removes the matching defaults. */
#ifndef VIBE_KEYS_H
#define VIBE_KEYS_H

#include <stddef.h>

/* What `when` clauses can read: names with a bool or a string value. */
typedef struct {
    const char *name;
    int is_bool;
    int boolean;
    const char *text; /* a string value, when !is_bool */
} KeyContextVar;

typedef struct {
    int count;
    const KeyContextVar *vars;
} KeyContext;

/* The result of one press. */
typedef enum { KEY_NONE, KEY_RUN, KEY_PENDING } KeyResult;

/* Replaces the rules with the defaults and the user's file text (JSONC: line and block comments are ignored;
 * trailing commas are not allowed). A bad file keeps the defaults and sets the problem text. Returns 0 on success. */
int keys_load(const char *user_text);
/* The last problem found by keys_load ("" when none). */
const char *keys_problem(void);

/* One key press, as GDK reports it: ctrl/shift/alt flags and the keysym's name (gdk_keyval_name). */
KeyResult keys_press(int ctrl, int shift, int alt, const char *keyname, const KeyContext *ctx, char *command, size_t cap);
/* Drops a half-typed chord (the window lost focus, or a press did not continue it). */
void keys_reset_chord(void);

/* The keys that run `command` (for the shortcuts list), e.g. "ctrl+shift+left"; "" when none. */
const char *keys_for(const char *command, char *out, size_t cap);

/* The keys in force, one per key (noop rules left out): how many, and the command, key and when of entry i. */
int keys_list_count(void);
int keys_list_at(int index, char *command, size_t cc, char *key, size_t ck, char *when, size_t cw);

/* One rule as the file has it: the command ("-name" removes the defaults of that command), its key and its when. */
typedef struct {
    char command[64];
    char key[96];
    char when[192];
} KeyEntry;

/* The rules of a keybindings.json text, in order. Returns their count, or -1 when it is not a JSON array. */
int keys_parse_file(const char *text, KeyEntry *out, int max);
/* The rules as keybindings.json text (free with g_free). */
char *keys_format_file(const KeyEntry *entries, int count);
/* 1 when the key text is a key or chord that can be read; 1 when a `when` clause reads (empty reads). */
int keys_check_key(const char *text);
/* 1 when two key texts name the same key or chord, whatever their spelling. */
int keys_same_key(const char *a, const char *b);
int keys_check_when(const char *text);
/* Every rule in force, defaults and the user's: how many, and rule i (user is 1 when it came from the file). */
int keys_rule_count(void);
int keys_rule_at(int index, char *command, size_t cc, char *key, size_t ck, char *when, size_t cw, int *user);

/* Tests of `when` clauses: 1 when the expression holds in ctx, 0 when not, -1 when it cannot be read. */
int keys_when(const char *expr, const KeyContext *ctx);

#endif
