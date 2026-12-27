#include "common.h"
#include "settings.h"
#include "encode.h"
#include "jsonedit.h"
#include "paths.h"

#define SOFTWARE_SPEEDS "ultrafast,superfast,veryfast,faster,fast,medium,slow,slower,veryslow,placebo," \
                        "0,1,2,3,4,5,6,7,8,9,10,11,12,13"

/*
 * In the order "config list" shows them. The limits and defaults are those of
 * config.c and encode.c, which read the same files for a run.
 */
const Setting settings_table[] = {
    {FILE_SETTINGS, "", "src_dir_path", 0, VALUE_PATH, NULL, 0, 0, NULL, "",
     "input when -i is not given"},
    {FILE_SETTINGS, "", "dst_dir_path", 0, VALUE_PATH, NULL, 0, 0, NULL, "",
     "output when -o is not given; empty: [IC]<input>"},
    {FILE_SETTINGS, "", "default_preset_path", 0, VALUE_JSON_PATH, NULL, 0, 0, NULL,
     ".config/incoming/preset/preset.json", "preset when -p is not given"},
    {FILE_SETTINGS, "logging", "log_filename", 1, VALUE_FILENAME, NULL, 0, 0, NULL, "ic_log.log",
     "name of the log file"},
    {FILE_SETTINGS, "logging", "custom_log_file_path", 1, VALUE_LOG_PATH, NULL, 0, 0, NULL, "",
     "folder for logs and reports; empty: ~/.config/log"},
    {FILE_SETTINGS, "logging", "create_log_dst_dir_toggle", 0, VALUE_BOOL, NULL, 0, 0, NULL, "true",
     "create the log folder when it is missing"},

    {FILE_PRESET, "", "process_hidden_files_toggle", 0, VALUE_BOOL, NULL, 0, 0, NULL, "true",
     "include files whose names start with a dot"},
    {FILE_PRESET, "", "keep_original_if_larger", 0, VALUE_BOOL, NULL, 0, 0, NULL, "true",
     "use the source when its conversion is larger and has the same format"},
    {FILE_PRESET, "archive_process", "archive_process_toggle", 0, VALUE_BOOL, NULL, 0, 0, NULL, "true",
     "extract archives"},

    {FILE_PRESET, "image_process", "image_process_toggle", 0, VALUE_BOOL, NULL, 0, 0, NULL, "true",
     "convert images"},
    {FILE_PRESET, "image_process", "input_ext", 1, VALUE_EXTENSION_LIST, IMAGE_TYPES, 0, 0, NULL,
     DEFAULT_IMAGE_INPUTS, "images to convert; others are copied"},
    {FILE_PRESET, "image_process", "output_ext", 1, VALUE_EXTENSION, IMAGE_TYPES, 0, 0, NULL, ".jpg",
     "image output format"},
    {FILE_PRESET, "image_process", "output_quality", 1, VALUE_INTEGER, NULL, 0, 100, NULL, "85",
     "image quality; higher is better"},
    {FILE_PRESET, "image_process", "parallel_jobs", 1, VALUE_INTEGER, NULL, 0, MAX_VIDEO_JOBS, "auto", "0",
     "images converted at once"},
    {FILE_PRESET, "image_process", "remove_all_exif_data", 0, VALUE_BOOL, NULL, 0, 0, NULL, "false",
     "remove all metadata from images"},
    {FILE_PRESET, "image_process", "remove_only_gps_exif_data", 0, VALUE_BOOL, NULL, 0, 0, NULL, "false",
     "remove only the location from images"},

    {FILE_PRESET, "video_process", "video_process_toggle", 0, VALUE_BOOL, NULL, 0, 0, NULL, "true",
     "convert videos"},
    {FILE_PRESET, "video_process", "video_engine", 0, VALUE_CHOICE, "handbrake,ffmpeg", 0, 0, NULL,
     "handbrake", "program that converts videos"},
    {FILE_PRESET, "video_process", "input_video_ext", 0, VALUE_EXTENSION_LIST, VIDEO_TYPES, 0, 0, NULL,
     DEFAULT_VIDEO_INPUTS, "videos to convert; others are copied"},
    {FILE_PRESET, "video_process", "output_video_ext", 0, VALUE_EXTENSION, "mp4,m4v,mkv", 0, 0, NULL, ".mp4",
     "video output format"},
    {FILE_PRESET, "video_process", "hardware_decoding", 0, VALUE_BOOL, NULL, 0, 0, NULL, "true",
     "decode on the media engine (macOS)"},
    {FILE_PRESET, "video_process", "HandBrake_presets_path", 0, VALUE_JSON_PATH, NULL, 0, 0, NULL, "",
     "preset exported from HandBrake"},

    {FILE_PRESET, "video_process.parallel_encoding", "mode", 1, VALUE_CHOICE, "auto,fixed,off", 0, 0, NULL,
     "auto", "how many videos are converted at once"},
    {FILE_PRESET, "video_process.parallel_encoding", "jobs", 1, VALUE_INTEGER, NULL, 1, MAX_VIDEO_JOBS, NULL,
     "2", "videos at once in fixed mode"},
    {FILE_PRESET, "video_process.parallel_encoding", "encode_engines", 1, VALUE_INTEGER, NULL, 0,
     MAX_VIDEO_JOBS, "auto", "0", "hardware encode engines, in auto mode"},
    {FILE_PRESET, "video_process.parallel_encoding", "jobs_per_engine", 1, VALUE_INTEGER, NULL, 1,
     MAX_VIDEO_JOBS, NULL, "3", "videos per encode engine, in auto mode"},
    {FILE_PRESET, "video_process.parallel_encoding", "max_jobs", 1, VALUE_INTEGER, NULL, 1, MAX_VIDEO_JOBS,
     NULL, "8", "upper limit in every mode"},

    {FILE_PRESET, "video_process.ffmpeg", "codec", 1, VALUE_CHOICE, "h264,h265,av1", 0, 0, NULL, "",
     "video format"},
    {FILE_PRESET, "video_process.ffmpeg", "bit_depth", 1, VALUE_INTEGER, "8,10", 8, 10, NULL, "8",
     "bits per color"},
    {FILE_PRESET, "video_process.ffmpeg", "hardware_encoder", 1, VALUE_BOOL, NULL, 0, 0, NULL, "true",
     "encode with VideoToolbox (macOS)"},
    {FILE_PRESET, "video_process.ffmpeg", "hardware_quality", 1, VALUE_NUMBER, NULL, 1, 100, NULL, "50",
     "VideoToolbox quality; higher is better"},
    {FILE_PRESET, "video_process.ffmpeg", "software_quality", 1, VALUE_NUMBER, NULL, 0, 63, NULL, "24",
     "x264, x265 or SVT-AV1 quality; lower is better"},
    {FILE_PRESET, "video_process.ffmpeg", "software_speed", 1, VALUE_CHOICE, SOFTWARE_SPEEDS, 0, 0, NULL,
     "fast", "speed of the software encoder"},
    {FILE_PRESET, "video_process.ffmpeg", "max_width", 1, VALUE_INTEGER, NULL, 0, 16384, "none", "0",
     "shrink wider videos"},
    {FILE_PRESET, "video_process.ffmpeg", "max_height", 1, VALUE_INTEGER, NULL, 0, 16384, "none", "0",
     "shrink taller videos"},
    {FILE_PRESET, "video_process.ffmpeg", "max_frame_rate", 1, VALUE_NUMBER, NULL, 0, 300, "none", "0",
     "lower higher frame rates"},
    {FILE_PRESET, "video_process.ffmpeg", "crop_black_borders", 1, VALUE_BOOL, NULL, 0, 0, NULL, "false",
     "cut off black borders"},
    {FILE_PRESET, "video_process.ffmpeg", "deinterlace", 1, VALUE_BOOL, NULL, 0, 0, NULL, "false",
     "deinterlace interlaced videos"},
    {FILE_PRESET, "video_process.ffmpeg", "subtitles", 1, VALUE_BOOL, NULL, 0, 0, NULL, "false",
     "keep subtitle tracks"},
    {FILE_PRESET, "video_process.ffmpeg", "audio_bitrate", 1, VALUE_INTEGER, NULL, 32, 1536, NULL, "320",
     "kbit/s for audio that is not AAC"},
};
const size_t settings_count = sizeof(settings_table) / sizeof(settings_table[0]);

/* The innermost object a setting is in: "ffmpeg", "image_process", or "". */
const char *setting_group(const Setting *setting)
{
    const char *dot = strrchr(setting->section, '.');
    return dot == NULL ? setting->section : dot + 1;
}

/* The name shown: "output_quality", but "ffmpeg.codec", as "codec" alone says too little. */
void setting_name(const Setting *setting, char *out, size_t out_size)
{
    if (strchr(setting->section, '.') == NULL) snprintf(out, out_size, "%s", setting->key);
    else snprintf(out, out_size, "%s.%s", setting_group(setting), setting->key);
}

/* A key, with as many of the objects around it as the user likes: jobs, parallel_encoding.jobs, ... */
const Setting *find_setting(const char *name)
{
    size_t length = strlen(name);
    size_t i;

    if (strcasecmp(name, "HandBrake_hw_decoding") == 0) return find_setting("hardware_decoding");
    for (i = 0; i < settings_count; i++) {
        char full[128];
        size_t full_length;
        snprintf(full, sizeof(full), ".%s%s%s", settings_table[i].section,
                 settings_table[i].section[0] == '\0' ? "" : ".", settings_table[i].key);
        full_length = strlen(full);
        if (length < full_length && full[full_length - length - 1] == '.' &&
            strcasecmp(full + full_length - length, name) == 0) return &settings_table[i];
    }
    return NULL;
}

/* What a user may type, for messages: "0-100", "auto, fixed or off". */
void setting_accepts(const Setting *setting, char *out, size_t out_size)
{
    size_t used = 0;
    const char *entry;

    if (setting->type == VALUE_BOOL) {
        snprintf(out, out_size, "true or false");
    } else if (strcmp(setting->key, "software_speed") == 0) {
        snprintf(out, out_size, "ultrafast to placebo for h264 and h265, 0-13 for av1");
    } else if (setting->choices != NULL) {
        int several = setting->type == VALUE_EXTENSION_LIST;
        used = (size_t)snprintf(out, out_size, "%s", several ? "any of " : "");
        for (entry = setting->choices; *entry != '\0' && used < out_size;) {
            size_t length = strcspn(entry, ",");
            int last = entry[length] == '\0';
            used += (size_t)snprintf(out + used, out_size - used, "%s%.*s",
                                     entry == setting->choices ? "" : !last ? ", " : several ? " and " : " or ",
                                     (int)length, entry);
            entry += last ? length : length + 1;
        }
    } else if (setting->type == VALUE_INTEGER || setting->type == VALUE_NUMBER) {
        snprintf(out, out_size, "%g-%g%s%s", setting->low, setting->high,
                 setting->zero_name == NULL ? "" : ", 0 = ",
                 setting->zero_name == NULL ? "" : setting->zero_name);
    } else if (setting->type == VALUE_FILENAME) {
        snprintf(out, out_size, "a file name without /");
    } else {
        snprintf(out, out_size, setting->type == VALUE_JSON_PATH ? "the path of a JSON file" : "a path");
    }
}

/* The object the program looks in for a setting, or NULL. */
const JsonValue *setting_section(const Setting *setting, const JsonValue *root)
{
    return setting->only_in_section ? json_find_object(root, setting_group(setting)) : root;
}

/* The value the program uses when it reads this file, or NULL. */
const JsonValue *setting_member(const Setting *setting, const JsonValue *root)
{
    return json_find(setting_section(setting, root), setting->key);
}

/* The entry of a list that input names, spelled as in the list. */
static int parse_choice(const char *input, const char *choices, char *out, size_t out_size)
{
    size_t i;

    if (input[0] == '\0' || strchr(input, ',') != NULL || !name_in_list(input, choices)) return -1;
    snprintf(out, out_size, "%s", input);
    for (i = 0; out[i] != '\0'; i++) {
        if (out[i] >= 'A' && out[i] <= 'Z') out[i] = (char)(out[i] - 'A' + 'a');
    }
    return 0;
}

/*
 * "JPG, .png" as "jpg,png". Fails when nothing is named, or something that is
 * not one of choices: ImageMagick takes its decoder from the extension, so a
 * list must not let in PDF, SVG or the like.
 */
int parse_extension_list(const char *input, const char *choices, char *out, size_t out_size)
{
    size_t used = 0;

    out[0] = '\0';
    for (;;) {
        char word[32];
        char extension[32];
        size_t length;

        input += strspn(input, ", ");
        if (*input == '\0') return used > 0 ? 0 : -1;
        if (*input == '.') input++;
        length = strcspn(input, ", ");
        if (length >= sizeof(word)) return -1;
        memcpy(word, input, length);
        word[length] = '\0';
        input += length;
        if (parse_choice(word, choices, extension, sizeof(extension)) != 0) return -1;
        if (used > 0 && name_in_list(extension, out)) continue;
        used += (size_t)snprintf(out + used, out_size - used, "%s%s", used > 0 ? "," : "", extension);
        if (used >= out_size) return -1;
    }
}

/* Whether the program accepts the value of a file; writes its text to out. */
int read_setting(const Setting *setting, const JsonValue *value, char *out, size_t out_size)
{
    int from_ffmpeg = strcmp(setting_group(setting), "ffmpeg") == 0;

    switch (setting->type) {
    case VALUE_BOOL: {
        int on;
        if (value->type == JSON_BOOL) {
            on = value->boolean;
        } else if (from_ffmpeg) {
            return -1;
        } else if (value->type == JSON_STRING &&
                   (strcasecmp(value->string, "true") == 0 || strcmp(value->string, "1") == 0)) {
            on = 1;
        } else if (value->type == JSON_STRING &&
                   (strcasecmp(value->string, "false") == 0 || strcmp(value->string, "0") == 0)) {
            on = 0;
        } else if (value->type == JSON_NUMBER && (value->number == 0 || value->number == 1)) {
            on = value->number != 0;
        } else {
            return -1;
        }
        snprintf(out, out_size, "%s", on ? "true" : "false");
        return 0;
    }
    case VALUE_INTEGER:
    case VALUE_NUMBER:
        if (value->type != JSON_NUMBER || value->number < setting->low || value->number > setting->high) return -1;
        if (setting->type == VALUE_INTEGER && value->number != (double)(long)value->number) return -1;
        snprintf(out, out_size, "%.10g", value->number);
        return 0;
    case VALUE_CHOICE:
        if (value->type != JSON_STRING) return -1;
        /* Any speed goes to the encoder as it is; other names must be spelled exactly. */
        if (strcmp(setting->key, "software_speed") != 0 &&
            (parse_choice(value->string, setting->choices, out, out_size) != 0 ||
             strcmp(out, value->string) != 0)) return -1;
        break;
    case VALUE_EXTENSION:
        /* As much as Config has room for. */
        if (value->type != JSON_STRING || strlen(value->string) > 31) return -1;
        break;
    case VALUE_EXTENSION_LIST:
        if (value->type != JSON_STRING) return -1;
        return parse_extension_list(value->string, setting->choices, out, out_size);
    default:
        if (value->type != JSON_STRING) return -1;
        break;
    }
    if (value->string[0] == '\0' && setting->fallback[0] != '\0') return -1;
    return (size_t)snprintf(out, out_size, "%s", value->string) < out_size ? 0 : -1;
}

/* The JSON text of a value from parse_setting(), for free(). */
char *setting_literal(const Setting *setting, const char *value)
{
    if (setting->type == VALUE_BOOL || setting->type == VALUE_INTEGER || setting->type == VALUE_NUMBER) {
        return duplicate_string(value);
    }
    return json_quote(value);
}

/* ---- values from the command line ---------------------------------------- */

static int is_utf8(const char *text)
{
    const unsigned char *c = (const unsigned char *)text;

    while (*c != '\0') {
        int more = *c < 0x80 ? 0 : *c >= 0xC2 && *c < 0xE0 ? 1 : (*c & 0xF0) == 0xE0 ? 2 :
                   *c >= 0xF0 && *c < 0xF5 ? 3 : -1;
        if (more < 0) return 0;
        if ((*c == 0xE0 && c[1] < 0xA0) || (*c == 0xED && c[1] >= 0xA0) ||
            (*c == 0xF0 && c[1] < 0x90) || (*c == 0xF4 && c[1] >= 0x90)) return 0;
        for (c++; more > 0; more--, c++) {
            if ((*c & 0xC0) != 0x80) return 0;
        }
    }
    return 1;
}

static int parse_boolean(const char *input, char *out, size_t out_size)
{
    if (name_in_list(input, "true,on,yes,1")) snprintf(out, out_size, "true");
    else if (name_in_list(input, "false,off,no,0")) snprintf(out, out_size, "false");
    else return -1;
    return 0;
}

static int parse_number(const Setting *setting, const char *input, char *out, size_t out_size)
{
    const char *allowed = setting->type == VALUE_NUMBER ? "0123456789." : "0123456789";
    char *end;
    double number;

    if (setting->zero_name != NULL && strcasecmp(input, setting->zero_name) == 0) input = "0";
    /* Digits and a point only: strtod() would also take "inf", "0x10" and "1e2". */
    if (input[0] == '\0' || input[strspn(input, allowed)] != '\0') return -1;
    number = strtod(input, &end);
    if (end == input || *end != '\0' || number < setting->low || number > setting->high) return -1;
    snprintf(out, out_size, "%.10g", number);
    return setting->choices == NULL || name_in_list(out, setting->choices) ? 0 : -1;
}

/* "~" and "~/..." as the shell expands them, for a path that reached here in quotes. */
static int expand_home(const char *input, char *out, size_t out_size)
{
    int in_home = input[0] == '~' && (input[1] == '/' || input[1] == '\0');
    int written = snprintf(out, out_size, "%s%s", in_home ? getenv("HOME") : "", in_home ? input + 1 : input);
    return written >= 0 && (size_t)written < out_size ? 0 : -1;
}

/* Prefix path with the working directory, as it means something else in the next one. */
static int make_absolute(char *path, size_t path_size)
{
    char folder[MAX_PATH_LEN];
    char joined[MAX_PATH_LEN];
    const char *rest = path;

    if (path[0] == '/' || path[0] == '\0') return 0;
    if (getcwd(folder, sizeof(folder)) == NULL) return -1;
    while (rest[0] == '.' && (rest[1] == '/' || rest[1] == '\0')) {
        rest++;
        while (*rest == '/') rest++;
    }
    if (*rest == '\0') snprintf(joined, sizeof(joined), "%s", folder);
    else if (path_join(joined, sizeof(joined), strcmp(folder, "/") == 0 ? "" : folder, rest) != 0) return -1;
    return (size_t)snprintf(path, path_size, "%s", joined) < path_size ? 0 : -1;
}

/* Written as a path from the working directory. */
static int is_here(const char *path)
{
    return strncmp(path, "./", 2) == 0 || strncmp(path, "../", 3) == 0;
}

/* A preset: one that is not there or not JSON would make every run fail. */
static int parse_json_path(const char *input, char *out, size_t out_size, char *error, size_t error_size)
{
    char path[MAX_PATH_LEN];
    struct stat info;
    JsonValue *root;
    int is_object;

    if (out[0] == '\0') {
        snprintf(error, error_size, "a path is needed");
        return -1;
    }
    /* The program reads a relative path from the home folder; people also mean the current one. */
    if (out[0] == '/') snprintf(path, sizeof(path), "%s", out);
    else if (path_join(path, sizeof(path), getenv("HOME"), out) != 0) path[0] = '\0';
    if (is_here(out) || stat(path, &info) != 0) {
        if (make_absolute(out, out_size) != 0) path[0] = '\0';
        else snprintf(path, sizeof(path), "%s", out);
    }
    if (stat(path, &info) != 0 || !S_ISREG(info.st_mode)) {
        snprintf(error, error_size, "there is no file '%s'", input);
        return -1;
    }
    if (read_json_file(path, &root) != 0) {
        snprintf(error, error_size, "'%s' cannot be read as JSON", input);
        return -1;
    }
    is_object = root->type == JSON_OBJECT;
    json_free(root);
    if (!is_object) snprintf(error, error_size, "'%s' is not a preset", input);
    return is_object ? 0 : -1;
}

/* Check what the user typed and write the value to store to out. */
int parse_setting(const Setting *setting, const char *input, char *out, size_t out_size,
                  char *error, size_t error_size)
{
    char accepts[256];
    int result = 0;

    setting_accepts(setting, accepts, sizeof(accepts));
    if (!is_utf8(input)) {
        snprintf(error, error_size, "the value is not valid UTF-8 text");
        return -1;
    }
    switch (setting->type) {
    case VALUE_BOOL: result = parse_boolean(input, out, out_size); break;
    case VALUE_INTEGER:
    case VALUE_NUMBER: result = parse_number(setting, input, out, out_size); break;
    case VALUE_CHOICE: result = parse_choice(input, setting->choices, out, out_size); break;
    case VALUE_EXTENSION:
        out[0] = '.';
        result = parse_choice(input[0] == '.' ? input + 1 : input, setting->choices, out + 1, out_size - 1);
        break;
    case VALUE_EXTENSION_LIST: result = parse_extension_list(input, setting->choices, out, out_size); break;
    case VALUE_FILENAME:
        /* 200 leaves room for the ".5" of rotated logs within a name's 255 bytes. */
        if (input[0] == '\0' || strchr(input, '/') != NULL || strcmp(input, ".") == 0 ||
            strcmp(input, "..") == 0 || strlen(input) > 200) result = -1;
        else snprintf(out, out_size, "%s", input);
        break;
    case VALUE_PATH:
    case VALUE_LOG_PATH:
    case VALUE_JSON_PATH:
        if (expand_home(input, out, out_size) != 0 ||
            ((setting->type == VALUE_PATH || (setting->type == VALUE_LOG_PATH && is_here(out))) &&
             make_absolute(out, out_size) != 0)) {
            snprintf(error, error_size, "the path is too long");
            return -1;
        }
        if (setting->type == VALUE_JSON_PATH) return parse_json_path(input, out, out_size, error, error_size);
        if (setting->type == VALUE_LOG_PATH && out[0] != '\0') {
            char path[MAX_PATH_LEN * 2];
            struct stat info;
            snprintf(path, sizeof(path), "%s%s%s", out[0] == '/' ? "" : getenv("HOME"), out[0] == '/' ? "" : "/", out);
            if (stat(path, &info) == 0 && !S_ISDIR(info.st_mode)) {
                snprintf(error, error_size, "'%s' is a file, not a folder", input);
                return -1;
            }
        }
        break;
    }
    if (result != 0) snprintf(error, error_size, "'%s' is not valid; use %s", input, accepts);
    return result;
}

/* ---- typing errors -------------------------------------------------------- */

/* How many letters have to be added, removed or changed to turn a into b. */
static size_t edit_distance(const char *a, const char *b)
{
    size_t row[64];
    size_t columns = strlen(b);
    size_t i, j;

    if (columns >= sizeof(row) / sizeof(row[0])) return (size_t)-1;
    for (j = 0; j <= columns; j++) row[j] = j;
    for (i = 1; a[i - 1] != '\0'; i++) {
        size_t diagonal = row[0];
        row[0] = i;
        for (j = 1; j <= columns; j++) {
            size_t above = row[j];
            size_t best = diagonal + (strncasecmp(&a[i - 1], &b[j - 1], 1) != 0);
            if (above + 1 < best) best = above + 1;
            if (row[j - 1] + 1 < best) best = row[j - 1] + 1;
            row[j] = best;
            diagonal = above;
        }
    }
    return row[columns];
}

static int contains(const char *text, const char *part)
{
    size_t length = strlen(part);
    for (; *text != '\0'; text++) {
        if (strncasecmp(text, part, length) == 0) return 1;
    }
    return 0;
}

/* Name the settings an unknown one may stand for, on standard error. */
void suggest_settings(const char *name)
{
    const char *key = strrchr(name, '.') == NULL ? name : strrchr(name, '.') + 1;
    size_t shown = 0;
    size_t i;

    for (i = 0; i < settings_count && shown < 5; i++) {
        char known[128];
        if (!(strlen(key) >= 3 && contains(settings_table[i].key, key)) &&
            edit_distance(key, settings_table[i].key) > strlen(settings_table[i].key) / 4) continue;
        setting_name(&settings_table[i], known, sizeof(known));
        fprintf(stderr, "%s%s", shown++ == 0 ? "Did you mean: " : ", ", known);
    }
    if (shown > 0) fputc('\n', stderr);
}
