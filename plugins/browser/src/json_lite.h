/* json_lite.c: a small JSON reader for the answers of the app's commands (see the comment there). */
#ifndef VIBE_JSON_LITE_H
#define VIBE_JSON_LITE_H

#include <glib.h>

typedef struct JNode JNode;
typedef enum { JN_NULL, JN_BOOL, JN_NUMBER, JN_STRING, JN_ARRAY, JN_OBJECT } JType;

/* The tree of a JSON text, or NULL when the text is not one. Free it with json_free. */
JNode *json_parse(const char *text);
void json_free(JNode *n);

JType json_type(const JNode *n);
/* The value under key in an object, or NULL. */
const JNode *json_get(const JNode *obj, const char *key);
/* The text of a string node (owned by the tree), or NULL. */
const char *json_str(const JNode *n);
gboolean json_bool(const JNode *n, gboolean fallback);
/* The elements of an array, and the element at i (NULL past the end). */
guint json_len(const JNode *n);
const JNode *json_at(const JNode *arr, guint i);

/* The text as a JSON string, quoted and escaped (free it). */
char *json_quote(const char *s);

#endif
