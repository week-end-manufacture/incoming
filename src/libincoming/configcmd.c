#include "common.h"
#include "configcmd.h"
#include "config.h"
#include "encode.h"
#include "files.h"
#include "json.h"
#include "jsonedit.h"
#include "paths.h"
#include "process.h"
#include "settings.h"
#include <sys/file.h>

#define EXIT_USAGE 2

typedef struct {
    char path[MAX_PATH_LEN]; /* empty: not loaded */
    char *text;
    JsonValue *root;
} Document;

/* The files of a run, the last to be read first: its values win. */
enum { USER_PRESET, DEFAULT_PRESET, SETTINGS, DOCUMENT_COUNT };

typedef struct {
    Document documents[DOCUMENT_COUNT];
} Files;

/* ---- reading ------------------------------------------------------------- */

static void free_document(Document *document)
{
    free(document->text);
    json_free(document->root);
    memset(document, 0, sizeof(*document));
}

static void free_files(Files *files)
{
    int i;
    for (i = 0; i < DOCUMENT_COUNT; i++) free_document(&files->documents[i]);
}

/* Take over text as the document's contents. Returns -1 and keeps nothing when it is not an object. */
static int parse_document(Document *document, char *text)
{
    char error[128];
    JsonValue *root = json_parse(text, error, sizeof(error));

    if (root == NULL) {
        fprintf(stderr, "'%s' is not valid JSON (%s)\n", document->path, error);
    } else if (root->type != JSON_OBJECT) {
        fprintf(stderr, "'%s' must hold settings in { }\n", document->path);
        json_free(root);
        root = NULL;
    }
    if (root == NULL) {
        free(text);
        return -1;
    }
    free(document->text);
    json_free(document->root);
    document->text = text;
    document->root = root;
    return 0;
}

static int load_document(Document *document, const char *path)
{
    struct stat info;
    char *text = NULL;

    snprintf(document->path, sizeof(document->path), "%s", path);
    if (read_file(path, &text) != 0) return -1;
    /* Text after a NUL byte would be lost when the file is written again. */
    if (stat(path, &info) != 0 || (off_t)strlen(text) != info.st_size) {
        fprintf(stderr, "'%s' is not a text file, or it is being changed\n", path);
        free(text);
        return -1;
    }
    return parse_document(document, text);
}

static int load_settings_file(Files *files)
{
    char path[MAX_PATH_LEN];

    if (path_join(path, sizeof(path), getenv("HOME"), ".config/incoming/settings.json") != 0) {
        fprintf(stderr, "Settings file path is too long\n");
        return -1;
    }
    if (load_document(&files->documents[SETTINGS], path) == 0) return 0;
    if (!path_exists(path)) suggest_example_settings();
    return -1;
}

/* Load the preset a run would use and, with -p NAME, that one as well. */
static int load_presets(Files *files, const char *user_preset)
{
    static const char preset_key[] = "default_preset_path";
    const Setting *setting = find_setting(preset_key);
    const JsonValue *member = setting_member(setting, files->documents[SETTINGS].root);
    char value[SETTING_SIZE];
    char path[MAX_PATH_LEN];
    const char *home = getenv("HOME");

    if (member == NULL || read_setting(setting, member, value, sizeof(value)) != 0) {
        fprintf(stderr, "%s is missing from '%s'; set it with: incoming config set %s PATH\n",
                preset_key, files->documents[SETTINGS].path, preset_key);
        return -1;
    }
    if ((size_t)snprintf(path, sizeof(path), "%s%s%s", value[0] == '/' ? "" : home,
                         value[0] == '/' ? "" : "/", value) >= sizeof(path)) {
        fprintf(stderr, "Default preset path is too long\n");
        return -1;
    }
    if (load_document(&files->documents[DEFAULT_PRESET], path) != 0) return -1;
    if (user_preset == NULL) return 0;
    if ((size_t)snprintf(path, sizeof(path), "%s/.config/incoming/preset/%s.json", home, user_preset) >=
        sizeof(path)) {
        fprintf(stderr, "User preset path is too long\n");
        return -1;
    }
    return load_document(&files->documents[USER_PRESET], path);
}

/* The file a change of this setting goes to. */
static Document *target_document(Files *files, const Setting *setting)
{
    if (setting->file == FILE_SETTINGS) return &files->documents[SETTINGS];
    return &files->documents[files->documents[USER_PRESET].root != NULL ? USER_PRESET : DEFAULT_PRESET];
}

/* ---- the value a run would use ------------------------------------------- */

typedef struct {
    char value[SETTING_SIZE];
    int is_default;            /* no file has a usable value */
    const Document *invalid;   /* a file whose value is ignored, or NULL */
} Effective;

/*
 * Whether a run looks for a setting in documents[index]. Mirrors
 * load_config() and apply_preset_file(): a preset chosen with -p is read after
 * the default one, which is read after settings.json.
 */
static int is_read_from(const Files *files, const Setting *setting, int index)
{
    const JsonValue *user_preset = files->documents[USER_PRESET].root;
    int top = user_preset != NULL ? USER_PRESET : DEFAULT_PRESET;

    if (files->documents[index].root == NULL) return 0;
    if (setting->file == FILE_SETTINGS) return index == SETTINGS;
    if (index == SETTINGS) return strstr(setting->key, "_exif_data") != NULL;
    /* A preset without output_ext means .jpg, whatever the default preset says. */
    if (strcmp(setting->key, "output_ext") == 0) return index == top;
    /* The "ffmpeg" settings come from one file, not from a mix of both. */
    if (strcmp(setting_group(setting), "ffmpeg") == 0 && user_preset != NULL) {
        int from_user = has_encode_settings(user_preset) ||
                        json_find(user_preset, "HandBrake_presets_path") != NULL ||
                        !has_encode_settings(files->documents[DEFAULT_PRESET].root);
        return index == (from_user ? USER_PRESET : DEFAULT_PRESET);
    }
    return 1;
}

static void find_effective(const Files *files, const Setting *setting, Effective *effective)
{
    int index;

    effective->is_default = 0;
    effective->invalid = NULL;
    for (index = 0; index < DOCUMENT_COUNT; index++) {
        const Document *document = &files->documents[index];
        const JsonValue *member;

        if (!is_read_from(files, setting, index)) continue;
        member = setting_member(setting, document->root);
        if (member == NULL && strcmp(setting->key, "hardware_decoding") == 0) {
            member = json_find(document->root, "HandBrake_hw_decoding");
        }
        if (member == NULL) continue;
        if (read_setting(setting, member, effective->value, sizeof(effective->value)) == 0) return;
        if (effective->invalid == NULL) effective->invalid = document;
    }
    effective->is_default = 1;
    snprintf(effective->value, sizeof(effective->value), "%s", setting->fallback);
    if (strcmp(setting->key, "software_quality") == 0 || strcmp(setting->key, "software_speed") == 0) {
        /* These defaults depend on the format. */
        Effective codec;
        EncodeSettings defaults;
        find_effective(files, find_setting("ffmpeg.codec"), &codec);
        if (codec.value[0] == '\0') return;
        use_software_encoder(&defaults, software_encoder_for(codec.value));
        if (strcmp(setting->key, "software_speed") == 0) {
            snprintf(effective->value, sizeof(effective->value), "%s", defaults.speed);
        } else {
            snprintf(effective->value, sizeof(effective->value), "%g", defaults.quality);
        }
    }
}

static int effective_is(const Files *files, const char *name, const char *value)
{
    Effective effective;
    find_effective(files, find_setting(name), &effective);
    return strcmp(effective.value, value) == 0;
}

static void warn_invalid(const Setting *setting, const Effective *effective)
{
    char name[128];
    char accepts[256];

    if (effective->invalid == NULL) return;
    setting_name(setting, name, sizeof(name));
    setting_accepts(setting, accepts, sizeof(accepts));
    fprintf(stderr, "Warning: %s in '%s' is not valid; it must be %s\n", name, effective->invalid->path, accepts);
}

/* ---- writing --------------------------------------------------------------- */

/* Put text at path in one step: a crash or a full disk leaves the old file, never half of one. */
static int replace_file(const char *path, const char *text, const struct stat *like)
{
    char temporary[MAX_PATH_LEN];
    size_t length = strlen(text);
    size_t offset = 0;
    int failed = 0;
    int fd;

    if ((size_t)snprintf(temporary, sizeof(temporary), "%s.XXXXXX", path) >= sizeof(temporary)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    fd = mkstemp(temporary);
    if (fd < 0) return -1;
    if (fchown(fd, like->st_uid, like->st_gid) != 0 || fchmod(fd, like->st_mode & 0777) != 0) {
        /* Not every user and file system can keep these; then it is readable by its owner only. */
    }
    while (!failed && offset < length) {
        ssize_t written = write(fd, text + offset, length - offset);
        if (written > 0) offset += (size_t)written;
        else if (written == 0 || errno != EINTR) failed = written == 0 ? EIO : errno;
    }
    if (!failed && fsync(fd) != 0 && errno != EINVAL && errno != ENOTSUP) failed = errno;
    if (close(fd) != 0 && !failed) failed = errno;
    if (!failed && rename(temporary, path) != 0) failed = errno;
    if (failed) {
        unlink(temporary);
        errno = failed;
        return -1;
    }
    return 0;
}

/*
 * Write a changed document, keeping the version before it as "<file>.bak". A
 * link is followed, so settings kept elsewhere (dotfiles) stay a link. backup
 * is set to the path of the copy.
 */
static int save_document(const Document *document, const char *text, char *backup, size_t backup_size)
{
    char *path = realpath(document->path, NULL);
    struct stat info;
    int result = -1;

    if (path == NULL || stat(path, &info) != 0 || access(path, W_OK) != 0) {
        fprintf(stderr, "Unable to change '%s': %s\n", document->path, strerror(errno));
    } else if ((size_t)snprintf(backup, backup_size, "%s.bak", path) >= backup_size) {
        fprintf(stderr, "Unable to change '%s': the path is too long\n", document->path);
    } else if (replace_file(backup, document->text, &info) != 0) {
        fprintf(stderr, "Nothing changed: unable to write the backup '%s': %s\n", backup, strerror(errno));
    } else if (replace_file(path, text, &info) != 0) {
        fprintf(stderr, "Nothing changed: unable to write '%s': %s\n", path, strerror(errno));
    } else {
        char *slash = strrchr(path, '/');
        int folder;
        slash[slash == path] = '\0';
        folder = open(path, O_RDONLY);
        if (folder >= 0) {
            fsync(folder); /* so that the new name survives a power failure */
            close(folder);
        }
        result = 0;
    }
    free(path);
    return result;
}

/*
 * Let one "config set" at a time read and write, so that none undoes another.
 * The folder itself is locked, which leaves no lock file behind. File systems
 * without locks are used without one.
 */
static int lock_settings(void)
{
    char path[MAX_PATH_LEN];
    int fd;

    if (path_join(path, sizeof(path), getenv("HOME"), ".config/incoming") != 0) return -1;
    fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    while (flock(fd, LOCK_EX) != 0 && errno == EINTR) {
    }
    return fd;
}

/* The text of root with key added to the object named by section, which is created when missing. */
static char *insert_setting(const Document *document, const Setting *setting, const char *literal)
{
    const JsonValue *object = document->root;
    const char *rest = setting->section;
    char *member = duplicate_string(literal);
    const char *key = setting->key;
    char names[2][64];
    int missing = 0;
    char *text;

    /* Go down as far as the objects exist, wherever the program would find them. */
    while (*rest != '\0') {
        size_t length = strcspn(rest, ".");
        const JsonValue *next;
        snprintf(names[missing], sizeof(names[missing]), "%.*s", (int)length, rest);
        rest += length + (rest[length] == '.');
        next = json_find(document->root, names[missing]);
        if (next == NULL) {
            missing++;
        } else if (next->type != JSON_OBJECT) {
            fprintf(stderr, "\"%s\" in '%s' must hold settings in { }\n", names[missing], document->path);
            free(member);
            return NULL;
        } else {
            object = next;
            missing = 0;
        }
    }
    while (missing > 0) {
        char *quoted = json_quote(key);
        size_t size = strlen(quoted) + strlen(member) + 4;
        char *wrapped = malloc(size);
        if (wrapped == NULL) {
            perror("malloc");
            exit(EXIT_FAILURE);
        }
        snprintf(wrapped, size, "{%s:%s}", quoted, member);
        free(quoted);
        free(member);
        member = wrapped;
        key = names[--missing];
    }
    text = json_insert_member(document->text, object, key, member);
    free(member);
    return text;
}

/*
 * Whether two versions of a file mean the same to the program, except for one
 * setting. Checked before saving, so an unusual file is refused, not damaged.
 */
static int others_unchanged(const JsonValue *before, const JsonValue *after, const Setting *changed)
{
    size_t i;

    for (i = 0; i < settings_count; i++) {
        const Setting *setting = &settings_table[i];
        const JsonValue *old_member = setting_member(setting, before);
        const JsonValue *new_member = setting_member(setting, after);
        char old_value[SETTING_SIZE] = "";
        char new_value[SETTING_SIZE] = "";
        int old_result, new_result;

        if (setting == changed) continue;
        if ((old_member == NULL) != (new_member == NULL)) return 0;
        if (old_member == NULL) continue;
        old_result = read_setting(setting, old_member, old_value, sizeof(old_value));
        new_result = read_setting(setting, new_member, new_value, sizeof(new_value));
        if (old_result != new_result || (old_result == 0 && strcmp(old_value, new_value) != 0)) return 0;
    }
    return 1;
}

/* ---- commands -------------------------------------------------------------- */

static void print_config_usage(FILE *out)
{
    fputs("Usage: incoming config <command> [-p PRESET]\n"
          "  list               Show every setting, its value and what it accepts\n"
          "  get KEY            Print the value a run would use\n"
          "  set KEY VALUE      Change a setting\n"
          "  unset KEY          Go back to the default of a setting\n"
          "\n"
          "  -p, --user_preset NAME   Use ~/.config/incoming/preset/NAME.json, as for a run\n"
          "\n"
          "Examples:\n"
          "  incoming config set output_quality 90\n"
          "  incoming config set video_engine ffmpeg\n"
          "  incoming config set src_dir_path \"/Users/you/My Photos\"\n"
          "\n"
          "Only the named setting changes; the rest of the file stays as it is, and the\n"
          "previous version is kept next to it as a .bak file.\n", out);
}

/* A value on one line of a table: text from a file must not control the terminal. */
static void print_padded(const char *text, int width)
{
    int columns = 0;

    for (; *text != '\0'; text++) {
        unsigned char c = (unsigned char)*text;
        putchar(c < 0x20 || c == 0x7F ? '?' : c);
        if ((c & 0xC0) != 0x80) columns++;
    }
    for (; columns < width; columns++) putchar(' ');
}

static void list_settings(const Files *files, SettingFile file)
{
    size_t i;

    for (i = 0; i < settings_count; i++) {
        const Setting *setting = &settings_table[i];
        Effective effective;
        char name[128];
        char accepts[256];
        char shown[SETTING_SIZE + 16];

        if (setting->file != file) continue;
        find_effective(files, setting, &effective);
        setting_name(setting, name, sizeof(name));
        setting_accepts(setting, accepts, sizeof(accepts));
        snprintf(shown, sizeof(shown), "%s%s", effective.value[0] == '\0' ? "(empty)" : effective.value,
                 effective.is_default && effective.value[0] != '\0' ? " (default)" : "");
        printf("  ");
        print_padded(name, 34);
        print_padded(shown, 18);
        printf("  %s", setting->help);
        if (setting->type != VALUE_BOOL && setting->type != VALUE_PATH && setting->type != VALUE_LOG_PATH &&
            setting->type != VALUE_JSON_PATH) printf(" (%s)", accepts);
        putchar('\n');
    }
}

static void warn_all_invalid(const Files *files, int with_presets)
{
    size_t i;

    fflush(stdout);
    for (i = 0; i < settings_count; i++) {
        Effective effective;
        if (settings_table[i].file == FILE_PRESET && !with_presets) continue;
        find_effective(files, &settings_table[i], &effective);
        warn_invalid(&settings_table[i], &effective);
    }
}

static int command_list(Files *files, const char *user_preset)
{
    int presets;

    if (load_settings_file(files) != 0) return EXIT_FAILURE;
    printf("%s\n", files->documents[SETTINGS].path);
    list_settings(files, FILE_SETTINGS);
    fflush(stdout);
    presets = load_presets(files, user_preset) == 0;
    if (presets) {
        printf("\n%s\n", files->documents[DEFAULT_PRESET].path);
        if (user_preset != NULL) printf("%s\n", files->documents[USER_PRESET].path);
        list_settings(files, FILE_PRESET);
        if (effective_is(files, "ffmpeg.codec", "")) {
            printf("\nThe other ffmpeg settings are used once ffmpeg.codec is set.\n");
        }
    }
    warn_all_invalid(files, presets);
    return presets ? EXIT_SUCCESS : EXIT_FAILURE;
}

static int command_get(Files *files, const Setting *setting)
{
    Effective effective;

    find_effective(files, setting, &effective);
    puts(effective.value);
    fflush(stdout);
    warn_invalid(setting, &effective);
    return EXIT_SUCCESS;
}

/* Say so when a change will not do what its name promises. */
static void print_notes(const Files *files, const Setting *setting)
{
    const char *key = setting->key;
    const char *group = setting_group(setting);
    Effective effective;

    find_effective(files, setting, &effective);
    if (strcmp(key, "src_dir_path") == 0 && effective.value[0] != '\0' && access(effective.value, F_OK) != 0) {
        printf("Note: '%s' does not exist at the moment\n", effective.value);
    }
    if (strcmp(key, "video_engine") == 0) {
        if (strcmp(effective.value, "handbrake") == 0 && !program_on_path("HandBrakeCLI")) {
            printf("Note: HandBrakeCLI is not installed\n");
        } else if (strcmp(effective.value, "ffmpeg") == 0 &&
                   !(program_on_path("ffmpeg") && program_on_path("ffprobe"))) {
            printf("Note: ffmpeg and ffprobe are not both installed\n");
        }
    }
    if (strcmp(group, "ffmpeg") == 0) {
        if (effective_is(files, "ffmpeg.codec", "")) {
            printf("Note: the ffmpeg settings are used once ffmpeg.codec is set\n");
        } else if (!effective_is(files, "video_engine", "ffmpeg")) {
            printf("Note: used when video_engine is ffmpeg; it is handbrake\n");
        }
    }
    if (strcmp(key, "codec") == 0 || strcmp(key, "software_speed") == 0) {
        Effective speed;
        int by_number;
        find_effective(files, find_setting("ffmpeg.software_speed"), &speed);
        by_number = speed.value[0] >= '0' && speed.value[0] <= '9';
        if (effective_is(files, "ffmpeg.codec", "av1") && !by_number) {
            printf("Note: av1 needs a number as ffmpeg.software_speed, not %s; 8 is usual, with "
                   "ffmpeg.software_quality 30\n", speed.value);
        } else if (!effective_is(files, "ffmpeg.codec", "av1") && by_number) {
            printf("Note: ffmpeg.software_speed %s is meant for av1; fast is usual for h264 and h265\n",
                   speed.value);
        }
    }
    if (strcmp(group, "parallel_encoding") == 0) {
        const char *needed = strcmp(key, "jobs") == 0 ? "fixed" :
                             strcmp(key, "encode_engines") == 0 || strcmp(key, "jobs_per_engine") == 0 ? "auto" : NULL;
        if (needed != NULL && !effective_is(files, "parallel_encoding.mode", needed)) {
            printf("Note: used when parallel_encoding.mode is %s\n", needed);
        }
    }
    if (strcmp(key, "remove_only_gps_exif_data") == 0 && strcmp(effective.value, "true") == 0) {
        if (effective_is(files, "remove_all_exif_data", "true")) {
            printf("Note: remove_all_exif_data is on and removes everything\n");
        } else if (!program_on_path("exiftool")) {
            printf("Note: exiftool is not installed; without it all metadata is removed\n");
        }
    }
}

/* Give a setting a new value, or with value NULL its default. */
static int change_setting(Files *files, const Setting *setting, const char *value)
{
    Document *document = target_document(files, setting);
    Document changed = {0};
    Effective before, after;
    const JsonValue *member = setting_member(setting, document->root);
    char current[SETTING_SIZE];
    char name[128];
    char backup[MAX_PATH_LEN];
    char *text = NULL;
    int result = EXIT_FAILURE;

    setting_name(setting, name, sizeof(name));
    find_effective(files, setting, &before);
    /* A run needs these three in the file, so they get their default instead of going. */
    if (value == NULL && setting->file == FILE_SETTINGS && setting->section[0] == '\0') value = setting->fallback;
    if (value != NULL) {
        char *literal = setting_literal(setting, value);
        int same = member != NULL && read_setting(setting, member, current, sizeof(current)) == 0 &&
                   strcmp(current, value) == 0 &&
                   (setting->type == VALUE_BOOL ? member->type == JSON_BOOL : 1);
        if (same) {
            printf("%s is already %s\n", name, value[0] == '\0' ? "empty" : value);
            free(literal);
            return EXIT_SUCCESS;
        }
        text = member != NULL ? json_replace_value(document->text, member, literal) :
                                insert_setting(document, setting, literal);
        free(literal);
        if (text == NULL) return EXIT_FAILURE;
    } else {
        /* Every copy, and the older name: else one of them would come into use. */
        snprintf(changed.path, sizeof(changed.path), "%s", document->path);
        if (parse_document(&changed, duplicate_string(document->text)) != 0) return EXIT_FAILURE;
        for (;;) {
            member = setting_member(setting, changed.root);
            if (member == NULL && strcmp(setting->key, "hardware_decoding") == 0) {
                member = json_find(changed.root, "HandBrake_hw_decoding");
            }
            if (member == NULL) break;
            if (parse_document(&changed, json_remove_member(changed.text, changed.root, member)) != 0) {
                free_document(&changed);
                return EXIT_FAILURE;
            }
        }
        if (strcmp(changed.text, document->text) == 0) {
            printf("%s is not set; %s applies\n", name, before.value[0] == '\0' ? "nothing" : before.value);
            free_document(&changed);
            return EXIT_SUCCESS;
        }
        text = duplicate_string(changed.text);
        free_document(&changed);
    }

    /* Read the result back before it replaces anything. */
    snprintf(changed.path, sizeof(changed.path), "%s", document->path);
    if (parse_document(&changed, text) != 0) return EXIT_FAILURE;
    member = setting_member(setting, changed.root);
    if ((value == NULL ? member != NULL : member == NULL ||
         read_setting(setting, member, current, sizeof(current)) != 0 || strcmp(current, value) != 0) ||
        !others_unchanged(document->root, changed.root, setting)) {
        fprintf(stderr, "Nothing changed: '%s' has an unusual layout; change %s in an editor\n",
                document->path, name);
    } else if (save_document(document, changed.text, backup, sizeof(backup)) == 0) {
        Document old = *document;
        *document = changed;
        changed = old;
        find_effective(files, setting, &after);
        printf("%s: %s -> %s\n", name, before.value[0] == '\0' ? "(empty)" : before.value,
               after.value[0] == '\0' ? "(empty)" : after.value);
        printf("Saved in %s\nPrevious version: %s\n", document->path, backup);
        print_notes(files, setting);
        result = EXIT_SUCCESS;
    }
    free_document(&changed);
    return result;
}

/* A setting by name; an unknown one is reported. */
static const Setting *require_setting(const char *name)
{
    const Setting *setting = find_setting(name);

    if (setting != NULL) return setting;
    fprintf(stderr, "There is no setting '%s'; see: incoming config list\n", name);
    suggest_settings(name);
    return NULL;
}

int run_config_command(int argc, char **argv)
{
    const char *words[4];
    const char *home = getenv("HOME");
    const char *user_preset = NULL;
    const char *command;
    const Setting *setting;
    char value[SETTING_SIZE];
    Files files;
    int count = 0;
    int options = 1;
    int lock = -1;
    int result;
    int changes;
    int i;

    for (i = 0; i < argc; i++) {
        if (options && strcmp(argv[i], "--") == 0) {
            options = 0;
        } else if (options && (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0 ||
                               (count == 0 && strcmp(argv[i], "help") == 0))) {
            print_config_usage(stdout);
            return EXIT_SUCCESS;
        } else if (options && (strcmp(argv[i], "-p") == 0 || strcmp(argv[i], "--user_preset") == 0)) {
            if (++i == argc) {
                fprintf(stderr, "%s needs the name of a preset\n", argv[i - 1]);
                return EXIT_USAGE;
            }
            user_preset = argv[i];
        } else if (count < 4) {
            words[count++] = argv[i];
        }
    }
    command = count == 0 ? "list" : words[0];
    changes = strcmp(command, "set") == 0 || strcmp(command, "unset") == 0;
    if (home == NULL || home[0] == '\0') {
        fprintf(stderr, "HOME environment variable is not set\n");
        return EXIT_FAILURE;
    }
    if (user_preset != NULL && (user_preset[0] == '\0' || strchr(user_preset, '/') != NULL)) {
        fprintf(stderr, "-p takes the name of a preset in ~/.config/incoming/preset, without .json\n");
        return EXIT_USAGE;
    }
    memset(&files, 0, sizeof(files));
    if (strcmp(command, "list") == 0 && count <= 1) {
        result = command_list(&files, user_preset);
        free_files(&files);
        return result;
    }
    if (!changes && strcmp(command, "get") != 0) {
        if (strcmp(command, "list") != 0) fprintf(stderr, "There is no command 'config %s'\n\n", command);
        print_config_usage(stderr);
        return EXIT_USAGE;
    }
    if (count < 2) {
        fprintf(stderr, "Name a setting: incoming config %s KEY%s\n", command,
                strcmp(command, "set") == 0 ? " VALUE" : "");
        return EXIT_USAGE;
    }
    setting = require_setting(words[1]);
    if (setting == NULL) return EXIT_USAGE;
    if (strcmp(command, "set") == 0) {
        char error[MAX_PATH_LEN + 512];
        if (count == 2) {
            setting_accepts(setting, error, sizeof(error));
            fprintf(stderr, "Give %s a value: %s\n", words[1], error);
            return EXIT_USAGE;
        }
        if (count > 3) {
            fprintf(stderr, "Too many values; put one that has spaces in quotes\n");
            return EXIT_USAGE;
        }
        if (parse_setting(setting, words[2], value, sizeof(value), error, sizeof(error)) != 0) {
            fprintf(stderr, "Nothing changed: %s: %s\n", words[1], error);
            return EXIT_USAGE;
        }
    } else if (count > 2) {
        fprintf(stderr, "'config %s' takes one setting\n", command);
        return EXIT_USAGE;
    }
    if (changes && setting->file == FILE_SETTINGS && user_preset != NULL) {
        fprintf(stderr, "%s is in settings.json, not in a preset; leave out -p\n", words[1]);
        return EXIT_USAGE;
    }

    if (strcmp(command, "unset") == 0 && strcmp(setting->key, "default_preset_path") == 0) {
        char error[MAX_PATH_LEN + 512];
        if (parse_setting(setting, setting->fallback, value, sizeof(value), error, sizeof(error)) != 0) {
            fprintf(stderr, "Nothing changed: %s: %s\n", words[1], error);
            return EXIT_FAILURE;
        }
    }

    if (changes) lock = lock_settings();
    if (load_settings_file(&files) != 0 ||
        (setting->file == FILE_PRESET && load_presets(&files, user_preset) != 0)) result = EXIT_FAILURE;
    else if (!changes) result = command_get(&files, setting);
    else result = change_setting(&files, setting, strcmp(command, "set") == 0 ? value : NULL);
    if (lock >= 0) close(lock);
    free_files(&files);
    return result;
}
