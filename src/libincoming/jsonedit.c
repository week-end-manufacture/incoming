#include "common.h"
#include "jsonedit.h"

static void *allocate(size_t size)
{
    void *memory = malloc(size);
    if (memory == NULL) {
        perror("malloc");
        exit(EXIT_FAILURE);
    }
    return memory;
}

/* text with everything from start to end replaced. */
static char *replace_range(const char *text, size_t start, size_t end, const char *replacement)
{
    size_t inserted = strlen(replacement);
    size_t rest = strlen(text + end);
    char *result = allocate(start + inserted + rest + 1);

    memcpy(result, text, start);
    memcpy(result + start, replacement, inserted);
    memcpy(result + start + inserted, text + end, rest + 1);
    return result;
}

char *json_quote(const char *string)
{
    size_t size = strlen(string) * 6 + 3;
    char *quoted = allocate(size);
    char *out = quoted;

    *out++ = '"';
    for (; *string != '\0'; string++) {
        unsigned char c = (unsigned char)*string;
        if (c == '"' || c == '\\') {
            *out++ = '\\';
            *out++ = (char)c;
        } else if (c < 0x20) {
            out += snprintf(out, size - (size_t)(out - quoted), "\\u%04x", c);
        } else {
            *out++ = (char)c;
        }
    }
    *out++ = '"';
    *out = '\0';
    return quoted;
}

char *json_replace_value(const char *text, const JsonValue *value, const char *literal)
{
    return replace_range(text, value->start, value->end, literal);
}

static int is_space(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

/*
 * Add a member at the end of object, on its own line and indented when the
 * last member is, and with the same spacing after the colon.
 */
char *json_insert_member(const char *text, const JsonValue *object, const char *key, const char *literal)
{
    const JsonValue *last = object->child;
    char *quoted = json_quote(key);
    size_t gap_start, gap_length;
    size_t colon_start, colon_length;
    size_t position;
    size_t size;
    char *member;
    char *result;

    if (last == NULL) {
        /* "{}", perhaps with white space inside. */
        size = strlen(quoted) + strlen(literal) + 2;
        member = allocate(size);
        snprintf(member, size, "%s:%s", quoted, literal);
        position = object->start + 1;
    } else {
        size_t i;
        while (last->next != NULL) last = last->next;
        /* The white space before the last member, without any blank lines. */
        gap_start = last->key_start;
        while (gap_start > 0 && is_space(text[gap_start - 1])) gap_start--;
        for (i = last->key_start; i > gap_start; i--) {
            if (text[i - 1] != '\n') continue;
            gap_start = i - 1 > gap_start && text[i - 2] == '\r' ? i - 2 : i - 1;
            break;
        }
        gap_length = last->key_start - gap_start;
        colon_start = last->start;
        while (is_space(text[colon_start - 1])) colon_start--;
        colon_length = last->start - colon_start;
        if (memchr(text + colon_start, '\n', colon_length) != NULL) colon_length = 0;
        size = 1 + gap_length + strlen(quoted) + 1 + colon_length + strlen(literal) + 1;
        member = allocate(size);
        snprintf(member, size, ",%.*s%s:%.*s%s", (int)gap_length, text + gap_start, quoted,
                 (int)colon_length, text + colon_start, literal);
        position = last->end;
    }
    result = replace_range(text, position, position, member);
    free(member);
    free(quoted);
    return result;
}

static const JsonValue *parent_of(const JsonValue *node, const JsonValue *member)
{
    const JsonValue *child;

    for (child = node->child; child != NULL; child = child->next) {
        const JsonValue *found;
        if (child == member) return node;
        found = parent_of(child, member);
        if (found != NULL) return found;
    }
    return NULL;
}

/* Remove a member of an object together with the comma it no longer needs. */
char *json_remove_member(const char *text, const JsonValue *root, const JsonValue *member)
{
    const JsonValue *previous = NULL;
    const JsonValue *child;

    if (member->next != NULL) return replace_range(text, member->key_start, member->next->key_start, "");
    for (child = parent_of(root, member)->child; child != member; child = child->next) previous = child;
    return replace_range(text, previous == NULL ? member->key_start : previous->end, member->end, "");
}
