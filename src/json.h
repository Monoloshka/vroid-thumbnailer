/* json.h - small JSON parser that builds a read-only tree.
   SPDX-License-Identifier: CC0-1.0 */
#ifndef JSON_H
#define JSON_H

#include <stddef.h>

typedef enum { JSON_NULL, JSON_BOOL, JSON_NUMBER, JSON_STRING, JSON_ARRAY, JSON_OBJECT } json_type;

typedef struct json json;
struct json {
    json_type type;
    int count;          /* children of an array or object */
    double number;      /* JSON_NUMBER, and 0/1 for JSON_BOOL */
    char *string;       /* JSON_STRING, NUL-terminated UTF-8 */
    char **keys;        /* JSON_OBJECT: count keys */
    json *items;        /* JSON_ARRAY / JSON_OBJECT: count values */
};

/* Returns NULL on a syntax error, on nesting deeper than 64 levels, on more
   than 4 Mi values or when memory runs out. */
json *json_parse(const char *text, size_t len);
void json_free(json *v);

/* Lookups accept NULL and wrong types and then return NULL / the default. */
const json *json_get(const json *obj, const char *key);
const json *json_at(const json *arr, long index);
long json_int(const json *v, long def);
double json_num(const json *v, double def);
const char *json_str(const json *v);   /* NULL unless a string */
int json_len(const json *arr);         /* 0 unless an array */

#endif
