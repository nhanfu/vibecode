#include "json.h"

#include <glib.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    const char *p;
    int depth;
    int ok;
} Reader;

void json_append_string(GString *out, const char *s) {
    g_string_append_c(out, '"');
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        switch (*p) {
        case '"': g_string_append(out, "\\\""); break;
        case '\\': g_string_append(out, "\\\\"); break;
        case '\n': g_string_append(out, "\\n"); break;
        case '\r': g_string_append(out, "\\r"); break;
        case '\t': g_string_append(out, "\\t"); break;
        case '\b': g_string_append(out, "\\b"); break;
        case '\f': g_string_append(out, "\\f"); break;
        default:
            if (*p < 0x20) g_string_append_printf(out, "\\u%04x", *p);
            else g_string_append_c(out, (char)*p);
        }
    }
    g_string_append_c(out, '"');
}

static JVal *node_new(JType type) {
    JVal *v = g_new0(JVal, 1);
    v->type = type;
    return v;
}

static void skip_ws(Reader *r) {
    while (*r->p == ' ' || *r->p == '\t' || *r->p == '\n' || *r->p == '\r') r->p++;
}

static void put_utf8(GString *out, unsigned cp) {
    char buf[8];
    int n = g_unichar_to_utf8(cp, buf);
    g_string_append_len(out, buf, n);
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

static char *read_string(Reader *r) {
    GString *out = g_string_new(NULL);
    r->p++; /* opening quote */
    while (*r->p && *r->p != '"') {
        if (*r->p != '\\') {
            g_string_append_c(out, *r->p++);
            continue;
        }
        r->p++;
        switch (*r->p) {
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
            if (!hex4(r->p + 1, &cp)) goto fail;
            r->p += 4;
            /* a surrogate pair: the second half follows as \uXXXX */
            if (cp >= 0xD800 && cp <= 0xDBFF && r->p[1] == '\\' && r->p[2] == 'u') {
                unsigned lo;
                if (hex4(r->p + 3, &lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                    r->p += 6;
                }
            }
            put_utf8(out, cp);
            break;
        }
        default: goto fail;
        }
        r->p++;
    }
    if (*r->p != '"') goto fail;
    r->p++;
    return g_string_free(out, FALSE);
fail:
    g_string_free(out, TRUE);
    r->ok = 0;
    return NULL;
}

static JVal *read_value(Reader *r);

static JVal *read_array(Reader *r) {
    JVal *v = node_new(J_ARRAY);
    r->p++;
    skip_ws(r);
    if (*r->p == ']') { r->p++; return v; }
    for (;;) {
        skip_ws(r);
        JVal *item = read_value(r);
        if (!item) goto fail;
        v->items = g_renew(JVal *, v->items, v->count + 1);
        v->items[v->count++] = item;
        skip_ws(r);
        if (*r->p == ',') { r->p++; continue; }
        if (*r->p == ']') { r->p++; return v; }
        goto fail;
    }
fail:
    json_free(v);
    r->ok = 0;
    return NULL;
}

static JVal *read_object(Reader *r) {
    JVal *v = node_new(J_OBJECT);
    r->p++;
    skip_ws(r);
    if (*r->p == '}') { r->p++; return v; }
    for (;;) {
        skip_ws(r);
        if (*r->p != '"') goto fail;
        char *key = read_string(r);
        if (!key) goto fail;
        skip_ws(r);
        if (*r->p != ':') { g_free(key); goto fail; }
        r->p++;
        skip_ws(r);
        JVal *value = read_value(r);
        if (!value) { g_free(key); goto fail; }
        v->keys = g_renew(char *, v->keys, v->count + 1);
        v->items = g_renew(JVal *, v->items, v->count + 1);
        v->keys[v->count] = key;
        v->items[v->count] = value;
        v->count++;
        skip_ws(r);
        if (*r->p == ',') { r->p++; continue; }
        if (*r->p == '}') { r->p++; return v; }
        goto fail;
    }
fail:
    json_free(v);
    r->ok = 0;
    return NULL;
}

static JVal *read_value(Reader *r) {
    if (++r->depth > 200) { r->ok = 0; return NULL; }
    JVal *v = NULL;
    skip_ws(r);
    char c = *r->p;
    if (c == '{') v = read_object(r);
    else if (c == '[') v = read_array(r);
    else if (c == '"') {
        char *s = read_string(r);
        if (s) { v = node_new(J_STRING); v->string = s; }
    } else if (!strncmp(r->p, "true", 4)) { r->p += 4; v = node_new(J_BOOL); v->boolean = 1; }
    else if (!strncmp(r->p, "false", 5)) { r->p += 5; v = node_new(J_BOOL); }
    else if (!strncmp(r->p, "null", 4)) { r->p += 4; v = node_new(J_NULL); }
    else if (c == '-' || (c >= '0' && c <= '9')) {
        char *end = NULL;
        double d = strtod(r->p, &end);
        if (end == r->p) { r->ok = 0; }
        else { v = node_new(J_NUMBER); v->number = d; r->p = end; }
    } else {
        r->ok = 0;
    }
    if (!r->ok) { json_free(v); v = NULL; }
    r->depth--;
    return v;
}

JVal *json_parse(const char *text) {
    if (!text) return NULL;
    Reader r = {text, 0, 1};
    JVal *v = read_value(&r);
    skip_ws(&r);
    if (!r.ok || !v || *r.p != '\0') { json_free(v); return NULL; }
    return v;
}

void json_free(JVal *v) {
    if (!v) return;
    if (v->type == J_STRING) g_free(v->string);
    for (size_t i = 0; i < v->count; i++) {
        if (v->keys) g_free(v->keys[i]);
        json_free(v->items[i]);
    }
    g_free(v->keys);
    g_free(v->items);
    g_free(v);
}

const JVal *json_get(const JVal *object, const char *key) {
    if (!object || object->type != J_OBJECT) return NULL;
    for (size_t i = 0; i < object->count; i++) {
        if (!strcmp(object->keys[i], key)) return object->items[i];
    }
    return NULL;
}

const JVal *json_at(const JVal *array, size_t index) {
    if (!array || array->type != J_ARRAY || index >= array->count) return NULL;
    return array->items[index];
}

const char *json_str(const JVal *object, const char *key) {
    const JVal *v = json_get(object, key);
    return (v && v->type == J_STRING) ? v->string : "";
}

int json_bool(const JVal *object, const char *key, int fallback) {
    const JVal *v = json_get(object, key);
    return (v && v->type == J_BOOL) ? v->boolean : fallback;
}

double json_num(const JVal *object, const char *key, double fallback) {
    const JVal *v = json_get(object, key);
    return (v && v->type == J_NUMBER) ? v->number : fallback;
}

const JVal *json_arr(const JVal *object, const char *key, size_t *n) {
    const JVal *v = json_get(object, key);
    if (!v || v->type != J_ARRAY) { if (n) *n = 0; return NULL; }
    if (n) *n = v->count;
    return v;
}
