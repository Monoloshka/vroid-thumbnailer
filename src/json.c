/* json.c - small JSON parser that builds a read-only tree.
   SPDX-License-Identifier: CC0-1.0 */
#include "json.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define MAX_DEPTH 64
/* Every value costs a ~48-byte node, so "[0,0,0,...]" would turn 64 MB of
   text into 1.5 GB of tree. Real VRM files stay under 100 000 values. */
#define MAX_VALUES (4L * 1024L * 1024L)

typedef struct {
    const char *s;
    size_t n, i;
    long values;
} parser;

static void skip_ws(parser *p) {
    while (p->i < p->n) {
        char c = p->s[p->i];
        if (c != ' ' && c != '\t' && c != '\n' && c != '\r') break;
        p->i++;
    }
}

static int hex4(parser *p, unsigned *out) {
    unsigned v = 0;
    int k;
    if (p->i + 4 > p->n) return 0;
    for (k = 0; k < 4; k++) {
        char c = p->s[p->i++];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') v |= (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= (unsigned)(c - 'A' + 10);
        else return 0;
    }
    *out = v;
    return 1;
}

static size_t put_utf8(char *o, unsigned cp) {
    if (cp < 0x80) { o[0] = (char)cp; return 1; }
    if (cp < 0x800) {
        o[0] = (char)(0xC0 | (cp >> 6));
        o[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        o[0] = (char)(0xE0 | (cp >> 12));
        o[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        o[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    o[0] = (char)(0xF0 | (cp >> 18));
    o[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    o[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    o[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* p->s[p->i] is the opening quote. Decoded text never grows past the raw
   text, so the raw length is a safe allocation size. */
static char *parse_string(parser *p) {
    size_t start = ++p->i, end = start, o = 0;
    char *out;
    while (end < p->n && p->s[end] != '"') {
        if (p->s[end] == '\\') end++;
        end++;
    }
    if (end >= p->n) return NULL;
    out = (char *)malloc(end - start + 1);
    if (!out) return NULL;
    while (p->i < end) {
        char c = p->s[p->i++];
        if (c != '\\') { out[o++] = c; continue; }
        c = p->s[p->i++];
        switch (c) {
        case '"': case '\\': case '/': out[o++] = c; break;
        case 'b': out[o++] = '\b'; break;
        case 'f': out[o++] = '\f'; break;
        case 'n': out[o++] = '\n'; break;
        case 'r': out[o++] = '\r'; break;
        case 't': out[o++] = '\t'; break;
        case 'u': {
            unsigned cp, lo;
            if (!hex4(p, &cp)) goto bad;
            if (cp >= 0xD800 && cp < 0xDC00 && p->i + 6 <= end &&
                p->s[p->i] == '\\' && p->s[p->i + 1] == 'u') {
                size_t save = p->i;
                p->i += 2;
                if (hex4(p, &lo) && lo >= 0xDC00 && lo < 0xE000)
                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                else
                    p->i = save;
            }
            if (cp >= 0xD800 && cp < 0xE000) cp = 0xFFFD;
            o += put_utf8(out + o, cp);
            break;
        }
        default: goto bad;
        }
    }
    out[o] = 0;
    p->i = end + 1;
    return out;
bad:
    free(out);
    return NULL;
}

static int parse_value(parser *p, json *v, int depth);

static int grow(json **items, char ***keys, int count, int *cap) {
    int ncap;
    json *ni;
    if (count < *cap) return 1;
    ncap = *cap ? *cap * 2 : 4;
    ni = (json *)realloc(*items, (size_t)ncap * sizeof(json));
    if (!ni) return 0;
    *items = ni;
    if (keys) {
        char **nk = (char **)realloc(*keys, (size_t)ncap * sizeof(char *));
        if (!nk) return 0;
        *keys = nk;
    }
    *cap = ncap;
    return 1;
}

static int parse_container(parser *p, json *v, int depth, int is_obj) {
    int cap = 0;
    char close = is_obj ? '}' : ']';
    v->type = is_obj ? JSON_OBJECT : JSON_ARRAY;
    p->i++;
    skip_ws(p);
    if (p->i < p->n && p->s[p->i] == close) { p->i++; return 1; }
    for (;;) {
        char *key = NULL;
        skip_ws(p);
        if (is_obj) {
            if (p->i >= p->n || p->s[p->i] != '"') return 0;
            key = parse_string(p);
            if (!key) return 0;
            skip_ws(p);
            if (p->i >= p->n || p->s[p->i] != ':') { free(key); return 0; }
            p->i++;
        }
        if (!grow(&v->items, is_obj ? &v->keys : NULL, v->count, &cap)) { free(key); return 0; }
        memset(&v->items[v->count], 0, sizeof(json));
        if (is_obj) v->keys[v->count] = key;
        v->count++;
        if (!parse_value(p, &v->items[v->count - 1], depth + 1)) return 0;
        skip_ws(p);
        if (p->i >= p->n) return 0;
        if (p->s[p->i] == ',') { p->i++; continue; }
        if (p->s[p->i] == close) { p->i++; return 1; }
        return 0;
    }
}

static int match_word(parser *p, const char *w) {
    size_t l = strlen(w);
    if (p->i + l > p->n || memcmp(p->s + p->i, w, l) != 0) return 0;
    p->i += l;
    return 1;
}

static int parse_number(parser *p, json *v) {
    char buf[64], *end;
    size_t k = 0;
    while (p->i < p->n && k < sizeof(buf) - 1) {
        char c = p->s[p->i];
        if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' || c == 'E')
            buf[k++] = c, p->i++;
        else
            break;
    }
    buf[k] = 0;
    if (!k) return 0;
    v->type = JSON_NUMBER;
    v->number = strtod(buf, &end);
    if (*end || !isfinite(v->number)) return 0;
    return 1;
}

static int parse_value(parser *p, json *v, int depth) {
    if (depth > MAX_DEPTH || ++p->values > MAX_VALUES) return 0;
    skip_ws(p);
    if (p->i >= p->n) return 0;
    switch (p->s[p->i]) {
    case '{': return parse_container(p, v, depth, 1);
    case '[': return parse_container(p, v, depth, 0);
    case '"':
        v->type = JSON_STRING;
        v->string = parse_string(p);
        return v->string != NULL;
    case 't': v->type = JSON_BOOL; v->number = 1; return match_word(p, "true");
    case 'f': v->type = JSON_BOOL; v->number = 0; return match_word(p, "false");
    case 'n': v->type = JSON_NULL; return match_word(p, "null");
    default: return parse_number(p, v);
    }
}

static void free_inner(json *v) {
    int k;
    for (k = 0; k < v->count; k++) {
        free_inner(&v->items[k]);
        if (v->keys) free(v->keys[k]);
    }
    free(v->items);
    free(v->keys);
    free(v->string);
}

json *json_parse(const char *text, size_t len) {
    parser p;
    json *v = (json *)calloc(1, sizeof(json));
    if (!v) return NULL;
    p.s = text;
    p.n = len;
    p.i = 0;
    p.values = 0;
    if (len >= 3 && memcmp(text, "\xEF\xBB\xBF", 3) == 0) p.i = 3;   /* UTF-8 BOM */
    if (!parse_value(&p, v, 0)) {
        json_free(v);
        return NULL;
    }
    return v;
}

void json_free(json *v) {
    if (!v) return;
    free_inner(v);
    free(v);
}

const json *json_get(const json *obj, const char *key) {
    int k;
    if (!obj || obj->type != JSON_OBJECT) return NULL;
    for (k = 0; k < obj->count; k++)
        if (strcmp(obj->keys[k], key) == 0) return &obj->items[k];
    return NULL;
}

const json *json_at(const json *arr, long index) {
    if (!arr || arr->type != JSON_ARRAY || index < 0 || index >= arr->count) return NULL;
    return &arr->items[index];
}

long json_int(const json *v, long def) {
    if (!v || v->type != JSON_NUMBER) return def;
    if (v->number < -2147483648.0 || v->number > 2147483647.0) return def;
    return (long)v->number;
}

double json_num(const json *v, double def) {
    if (!v || (v->type != JSON_NUMBER && v->type != JSON_BOOL)) return def;
    return v->number;
}

const char *json_str(const json *v) {
    return (v && v->type == JSON_STRING) ? v->string : NULL;
}

int json_len(const json *arr) {
    return (arr && arr->type == JSON_ARRAY) ? arr->count : 0;
}
