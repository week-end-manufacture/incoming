/* Strings, paths, and the two path containers (hash set and stack). */
#ifndef INCOMING_PATHS_H
#define INCOMING_PATHS_H

#include "common.h"

typedef struct {
    char **slots;
    size_t count;
    size_t capacity;
} PathSet;

typedef struct {
    char **paths;
    size_t count;
    size_t capacity;
} PathStack;

char *duplicate_string(const char *value);
void set_string(char **field, const char *value);
int path_set_contains(const PathSet *set, const char *path);
void path_set_insert_owned(PathSet *set, char *path);
void path_set_free(PathSet *set);
void trim_trailing_slash(char *path);
int path_join(char *out, size_t out_size, const char *left, const char *right);
const char *extension_of(const char *name);
int path_exists(const char *path);
void path_stack_push(PathStack *stack, const char *path);
void path_stack_reverse(PathStack *stack, size_t from);
void path_stack_free(PathStack *stack);

#endif
