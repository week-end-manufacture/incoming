#include "common.h"
#include "config.h"
#include "encode.h"
#include "json.h"
#include "log.h"
#include "paths.h"
#include "settings.h"
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

int setting_string(const JsonValue *root, const char *key, char *out, size_t out_size)
{
    const JsonValue *value = json_find(root, key);
    int written;
    if (value == NULL) return -1;
    if (value->type != JSON_STRING) {
        log_message("WARNING", "Setting '%s' should be a string in quotes; ignoring it", key);
        return -1;
    }
    written = snprintf(out, out_size, "%s", value->string);
    if (written < 0 || (size_t)written >= out_size) {
        log_message("WARNING", "Setting '%s' is too long; ignoring it", key);
        return -1;
    }
    return 0;
}

static int setting_string_in_object(const JsonValue *root, const char *object_key,
                                    const char *key, char *out, size_t out_size)
{
    const JsonValue *object = json_find_object(root, object_key);
    return object == NULL ? -1 : setting_string(object, key, out, out_size);
}

/* Returns 0 with a whole number from 0 to 100, 1 when missing, -1 when invalid. */
static int setting_int_in_object(const JsonValue *root, const char *object_key,
                                 const char *key, int *out)
{
    const JsonValue *object = json_find_object(root, object_key);
    const JsonValue *value;

    if (object == NULL) return 1;
    value = json_find(object, key);
    if (value == NULL) return 1;
    if (value->type != JSON_NUMBER || value->number < 0 || value->number > 100 ||
        value->number != (double)(int)value->number) {
        return -1;
    }
    *out = (int)value->number;
    return 0;
}

static int setting_bool(const JsonValue *root, const char *key, int fallback)
{
    const JsonValue *value = json_find(root, key);

    if (value == NULL) return fallback;
    if (value->type == JSON_BOOL) return value->boolean;
    /* Common slips such as "false" in quotes, False or 0 are accepted with a warning. */
    if (value->type == JSON_STRING) {
        if (strcasecmp(value->string, "true") == 0 || strcmp(value->string, "1") == 0) {
            log_message("WARNING", "Setting '%s' should be JSON true; treating it as true", key);
            return 1;
        }
        if (strcasecmp(value->string, "false") == 0 || strcmp(value->string, "0") == 0) {
            log_message("WARNING", "Setting '%s' should be JSON false; treating it as false", key);
            return 0;
        }
    } else if (value->type == JSON_NUMBER && (value->number == 0 || value->number == 1)) {
        log_message("WARNING", "Setting '%s' should be JSON %s; treating it as %s", key,
                    value->number != 0 ? "true" : "false", value->number != 0 ? "true" : "false");
        return value->number != 0;
    }
    log_message("WARNING", "Setting '%s' is not true or false; using %s",
                key, fallback ? "true" : "false");
    return fallback;
}

static void read_parallel_int(const JsonValue *preset, const char *key, int minimum,
                              int maximum, int *value)
{
    int parsed = *value;
    int result = setting_int_in_object(preset, "parallel_encoding", key, &parsed);
    if (result == 0 && parsed >= minimum && parsed <= maximum) {
        *value = parsed;
    } else if (result != 1) {
        log_message("WARNING", "parallel_encoding.%s must be %d-%d; using %d",
                    key, minimum, maximum, *value);
    }
}

/* video_process.parallel_encoding: how many videos are converted at once. */
static void apply_parallel_settings(Config *config, const JsonValue *preset)
{
    char mode[16];
    if (setting_string_in_object(preset, "parallel_encoding", "mode", mode, sizeof(mode)) == 0) {
        if (strcmp(mode, "auto") == 0 || strcmp(mode, "fixed") == 0 || strcmp(mode, "off") == 0) {
            snprintf(config->video_parallel_mode, sizeof(config->video_parallel_mode), "%s", mode);
        } else {
            log_message("WARNING", "parallel_encoding.mode must be auto, fixed or off; using %s",
                        config->video_parallel_mode);
        }
    }
    read_parallel_int(preset, "jobs", 1, MAX_VIDEO_JOBS, &config->video_jobs);
    read_parallel_int(preset, "encode_engines", 0, MAX_VIDEO_JOBS, &config->video_encode_engines);
    read_parallel_int(preset, "jobs_per_engine", 1, MAX_VIDEO_JOBS, &config->video_jobs_per_engine);
    read_parallel_int(preset, "max_jobs", 1, MAX_VIDEO_JOBS, &config->video_max_jobs);
}

int parse_video_engine(const char *name, EngineChoice *engine)
{
    if (strcmp(name, "ffmpeg") == 0) *engine = ENGINE_FFMPEG;
    else if (strcmp(name, "handbrake") == 0) *engine = ENGINE_HANDBRAKE;
    else return -1;
    return 0;
}

/* Take over which files are converted: "jpg,png" becomes ".jpg,.png". */
static void set_extensions(char *out, size_t out_size, const char *list)
{
    size_t used = 0;

    while (*list != '\0' && used < out_size) {
        size_t length = strcspn(list, ",");
        used += (size_t)snprintf(out + used, out_size - used, "%s.%.*s", used > 0 ? "," : "", (int)length, list);
        list += length;
        if (*list == ',') list++;
    }
}

static void read_extensions(const JsonValue *object, const char *key, const char *choices,
                            char *out, size_t out_size)
{
    char list[512];
    char known[512];

    if (object == NULL || setting_string(object, key, list, sizeof(list)) != 0) return;
    if (parse_extension_list(list, choices, known, sizeof(known)) == 0) set_extensions(out, out_size, known);
    else log_message("WARNING", "%s is not a list of extensions from %s; using %s", key, choices, out);
}

int apply_preset_file(Config *config, const char *path)
{
    JsonValue *preset = NULL;
    if (read_json_file(path, &preset) != 0) {
        return -1;
    }
    config->image_enabled = setting_bool(preset, "image_process_toggle", config->image_enabled);
    config->video_enabled = setting_bool(preset, "video_process_toggle", config->video_enabled);
    config->archive_enabled = setting_bool(preset, "archive_process_toggle", config->archive_enabled);
    config->process_hidden = setting_bool(preset, "process_hidden_files_toggle", config->process_hidden);
    config->keep_original_if_larger = setting_bool(preset, "keep_original_if_larger",
                                                   config->keep_original_if_larger);
    read_extensions(json_find_object(preset, "image_process"), "input_ext", IMAGE_TYPES,
                    config->image_ext, sizeof(config->image_ext));
    read_extensions(preset, "input_video_ext", VIDEO_TYPES, config->video_ext, sizeof(config->video_ext));
    config->remove_all_exif = setting_bool(preset, "remove_all_exif_data", config->remove_all_exif);
    config->remove_gps_exif = setting_bool(preset, "remove_only_gps_exif_data", config->remove_gps_exif);
    if (setting_string_in_object(preset, "image_process", "output_ext",
                                 config->output_image_ext,
                                 sizeof(config->output_image_ext)) != 0 ||
        config->output_image_ext[0] == '\0') {
        snprintf(config->output_image_ext, sizeof(config->output_image_ext), ".jpg");
        log_message("WARNING", "Image output_ext is missing or empty in preset; using .jpg");
    }
    {
        int jobs = config->image_jobs;
        int result = setting_int_in_object(preset, "image_process", "parallel_jobs", &jobs);
        if (result == 0 && jobs <= MAX_VIDEO_JOBS) {
            config->image_jobs = jobs;
        } else if (result != 1) {
            log_message("WARNING", "image_process.parallel_jobs must be 0 (auto) to %d; using %d",
                        MAX_VIDEO_JOBS, config->image_jobs);
        }
    }
    {
        int result = setting_int_in_object(preset, "image_process",
                                           "output_quality",
                                           &config->output_quality);
        if (result < 0) {
            log_message("WARNING",
                        "Image output_quality in preset is invalid; using %d",
                        config->output_quality);
        }
    }
    setting_string(preset, "output_video_ext", config->output_video_ext, sizeof(config->output_video_ext));
    if (setting_string(preset, "HandBrake_presets_path", config->handbrake_preset,
                       sizeof(config->handbrake_preset)) == 0) {
        /* A preset chosen with -p replaces the default one's video settings, in either form. */
        config->encode_settings[0] = '\0';
    }
    if (has_encode_settings(preset)) {
        snprintf(config->encode_settings, sizeof(config->encode_settings), "%s", path);
    }
    /* HandBrake_hw_decoding is its name from before the ffmpeg engine. */
    config->hw_decode = setting_bool(preset, "HandBrake_hw_decoding", config->hw_decode);
    config->hw_decode = setting_bool(preset, "hardware_decoding", config->hw_decode);
    {
        char engine[32];
        if (setting_string(preset, "video_engine", engine, sizeof(engine)) == 0 &&
            parse_video_engine(engine, &config->video_engine) != 0) {
            log_message("WARNING", "video_engine must be handbrake or ffmpeg, not '%s'", engine);
        }
    }
    apply_parallel_settings(config, preset);
    json_free(preset);
    return 0;
}

/* The folder the running program is in, with links resolved. */
static int program_folder(char *out, size_t out_size)
{
    char *path = NULL;
    char *slash;
    int result = -1;
#if defined(__APPLE__)
    char started_as[MAX_PATH_LEN];
    uint32_t size = sizeof(started_as);

    if (_NSGetExecutablePath(started_as, &size) == 0) path = realpath(started_as, NULL);
#elif defined(__linux__)
    path = realpath("/proc/self/exe", NULL);
#endif
    if (path == NULL) return -1;
    slash = strrchr(path, '/');
    if (slash != NULL && strlen(path) < out_size) {
        *slash = '\0';
        snprintf(out, out_size, "%s", path);
        result = 0;
    }
    free(path);
    return result;
}

static int has_settings(const char *folder)
{
    char path[MAX_PATH_LEN];
    return path_join(path, sizeof(path), folder, "settings.json") == 0 && path_exists(path);
}

/* The settings incoming is installed with: those of this very copy, else a known place. */
static int find_default_settings(char *out, size_t out_size)
{
    static const char *const folders[] = {
        "/opt/homebrew/share/incoming/config", "/usr/local/share/incoming/config",
        "/home/linuxbrew/.linuxbrew/share/incoming/config", "/usr/share/incoming/config",
    };
    char program[MAX_PATH_LEN];
    size_t i;

    if (program_folder(program, sizeof(program)) == 0) {
        char *slash = strrchr(program, '/');
        /* Next to the program in the tar.gz and the source tree. */
        if (path_join(out, out_size, program, "config") == 0 && has_settings(out)) return 0;
        if (slash != NULL) {
            *slash = '\0';
            if (path_join(out, out_size, program, "share/incoming/config") == 0 && has_settings(out)) return 0;
        }
    }
    for (i = 0; i < sizeof(folders) / sizeof(folders[0]); i++) {
        if (!has_settings(folders[i])) continue;
        snprintf(out, out_size, "%s", folders[i]);
        return 0;
    }
    return -1;
}

static void print_copy_commands(const char *folder)
{
    fprintf(stderr, "  mkdir -p ~/.config/incoming\n  cp -Rn \"%s\"/* ~/.config/incoming/\n", folder);
}

/* There is no settings.json to show or change, so say where to get one. */
void suggest_example_settings(void)
{
    char folder[MAX_PATH_LEN];

    if (find_default_settings(folder, sizeof(folder)) != 0) return;
    fprintf(stderr, "Copy the default settings first:\n");
    print_copy_commands(folder);
}

/* Say that a run does without a settings.json, and how to get one. */
void announce_default_settings(const Config *config)
{
    if (config->defaults_dir[0] == '\0') return;
    log_message("INFO", "No settings.json in ~/.config/incoming; using the default settings");
    fprintf(stderr, "To change them, copy them to your home folder first:\n");
    print_copy_commands(config->defaults_dir);
}

/*
 * The file a path in the settings stands for: a relative one starts at the home
 * folder. Without a settings.json, files missing there are the installed ones.
 */
int resolve_config_path(const Config *config, const char *path, char *out, size_t out_size)
{
    static const char settings_folder[] = ".config/incoming/";
    const char *home = getenv("HOME");
    int written;

    if (path[0] == '/') {
        written = snprintf(out, out_size, "%s", path);
        return written >= 0 && (size_t)written < out_size ? 0 : -1;
    }
    if (path_join(out, out_size, home == NULL ? "" : home, path) != 0) return -1;
    if (config->defaults_dir[0] == '\0' || path_exists(out) ||
        strncmp(path, settings_folder, strlen(settings_folder)) != 0) return 0;
    return path_join(out, out_size, config->defaults_dir, path + strlen(settings_folder));
}

int load_config(Config *config)
{
    const char *home = getenv("HOME");
    char settings_path[MAX_PATH_LEN];
    char defaults_dir[MAX_PATH_LEN] = "";
    JsonValue *json = NULL;
    if (home == NULL || home[0] == '\0') {
        log_message("ERROR", "HOME environment variable is not set");
        return -1;
    }
    if (snprintf(settings_path, sizeof(settings_path), "%s/.config/incoming/settings.json", home) >=
        (int)sizeof(settings_path)) {
        log_message("ERROR", "Settings file path is too long");
        return -1;
    }
    /* A settings.json that is there but damaged stays an error: its values were meant to count. */
    if (!path_exists(settings_path) && errno == ENOENT &&
        find_default_settings(defaults_dir, sizeof(defaults_dir)) == 0 &&
        path_join(settings_path, sizeof(settings_path), defaults_dir, "settings.json") != 0) {
        log_message("ERROR", "Settings file path is too long");
        return -1;
    }
    if (read_json_file(settings_path, &json) != 0) return -1;
    memset(config, 0, sizeof(*config));
    snprintf(config->defaults_dir, sizeof(config->defaults_dir), "%s", defaults_dir);
    if (setting_string(json, "src_dir_path", config->src_dir, sizeof(config->src_dir)) != 0 ||
        setting_string(json, "dst_dir_path", config->dst_dir, sizeof(config->dst_dir)) != 0 ||
        setting_string(json, "default_preset_path", config->default_preset, sizeof(config->default_preset)) != 0) {
        json_free(json);
        log_message("ERROR", "Required setting is missing from %s", settings_path);
        return -1;
    }
    config->image_enabled = 1;
    config->video_enabled = 1;
    config->archive_enabled = 1;
    config->hw_decode = 1;
    snprintf(config->video_parallel_mode, sizeof(config->video_parallel_mode), "auto");
    config->video_jobs = 2;
    config->video_encode_engines = 0;
    config->video_jobs_per_engine = 3;
    config->video_max_jobs = 8;
    config->process_hidden = 1;
    config->keep_original_if_larger = 1;
    set_extensions(config->image_ext, sizeof(config->image_ext), DEFAULT_IMAGE_INPUTS);
    set_extensions(config->video_ext, sizeof(config->video_ext), DEFAULT_VIDEO_INPUTS);
    snprintf(config->output_image_ext, sizeof(config->output_image_ext), ".jpg");
    snprintf(config->output_video_ext, sizeof(config->output_video_ext), ".mp4");
    config->output_quality = 85;
    config->remove_all_exif = setting_bool(json, "remove_all_exif_data", 0);
    config->remove_gps_exif = setting_bool(json, "remove_only_gps_exif_data", 0);
    snprintf(config->log_filename, sizeof(config->log_filename), "ic_log.log");
    setting_string_in_object(json, "logging", "log_filename",
                             config->log_filename, sizeof(config->log_filename));
    setting_string_in_object(json, "logging", "custom_log_file_path",
                             config->custom_log_file_path,
                             sizeof(config->custom_log_file_path));
    config->create_log_dst_dir = setting_bool(json, "create_log_dst_dir_toggle", 1);
    json_free(json);
    return 0;
}
