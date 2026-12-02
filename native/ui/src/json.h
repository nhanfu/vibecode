/* A small JSON reader for the shell: the command layer answers in JSON, and the shell reads the fields it shows.
 * A tree is freed with json_free. Lookups return NULL when a key or an index is missing. */
#ifndef VIBE_JSON_H
#define VIBE_JSON_H

#include <stddef.h>

typedef struct _GString GString;

typedef enum { J_NULL, J_BOOL, J_NUMBER, J_STRING, J_ARRAY, J_OBJECT } JType;

typedef struct JVal {
    JType type;
    int boolean;
    double number;
    char *string;            /* J_STRING */
    size_t count;            /* J_ARRAY items, J_OBJECT members */
    struct JVal **items;     /* J_ARRAY values, J_OBJECT values */
    char **keys;             /* J_OBJECT keys */
} JVal;

JVal *json_parse(const char *text);
void json_free(JVal *v);
const JVal *json_get(const JVal *object, const char *key);
const JVal *json_at(const JVal *array, size_t index);
/* The string of a member, or "" when it is missing or not a string. */
const char *json_str(const JVal *object, const char *key);
int json_bool(const JVal *object, const char *key, int fallback);
double json_num(const JVal *object, const char *key, double fallback);
/* The array of values (count in *n), or NULL. */
const JVal *json_arr(const JVal *object, const char *key, size_t *n);
/* Appends s to out as a JSON string, quotes included: quotes, backslashes and control characters are escaped. */
void json_append_string(GString *out, const char *s);

#endif
