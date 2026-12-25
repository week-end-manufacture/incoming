#include "common.h"
#include "paths.h"

char *duplicate_string(const char *value)
{
    char *copy = strdup(value == NULL ? "" : value);
    if (copy == NULL) {
        perror("strdup");
        exit(EXIT_FAILURE);
    }
    return copy;
}

void set_string(char **field, const char *value)
{
    char *copy = duplicate_string(value);
    free(*field);
    *field = copy;
}

static size_t hash_path(const char *path)
{
    size_t hash = (size_t)14695981039346656037ULL;
    while (*path != '\0') {
        hash ^= (unsigned char)*path++;
        hash *= (size_t)1099511628211ULL;
    }
    return hash;
}

int path_set_contains(const PathSet *set, const char *path)
{
    size_t index;
    if (set->capacity == 0) return 0;
    for (index = hash_path(path) & (set->capacity - 1); set->slots[index] != NULL;
         index = (index + 1) & (set->capacity - 1)) {
        if (strcmp(set->slots[index], path) == 0) return 1;
    }
    return 0;
}

void path_set_insert_owned(PathSet *set, char *path)
{
    size_t index;
    if ((set->count + 1) * 2 > set->capacity) {
        size_t next = set->capacity == 0 ? 256 : set->capacity * 2;
        char **slots = calloc(next, sizeof(*slots));
        size_t i;
        if (slots == NULL) {
            perror("calloc");
            exit(EXIT_FAILURE);
        }
        for (i = 0; i < set->capacity; i++) {
            if (set->slots[i] == NULL) continue;
            for (index = hash_path(set->slots[i]) & (next - 1); slots[index] != NULL;
                 index = (index + 1) & (next - 1)) {
            }
            slots[index] = set->slots[i];
        }
        free(set->slots);
        set->slots = slots;
        set->capacity = next;
    }
    for (index = hash_path(path) & (set->capacity - 1); set->slots[index] != NULL;
         index = (index + 1) & (set->capacity - 1)) {
    }
    set->slots[index] = path;
    set->count++;
}

void path_set_free(PathSet *set)
{
    size_t i;
    for (i = 0; i < set->capacity; i++) free(set->slots[i]);
    free(set->slots);
    memset(set, 0, sizeof(*set));
}

void trim_trailing_slash(char *path)
{
    size_t length = strlen(path);
    while (length > 1 && path[length - 1] == '/') {
        path[--length] = '\0';
    }
}

int path_join(char *out, size_t out_size, const char *left, const char *right)
{
    int written = snprintf(out, out_size, "%s/%s", left, right);
    return written >= 0 && (size_t)written < out_size ? 0 : -1;
}

const char *extension_of(const char *name)
{
    const char *slash = strrchr(name, '/');
    const char *dot = strrchr(name, '.');
    return dot != NULL && (slash == NULL || dot > slash) ? dot : "";
}

int path_exists(const char *path)
{
    struct stat info;
    return lstat(path, &info) == 0;
}

void path_stack_push(PathStack *stack, const char *path)
{
    if (stack->count == stack->capacity) {
        size_t next = stack->capacity == 0 ? 64 : stack->capacity * 2;
        char **paths = realloc(stack->paths, next * sizeof(*paths));
        if (paths == NULL) {
            perror("realloc");
            exit(EXIT_FAILURE);
        }
        stack->paths = paths;
        stack->capacity = next;
    }
    stack->paths[stack->count++] = duplicate_string(path);
}

void path_stack_reverse(PathStack *stack, size_t from)
{
    size_t low = from;
    size_t high = stack->count;
    while (high > low + 1) {
        char *swap = stack->paths[low];
        stack->paths[low++] = stack->paths[--high];
        stack->paths[high] = swap;
    }
}

void path_stack_free(PathStack *stack)
{
    size_t i;
    for (i = 0; i < stack->count; i++) free(stack->paths[i]);
    free(stack->paths);
    memset(stack, 0, sizeof(*stack));
}
