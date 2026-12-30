#include "common.h"
#include "items.h"
#include "archive.h"
#include "files.h"
#include "image.h"
#include "log.h"
#include "paths.h"
#include "process.h"

dev_t excluded_dir_dev;
ino_t excluded_dir_ino;
int excluded_dir_set;

static int extension_in_list(const char *extension, const char *list)
{
    char copy[MAX_PATH_LEN];
    char *token;
    char *save = NULL;

    snprintf(copy, sizeof(copy), "%s", list);
    for (token = strtok_r(copy, ",", &save); token != NULL; token = strtok_r(NULL, ",", &save)) {
        if (strcasecmp(extension, token) == 0) {
            return 1;
        }
    }
    return 0;
}

static Kind classify(const char *path, const Config *config)
{
    const char *extension = extension_of(path);

    if (extension_in_list(extension, config->video_ext)) return KIND_VIDEO;
    if (extension_in_list(extension, config->image_ext)) {
        /* A JPEG for every frame of an animation is of no use to anybody. */
        return is_animated_image(path) ? KIND_OTHER : KIND_IMAGE;
    }
    /* With archive processing off, archives are ordinary files and are copied as they are. */
    if (!config->archive_enabled) return KIND_OTHER;
    if (strcasecmp(extension, ".zip") == 0 || strcasecmp(extension, ".rar") == 0 ||
        strcasecmp(extension, ".7z") == 0) return KIND_ARCHIVE;
    return KIND_OTHER;
}

static void list_add(ItemList *list, const char *src_dir, const char *dst_dir,
                     const char *name, const char *src_path, const char *dst_path,
                     Kind kind, State state, off_t size)
{
    Item *item;
    if (list->count == list->capacity) {
        size_t next = list->capacity == 0 ? 64 : list->capacity * 2;
        Item *items = realloc(list->items, next * sizeof(*items));
        if (items == NULL) {
            perror("realloc");
            exit(EXIT_FAILURE);
        }
        list->items = items;
        list->capacity = next;
    }
    item = &list->items[list->count++];
    memset(item, 0, sizeof(*item));
    item->src_dir = duplicate_string(src_dir);
    item->dst_dir = duplicate_string(dst_dir);
    item->name = duplicate_string(name);
    item->extension = duplicate_string(extension_of(name));
    item->src_path = duplicate_string(src_path);
    item->dst_path = duplicate_string(dst_path);
    item->kind = kind;
    item->state = state;
    item->incoming_size = size;
    item->outgoing_size = 0;
}

/*
 * Add every file under source to list, mirrored under destination. The walk
 * uses its own stack instead of recursion, so a deeply nested tree (easy to
 * build inside an archive) cannot overflow the call stack. Sources and
 * destinations are pushed in pairs, destination first.
 */
static void scan_directory(const char *source, const char *destination,
                           const Config *config, ItemList *list)
{
    PathStack pending = {0};
    char source_path[MAX_PATH_LEN];
    char destination_path[MAX_PATH_LEN];
    struct stat info;

    path_stack_push(&pending, destination);
    path_stack_push(&pending, source);
    while (pending.count >= 2 && !terminate_requested) {
        char *current_source = pending.paths[--pending.count];
        char *current_destination = pending.paths[--pending.count];
        size_t first_child = pending.count;
        DIR *directory = opendir(current_source);
        struct dirent *entry;

        if (directory == NULL) {
            log_message("ERROR", "Unable to scan '%s': %s", current_source, strerror(errno));
            free(current_source);
            free(current_destination);
            continue;
        }
        while ((entry = readdir(directory)) != NULL) {
            if (terminate_requested) break;
            if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
            if (strncmp(entry->d_name, "._", 2) == 0) continue;
            if (!config->process_hidden && entry->d_name[0] == '.') continue;
            if (path_join(source_path, sizeof(source_path), current_source, entry->d_name) != 0 ||
                path_join(destination_path, sizeof(destination_path), current_destination,
                          entry->d_name) != 0) {
                log_message("ERROR", "Path is too long while scanning '%s'", current_source);
                continue;
            }
            if (lstat(source_path, &info) != 0) {
                log_message("WARNING", "Unable to inspect '%s': %s",
                            source_path, strerror(errno));
                continue;
            }
            if (S_ISDIR(info.st_mode)) {
                if (strncmp(entry->d_name, ".ic-extract-", 12) == 0) continue;
                if (excluded_dir_set && info.st_dev == excluded_dir_dev &&
                    info.st_ino == excluded_dir_ino) {
                    log_message("INFO", "Skipping destination directory inside source: '%s'",
                                source_path);
                    continue;
                }
                path_stack_push(&pending, destination_path);
                path_stack_push(&pending, source_path);
            } else if (S_ISREG(info.st_mode)) {
                if (strncmp(entry->d_name, ".ic-partial-", 12) == 0) continue;
                list_add(list, current_source, current_destination, entry->d_name, source_path,
                         destination_path, classify(source_path, config),
                         STATE_INCOMING, info.st_size);
            }
        }
        closedir(directory);
        /* Visit subdirectories in the order they were read (pairs stay intact). */
        path_stack_reverse(&pending, first_child);
        {
            size_t i;
            for (i = first_child; i + 1 < pending.count; i += 2) {
                char *swap = pending.paths[i];
                pending.paths[i] = pending.paths[i + 1];
                pending.paths[i + 1] = swap;
            }
        }
        free(current_source);
        free(current_destination);
    }
    path_stack_free(&pending);
}

void mark_outgoing(Item *item, const char *output_path, off_t size)
{
    item->state = STATE_OUTGOING;
    item->outgoing_size = size;
    item->outgoing_completed = 1;
    set_string(&item->dst_path, output_path);
}

/*
 * Remember the first error since forget_error() as the item's. Errors after a
 * request to stop come from stopping, so the file is unfinished, not failed.
 */
void keep_problem(Item *item)
{
    if (!terminate_requested && item->problem == NULL && first_error()[0] != '\0') {
        set_string(&item->problem, first_error());
    }
}

/*
 * Put the source itself at output_path, a MAX_PATH_LEN buffer with a path from
 * reserve_output_path(): moved when it is to go anyway, else copied.
 */
int use_original(Item *item, char *output_path, int unlink_sources)
{
    struct stat info;

    if (unlink_sources && move_file(item->src_path, output_path) == 0 &&
        lstat(output_path, &info) == 0) {
        /* Same volume: moved in place of copy + delete; nothing left to unlink. */
        mark_outgoing(item, output_path, info.st_size);
        item->state = STATE_DELETED;
        printf("✓ Moved: %s\n", item->src_path);
        fflush(stdout);
        log_file_only("INFO", "Moved source file '%s' to '%s'", item->src_path, output_path);
        return 0;
    }
    if (copy_file(item->src_path, output_path) != 0 ||
        require_regular_file(output_path, "copied output", &info) != 0) return -1;
    mark_outgoing(item, output_path, info.st_size);
    return 0;
}

/* Copy one file as it is, under its own name, or move it when its source is to go. */
int copy_item(Item *item, int unlink_sources)
{
    char output_path[MAX_PATH_LEN];

    if (mkdir_p(item->dst_dir) != 0) {
        log_message("ERROR", "Unable to create destination directory '%s': %s",
                    item->dst_dir, strerror(errno));
        return -1;
    }
    if (reserve_output_path(item->dst_path, output_path, sizeof(output_path)) != 0) {
        log_message("ERROR", "Output path is too long for '%s'", item->src_path);
        return -1;
    }
    return use_original(item, output_path, unlink_sources);
}

void free_items(ItemList *list)
{
    size_t i;
    for (i = 0; i < list->count; i++) {
        free(list->items[i].src_dir); free(list->items[i].dst_dir); free(list->items[i].name);
        free(list->items[i].extension); free(list->items[i].src_path); free(list->items[i].dst_path);
        free(list->items[i].change); free(list->items[i].problem);
    }
    free(list->items);
    memset(list, 0, sizeof(*list));
}

/* Drop items whose source is inside directory; returns how many of them came before index. */
static size_t remove_items_under(ItemList *list, const char *directory, size_t index)
{
    size_t length = strlen(directory);
    size_t read_index;
    size_t write_index = 0;
    size_t removed_before = 0;

    for (read_index = 0; read_index < list->count; read_index++) {
        Item *item = &list->items[read_index];
        if (strncmp(item->src_path, directory, length) == 0 && item->src_path[length] == '/') {
            free(item->src_dir); free(item->dst_dir); free(item->name);
            free(item->extension); free(item->src_path); free(item->dst_path);
            free(item->change); free(item->problem);
            if (read_index < index) removed_before++;
            continue;
        }
        if (write_index != read_index) list->items[write_index] = *item;
        write_index++;
    }
    list->count = write_index;
    return removed_before;
}

/*
 * Build the work list. Archives are extracted first (as the legacy version
 * did) so their contents are converted in the same run.
 */
void build_item_list(const Config *config, const char *source_parent,
                     const char *source_name, int source_is_dir, int extract,
                     ItemList *list, size_t *failures)
{
    size_t i;

    if (source_is_dir) {
        scan_directory(config->src_dir, config->dst_dir, config, list);
    } else {
        char destination_path[MAX_PATH_LEN];
        if (path_join(destination_path, sizeof(destination_path), config->dst_dir, source_name) != 0) {
            log_message("ERROR", "Destination path is too long for '%s'", config->src_dir);
            (*failures)++;
            return;
        }
        list_add(list, source_parent, config->dst_dir, source_name, config->src_dir,
                 destination_path, classify(config->src_dir, config),
                 STATE_INCOMING, 0);
        {
            struct stat info;
            if (stat(config->src_dir, &info) == 0) list->items[0].incoming_size = info.st_size;
        }
    }
    if (!extract || !config->archive_enabled) return;
    /*
     * Items found inside an extracted archive are appended to the list, so
     * archives inside archives are reached by the same loop, up to
     * MAX_ARCHIVE_DEPTH levels. Deeper ones, and any that fail to extract,
     * stay STATE_INCOMING and are copied as they are.
     */
    for (i = 0; i < list->count && !terminate_requested; i++) {
        char directory[MAX_PATH_LEN];
        char nested_destination[MAX_PATH_LEN];
        const char *base;
        int depth;
        size_t first_new;
        size_t j;

        if (list->items[i].kind != KIND_ARCHIVE || list->items[i].state != STATE_INCOMING) continue;
        depth = list->items[i].archive_depth;
        if (depth >= MAX_ARCHIVE_DEPTH) {
            log_message("WARNING", "Archive '%s' is nested more than %d levels deep; copying it as it is",
                        list->items[i].src_path, MAX_ARCHIVE_DEPTH);
            continue;
        }
        forget_error();
        if (extract_archive(&list->items[i], directory, sizeof(directory)) != 0) {
            keep_problem(&list->items[i]);
            (*failures)++;
            continue;
        }
        base = strrchr(directory, '/');
        if (path_join(nested_destination, sizeof(nested_destination), list->items[i].dst_dir,
                      base == NULL ? directory : base + 1) != 0) {
            log_message("ERROR", "Destination path is too long for '%s'", directory);
            keep_problem(&list->items[i]);
            (*failures)++;
            continue;
        }
        /* A folder left by an earlier run may already have been scanned. */
        i -= remove_items_under(list, directory, i);
        first_new = list->count;
        scan_directory(directory, nested_destination, config, list);
        for (j = first_new; j < list->count; j++) list->items[j].archive_depth = depth + 1;
    }
}

/*
 * Duration of a media file in seconds, read with ffprobe. Returns 0 on
 * success, 1 when ffprobe is not installed and -1 when the file has no
 * readable duration.
 */
static int media_duration(const char *path, double *seconds)
{
    char output[128];
    char *end;
    char *argv[] = {"ffprobe", "-v", "error", "-show_entries", "format=duration",
                    "-of", "default=noprint_wrappers=1:nokey=1", (char *)path, NULL};
    int status = run_capture(argv, output, sizeof(output));

    if (status == 127) return 1;
    if (status != 0) return -1;
    errno = 0;
    *seconds = strtod(output, &end);
    if (errno != 0 || end == output || *seconds <= 0.0) return -1;
    return 0;
}

/*
 * Before a source is deleted, check that its output is really there: not
 * empty, a copy of the same size, and for videos (when ffprobe is
 * installed) a duration within 3% or 2 seconds of the source.
 */
static int verify_output(const Item *item)
{
    struct stat info;

    if (lstat(item->dst_path, &info) != 0 || !S_ISREG(info.st_mode)) {
        log_message("ERROR", "Output '%s' is missing", item->dst_path);
        return -1;
    }
    if (info.st_size == 0 && item->incoming_size > 0) {
        log_message("ERROR", "Output '%s' is empty", item->dst_path);
        return -1;
    }
    if ((item->kind == KIND_OTHER || item->kind == KIND_ARCHIVE || item->output != OUTPUT_CONVERTED) &&
        info.st_size != item->incoming_size) {
        log_message("ERROR", "Copy '%s' is %lld bytes but its source is %lld bytes",
                    item->dst_path, (long long)info.st_size, (long long)item->incoming_size);
        return -1;
    }
    if (item->kind == KIND_VIDEO && item->output == OUTPUT_CONVERTED) {
        static int ffprobe_missing_reported;
        double source_seconds = 0.0;
        double output_seconds = 0.0;
        int source_result = media_duration(item->src_path, &source_seconds);
        int output_result;

        if (source_result == 1) {
            if (!ffprobe_missing_reported) {
                log_message("WARNING", "ffprobe is not installed; video durations are not checked before sources are deleted");
                ffprobe_missing_reported = 1;
            }
            return 0;
        }
        output_result = media_duration(item->dst_path, &output_seconds);
        if (output_result != 0) {
            log_message("ERROR", "Output '%s' has no readable duration", item->dst_path);
            return -1;
        }
        if (source_result == 0) {
            double difference = output_seconds - source_seconds;
            double allowed = source_seconds * 0.03;
            if (difference < 0) difference = -difference;
            if (allowed < 2.0) allowed = 2.0;
            if (difference > allowed) {
                log_message("ERROR", "Output '%s' lasts %.1f s but its source lasts %.1f s",
                            item->dst_path, output_seconds, source_seconds);
                return -1;
            }
        }
    }
    return 0;
}

/* Returns -1 when the source was kept because its output did not check out. */
int unlink_source_if_requested(Item *item, int unlink_sources)
{
    if (!unlink_sources || item->state != STATE_OUTGOING) return 0;
    if (verify_output(item) != 0) {
        log_message("ERROR", "Keeping source '%s' because its output did not pass the check",
                    item->src_path);
        return -1;
    }
    if (unlink(item->src_path) == 0) {
        item->state = STATE_DELETED;
        printf("✓ Unlinked successfully: %s\n", item->src_path);
        fflush(stdout);
        log_file_only("INFO", "Unlinked source file '%s'", item->src_path);
    } else {
        log_message("ERROR", "Unable to unlink source file '%s': %s",
                    item->src_path, strerror(errno));
    }
    return 0;
}
