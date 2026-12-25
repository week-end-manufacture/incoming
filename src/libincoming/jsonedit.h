/*
 * Changing one member of a JSON text. Everything else (order, spacing, members
 * incoming does not know) stays byte for byte as it was.
 */
#ifndef INCOMING_JSONEDIT_H
#define INCOMING_JSONEDIT_H

#include "common.h"
#include "json.h"

/* Each returns a new text for free(); values must come from parsing text. */
char *json_quote(const char *string);
char *json_replace_value(const char *text, const JsonValue *value, const char *literal);
char *json_insert_member(const char *text, const JsonValue *object, const char *key, const char *literal);
char *json_remove_member(const char *text, const JsonValue *root, const JsonValue *member);

#endif
