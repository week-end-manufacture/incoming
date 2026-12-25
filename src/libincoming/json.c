#include "common.h"
#include "json.h"
#include "files.h"
#include "log.h"

#define JSON_MAX_DEPTH 64

typedef struct {
    const char *start;
    const char *cursor;
    const char *error;
} JsonParser;

void json_free(JsonValue *value)
{
    while (value != NULL) {
        JsonValue *next = value->next;
        json_free(value->child);
        free(value->key);
        free(value->string);
        free(value);
        value = next;
    }
}

static JsonValue *json_new(JsonType type)
{
    JsonValue *value = calloc(1, sizeof(*value));
    if (value == NULL) {
        perror("calloc");
        exit(EXIT_FAILURE);
    }
    value->type = type;
    return value;
}

static void json_skip_space(JsonParser *parser)
{
    while (*parser->cursor == ' ' || *parser->cursor == '\t' ||
           *parser->cursor == '\r' || *parser->cursor == '\n') {
        parser->cursor++;
    }
}

static int json_fail(JsonParser *parser, const char *message)
{
    if (parser->error == NULL) parser->error = message;
    return -1;
}

static int json_hex4(const char *text, unsigned int *out)
{
    int i;
    *out = 0;
    for (i = 0; i < 4; i++) {
        char c = text[i];
        *out <<= 4;
        if (c >= '0' && c <= '9') *out |= (unsigned int)(c - '0');
        else if (c >= 'a' && c <= 'f') *out |= (unsigned int)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') *out |= (unsigned int)(c - 'A' + 10);
        else return -1;
    }
    return 0;
}

/* Parse a string at the cursor (which is on the opening quote). */
static int json_parse_string(JsonParser *parser, char **out)
{
    const char *cursor = parser->cursor + 1;
    size_t capacity = 32;
    size_t length = 0;
    char *buffer = malloc(capacity);

    if (buffer == NULL) {
        perror("malloc");
        exit(EXIT_FAILURE);
    }
    for (;;) {
        unsigned char c = (unsigned char)*cursor;
        unsigned int code;
        char encoded[4];
        size_t encoded_length = 1;

        if (c == '"') break;
        if (c == '\0') {
            free(buffer);
            return json_fail(parser, "unterminated string");
        }
        if (c < 0x20) {
            parser->cursor = cursor;
            free(buffer);
            return json_fail(parser, "control character in string");
        }
        if (c != '\\') {
            encoded[0] = (char)c;
            cursor++;
        } else {
            cursor++;
            switch (*cursor) {
            case '"': encoded[0] = '"'; break;
            case '\\': encoded[0] = '\\'; break;
            case '/': encoded[0] = '/'; break;
            case 'b': encoded[0] = '\b'; break;
            case 'f': encoded[0] = '\f'; break;
            case 'n': encoded[0] = '\n'; break;
            case 'r': encoded[0] = '\r'; break;
            case 't': encoded[0] = '\t'; break;
            case 'u':
                if (json_hex4(cursor + 1, &code) != 0) {
                    parser->cursor = cursor;
                    free(buffer);
                    return json_fail(parser, "bad \\u escape");
                }
                cursor += 4;
                if (code >= 0xD800 && code <= 0xDBFF) {
                    unsigned int low;
                    if (cursor[1] != '\\' || cursor[2] != 'u' || json_hex4(cursor + 3, &low) != 0 ||
                        low < 0xDC00 || low > 0xDFFF) {
                        parser->cursor = cursor;
                        free(buffer);
                        return json_fail(parser, "unpaired surrogate in \\u escape");
                    }
                    cursor += 6;
                    code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                } else if (code >= 0xDC00 && code <= 0xDFFF) {
                    parser->cursor = cursor;
                    free(buffer);
                    return json_fail(parser, "unpaired surrogate in \\u escape");
                }
                if (code == 0) {
                    parser->cursor = cursor;
                    free(buffer);
                    return json_fail(parser, "\\u0000 is not allowed");
                }
                if (code < 0x80) {
                    encoded[0] = (char)code;
                } else if (code < 0x800) {
                    encoded[0] = (char)(0xC0 | (code >> 6));
                    encoded[1] = (char)(0x80 | (code & 0x3F));
                    encoded_length = 2;
                } else if (code < 0x10000) {
                    encoded[0] = (char)(0xE0 | (code >> 12));
                    encoded[1] = (char)(0x80 | ((code >> 6) & 0x3F));
                    encoded[2] = (char)(0x80 | (code & 0x3F));
                    encoded_length = 3;
                } else {
                    encoded[0] = (char)(0xF0 | (code >> 18));
                    encoded[1] = (char)(0x80 | ((code >> 12) & 0x3F));
                    encoded[2] = (char)(0x80 | ((code >> 6) & 0x3F));
                    encoded[3] = (char)(0x80 | (code & 0x3F));
                    encoded_length = 4;
                }
                break;
            default:
                parser->cursor = cursor;
                free(buffer);
                return json_fail(parser, "bad escape in string");
            }
            cursor++;
        }
        if (length + encoded_length + 1 > capacity) {
            char *grown;
            capacity *= 2;
            grown = realloc(buffer, capacity);
            if (grown == NULL) {
                perror("realloc");
                exit(EXIT_FAILURE);
            }
            buffer = grown;
        }
        memcpy(buffer + length, encoded, encoded_length);
        length += encoded_length;
    }
    buffer[length] = '\0';
    parser->cursor = cursor + 1;
    *out = buffer;
    return 0;
}

static int json_parse_number(JsonParser *parser, double *out)
{
    const char *cursor = parser->cursor;
    char *end;

    if (*cursor == '-') cursor++;
    if (*cursor == '0') {
        cursor++;
    } else if (*cursor >= '1' && *cursor <= '9') {
        while (*cursor >= '0' && *cursor <= '9') cursor++;
    } else {
        return json_fail(parser, "unexpected character");
    }
    if (*cursor == '.') {
        cursor++;
        if (*cursor < '0' || *cursor > '9') return json_fail(parser, "bad number");
        while (*cursor >= '0' && *cursor <= '9') cursor++;
    }
    if (*cursor == 'e' || *cursor == 'E') {
        cursor++;
        if (*cursor == '+' || *cursor == '-') cursor++;
        if (*cursor < '0' || *cursor > '9') return json_fail(parser, "bad number");
        while (*cursor >= '0' && *cursor <= '9') cursor++;
    }
    errno = 0;
    *out = strtod(parser->cursor, &end);
    if (end != cursor) return json_fail(parser, "bad number");
    parser->cursor = cursor;
    return 0;
}

static JsonValue *json_parse_value(JsonParser *parser, int depth);

/* The value at the cursor, without its place in the text. */
static JsonValue *json_parse_bare_value(JsonParser *parser, int depth)
{
    JsonValue *value;

    if (depth > JSON_MAX_DEPTH) {
        json_fail(parser, "nested too deeply");
        return NULL;
    }
    switch (*parser->cursor) {
    case '{':
    case '[': {
        char close = *parser->cursor == '{' ? '}' : ']';
        JsonValue **tail;
        value = json_new(close == '}' ? JSON_OBJECT : JSON_ARRAY);
        tail = &value->child;
        parser->cursor++;
        json_skip_space(parser);
        if (*parser->cursor == close) {
            parser->cursor++;
            return value;
        }
        for (;;) {
            char *key = NULL;
            size_t key_start;
            JsonValue *element;
            json_skip_space(parser);
            key_start = (size_t)(parser->cursor - parser->start);
            if (close == '}') {
                if (*parser->cursor != '"' ||
                    json_parse_string(parser, &key) != 0) {
                    json_fail(parser, "expected a member name in quotes");
                    json_free(value);
                    return NULL;
                }
                json_skip_space(parser);
                if (*parser->cursor != ':') {
                    free(key);
                    json_fail(parser, "expected ':' after member name");
                    json_free(value);
                    return NULL;
                }
                parser->cursor++;
            }
            element = json_parse_value(parser, depth + 1);
            if (element == NULL) {
                free(key);
                json_free(value);
                return NULL;
            }
            element->key = key;
            element->key_start = key_start;
            *tail = element;
            tail = &element->next;
            json_skip_space(parser);
            if (*parser->cursor == ',') {
                parser->cursor++;
                continue;
            }
            if (*parser->cursor == close) {
                parser->cursor++;
                return value;
            }
            json_fail(parser, close == '}' ? "expected ',' or '}'" : "expected ',' or ']'");
            json_free(value);
            return NULL;
        }
    }
    case '"':
        value = json_new(JSON_STRING);
        if (json_parse_string(parser, &value->string) != 0) {
            json_free(value);
            return NULL;
        }
        return value;
    case 't':
    case 'f':
    case 'n':
        if (strncmp(parser->cursor, "true", 4) == 0) {
            value = json_new(JSON_BOOL);
            value->boolean = 1;
            parser->cursor += 4;
        } else if (strncmp(parser->cursor, "false", 5) == 0) {
            value = json_new(JSON_BOOL);
            parser->cursor += 5;
        } else if (strncmp(parser->cursor, "null", 4) == 0) {
            value = json_new(JSON_NULL);
            parser->cursor += 4;
        } else {
            json_fail(parser, "unexpected word");
            return NULL;
        }
        return value;
    default:
        value = json_new(JSON_NUMBER);
        if (json_parse_number(parser, &value->number) != 0) {
            json_free(value);
            return NULL;
        }
        return value;
    }
}

static JsonValue *json_parse_value(JsonParser *parser, int depth)
{
    JsonValue *value;
    size_t start;

    json_skip_space(parser);
    start = (size_t)(parser->cursor - parser->start);
    value = json_parse_bare_value(parser, depth);
    if (value != NULL) {
        value->start = start;
        value->end = (size_t)(parser->cursor - parser->start);
    }
    return value;
}

/*
 * Parse text as one JSON value. On failure returns NULL and describes the
 * problem, with its line and column, in error.
 */
JsonValue *json_parse(const char *text, char *error, size_t error_size)
{
    JsonParser parser;
    JsonValue *root;

    parser.start = text;
    parser.cursor = text;
    parser.error = NULL;
    /* A UTF-8 byte order mark, as some editors write, is skipped. */
    if ((unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB &&
        (unsigned char)text[2] == 0xBF) {
        parser.cursor += 3;
    }
    root = json_parse_value(&parser, 0);
    if (root != NULL) {
        json_skip_space(&parser);
        if (*parser.cursor != '\0') {
            json_fail(&parser, "unexpected text after the end");
            json_free(root);
            root = NULL;
        }
    }
    if (root == NULL) {
        const char *cursor;
        int line = 1;
        int column = 1;
        for (cursor = text; cursor < parser.cursor && *cursor != '\0'; cursor++) {
            if (*cursor == '\n') {
                line++;
                column = 1;
            } else {
                column++;
            }
        }
        snprintf(error, error_size, "line %d, column %d: %s", line, column,
                 parser.error == NULL ? "invalid JSON" : parser.error);
    }
    return root;
}

/* The first member named key anywhere below node, in document order. */
const JsonValue *json_find(const JsonValue *node, const char *key)
{
    const JsonValue *child;
    if (node == NULL) return NULL;
    for (child = node->child; child != NULL; child = child->next) {
        const JsonValue *found;
        if (child->key != NULL && strcmp(child->key, key) == 0) return child;
        found = json_find(child, key);
        if (found != NULL) return found;
    }
    return NULL;
}

const JsonValue *json_find_object(const JsonValue *root, const char *object_key)
{
    const JsonValue *object = json_find(root, object_key);
    return object != NULL && object->type == JSON_OBJECT ? object : NULL;
}

/* Read and parse a JSON file; an invalid file is reported with its line. */
int read_json_file(const char *path, JsonValue **root)
{
    char *text = NULL;
    char error[128];

    if (read_file(path, &text) != 0) return -1;
    *root = json_parse(text, error, sizeof(error));
    free(text);
    if (*root == NULL) {
        log_message("ERROR", "'%s' is not valid JSON (%s)", path, error);
        return -1;
    }
    return 0;
}
