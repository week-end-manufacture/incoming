/* A small strict JSON parser. */
#ifndef INCOMING_JSON_H
#define INCOMING_JSON_H

#include "common.h"

typedef enum { JSON_NULL, JSON_BOOL, JSON_NUMBER, JSON_STRING, JSON_ARRAY, JSON_OBJECT } JsonType;

typedef struct JsonValue {
    JsonType type;
    char *key;                /* member name, inside an object */
    char *string;             /* JSON_STRING, decoded to UTF-8 */
    double number;
    int boolean;
    struct JsonValue *child;  /* first element or member */
    struct JsonValue *next;   /* next sibling */
    size_t key_start;         /* where the member name's opening quote is in the text */
    size_t start;             /* where the value itself begins ... */
    size_t end;               /* ... and the first position after it */
} JsonValue;

void json_free(JsonValue *value);
JsonValue *json_parse(const char *text, char *error, size_t error_size);
const JsonValue *json_find(const JsonValue *node, const char *key);
const JsonValue *json_find_object(const JsonValue *root, const char *object_key);
int read_json_file(const char *path, JsonValue **root);

#endif
