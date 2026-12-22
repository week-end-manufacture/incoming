#if defined(__linux__)
#define _GNU_SOURCE
#elif defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>
#if defined(__APPLE__)
#include <copyfile.h>
#include <sys/sysctl.h>
#elif defined(__linux__)
#include <sched.h>
#include <sys/syscall.h>
#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE 1 /* <linux/fs.h>; older musl headers lack it */
#endif
#endif

#define INCOMING_VERSION "1.1.0"
#define INCOMING_VENDOR "Week End Manufacture"
#define INCOMING_HOMEPAGE "https://github.com/week-end-manufacture/incoming"
#define MAX_PATH_LEN 4096
#define MAX_VIDEO_JOBS 16
#define HANDBRAKE_ARGC 14
#define MAX_ARCHIVE_DEPTH 3

typedef enum { KIND_VIDEO, KIND_IMAGE, KIND_ARCHIVE, KIND_OTHER } Kind;
typedef enum { STATE_INCOMING, STATE_OUTGOING, STATE_UNZIPPED, STATE_DELETED, STATE_DUMMY } State;

typedef struct {
    char *src_dir;
    char *dst_dir;
    char *name;
    char *extension;
    char *src_path;
    char *dst_path;
    Kind kind;
    State state;
    off_t incoming_size;
    off_t outgoing_size;
    double processing_seconds;
    int outgoing_completed;
    int archive_depth;
} Item;

typedef struct {
    Item *items;
    size_t count;
    size_t capacity;
} ItemList;

typedef struct {
    char src_dir[MAX_PATH_LEN];
    char dst_dir[MAX_PATH_LEN];
    char default_preset[MAX_PATH_LEN];
    char handbrake_preset[MAX_PATH_LEN];
    char log_filename[MAX_PATH_LEN];
    char custom_log_file_path[MAX_PATH_LEN];
    char image_ext[MAX_PATH_LEN];
    char video_ext[MAX_PATH_LEN];
    char output_image_ext[32];
    char output_video_ext[32];
    int image_enabled;
    int video_enabled;
    int archive_enabled;
    int output_quality;
    int remove_all_exif;
    int remove_gps_exif;
    int use_handbrake;
    int handbrake_hw_decode;
    const char *encoder_fallback; /* software encoder used instead of VideoToolbox, or NULL */
    char video_parallel_mode[16];
    int video_jobs;
    int video_encode_engines;
    int video_jobs_per_engine;
    int video_max_jobs;
    int process_hidden;
    int create_log_dst_dir;
    int image_jobs;          /* 0: auto */
    int image_single_thread; /* set while images convert in parallel */
} Config;

typedef struct {
    char **slots;
    size_t count;
    size_t capacity;
} PathSet;

static FILE *log_file;
static volatile sig_atomic_t terminate_requested;
static volatile sig_atomic_t active_child = -1;
static volatile sig_atomic_t active_video_children[MAX_VIDEO_JOBS];
static PathSet reserved_outputs;
static dev_t excluded_dir_dev;
static ino_t excluded_dir_ino;
static int excluded_dir_set;

static void log_message(const char *level, const char *format, ...);
static int program_on_path(const char *name);

static void handle_termination_signal(int signal_number)
{
    size_t index;
    terminate_requested = signal_number;
    if (active_child > 0) {
        kill((pid_t)active_child, SIGTERM);
    }
    for (index = 0; index < MAX_VIDEO_JOBS; index++) {
        if (active_video_children[index] > 0) kill((pid_t)active_video_children[index], SIGTERM);
    }
}

static int install_signal_handlers(void)
{
    struct sigaction action;

    memset(&action, 0, sizeof(action));
    action.sa_handler = handle_termination_signal;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGTERM, &action, NULL) != 0 ||
        sigaction(SIGINT, &action, NULL) != 0) {
        log_message("ERROR", "Unable to install termination signal handlers: %s", strerror(errno));
        return -1;
    }
    return 0;
}

static void format_current_timestamp(char *out, size_t out_size)
{
    time_t now = time(NULL);
    struct tm tm_now;

    localtime_r(&now, &tm_now);
    strftime(out, out_size, "%Y-%m-%d %H:%M:%S", &tm_now);
}

static void log_message(const char *level, const char *format, ...)
{
    char timestamp[32];
    time_t now = time(NULL);
    struct tm tm_now;
    va_list args;

    localtime_r(&now, &tm_now);
    strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", &tm_now);
    va_start(args, format);
    vfprintf(stderr, format, args);
    fputc('\n', stderr);
    va_end(args);
    if (log_file != NULL) {
        fprintf(log_file, "[%s|%s|incoming] ", timestamp, level);
        va_start(args, format);
        vfprintf(log_file, format, args);
        fputc('\n', log_file);
        fflush(log_file);
        va_end(args);
    }
}

static void log_file_only(const char *level, const char *format, ...)
{
    char timestamp[32];
    time_t now;
    struct tm tm_now;
    va_list args;

    if (log_file == NULL) return;
    now = time(NULL);
    localtime_r(&now, &tm_now);
    strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", &tm_now);
    fprintf(log_file, "[%s|%s|incoming] ", timestamp, level);
    va_start(args, format);
    vfprintf(log_file, format, args);
    va_end(args);
    fputc('\n', log_file);
}

static int get_monotonic_time(struct timespec *out)
{
    if (clock_gettime(CLOCK_MONOTONIC, out) != 0) {
        log_message("ERROR", "Unable to read monotonic clock: %s", strerror(errno));
        return -1;
    }
    return 0;
}

static void format_elapsed_time(const struct timespec *started_at,
                                const struct timespec *completed_at,
                                char *out,
                                size_t out_size)
{
    time_t seconds = completed_at->tv_sec - started_at->tv_sec;

    if (completed_at->tv_nsec < started_at->tv_nsec) seconds--;
    if (seconds < 0) seconds = 0;
    snprintf(out, out_size, "%02lld:%02lld:%02lld",
             (long long)(seconds / 3600),
             (long long)((seconds % 3600) / 60),
             (long long)(seconds % 60));
}

static double elapsed_seconds(const struct timespec *started_at,
                              const struct timespec *completed_at)
{
    return (double)(completed_at->tv_sec - started_at->tv_sec) +
           (double)(completed_at->tv_nsec - started_at->tv_nsec) / 1000000000.0;
}

static char *duplicate_string(const char *value)
{
    char *copy = strdup(value == NULL ? "" : value);
    if (copy == NULL) {
        perror("strdup");
        exit(EXIT_FAILURE);
    }
    return copy;
}

static void set_string(char **field, const char *value)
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

static int path_set_contains(const PathSet *set, const char *path)
{
    size_t index;
    if (set->capacity == 0) return 0;
    for (index = hash_path(path) & (set->capacity - 1); set->slots[index] != NULL;
         index = (index + 1) & (set->capacity - 1)) {
        if (strcmp(set->slots[index], path) == 0) return 1;
    }
    return 0;
}

static void path_set_insert_owned(PathSet *set, char *path)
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

static void path_set_free(PathSet *set)
{
    size_t i;
    for (i = 0; i < set->capacity; i++) free(set->slots[i]);
    free(set->slots);
    memset(set, 0, sizeof(*set));
}

static void trim_trailing_slash(char *path)
{
    size_t length = strlen(path);
    while (length > 1 && path[length - 1] == '/') {
        path[--length] = '\0';
    }
}

static int path_join(char *out, size_t out_size, const char *left, const char *right)
{
    int written = snprintf(out, out_size, "%s/%s", left, right);
    return written >= 0 && (size_t)written < out_size ? 0 : -1;
}

static const char *extension_of(const char *name)
{
    const char *slash = strrchr(name, '/');
    const char *dot = strrchr(name, '.');
    return dot != NULL && (slash == NULL || dot > slash) ? dot : "";
}

static int path_exists(const char *path)
{
    struct stat info;
    return lstat(path, &info) == 0;
}

/*
 * Pick the output path for this run. An output never replaces a file that is
 * already in the destination (for example from an earlier run), and two
 * inputs that map to the same output (photo.png and photo.jpg both becoming
 * photo.jpg) never overwrite each other: later ones get " (1)", " (2)", ...
 */
static int reserve_output_path(const char *desired, char *out, size_t out_size)
{
    const char *extension = extension_of(desired);
    int stem_length = (int)(extension - desired);
    unsigned int attempt;

    if (!path_set_contains(&reserved_outputs, desired) && !path_exists(desired)) {
        if (snprintf(out, out_size, "%s", desired) >= (int)out_size) return -1;
        path_set_insert_owned(&reserved_outputs, duplicate_string(out));
        return 0;
    }
    for (attempt = 1; attempt < 100000; attempt++) {
        int written = snprintf(out, out_size, "%.*s (%u)%s",
                               stem_length, desired, attempt, extension);
        if (written < 0 || (size_t)written >= out_size) return -1;
        if (!path_set_contains(&reserved_outputs, out) && !path_exists(out)) {
            log_message("WARNING", "Output '%s' already exists; writing '%s'", desired, out);
            path_set_insert_owned(&reserved_outputs, duplicate_string(out));
            return 0;
        }
    }
    return -1;
}

/*
 * rename() that fails with EEXIST instead of replacing an existing file.
 * Filesystems without an exclusive rename fall back to link(), and those
 * without hard links (exFAT) to a check right before the rename.
 */
static int rename_no_replace(const char *from, const char *to)
{
#if defined(__APPLE__)
    if (renamex_np(from, to, RENAME_EXCL) == 0) return 0;
    if (errno != ENOTSUP && errno != EINVAL) return -1;
#elif defined(__linux__) && defined(SYS_renameat2)
    /* Called directly because older musl versions have no renameat2(). */
    if (syscall(SYS_renameat2, AT_FDCWD, from, AT_FDCWD, to, RENAME_NOREPLACE) == 0) return 0;
    if (errno != EINVAL && errno != ENOSYS && errno != ENOTSUP) return -1;
#endif
    if (link(from, to) == 0) {
        unlink(from);
        return 0;
    }
    if (errno == EEXIST) return -1;
    if (path_exists(to)) {
        errno = EEXIST;
        return -1;
    }
    return rename(from, to);
}

/*
 * Build a hidden temporary path next to the final output. The original
 * extension is kept so converters can still infer the output format.
 */
static int temporary_output_path(const char *final_path, char *out, size_t out_size)
{
    const char *slash = strrchr(final_path, '/');
    int written;

    if (slash == NULL) {
        written = snprintf(out, out_size, ".ic-partial-%ld-%s", (long)getpid(), final_path);
    } else {
        written = snprintf(out, out_size, "%.*s/.ic-partial-%ld-%s",
                           (int)(slash - final_path), final_path, (long)getpid(), slash + 1);
    }
    if (written < 0 || (size_t)written >= out_size) return -1;
    if (unlink(out) != 0 && errno != ENOENT) return -1;
    return 0;
}

/*
 * Move a finished output into place. final_path is a MAX_PATH_LEN buffer:
 * if a file appeared there meanwhile, the next free name is picked and
 * written back into it.
 */
static int commit_output(const char *temporary_path, char *final_path)
{
    int attempt;

    for (attempt = 0; attempt < 8; attempt++) {
        char desired[MAX_PATH_LEN];
        if (rename_no_replace(temporary_path, final_path) == 0) return 0;
        if (errno != EEXIST) break;
        snprintf(desired, sizeof(desired), "%s", final_path);
        if (reserve_output_path(desired, final_path, MAX_PATH_LEN) != 0) {
            errno = ENAMETOOLONG;
            break;
        }
    }
    log_message("ERROR", "Unable to move '%s' to '%s': %s",
                temporary_path, final_path, strerror(errno));
    unlink(temporary_path);
    return -1;
}

static void discard_output(const char *temporary_path)
{
    if (unlink(temporary_path) != 0 && errno != ENOENT) {
        log_message("WARNING", "Unable to remove partial output '%s': %s",
                    temporary_path, strerror(errno));
    }
}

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

static Kind classify(const char *extension, const Config *config)
{
    if (extension_in_list(extension, config->video_ext)) return KIND_VIDEO;
    if (extension_in_list(extension, config->image_ext)) return KIND_IMAGE;
    /* With archive processing off, archives are ordinary files and are copied as they are. */
    if (!config->archive_enabled) return KIND_OTHER;
    if (strcasecmp(extension, ".zip") == 0 || strcasecmp(extension, ".rar") == 0 ||
        strcasecmp(extension, ".7z") == 0) return KIND_ARCHIVE;
    return KIND_OTHER;
}

static int mkdir_p(const char *path)
{
    char buffer[MAX_PATH_LEN];
    char *cursor;
    struct stat st;

    if (path[0] == '\0') {
        errno = ENOENT;
        return -1;
    }
    if (stat(path, &st) == 0) return S_ISDIR(st.st_mode) ? 0 : -1;
    if (strlen(path) >= sizeof(buffer)) return -1;
    snprintf(buffer, sizeof(buffer), "%s", path);
    for (cursor = buffer + 1; *cursor != '\0'; cursor++) {
        if (*cursor == '/') {
            *cursor = '\0';
            if (mkdir(buffer, 0755) != 0 && errno != EEXIST) return -1;
            *cursor = '/';
        }
    }
    return mkdir(buffer, 0755) == 0 || errno == EEXIST ? 0 : -1;
}

static int copy_descriptor(int input, int output, const char *source, const char *destination)
{
    char buffer[1024 * 256];
    ssize_t read_count;

#if defined(__linux__)
    for (;;) {
        ssize_t copied = copy_file_range(input, NULL, output, NULL, (size_t)1 << 30, 0);
        if (copied > 0) continue;
        if (copied == 0) return 0;
        if (errno == EINTR && !terminate_requested) continue;
        if (errno != EXDEV && errno != ENOSYS && errno != EINVAL &&
            errno != EOPNOTSUPP && errno != EBADF && errno != EPERM) {
            log_message("ERROR", "Unable to copy '%s' to '%s': %s",
                        source, destination, strerror(errno));
            return -1;
        }
        break;
    }
#endif
    for (;;) {
        read_count = read(input, buffer, sizeof(buffer));
        if (read_count == 0) return 0;
        if (read_count < 0) {
            if (errno == EINTR && !terminate_requested) continue;
            log_message("ERROR", "Unable to read source file '%s': %s", source, strerror(errno));
            return -1;
        }
        {
            ssize_t offset = 0;
            while (offset < read_count) {
                ssize_t written = write(output, buffer + offset, (size_t)(read_count - offset));
                if (written < 0 && errno == EINTR && !terminate_requested) continue;
                if (written <= 0) {
                    log_message("ERROR", "Unable to write destination file '%s': %s",
                                destination, strerror(errno));
                    return -1;
                }
                offset += written;
            }
        }
    }
}

/*
 * Give a finished copy its source's permissions and dates, as copyfile()
 * does on macOS. Filesystems that cannot store them (exFAT, some network
 * mounts) still get the file itself.
 */
static void copy_metadata(int input, int output)
{
    struct stat info;

    if (fstat(input, &info) != 0) return;
    if (fchmod(output, info.st_mode & 0777) != 0) errno = 0;
#if defined(__linux__)
    {
        struct timespec times[2];
        times[0] = info.st_atim;
        times[1] = info.st_mtim;
        if (futimens(output, times) != 0) errno = 0;
    }
#endif
}

/*
 * Copy into a temporary file and rename it into place, so an interrupted or
 * failed copy never leaves a truncated file under the final name.
 */
static int copy_file(const char *source, char *destination)
{
    char temporary_path[MAX_PATH_LEN];
    int input;
    int output;
    int result;

    if (temporary_output_path(destination, temporary_path, sizeof(temporary_path)) != 0) {
        log_message("ERROR", "Unable to prepare temporary file for '%s'", destination);
        return -1;
    }
#if defined(__APPLE__)
    /* Clones on APFS (no data copied); falls back to a regular copy elsewhere. */
    if (copyfile(source, temporary_path, NULL, COPYFILE_CLONE) == 0) {
        return commit_output(temporary_path, destination);
    }
    discard_output(temporary_path);
#endif
    input = open(source, O_RDONLY);
    if (input < 0) {
        log_message("ERROR", "Unable to open source file '%s': %s", source, strerror(errno));
        return -1;
    }
    output = open(temporary_path, O_WRONLY | O_CREAT | O_EXCL, 0644);
    if (output < 0) {
        log_message("ERROR", "Unable to create destination file '%s': %s",
                    temporary_path, strerror(errno));
        close(input);
        return -1;
    }
    result = copy_descriptor(input, output, source, destination);
    if (result == 0) copy_metadata(input, output);
    if (close(input) != 0) {
        log_message("ERROR", "Unable to close source file '%s': %s", source, strerror(errno));
        result = -1;
    }
    if (close(output) != 0) {
        log_message("ERROR", "Unable to close destination file '%s': %s",
                    temporary_path, strerror(errno));
        result = -1;
    }
    if (result != 0) {
        discard_output(temporary_path);
        return -1;
    }
    return commit_output(temporary_path, destination);
}

/*
 * With --unlink, a file that is only copied can simply be moved when the
 * destination is on the same volume: instant, and no second copy on disk.
 * Returns -1 (and leaves the source alone) when that is not possible, so the
 * caller copies instead.
 */
static int move_file(const char *source, const char *destination)
{
    struct stat source_info;
    struct stat destination_info;
    char directory[MAX_PATH_LEN];
    char *slash;

    if (lstat(source, &source_info) != 0 || !S_ISREG(source_info.st_mode)) return -1;
    snprintf(directory, sizeof(directory), "%s", destination);
    slash = strrchr(directory, '/');
    if (slash == NULL) snprintf(directory, sizeof(directory), ".");
    else if (slash == directory) slash[1] = '\0';
    else *slash = '\0';
    if (stat(directory, &destination_info) != 0 || destination_info.st_dev != source_info.st_dev) {
        return -1;
    }
    return rename_no_replace(source, destination);
}

static int write_dummy_file(const char *desired)
{
    char path[MAX_PATH_LEN];
    FILE *file = NULL;
    int fd;

    if (reserve_output_path(desired, path, sizeof(path)) != 0) {
        log_message("ERROR", "Output path is too long for dummy file '%s'", desired);
        return -1;
    }
    fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0644);
    if (fd >= 0) {
        file = fdopen(fd, "w");
        if (file == NULL) close(fd);
    }
    if (file == NULL) {
        log_message("ERROR", "Unable to create dummy file '%s': %s", path, strerror(errno));
        return -1;
    }
    if (fputs("ic-dummy", file) == EOF) {
        log_message("ERROR", "Unable to write dummy file '%s': %s", path, strerror(errno));
        fclose(file);
        return -1;
    }
    if (fclose(file) != 0) {
        log_message("ERROR", "Unable to close dummy file '%s': %s", path, strerror(errno));
        return -1;
    }
    return 0;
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

typedef struct {
    char **paths;
    size_t count;
    size_t capacity;
} PathStack;

static void path_stack_push(PathStack *stack, const char *path)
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

static void path_stack_reverse(PathStack *stack, size_t from)
{
    size_t low = from;
    size_t high = stack->count;
    while (high > low + 1) {
        char *swap = stack->paths[low];
        stack->paths[low++] = stack->paths[--high];
        stack->paths[high] = swap;
    }
}

static void path_stack_free(PathStack *stack)
{
    size_t i;
    for (i = 0; i < stack->count; i++) free(stack->paths[i]);
    free(stack->paths);
    memset(stack, 0, sizeof(*stack));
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
                         destination_path, classify(extension_of(entry->d_name), config),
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

/* ---- configuration files: a small, strict JSON reader -------------------- */

typedef enum { JSON_NULL, JSON_BOOL, JSON_NUMBER, JSON_STRING, JSON_ARRAY, JSON_OBJECT } JsonType;

typedef struct JsonValue {
    JsonType type;
    char *key;                /* member name, inside an object */
    char *string;             /* JSON_STRING, decoded to UTF-8 */
    double number;
    int boolean;
    struct JsonValue *child;  /* first element or member */
    struct JsonValue *next;   /* next sibling */
} JsonValue;

#define JSON_MAX_DEPTH 64

typedef struct {
    const char *start;
    const char *cursor;
    const char *error;
} JsonParser;

static void json_free(JsonValue *value)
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

static JsonValue *json_parse_value(JsonParser *parser, int depth)
{
    JsonValue *value;

    json_skip_space(parser);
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
            JsonValue *element;
            json_skip_space(parser);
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

/*
 * Parse text as one JSON value. On failure returns NULL and describes the
 * problem, with its line and column, in error.
 */
static JsonValue *json_parse(const char *text, char *error, size_t error_size)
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
static const JsonValue *json_find(const JsonValue *node, const char *key)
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

static const JsonValue *json_find_object(const JsonValue *root, const char *object_key)
{
    const JsonValue *object = json_find(root, object_key);
    return object != NULL && object->type == JSON_OBJECT ? object : NULL;
}

static int setting_string(const JsonValue *root, const char *key, char *out, size_t out_size)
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

static int require_regular_file(const char *path, const char *purpose, struct stat *info)
{
    if (stat(path, info) != 0) {
        log_message("ERROR", "Unable to access %s '%s': %s",
                    purpose, path, strerror(errno));
        return -1;
    }
    if (!S_ISREG(info->st_mode)) {
        log_message("ERROR", "%s is not a regular file: '%s'", purpose, path);
        return -1;
    }
    return 0;
}

static int read_file(const char *path, char **contents)
{
    struct stat info;
    FILE *file;
    long length;

    if (require_regular_file(path, "configuration file", &info) != 0) return -1;
    file = fopen(path, "rb");
    if (file == NULL) {
        log_message("ERROR", "Unable to open file '%s': %s", path, strerror(errno));
        return -1;
    }
    if (fseek(file, 0, SEEK_END) != 0 || (length = ftell(file)) < 0 || fseek(file, 0, SEEK_SET) != 0) {
        log_message("ERROR", "Unable to determine size of file '%s': %s", path, strerror(errno));
        fclose(file);
        return -1;
    }
    *contents = malloc((size_t)length + 1);
    if (*contents == NULL) {
        log_message("ERROR", "Unable to allocate memory for file '%s'", path);
        fclose(file);
        return -1;
    }
    if (fread(*contents, 1, (size_t)length, file) != (size_t)length) {
        if (ferror(file)) {
            log_message("ERROR", "Unable to read file '%s': %s", path, strerror(errno));
        } else {
            log_message("ERROR", "Unexpected end of file while reading '%s'", path);
        }
        free(*contents);
        *contents = NULL;
        fclose(file);
        return -1;
    }
    (*contents)[length] = '\0';
    if (fclose(file) != 0) {
        log_message("ERROR", "Unable to close file '%s': %s", path, strerror(errno));
        free(*contents);
        *contents = NULL;
        return -1;
    }
    return 0;
}

/* Read and parse a JSON file; an invalid file is reported with its line. */
static int read_json_file(const char *path, JsonValue **root)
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

/* video_process.parallel_encoding: how many HandBrake jobs run at once. */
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

static int apply_preset_file(Config *config, const char *path)
{
    JsonValue *preset = NULL;
    if (read_json_file(path, &preset) != 0) {
        return -1;
    }
    config->image_enabled = setting_bool(preset, "image_process_toggle", config->image_enabled);
    config->video_enabled = setting_bool(preset, "video_process_toggle", config->video_enabled);
    config->archive_enabled = setting_bool(preset, "archive_process_toggle", config->archive_enabled);
    config->process_hidden = setting_bool(preset, "process_hidden_files_toggle", config->process_hidden);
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
    setting_string(preset, "HandBrake_presets_path", config->handbrake_preset, sizeof(config->handbrake_preset));
    config->handbrake_hw_decode = setting_bool(preset, "HandBrake_hw_decoding", config->handbrake_hw_decode);
    apply_parallel_settings(config, preset);
    json_free(preset);
    return 0;
}

static int load_config(Config *config)
{
    const char *home = getenv("HOME");
    char settings_path[MAX_PATH_LEN];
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
    if (read_json_file(settings_path, &json) != 0) {
        return -1;
    }
    memset(config, 0, sizeof(*config));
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
    config->handbrake_hw_decode = 1;
    snprintf(config->video_parallel_mode, sizeof(config->video_parallel_mode), "auto");
    config->video_jobs = 2;
    config->video_encode_engines = 0;
    config->video_jobs_per_engine = 3;
    config->video_max_jobs = 8;
    config->process_hidden = 1;
    snprintf(config->image_ext, sizeof(config->image_ext), ".jpg,.jpeg,.png,.bmp,.tiff,.tif");
    snprintf(config->video_ext, sizeof(config->video_ext), ".asf,.avi,.flv,.mkv,.mov,.mp4,.mpeg,.ts,.webm,.wmv,.m4v,.mpg,.mts,.m2ts,.vob,.evo");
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

/* Child processes must never wait for keyboard input (e.g. unzip's overwrite prompt). */
static void redirect_stdin_to_null(void)
{
    int null_fd = open("/dev/null", O_RDONLY);
    if (null_fd < 0) return;
    if (null_fd != STDIN_FILENO) {
        dup2(null_fd, STDIN_FILENO);
        close(null_fd);
    }
}

static int run_process(char *const argv[])
{
    pid_t child = fork();
    int status;
    if (child < 0) return -1;
    if (child == 0) {
        redirect_stdin_to_null();
        execvp(argv[0], argv);
        perror(argv[0]);
        _exit(127);
    }
    active_child = child;
    if (terminate_requested) kill(child, SIGTERM);
    for (;;) {
        if (waitpid(child, &status, 0) >= 0) break;
        if (errno != EINTR) {
            active_child = -1;
            return -1;
        }
    }
    active_child = -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static int run_handbrake_with_progress(char *const argv[])
{
    int pipe_fds[2];
    pid_t child;
    struct timespec started_at;
    struct timespec completed_at;
    struct timespec last_refresh;
    struct timespec now;
    char line[1024];
    char chunk[1024];
    char last_status[128] = "Starting";
    size_t line_length = 0;
    unsigned int loader_index = 0;
    int pipe_eof = 0;
    int read_error = 0;
    int status;

    if (get_monotonic_time(&started_at) != 0) return -1;
    if (pipe(pipe_fds) != 0) return -1;
    child = fork();
    if (child < 0) {
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        return -1;
    }

    if (child == 0) {
        const char *executable = argv[0];
        char *child_argv[16];
        size_t argument_count = 0;
        close(pipe_fds[0]);
        redirect_stdin_to_null();
        if (dup2(pipe_fds[1], STDOUT_FILENO) < 0 || dup2(pipe_fds[1], STDERR_FILENO) < 0) {
            dprintf(pipe_fds[1], "incoming: cannot redirect HandBrake output: %s\n", strerror(errno));
            _exit(127);
        }
        close(pipe_fds[1]);

        while (argv[argument_count] != NULL && argument_count < sizeof(child_argv) / sizeof(child_argv[0]) - 1) {
            child_argv[argument_count] = argv[argument_count];
            argument_count++;
        }

        child_argv[0] = "incoming";
        child_argv[argument_count] = NULL;
        execvp(executable, child_argv);
        dprintf(STDERR_FILENO, "%s: %s\n", executable, strerror(errno));

        _exit(127);
    }

    close(pipe_fds[1]);
    active_child = child;

    if (terminate_requested) kill(child, SIGTERM);
    last_refresh = started_at;

    while (!pipe_eof) {
        struct pollfd output_fd = {pipe_fds[0], POLLIN, 0};
        long elapsed_ms;
        int poll_timeout;
        int poll_result;

        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
            read_error = 1;
            break;
        }
        elapsed_ms = (now.tv_sec - last_refresh.tv_sec) * 1000L +
                     (now.tv_nsec - last_refresh.tv_nsec) / 1000000L;
        poll_timeout = elapsed_ms >= 250 ? 0 : (int)(250 - elapsed_ms);
        poll_result = poll(&output_fd, 1, poll_timeout);
        if (poll_result < 0) {
            if (errno == EINTR) continue;
            read_error = 1;
            break;
        }

        if (poll_result > 0 && (output_fd.revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t bytes_read = read(pipe_fds[0], chunk, sizeof(chunk));
            if (bytes_read > 0) {
                ssize_t index;
                for (index = 0; index < bytes_read; index++) {
                    char character = chunk[index];
                    if (character == '\r' || character == '\n') {
                        if (line_length > 0) {
                            char *progress;
                            line[line_length] = '\0';
                            progress = strstr(line, "Encoding: task");
                            if (progress != NULL) {
                                snprintf(last_status, sizeof(last_status), "%.127s", progress);
                            } else {
                                snprintf(last_status, sizeof(last_status), "%.127s", line);
                            }
                            line_length = 0;
                        }
                    } else if (line_length < sizeof(line) - 1) {
                        line[line_length++] = character;
                    }
                }
            } else if (bytes_read == 0) {
                pipe_eof = 1;
            } else if (errno != EINTR && errno != EAGAIN) {
                read_error = 1;
                break;
            }
        }

        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
            read_error = 1;
            break;
        }
        elapsed_ms = (now.tv_sec - last_refresh.tv_sec) * 1000L +
                     (now.tv_nsec - last_refresh.tv_nsec) / 1000000L;
        if (elapsed_ms >= 250) {
            printf("\r  ╰─  %c   [%-30.30s]", "\\|/-"[loader_index++ % 4], last_status);
            fflush(stdout);
            last_refresh = now;
        }
    }

    if (line_length > 0) {
        line[line_length] = '\0';
        snprintf(last_status, sizeof(last_status), "%.127s", line);
    }
    close(pipe_fds[0]);

    while (waitpid(child, &status, 0) < 0) {
        if (errno != EINTR) {
            active_child = -1;
            return -1;
        }
    }

    active_child = -1;

    if (get_monotonic_time(&completed_at) != 0) return -1;
    {
        char completed_timestamp[32];
        char processing_time[32];
        format_current_timestamp(completed_timestamp, sizeof(completed_timestamp));
        format_elapsed_time(&started_at, &completed_at, processing_time, sizeof(processing_time));
        int succeeded = WIFEXITED(status) && WEXITSTATUS(status) == 0 && !read_error;
        printf("\r  ╰─  %s [%s] (processing time: %s)%12s\n",
               succeeded ? "DONE" : "FAILED", completed_timestamp, processing_time, "");
    }
    
    fflush(stdout);
    
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        log_message("ERROR", "HandBrake process failed: %s", last_status);
        return -1;
    }

    if (read_error) {
        log_message("ERROR", "Unable to read HandBrake output");
        return -1;
    }

    return 0;
}

/* Replace the extension of name with new_extension and join it onto directory. */
static int converted_output_path(const char *directory, const char *name,
                                 const char *new_extension, char *out, size_t out_size)
{
    char output_name[MAX_PATH_LEN];
    char desired[MAX_PATH_LEN];
    const char *base = strrchr(name, '/');
    char *dot;

    if (snprintf(output_name, sizeof(output_name), "%s", base == NULL ? name : base + 1) >=
        (int)sizeof(output_name)) return -1;
    dot = strrchr(output_name, '.');
    if (dot != NULL && dot != output_name) *dot = '\0';
    if (strlen(output_name) + strlen(new_extension) >= sizeof(output_name)) return -1;
    strcat(output_name, new_extension);
    if (path_join(desired, sizeof(desired), directory, output_name) != 0) return -1;
    return reserve_output_path(desired, out, out_size);
}

static void mark_outgoing(Item *item, const char *output_path, off_t size)
{
    item->state = STATE_OUTGOING;
    item->outgoing_size = size;
    item->outgoing_completed = 1;
    set_string(&item->dst_path, output_path);
}

/*
 * Resource limits for ImageMagick, so a crafted image (a "decompression
 * bomb") fails instead of exhausting memory, disk or time.
 */
static const char *const image_limits[][2] = {
    {"memory", "2GiB"}, {"map", "4GiB"}, {"disk", "16GiB"},
    {"width", "64KP"}, {"height", "64KP"}, {"area", "1GP"}, {"time", "600"},
};

/*
 * The input argument for ImageMagick: the path with an explicit decoder
 * taken from the file extension, e.g. "jpeg:/in/photo.jpg". Without it
 * ImageMagick picks the decoder from the file's content, so a .jpg that is
 * really SVG, PostScript or PDF would reach those decoders (and Ghostscript).
 */
static int image_input_argument(const char *path, const char *extension,
                                char *out, size_t out_size)
{
    char coder[16];
    size_t length = 0;
    const char *cursor = extension[0] == '.' ? extension + 1 : extension;
    int written;

    if (*cursor == '\0') return -1;
    for (; *cursor != '\0'; cursor++) {
        unsigned char character = (unsigned char)*cursor;
        if (length + 1 >= sizeof(coder)) return -1;
        if (character >= 'A' && character <= 'Z') character = (unsigned char)(character - 'A' + 'a');
        if (!((character >= 'a' && character <= 'z') || (character >= '0' && character <= '9'))) return -1;
        coder[length++] = (char)character;
    }
    coder[length] = '\0';
    if (strcmp(coder, "jpg") == 0 || strcmp(coder, "jpe") == 0 || strcmp(coder, "jfif") == 0) {
        snprintf(coder, sizeof(coder), "jpeg");
    } else if (strcmp(coder, "tif") == 0) {
        snprintf(coder, sizeof(coder), "tiff");
    }
    written = snprintf(out, out_size, "%s:%s", coder, path);
    return written >= 0 && (size_t)written < out_size ? 0 : -1;
}

/*
 * Check the source, create the destination directory and pick the final and
 * temporary output paths. Returns 1 when image conversion is off.
 */
static int prepare_image(Item *item, const Config *config,
                         char *output_path, char *temporary_path)
{
    struct stat info;

    if (!config->image_enabled) return 1;
    if (require_regular_file(item->src_path, "image source", &info) != 0) return -1;
    if (mkdir_p(item->dst_dir) != 0) {
        log_message("ERROR", "Unable to create destination directory '%s': %s",
                    item->dst_dir, strerror(errno));
        return -1;
    }
    if (converted_output_path(item->dst_dir, item->name, config->output_image_ext,
                              output_path, MAX_PATH_LEN) != 0 ||
        temporary_output_path(output_path, temporary_path, MAX_PATH_LEN) != 0) {
        log_message("ERROR", "Output path is too long for '%s'", item->src_path);
        return -1;
    }
    return 0;
}

/*
 * Convert one image into temporary_path (ImageMagick, then exiftool when
 * only GPS data is to go). Runs in the main process or in an image worker,
 * so it only writes the temporary file and the log.
 */
static int convert_image(const Item *item, const Config *config, const char *temporary_path)
{
    char quality[16];
    char input[MAX_PATH_LEN + 32];
    char *argv[40];
    int argc = 0;
    size_t limit;
    int status;

    if (image_input_argument(item->src_path, item->extension, input, sizeof(input)) != 0) {
        log_message("ERROR", "Unable to name an ImageMagick decoder for '%s'", item->src_path);
        return -1;
    }
    snprintf(quality, sizeof(quality), "%d", config->output_quality);
    /* ImageMagick 6 (Debian 12, Ubuntu 24.04 and older) has convert, but no magick. */
    argv[argc++] = !program_on_path("magick") && program_on_path("convert") ? "convert" : "magick";
    for (limit = 0; limit < sizeof(image_limits) / sizeof(image_limits[0]); limit++) {
        argv[argc++] = "-limit";
        argv[argc++] = (char *)image_limits[limit][0];
        argv[argc++] = (char *)image_limits[limit][1];
    }
    if (config->image_single_thread) {
        /* Several images convert at once; one thread each avoids oversubscribing the cores. */
        argv[argc++] = "-limit";
        argv[argc++] = "thread";
        argv[argc++] = "1";
    }
    argv[argc++] = input;
    /* Turn the pixels upright and reset the EXIF orientation, so removing EXIF never leaves a photo sideways. */
    argv[argc++] = "-auto-orient";
    argv[argc++] = "-quality";
    argv[argc++] = quality;
    /* Remove EXIF, XMP, IPTC and comments, but keep the colour profile. */
    if (config->remove_all_exif) {
        argv[argc++] = "+profile";
        argv[argc++] = "!icc,*";
    }
    argv[argc++] = (char *)temporary_path;
    argv[argc] = NULL;
    status = run_process(argv);
    if (status == 127 && !terminate_requested && strcmp(argv[0], "magick") == 0) {
        discard_output(temporary_path);
        argv[0] = "convert";
        status = run_process(argv);
    }
    if (status != 0) {
        discard_output(temporary_path);
        log_message("ERROR", status == 127 ?
                    "Image conversion failed for '%s' (install ImageMagick)" :
                    "Image conversion failed for '%s'", item->src_path);
        return -1;
    }
    if (config->remove_gps_exif && !config->remove_all_exif) {
        char *gps_argv[] = {"exiftool", "-q", "-q", "-overwrite_original",
                            "-gps:all=", "-xmp:gps*=", (char *)temporary_path, NULL};
        if (run_process(gps_argv) != 0) {
            discard_output(temporary_path);
            log_message("ERROR", "Unable to remove GPS data from '%s'; it was not written",
                        item->src_path);
            return -1;
        }
    }
    return 0;
}

/* Move a finished image into place, or throw away a failed one. */
static int finish_image(Item *item, char *output_path, const char *temporary_path, int result)
{
    struct stat info;

    if (result != 0) {
        discard_output(temporary_path);
        return -1;
    }
    if (require_regular_file(temporary_path, "image output", &info) != 0) {
        discard_output(temporary_path);
        return -1;
    }
    if (commit_output(temporary_path, output_path) != 0) return -1;
    mark_outgoing(item, output_path, info.st_size);
    return 0;
}

static int process_image(Item *item, const Config *config)
{
    char output_path[MAX_PATH_LEN];
    char temporary_path[MAX_PATH_LEN];
    int prepared = prepare_image(item, config, output_path, temporary_path);

    if (prepared != 0) return prepared > 0 ? 0 : -1;
    return finish_image(item, output_path, temporary_path,
                        convert_image(item, config, temporary_path));
}

/*
 * Check the source and preset, create the destination directory and pick the
 * final and temporary output paths. Returns 1 when video conversion is off.
 */
static int prepare_video(Item *item, const Config *config,
                         char *output_path, char *temporary_path)
{
    struct stat info;

    if (!config->video_enabled) return 1;
    if (require_regular_file(item->src_path, "video source", &info) != 0) return -1;
    if (config->use_handbrake) {
        if (config->handbrake_preset[0] == '\0') {
            log_message("ERROR", "HandBrake preset path is not configured");
            return -1;
        }
        if (require_regular_file(config->handbrake_preset, "HandBrake preset", &info) != 0) return -1;
    }
    if (mkdir_p(item->dst_dir) != 0) {
        log_message("ERROR", "Unable to create destination directory '%s': %s",
                    item->dst_dir, strerror(errno));
        return -1;
    }
    if (converted_output_path(item->dst_dir, item->name, config->output_video_ext,
                              output_path, MAX_PATH_LEN) != 0 ||
        temporary_output_path(output_path, temporary_path, MAX_PATH_LEN) != 0) {
        log_message("ERROR", "Output path is too long for '%s'", item->src_path);
        return -1;
    }
    return 0;
}

#if !defined(__APPLE__)
/*
 * VideoToolbox encoders (vt_*) exist only on macOS; HandBrakeCLI stops with
 * "Unknown video codec" elsewhere. The software encoder for the same format,
 * or NULL when the preset's encoder needs no replacement.
 */
static const char *software_encoder_for(const char *encoder)
{
    if (strncmp(encoder, "vt_", 3) != 0) return NULL;
    if (strcmp(encoder, "vt_h264") == 0) return "x264";
    if (strcmp(encoder, "vt_h265_10bit") == 0) return "x265_10bit";
    return "x265";
}
#endif

/* argv must hold at least HANDBRAKE_ARGC entries. */
static void build_handbrake_argv(const Config *config, const char *source,
                                 const char *temporary_path, char **argv)
{
    argv[0] = "HandBrakeCLI"; argv[1] = "-i"; argv[2] = (char *)source;
    argv[3] = "-o"; argv[4] = (char *)temporary_path; argv[5] = "--preset-import-file";
    argv[6] = (char *)config->handbrake_preset; argv[7] = NULL;
#if defined(__APPLE__)
    /*
     * HandBrakeCLI resets the preset's VideoHWDecode to software decoding
     * unless this flag is given, so without it only the encoder runs on the
     * media engine. Sources VideoToolbox cannot decode fall back to software.
     */
    if (config->handbrake_hw_decode) {
        argv[7] = "--enable-hw-decoding"; argv[8] = "videotoolbox"; argv[9] = NULL;
    }
#else
    if (config->encoder_fallback != NULL) {
        /* The preset's quality is on VideoToolbox's 0-100 scale, so set x264/x265's own. */
        argv[7] = "--encoder"; argv[8] = (char *)config->encoder_fallback;
        argv[9] = "--encoder-preset"; argv[10] = "fast";
        argv[11] = "--quality"; argv[12] = strcmp(config->encoder_fallback, "x264") == 0 ? "22" : "24";
        argv[13] = NULL;
    }
#endif
}

/* Move a finished conversion into place, or throw away a failed one. */
static int finish_video(Item *item, char *output_path,
                        const char *temporary_path, int result)
{
    struct stat info;

    if (result != 0) {
        discard_output(temporary_path);
        log_message("ERROR", "Video conversion failed for '%s'", item->src_path);
        return -1;
    }
    if (require_regular_file(temporary_path, "video output", &info) != 0) {
        discard_output(temporary_path);
        return -1;
    }
    if (commit_output(temporary_path, output_path) != 0) return -1;
    mark_outgoing(item, output_path, info.st_size);
    return 0;
}

static int process_video(Item *item, const Config *config)
{
    char output_path[MAX_PATH_LEN];
    char temporary_path[MAX_PATH_LEN];
    char *argv[HANDBRAKE_ARGC];
    int result = prepare_video(item, config, output_path, temporary_path);

    if (result != 0) return result > 0 ? 0 : -1;
    printf("%s ==> %s via incoming\n", item->name, config->output_video_ext);
    if (config->use_handbrake) {
        build_handbrake_argv(config, item->src_path, temporary_path, argv);
        result = run_handbrake_with_progress(argv);
    } else {
        argv[0] = "ffmpeg"; argv[1] = "-nostdin"; argv[2] = "-i"; argv[3] = item->src_path;
        argv[4] = temporary_path; argv[5] = NULL;
        result = run_process(argv);
    }
    return finish_video(item, output_path, temporary_path, result);
}

/* ---- concurrent video encoding ------------------------------------------ */

static int unlink_source_if_requested(Item *item, int unlink_sources);

/*
 * Hardware video encode engines in this Mac's media engine. Apple silicon:
 * the base and Pro chips have one, Max chips two and Ultra chips (two Max
 * dies) four. Intel Macs encode through one Quick Sync or T2 engine. Other
 * systems have no VideoToolbox encoder, so 0.
 */
static int detect_video_encode_engines(char *chip, size_t chip_size)
{
#if defined(__APPLE__)
    char brand[256];
    size_t length = sizeof(brand);

    if (sysctlbyname("machdep.cpu.brand_string", brand, &length, NULL, 0) != 0) {
        snprintf(chip, chip_size, "unknown Mac");
        return 1;
    }
    brand[sizeof(brand) - 1] = '\0';
    snprintf(chip, chip_size, "%s", brand);
    if (strncmp(brand, "Apple ", 6) == 0) {
        if (strstr(brand, " Ultra") != NULL) return 4;
        if (strstr(brand, " Max") != NULL) return 2;
    }
    return 1;
#else
    snprintf(chip, chip_size, "no VideoToolbox");
    return 0;
#endif
}

#if defined(__linux__)
/*
 * The first number in a cgroup v2 file of this process, taking the smallest
 * over its cgroup and every parent, since each level can set a limit. For
 * cpu.max ("quota period") the result is in whole CPUs, rounded up. Returns
 * 0 when there is no limit, which is also the case under cgroup v1.
 */
static long long cgroup_limit(const char *file)
{
    char group[MAX_PATH_LEN] = "";
    char path[MAX_PATH_LEN + 64];
    char line[MAX_PATH_LEN];
    long long smallest = 0;
    FILE *stream = fopen("/proc/self/cgroup", "re");

    if (stream == NULL) return 0;
    while (fgets(line, sizeof(line), stream) != NULL) {
        if (strncmp(line, "0::", 3) != 0) continue;
        line[strcspn(line, "\n")] = '\0';
        snprintf(group, sizeof(group), "%s", line + 3);
        break;
    }
    fclose(stream);
    if (group[0] != '/') return 0;
    trim_trailing_slash(group);
    for (;;) {
        char *slash;
        long long value;
        long long period;
        int fields;

        snprintf(path, sizeof(path), "/sys/fs/cgroup%s/%s", strcmp(group, "/") == 0 ? "" : group, file);
        stream = fopen(path, "re");
        if (stream != NULL) {
            /* An unlimited level reads "max", which matches no number. */
            fields = fscanf(stream, "%lld %lld", &value, &period);
            fclose(stream);
            if (fields == 2 && period > 0) value = (value + period - 1) / period;
            if (fields >= 1 && value > 0 && (smallest == 0 || value < smallest)) smallest = value;
        }
        slash = strrchr(group, '/');
        if (slash == NULL || group[1] == '\0') break;
        if (slash == group) slash[1] = '\0';
        else *slash = '\0';
    }
    return smallest;
}
#endif

/*
 * Performance cores (Apple silicon) or online CPUs. On Linux, only the CPUs
 * this process may use: a container or systemd limit, or taskset, can allow
 * far fewer than the machine has.
 */
static int count_performance_cores(void)
{
    long online;
#if defined(__linux__)
    cpu_set_t allowed;
    long long quota;
#endif
#if defined(__APPLE__)
    int cores = 0;
    size_t length = sizeof(cores);
    if (sysctlbyname("hw.perflevel0.physicalcpu", &cores, &length, NULL, 0) == 0 && cores > 0) {
        return cores;
    }
#endif
    online = sysconf(_SC_NPROCESSORS_ONLN);
#if defined(__linux__)
    if (sched_getaffinity(0, sizeof(allowed), &allowed) == 0 && CPU_COUNT(&allowed) > 0) {
        online = CPU_COUNT(&allowed);
    }
    quota = cgroup_limit("cpu.max");
    if (quota > 0 && quota < online) online = (long)quota;
#endif
    return online > 0 ? (int)online : 1;
}

static long long physical_memory_bytes(void)
{
#if defined(__APPLE__)
    unsigned long long memory = 0;
    size_t length = sizeof(memory);
    if (sysctlbyname("hw.memsize", &memory, &length, NULL, 0) == 0) return (long long)memory;
    return 0;
#else
    long pages = sysconf(_SC_PHYS_PAGES);
    long page_size = sysconf(_SC_PAGESIZE);
    long long memory = pages <= 0 || page_size <= 0 ? 0 : (long long)pages * page_size;
#if defined(__linux__)
    long long limit = cgroup_limit("memory.max");
    if (limit > 0 && (memory == 0 || limit < memory)) memory = limit;
#endif
    return memory;
#endif
}

/* The HandBrake preset's VideoEncoder, e.g. "vt_h265". */
static void read_handbrake_encoder(const Config *config, char *encoder, size_t encoder_size)
{
    JsonValue *preset = NULL;
    encoder[0] = '\0';
    if (config->handbrake_preset[0] == '\0') return;
    if (read_json_file(config->handbrake_preset, &preset) != 0) return;
    if (setting_string(preset, "VideoEncoder", encoder, encoder_size) != 0) encoder[0] = '\0';
    json_free(preset);
}

/*
 * Decide how many HandBrake jobs run at once and explain why in reason.
 *   off   - one at a time
 *   fixed - parallel_encoding.jobs
 *   auto  - only for a VideoToolbox (vt_*) encoder: encode engines x
 *           jobs_per_engine, kept to half the performance cores and one job
 *           per 2 GB of memory. A software encoder already uses every core,
 *           so auto runs one job for it.
 * Every mode is limited by max_jobs and by the number of videos.
 */
static int decide_video_jobs(const Config *config, size_t video_count,
                             char *reason, size_t reason_size)
{
    int jobs = 1;

    if (strcmp(config->video_parallel_mode, "off") == 0) {
        snprintf(reason, reason_size, "off");
    } else if (strcmp(config->video_parallel_mode, "fixed") == 0) {
        jobs = config->video_jobs;
        snprintf(reason, reason_size, "fixed %d", config->video_jobs);
    } else if (!config->use_handbrake) {
        snprintf(reason, reason_size, "auto: ffmpeg runs one job");
    } else {
        char encoder[64];
        char chip[128];
        int engines;
        int cpu_limit;
        long long memory;
        int memory_limit;

        read_handbrake_encoder(config, encoder, sizeof(encoder));
        engines = detect_video_encode_engines(chip, sizeof(chip));
        if (config->video_encode_engines > 0) engines = config->video_encode_engines;
        if (config->encoder_fallback != NULL) {
            snprintf(reason, reason_size, "auto: %s instead of '%s' uses every core, one job",
                     config->encoder_fallback, encoder);
        } else if (strncmp(encoder, "vt_", 3) != 0) {
            snprintf(reason, reason_size, "auto: encoder '%s' is not VideoToolbox, one job",
                     encoder[0] == '\0' ? "unknown" : encoder);
        } else if (engines <= 0) {
            snprintf(reason, reason_size, "auto: %s, one job", chip);
        } else {
            jobs = engines * config->video_jobs_per_engine;
            cpu_limit = count_performance_cores() / 2;
            if (cpu_limit < 1) cpu_limit = 1;
            memory = physical_memory_bytes();
            memory_limit = memory > 0 ? (int)(memory / (2LL * 1024 * 1024 * 1024)) : jobs;
            if (memory_limit < 1) memory_limit = 1;
            if (jobs > cpu_limit) jobs = cpu_limit;
            if (jobs > memory_limit) jobs = memory_limit;
            snprintf(reason, reason_size,
                     "auto: %s, %d encode engine%s x %d per engine, cpu limit %d, memory limit %d",
                     chip, engines, engines == 1 ? "" : "s", config->video_jobs_per_engine,
                     cpu_limit, memory_limit);
        }
    }
    if (jobs > config->video_max_jobs) jobs = config->video_max_jobs;
    if (jobs > MAX_VIDEO_JOBS) jobs = MAX_VIDEO_JOBS;
    if (video_count > 0 && (size_t)jobs > video_count) jobs = (int)video_count;
    if (jobs < 1) jobs = 1;
    return jobs;
}

/* ---- concurrent image conversion ---------------------------------------- */

static void print_progressbar(size_t iteration, size_t total);

/*
 * How many images convert at once: image_process.parallel_jobs or
 * --image_jobs, or by default one per performance core, at most one per GB
 * of memory, 16 and the number of images.
 */
static int decide_image_jobs(const Config *config, size_t image_count, char *reason, size_t reason_size)
{
    int jobs;

    if (config->image_jobs > 0) {
        jobs = config->image_jobs;
        snprintf(reason, reason_size, "fixed %d", jobs);
    } else {
        long long memory = physical_memory_bytes();
        int memory_limit = memory > 0 ? (int)(memory / (1024LL * 1024 * 1024)) : MAX_VIDEO_JOBS;
        int cores = count_performance_cores();
        jobs = cores;
        if (memory_limit < 1) memory_limit = 1;
        if (jobs > memory_limit) jobs = memory_limit;
        snprintf(reason, reason_size, "auto: %d performance cores, memory limit %d", cores, memory_limit);
    }
    if (jobs > MAX_VIDEO_JOBS) jobs = MAX_VIDEO_JOBS;
    if (image_count > 0 && (size_t)jobs > image_count) jobs = (int)image_count;
    if (jobs < 1) jobs = 1;
    return jobs;
}

typedef struct {
    Item *item;
    pid_t pid;
    char output_path[MAX_PATH_LEN];
    char temporary_path[MAX_PATH_LEN];
    struct timespec started_at;
} ImageJob;

/*
 * Convert every image in list with up to `jobs` worker processes. The main
 * process picks the output names (so two images never get the same one) and
 * moves each result into place; a worker only runs the converters into its
 * temporary file. Returns the number of failed images.
 */
static size_t run_image_pool(ItemList *list, const Config *config, int jobs,
                             size_t image_count, int unlink_sources)
{
    ImageJob pool[MAX_VIDEO_JOBS];
    size_t next = 0;
    size_t done = 0;
    size_t failures = 0;
    int active = 0;
    int slot;

    for (slot = 0; slot < MAX_VIDEO_JOBS; slot++) {
        pool[slot].pid = -1;
        active_video_children[slot] = -1;
    }
    for (;;) {
        pid_t finished;
        int status;

        while (active < jobs && !terminate_requested && next < list->count) {
            Item *item = &list->items[next++];
            ImageJob *job = NULL;
            pid_t child;
            int prepared;

            if (item->kind != KIND_IMAGE) continue;
            for (slot = 0; slot < jobs; slot++) {
                if (pool[slot].pid <= 0) {
                    job = &pool[slot];
                    break;
                }
            }
            if (job == NULL) break;
            job->item = item;
            prepared = prepare_image(item, config, job->output_path, job->temporary_path);
            if (prepared != 0 || get_monotonic_time(&job->started_at) != 0) {
                if (prepared < 0) failures++;
                done++;
                print_progressbar(done, image_count);
                continue;
            }
            fflush(stdout);
            fflush(stderr);
            if (log_file != NULL) fflush(log_file);
            child = fork();
            if (child < 0) {
                log_message("ERROR", "Unable to start an image worker for '%s': %s",
                            item->src_path, strerror(errno));
                finish_image(item, job->output_path, job->temporary_path, -1);
                failures++;
                done++;
                continue;
            }
            if (child == 0) {
                int i;
                /* The worker's own converter is the only child it must stop on a signal. */
                for (i = 0; i < MAX_VIDEO_JOBS; i++) active_video_children[i] = -1;
                _exit(convert_image(item, config, job->temporary_path) == 0 ? 0 : 1);
            }
            job->pid = child;
            active_video_children[slot] = child;
            if (terminate_requested) kill(child, SIGTERM);
            active++;
        }
        if (active == 0) break;

        finished = waitpid(-1, &status, 0);
        if (finished < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (slot = 0; slot < jobs; slot++) {
            ImageJob *job = &pool[slot];
            struct timespec completed_at;
            int result;

            if (job->pid != finished) continue;
            job->pid = -1;
            active_video_children[slot] = -1;
            active--;
            result = WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
            if (finish_image(job->item, job->output_path, job->temporary_path, result) != 0) {
                failures++;
            }
            if (job->item->outgoing_completed && get_monotonic_time(&completed_at) == 0) {
                job->item->processing_seconds = elapsed_seconds(&job->started_at, &completed_at);
            }
            done++;
            print_progressbar(done, image_count);
            if (unlink_source_if_requested(job->item, unlink_sources) != 0) failures++;
            break;
        }
    }
    return failures;
}

/* Bounded copy of a HandBrake status line (snprintf trips -Wrestrict here). */
static void copy_status(char *destination, size_t destination_size, const char *source)
{
    size_t length = strlen(source);
    if (length >= destination_size) length = destination_size - 1;
    memcpy(destination, source, length);
    destination[length] = '\0';
}

typedef struct {
    Item *item;
    pid_t pid;
    int fd;
    size_t number;
    char output_path[MAX_PATH_LEN];
    char temporary_path[MAX_PATH_LEN];
    char line[1024];
    size_t line_length;
    char last_status[128];
    double percent;
    int read_error;
    struct timespec started_at;
} VideoJob;

static int start_video_job(VideoJob *job, char *const argv[], size_t slot)
{
    int pipe_fds[2];
    pid_t child;

    if (pipe(pipe_fds) != 0) return -1;
    child = fork();
    if (child < 0) {
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        return -1;
    }
    if (child == 0) {
        close(pipe_fds[0]);
        redirect_stdin_to_null();
        if (dup2(pipe_fds[1], STDOUT_FILENO) < 0 || dup2(pipe_fds[1], STDERR_FILENO) < 0) _exit(127);
        close(pipe_fds[1]);
        execvp(argv[0], argv);
        dprintf(STDERR_FILENO, "%s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    close(pipe_fds[1]);
    fcntl(pipe_fds[0], F_SETFD, FD_CLOEXEC);
    job->pid = child;
    job->fd = pipe_fds[0];
    job->line_length = 0;
    job->percent = 0.0;
    job->read_error = 0;
    snprintf(job->last_status, sizeof(job->last_status), "Starting");
    active_video_children[slot] = child;
    if (terminate_requested) kill(child, SIGTERM);
    return 0;
}

/* Keep the latest HandBrake status line and its percentage. */
static void video_job_consume(VideoJob *job, const char *chunk, ssize_t length)
{
    ssize_t index;
    for (index = 0; index < length; index++) {
        char character = chunk[index];
        if (character == '\r' || character == '\n') {
            if (job->line_length > 0) {
                char *progress;
                job->line[job->line_length] = '\0';
                progress = strstr(job->line, "Encoding: task");
                if (progress != NULL) {
                    char *comma = strchr(progress, ',');
                    copy_status(job->last_status, sizeof(job->last_status), progress);
                    if (comma != NULL) job->percent = strtod(comma + 1, NULL);
                } else {
                    copy_status(job->last_status, sizeof(job->last_status), job->line);
                }
                job->line_length = 0;
            }
        } else if (job->line_length < sizeof(job->line) - 1) {
            job->line[job->line_length++] = character;
        }
    }
}

static int last_status_width;

static void clear_status_line(void)
{
    if (last_status_width > 0) {
        printf("\r%*s\r", last_status_width, "");
        last_status_width = 0;
    }
}

static void print_pool_status(VideoJob *jobs, int slots, unsigned int tick)
{
    char status[512];
    size_t used = 0;
    int slot;
    int written = snprintf(status, sizeof(status), "  ╰─  %c  ", "\\|/-"[tick % 4]);

    if (written > 0) used = (size_t)written;
    for (slot = 0; slot < slots && used < sizeof(status); slot++) {
        if (jobs[slot].pid <= 0) continue;
        written = snprintf(status + used, sizeof(status) - used, " [%zu] %5.1f%%",
                           jobs[slot].number, jobs[slot].percent);
        if (written < 0) break;
        used += (size_t)written;
    }
    if (used >= sizeof(status)) used = sizeof(status) - 1;
    printf("\r%s", status);
    if ((int)used < last_status_width) printf("%*s", last_status_width - (int)used, "");
    last_status_width = (int)used;
    fflush(stdout);
}

/* Reap a job whose output pipe closed and move its result into place. */
static int complete_video_job(VideoJob *job, size_t slot, size_t video_count, int unlink_sources)
{
    int status = 0;
    int result;
    struct timespec completed_at;
    char completed_timestamp[32];
    char processing_time[32];

    if (job->line_length > 0) {
        job->line[job->line_length] = '\0';
        copy_status(job->last_status, sizeof(job->last_status), job->line);
    }
    close(job->fd);
    while (waitpid(job->pid, &status, 0) < 0) {
        if (errno != EINTR) {
            status = -1;
            break;
        }
    }
    active_video_children[slot] = -1;
    job->pid = -1;
    result = (status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0 && !job->read_error) ? 0 : -1;
    if (result != 0) {
        log_message("ERROR", "HandBrake process failed: %s", job->last_status);
    }
    if (get_monotonic_time(&completed_at) != 0) completed_at = job->started_at;
    format_current_timestamp(completed_timestamp, sizeof(completed_timestamp));
    format_elapsed_time(&job->started_at, &completed_at, processing_time, sizeof(processing_time));
    clear_status_line();
    printf("[%zu/%zu] %s %s [%s] (processing time: %s)\n", job->number, video_count,
           result == 0 ? "DONE" : "FAILED", job->item->name, completed_timestamp, processing_time);
    fflush(stdout);
    result = finish_video(job->item, job->output_path, job->temporary_path, result);
    if (job->item->outgoing_completed) {
        job->item->processing_seconds = elapsed_seconds(&job->started_at, &completed_at);
    }
    if (unlink_source_if_requested(job->item, unlink_sources) != 0) result = -1;
    return result;
}

/*
 * Convert every video in list with up to `jobs` HandBrake processes at once.
 * Returns the number of failed videos.
 */
static size_t run_video_pool(ItemList *list, const Config *config, int jobs,
                             size_t video_count, int unlink_sources)
{
    VideoJob pool[MAX_VIDEO_JOBS];
    size_t next = 0;
    size_t started = 0;
    size_t failures = 0;
    int active = 0;
    int slot;
    unsigned int tick = 0;

    for (slot = 0; slot < MAX_VIDEO_JOBS; slot++) {
        pool[slot].pid = -1;
        pool[slot].fd = -1;
        active_video_children[slot] = -1;
    }
    for (;;) {
        struct pollfd fds[MAX_VIDEO_JOBS];
        int fd_slots[MAX_VIDEO_JOBS];
        int fd_count = 0;
        int poll_result;

        /* Fill free slots. */
        while (active < jobs && !terminate_requested && next < list->count) {
            Item *item = &list->items[next++];
            VideoJob *job = NULL;
            char *argv[HANDBRAKE_ARGC];
            int prepared;

            if (item->kind != KIND_VIDEO) continue;
            for (slot = 0; slot < jobs; slot++) {
                if (pool[slot].pid <= 0) {
                    job = &pool[slot];
                    break;
                }
            }
            if (job == NULL) break;
            job->item = item;
            job->number = ++started;
            prepared = prepare_video(item, config, job->output_path, job->temporary_path);
            if (prepared != 0) {
                if (prepared < 0) failures++;
                continue;
            }
            clear_status_line();
            printf("[%zu/%zu] Encoding: %s ==> %s\n", job->number, video_count,
                   item->name, config->output_video_ext);
            fflush(stdout);
            build_handbrake_argv(config, item->src_path, job->temporary_path, argv);
            if (get_monotonic_time(&job->started_at) != 0 ||
                start_video_job(job, argv, (size_t)slot) != 0) {
                log_message("ERROR", "Unable to start HandBrake for '%s': %s",
                            item->src_path, strerror(errno));
                if (finish_video(item, job->output_path, job->temporary_path, -1) != 0) failures++;
                job->pid = -1;
                continue;
            }
            active++;
        }
        if (active == 0) break;

        for (slot = 0; slot < jobs; slot++) {
            if (pool[slot].pid <= 0) continue;
            fds[fd_count].fd = pool[slot].fd;
            fds[fd_count].events = POLLIN;
            fds[fd_count].revents = 0;
            fd_slots[fd_count] = slot;
            fd_count++;
        }
        poll_result = poll(fds, (nfds_t)fd_count, 250);
        if (poll_result < 0 && errno != EINTR) {
            for (slot = 0; slot < fd_count; slot++) pool[fd_slots[slot]].read_error = 1;
        }
        for (slot = 0; slot < fd_count; slot++) {
            VideoJob *job = &pool[fd_slots[slot]];
            int finished = 0;

            if (poll_result < 0) {
                finished = errno != EINTR;
            } else if (fds[slot].revents & (POLLIN | POLLHUP | POLLERR)) {
                char chunk[1024];
                ssize_t bytes_read = read(job->fd, chunk, sizeof(chunk));
                if (bytes_read > 0) {
                    video_job_consume(job, chunk, bytes_read);
                } else if (bytes_read == 0) {
                    finished = 1;
                } else if (errno != EINTR && errno != EAGAIN) {
                    job->read_error = 1;
                    finished = 1;
                }
            }
            if (finished) {
                if (complete_video_job(job, (size_t)fd_slots[slot], video_count, unlink_sources) != 0) {
                    failures++;
                }
                active--;
            }
        }
        if (active > 0) print_pool_status(pool, jobs, tick++);
    }
    clear_status_line();
    return failures;
}

static int run_capture(char *const argv[], char *out, size_t out_size);

/* Read the names in directory (except . and ..) before anything in it changes. */
static int list_directory(const char *directory, PathStack *names)
{
    DIR *dir = opendir(directory);
    struct dirent *entry;

    if (dir == NULL) return -1;
    while ((entry = readdir(dir)) != NULL) {
        if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
        path_stack_push(names, entry->d_name);
    }
    closedir(dir);
    return 0;
}

/* Delete root and everything below it. Links are removed, never followed. */
static void remove_tree(const char *root)
{
    PathStack pending = {0};
    PathStack directories = {0};
    char path[MAX_PATH_LEN];
    size_t i;

    path_stack_push(&pending, root);
    path_stack_push(&directories, root);
    while (pending.count > 0) {
        char *directory = pending.paths[--pending.count];
        PathStack names = {0};
        if (list_directory(directory, &names) == 0) {
            for (i = 0; i < names.count; i++) {
                struct stat info;
                if (path_join(path, sizeof(path), directory, names.paths[i]) != 0) continue;
                if (lstat(path, &info) != 0) continue;
                if (S_ISDIR(info.st_mode)) {
                    path_stack_push(&pending, path);
                    path_stack_push(&directories, path);
                } else {
                    unlink(path);
                }
            }
        }
        path_stack_free(&names);
        free(directory);
    }
    for (i = directories.count; i > 0; i--) rmdir(directories.paths[i - 1]);
    path_stack_free(&pending);
    path_stack_free(&directories);
}

/*
 * Keep only regular files and directories in a fresh extraction. Symbolic
 * links, devices, FIFOs and sockets are removed, so nothing extracted can
 * point outside its folder.
 */
static void sanitize_extracted_tree(const char *root, const char *archive)
{
    PathStack pending = {0};
    char path[MAX_PATH_LEN];
    size_t removed = 0;
    size_t i;

    path_stack_push(&pending, root);
    while (pending.count > 0) {
        char *directory = pending.paths[--pending.count];
        PathStack names = {0};
        if (list_directory(directory, &names) == 0) {
            for (i = 0; i < names.count; i++) {
                struct stat info;
                if (path_join(path, sizeof(path), directory, names.paths[i]) != 0) continue;
                if (lstat(path, &info) != 0) continue;
                if (S_ISDIR(info.st_mode)) {
                    path_stack_push(&pending, path);
                } else if (!S_ISREG(info.st_mode) && unlink(path) == 0) {
                    removed++;
                }
            }
        }
        path_stack_free(&names);
        free(directory);
    }
    path_stack_free(&pending);
    if (removed > 0) {
        log_message("WARNING", "Removed %zu link(s) or special file(s) extracted from '%s'",
                    removed, archive);
    }
}

/*
 * Move a fresh extraction into a folder left by an earlier run. Files with
 * the same name are replaced; a link or file standing where a folder goes
 * is replaced too, and nothing is ever written through a link.
 */
static int merge_extracted_tree(const char *from_root, const char *to_root)
{
    PathStack pending = {0};
    char from_path[MAX_PATH_LEN];
    char to_path[MAX_PATH_LEN];
    int result = 0;
    size_t i;

    path_stack_push(&pending, to_root);
    path_stack_push(&pending, from_root);
    while (pending.count >= 2) {
        char *from = pending.paths[--pending.count];
        char *to = pending.paths[--pending.count];
        PathStack names = {0};

        if (list_directory(from, &names) != 0) result = -1;
        for (i = 0; i < names.count; i++) {
            struct stat from_info;
            struct stat to_info;
            int exists;

            if (path_join(from_path, sizeof(from_path), from, names.paths[i]) != 0 ||
                path_join(to_path, sizeof(to_path), to, names.paths[i]) != 0 ||
                lstat(from_path, &from_info) != 0) {
                result = -1;
                continue;
            }
            exists = lstat(to_path, &to_info) == 0;
            if (exists && S_ISDIR(to_info.st_mode)) {
                if (S_ISDIR(from_info.st_mode)) {
                    path_stack_push(&pending, to_path);
                    path_stack_push(&pending, from_path);
                } else {
                    log_message("WARNING", "Not replacing folder '%s' with an extracted file", to_path);
                }
                continue;
            }
            if (exists && S_ISDIR(from_info.st_mode) && unlink(to_path) != 0) {
                log_message("ERROR", "Unable to replace '%s': %s", to_path, strerror(errno));
                result = -1;
                continue;
            }
            /* rename() replaces a file or link itself, never a link's target. */
            if (rename(from_path, to_path) != 0) {
                log_message("ERROR", "Unable to move '%s' to '%s': %s",
                            from_path, to_path, strerror(errno));
                result = -1;
            }
        }
        path_stack_free(&names);
        free(from);
        free(to);
    }
    path_stack_free(&pending);
    return result;
}

/*
 * Refuse a ZIP archive whose contents would not fit on the disk, or that
 * expands more than 200 times past 1 GiB (a "zip bomb"). Sizes come from
 * the archive's own listing; other formats are not checked in advance.
 */
static int check_zip_size(const Item *item)
{
    char listing[256];
    char *argv[] = {"unzip", "-Zt", item->src_path, NULL};
    char *marker;
    char *start;
    unsigned long long uncompressed;
    struct statvfs disk;

    if (run_capture(argv, listing, sizeof(listing)) != 0) return 0;
    marker = strstr(listing, " bytes uncompressed");
    if (marker == NULL) return 0;
    start = marker;
    while (start > listing && start[-1] >= '0' && start[-1] <= '9') start--;
    if (start == marker) return 0;
    uncompressed = strtoull(start, NULL, 10);
    if (uncompressed > (1ULL << 30) && item->incoming_size > 0 &&
        uncompressed / (unsigned long long)item->incoming_size > 200) {
        log_message("ERROR", "Not extracting '%s': %llu bytes packed into %lld (likely a zip bomb)",
                    item->src_path, uncompressed, (long long)item->incoming_size);
        return -1;
    }
    if (statvfs(item->src_dir, &disk) == 0) {
        unsigned long long available = (unsigned long long)disk.f_bavail * disk.f_frsize;
        if (uncompressed + (1ULL << 30) > available) {
            log_message("ERROR", "Not extracting '%s': it needs %llu bytes, only %llu are free",
                        item->src_path, uncompressed, available);
            return -1;
        }
    }
    return 0;
}

static const char *archive_type(const Item *item)
{
    return strcasecmp(item->extension, ".zip") == 0 ? "zip" :
           strcasecmp(item->extension, ".rar") == 0 ? "rar" : "7z";
}

/* The folder an archive is extracted into: "<name>_<type>" next to it. */
static int archive_folder_path(const Item *item, char *out, size_t out_size)
{
    char name[MAX_PATH_LEN];
    char *dot;
    int written;

    snprintf(name, sizeof(name), "%s", item->name);
    dot = strrchr(name, '.');
    if (dot != NULL) *dot = '\0';
    written = snprintf(out, out_size, "%s/%s_%s", item->src_dir, name, archive_type(item));
    return written < 0 || (size_t)written >= out_size ? -1 : 0;
}

/*
 * The first of names (NULL-terminated) that is installed, or the first name
 * when none is, so the error names the usual program.
 */
static const char *first_program_on_path(const char *const names[])
{
    size_t i;

    for (i = 0; names[i] != NULL; i++) {
        if (program_on_path(names[i])) return names[i];
    }
    return names[0];
}

/*
 * Extract an archive into "<name>_<type>" next to it. The archive is first
 * extracted into a new, empty hidden folder; links and special files are
 * removed there, and only then is the result moved into place (merged into
 * a folder an earlier run left). Extraction runs non-interactively.
 */
static int extract_archive(Item *item, char *directory, size_t directory_size)
{
    char temporary[MAX_PATH_LEN];
    char destination_arg[MAX_PATH_LEN + 3];
    struct stat info;
    const char *type;
    const char *program;
    /* 7-Zip is 7z, 7zz or 7za depending on the distribution, and also reads RAR. */
    static const char *const rar_programs[] = {"unrar", "7z", "7zz", NULL};
    static const char *const seven_zip_programs[] = {"7z", "7zz", "7za", NULL};
    char *argv[10];

    if (require_regular_file(item->src_path, "archive source", &info) != 0) return -1;
    type = archive_type(item);
    {
        int temporary_written = snprintf(temporary, sizeof(temporary), "%s/.ic-extract-XXXXXX",
                                         item->src_dir);
        if (archive_folder_path(item, directory, directory_size) != 0 ||
            temporary_written < 0 || (size_t)temporary_written >= sizeof(temporary)) {
            log_message("ERROR", "Extraction path is too long for '%s'", item->src_path);
            return -1;
        }
    }
    if (lstat(directory, &info) == 0 && !S_ISDIR(info.st_mode)) {
        log_message("ERROR", "Extraction folder '%s' exists and is not a folder", directory);
        return -1;
    }
    if (strcmp(type, "zip") == 0 && check_zip_size(item) != 0) return -1;
    if (mkdtemp(temporary) == NULL) {
        log_message("ERROR", "Unable to create extraction directory in '%s': %s",
                    item->src_dir, strerror(errno));
        return -1;
    }
    program = strcmp(type, "zip") == 0 ? "unzip" :
              first_program_on_path(strcmp(type, "rar") == 0 ? rar_programs : seven_zip_programs);
    if (strcmp(type, "zip") == 0) {
        argv[0] = "unzip"; argv[1] = "-q"; argv[2] = "-o"; argv[3] = item->src_path;
        argv[4] = "-d"; argv[5] = temporary; argv[6] = NULL;
    } else if (strcmp(program, "unrar") == 0) {
        /* unrar treats the destination as a path only when it ends with '/'. */
        snprintf(destination_arg, sizeof(destination_arg), "%s/", temporary);
        argv[0] = "unrar"; argv[1] = "x"; argv[2] = "-o+"; argv[3] = "-y"; argv[4] = "-idq";
        argv[5] = item->src_path; argv[6] = destination_arg; argv[7] = NULL;
    } else {
        /* 7z needs -o<dir>; a bare directory argument is read as a file filter. */
        snprintf(destination_arg, sizeof(destination_arg), "-o%s", temporary);
        argv[0] = (char *)program; argv[1] = "x"; argv[2] = "-y"; argv[3] = "-aoa"; argv[4] = "-bd";
        argv[5] = destination_arg; argv[6] = item->src_path; argv[7] = NULL;
    }
    if (run_process(argv) != 0) {
        remove_tree(temporary);
        log_message("ERROR", "Archive extraction failed for '%s' (is %s installed?)",
                    item->src_path, argv[0]);
        return -1;
    }
    sanitize_extracted_tree(temporary, item->src_path);
    if (lstat(directory, &info) != 0) {
        if (rename(temporary, directory) != 0) {
            log_message("ERROR", "Unable to move extracted files to '%s': %s",
                        directory, strerror(errno));
            remove_tree(temporary);
            return -1;
        }
    } else {
        int merged = merge_extracted_tree(temporary, directory);
        remove_tree(temporary);
        if (merged != 0) {
            log_message("ERROR", "Unable to move every extracted file from '%s' into '%s'",
                        item->src_path, directory);
            return -1;
        }
    }
    item->state = STATE_UNZIPPED;
    log_message("INFO", "Extracted '%s' into '%s'", item->src_path, directory);
    return 0;
}

static void free_items(ItemList *list)
{
    size_t i;
    for (i = 0; i < list->count; i++) {
        free(list->items[i].src_dir); free(list->items[i].dst_dir); free(list->items[i].name);
        free(list->items[i].extension); free(list->items[i].src_path); free(list->items[i].dst_path);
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
static void build_item_list(const Config *config, const char *source_parent,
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
                 destination_path, classify(extension_of(source_name), config),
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
        if (extract_archive(&list->items[i], directory, sizeof(directory)) != 0) {
            (*failures)++;
            continue;
        }
        base = strrchr(directory, '/');
        if (path_join(nested_destination, sizeof(nested_destination), list->items[i].dst_dir,
                      base == NULL ? directory : base + 1) != 0) {
            log_message("ERROR", "Destination path is too long for '%s'", directory);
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

static void format_size(off_t size, char *out, size_t out_size)
{
    static const char *units[] = {"B", "KB", "MB", "GB", "TB", "PB", "EB", "ZB", "YB"};
    double value = (double)size;
    size_t unit = 0;
    int written;

    if (size == 0) {
        snprintf(out, out_size, "0B");
        return;
    }
    while (value >= 1024.0 && unit < sizeof(units) / sizeof(units[0]) - 1) {
        value /= 1024.0;
        unit++;
    }
    written = snprintf(out, out_size, "%.2f %s", value, units[unit]);
    if (written < 0 || (size_t)written >= out_size || unit == 0) return;
    while (written > 0 && out[written - 1] == '0') out[--written] = '\0';
    if (written > 0 && out[written - 1] == '.') out[written++] = '0';
}

static void print_progressbar(size_t iteration, size_t total)
{
    const size_t length = 50;
    size_t filled_length;
    double percent;
    size_t i;

    if (total == 0) return;
    filled_length = length * iteration / total;
    percent = 100.0 * (double)iteration / (double)total;
    printf("\rImage Process: [");
    for (i = 0; i < filled_length; i++) fputs("█", stdout);
    for (i = filled_length; i < length; i++) putchar('-');
    printf("] %.1f%%", percent);
    fflush(stdout);
}

static int print_job_done(const struct timespec *started_at)
{
    char completed_timestamp[32];
    char processing_time[32];
    struct timespec completed_at;

    if (get_monotonic_time(&completed_at) != 0) return -1;
    format_current_timestamp(completed_timestamp, sizeof(completed_timestamp));
    format_elapsed_time(started_at, &completed_at, processing_time, sizeof(processing_time));
    printf("\n╰─ DONE [%s] (processing time: %s)\n\n",
           completed_timestamp, processing_time);
    fflush(stdout);
    return 0;
}

/*
 * Remove every empty directory below root (root itself stays). Directories
 * are collected first and removed deepest first, without recursion.
 */
static void remove_empty_source_directories(const char *root)
{
    PathStack pending = {0};
    PathStack found = {0};
    char child_path[MAX_PATH_LEN];
    size_t i;

    path_stack_push(&pending, root);
    while (pending.count > 0) {
        char *directory = pending.paths[--pending.count];
        DIR *dir = opendir(directory);
        struct dirent *entry;

        if (dir == NULL) {
            log_message("WARNING", "Unable to inspect source directory '%s': %s",
                        directory, strerror(errno));
            free(directory);
            continue;
        }
        while ((entry = readdir(dir)) != NULL) {
            struct stat info;

            if (strcmp(entry->d_name, ".") == 0 || strcmp(entry->d_name, "..") == 0) continue;
            if (path_join(child_path, sizeof(child_path), directory, entry->d_name) != 0) {
                log_message("WARNING", "Source path is too long under '%s'", directory);
                continue;
            }
            if (lstat(child_path, &info) != 0) {
                log_message("WARNING", "Unable to inspect '%s': %s",
                            child_path, strerror(errno));
                continue;
            }
            if (S_ISDIR(info.st_mode)) {
                path_stack_push(&pending, child_path);
                path_stack_push(&found, child_path);
            }
        }
        if (closedir(dir) != 0) {
            log_message("WARNING", "Unable to finish inspecting source directory '%s': %s",
                        directory, strerror(errno));
        }
        free(directory);
    }
    /* Every directory was found after its parent, so going backwards removes children first. */
    for (i = found.count; i > 0; i--) {
        const char *directory = found.paths[i - 1];
        if (rmdir(directory) == 0) {
            log_message("INFO", "Removed empty source directory '%s'", directory);
        } else if (errno != ENOTEMPTY && errno != EEXIST && errno != ENOENT) {
            log_message("WARNING", "Unable to remove empty source directory '%s': %s",
                        directory, strerror(errno));
        }
    }
    path_stack_free(&pending);
    path_stack_free(&found);
}

/*
 * Run argv and keep the first out_size - 1 bytes of its standard output.
 * Standard error is discarded. Returns the exit status, or -1.
 */
static int run_capture(char *const argv[], char *out, size_t out_size)
{
    int pipe_fds[2];
    pid_t child;
    size_t used = 0;
    int status;

    out[0] = '\0';
    if (pipe(pipe_fds) != 0) return -1;
    child = fork();
    if (child < 0) {
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        return -1;
    }
    if (child == 0) {
        int null_fd = open("/dev/null", O_RDWR);
        close(pipe_fds[0]);
        if (null_fd >= 0) {
            dup2(null_fd, STDIN_FILENO);
            dup2(null_fd, STDERR_FILENO);
            if (null_fd > STDERR_FILENO) close(null_fd);
        }
        if (dup2(pipe_fds[1], STDOUT_FILENO) < 0) _exit(127);
        close(pipe_fds[1]);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(pipe_fds[1]);
    active_child = child;
    if (terminate_requested) kill(child, SIGTERM);
    for (;;) {
        char chunk[512];
        ssize_t count = read(pipe_fds[0], chunk, sizeof(chunk));
        if (count == 0) break;
        if (count < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (used < out_size - 1) {
            size_t take = (size_t)count;
            if (take > out_size - 1 - used) take = out_size - 1 - used;
            memcpy(out + used, chunk, take);
            used += take;
        }
    }
    out[used] = '\0';
    close(pipe_fds[0]);
    while (waitpid(child, &status, 0) < 0) {
        if (errno != EINTR) {
            active_child = -1;
            return -1;
        }
    }
    active_child = -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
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
    if ((item->kind == KIND_OTHER || item->kind == KIND_ARCHIVE) &&
        info.st_size != item->incoming_size) {
        log_message("ERROR", "Copy '%s' is %lld bytes but its source is %lld bytes",
                    item->dst_path, (long long)info.st_size, (long long)item->incoming_size);
        return -1;
    }
    if (item->kind == KIND_VIDEO) {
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
static int unlink_source_if_requested(Item *item, int unlink_sources)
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
        log_message("INFO", "Unlinked source file '%s'", item->src_path);
    } else {
        log_message("ERROR", "Unable to unlink source file '%s': %s",
                    item->src_path, strerror(errno));
    }
    return 0;
}

static void print_process_start(const Config *config, const char *log_path)
{
    printf("\nProcess start"
           "\n- incoming:  [%s]"
           "\n- outgoing:  [%s]"
           "\n- log:       [%s]"
           "\n- preset:    [%s]"
           "\n\t- image process: %s"
           "\n\t\t%s"
           "\n\t\t==> %s (with ImageMagick quality = %d)"
           "\n\t- video process: %s"
           "\n\t\t%s"
           "\n\t\t==> %s (with incoming and preset [%s])"
           "\n\t- archive process: %s"
           "\n\t\t.zip,.rar,.7z ==> %s\n\n",
           config->src_dir, config->dst_dir, log_path, config->default_preset,
           config->image_enabled ? "True" : "False", config->image_ext,
           config->output_image_ext, config->output_quality,
           config->video_enabled ? "True" : "False", config->video_ext,
           config->output_video_ext, config->handbrake_preset,
           config->archive_enabled ? "True" : "False",
           config->archive_enabled ? "extracted to <name>_<type>" : "copied as they are");
}

/*
 * --dry-run: show what each file would become, changing nothing. Paths get
 * the same " (N)" suffix a real run would give them next to existing files.
 */
static void print_plan(const ItemList *list, const Config *config, int unlink_sources)
{
    size_t converted = 0, extracted = 0, copied = 0, skipped = 0;
    off_t total = 0;
    char total_size[64];
    size_t i;

    printf("Dry run: nothing is converted, copied, extracted or deleted\n\n");
    for (i = 0; i < list->count; i++) {
        const Item *item = &list->items[i];
        char target[MAX_PATH_LEN];
        const char *action;
        int planned = 0;

        total += item->incoming_size;
        if (item->kind == KIND_IMAGE || item->kind == KIND_VIDEO) {
            int enabled = item->kind == KIND_IMAGE ? config->image_enabled : config->video_enabled;
            const char *extension = item->kind == KIND_IMAGE ? config->output_image_ext :
                                                               config->output_video_ext;
            if (!enabled) {
                action = item->kind == KIND_IMAGE ? "skip (image processing is off)" :
                                                    "skip (video processing is off)";
            } else {
                action = "convert";
                planned = converted_output_path(item->dst_dir, item->name, extension,
                                                target, sizeof(target)) == 0;
            }
        } else if (item->kind == KIND_ARCHIVE) {
            action = "extract";
            planned = archive_folder_path(item, target, sizeof(target)) == 0;
        } else {
            action = "copy";
            planned = reserve_output_path(item->dst_path, target, sizeof(target)) == 0;
        }
        if (!planned && strncmp(action, "skip", 4) != 0) action = "fail (path is too long)";
        if (strncmp(action, "convert", 7) == 0) converted++;
        else if (strncmp(action, "extract", 7) == 0) extracted++;
        else if (strncmp(action, "copy", 4) == 0) copied++;
        else skipped++;
        if (planned) {
            printf("  %-8s %s\n           -> %s\n", action, item->src_path, target);
            log_file_only("INFO", "Dry run: %s '%s' -> '%s'", action, item->src_path, target);
        } else {
            printf("  %s: %s\n", action, item->src_path);
            log_file_only("INFO", "Dry run: %s '%s'", action, item->src_path);
        }
    }
    format_size(total, total_size, sizeof(total_size));
    printf("\n%zu to convert, %zu to extract, %zu to copy, %zu skipped (%s in total)\n",
           converted, extracted, copied, skipped, total_size);
    if (extracted > 0) {
        printf("Files inside archives are planned once the archive is extracted.\n");
    }
    if (unlink_sources) {
        printf("With --unlink, each source is deleted after its output is checked.\n");
    }
    log_message("INFO", "Dry run: %zu to convert, %zu to extract, %zu to copy, %zu skipped",
                converted, extracted, copied, skipped);
}

static void print_result(off_t incoming, off_t outgoing)
{
    char incoming_size[64];
    char outgoing_size[64];
    char completed_at[32];

    format_size(incoming, incoming_size, sizeof(incoming_size));
    format_size(outgoing, outgoing_size, sizeof(outgoing_size));
    format_current_timestamp(completed_at, sizeof(completed_at));
    printf("=IC END OF PROGRAM=================\n"
           "=RESULT============================\n"
           "=COMPLETED AT:[%s]=================\n"
           "=INCOMING SIZE:[%s]================\n"
           "=OUTGOING SIZE:[%s]================\n"
           "===================================\n",
           completed_at, incoming_size, outgoing_size);
}

#define LOG_ROTATE_BYTES (10L * 1024 * 1024)
#define LOG_KEEP_ROTATED 5
#define REPORT_KEEP 100

/*
 * Once the log passes LOG_ROTATE_BYTES it becomes "<log>.1"; older copies
 * move up to "<log>.5" and the oldest is dropped.
 */
static void rotate_log(const char *path)
{
    struct stat info;
    char older[MAX_PATH_LEN];
    char newer[MAX_PATH_LEN];
    int n;

    if (lstat(path, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < LOG_ROTATE_BYTES) return;
    for (n = LOG_KEEP_ROTATED - 1; n >= 1; n--) {
        if (snprintf(newer, sizeof(newer), "%s.%d", path, n) >= (int)sizeof(newer) ||
            snprintf(older, sizeof(older), "%s.%d", path, n + 1) >= (int)sizeof(older)) return;
        if (rename(newer, older) != 0 && errno != ENOENT) return;
    }
    if (snprintf(newer, sizeof(newer), "%s.1", path) >= (int)sizeof(newer)) return;
    rename(path, newer);
}

/* Open the log for appending; a new log is readable by its owner only. */
static FILE *open_log(const char *path)
{
    FILE *file;
    int fd;

    rotate_log(path);
    fd = open(path, O_WRONLY | O_APPEND | O_CREAT, 0600);
    if (fd < 0) return NULL;
    /* Converters started later must not inherit the log file. */
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    file = fdopen(fd, "a");
    if (file == NULL) close(fd);
    return file;
}

static int compare_strings(const void *left, const void *right)
{
    return strcmp(*(char *const *)left, *(char *const *)right);
}

/* Keep the REPORT_KEEP newest "report_*.txt" files in log_dir. */
static void prune_reports(const char *log_dir)
{
    PathStack names = {0};
    PathStack reports = {0};
    char path[MAX_PATH_LEN];
    size_t i;

    if (list_directory(log_dir, &names) != 0) return;
    for (i = 0; i < names.count; i++) {
        size_t length = strlen(names.paths[i]);
        if (strncmp(names.paths[i], "report_", 7) == 0 && length > 11 &&
            strcmp(names.paths[i] + length - 4, ".txt") == 0) {
            path_stack_push(&reports, names.paths[i]);
        }
    }
    path_stack_free(&names);
    if (reports.count > REPORT_KEEP) {
        /* Names carry a sortable timestamp, so the oldest sort first. */
        qsort(reports.paths, reports.count, sizeof(reports.paths[0]), compare_strings);
        for (i = 0; i + REPORT_KEEP < reports.count; i++) {
            struct stat info;
            if (path_join(path, sizeof(path), log_dir, reports.paths[i]) == 0 &&
                lstat(path, &info) == 0 && S_ISREG(info.st_mode)) {
                unlink(path);
            }
        }
    }
    path_stack_free(&reports);
}

static int write_report(const char *log_dir, const ItemList *list,
                        off_t incoming, off_t outgoing)
{
    char report_path[MAX_PATH_LEN];
    char timestamp[32];
    char generated_at[32];
    FILE *report;
    double total_seconds = 0.0;
    size_t outgoing_count = 0;
    size_t i;

    format_current_timestamp(generated_at, sizeof(generated_at));
    {
        time_t now = time(NULL);
        struct tm tm_now;
        localtime_r(&now, &tm_now);
        strftime(timestamp, sizeof(timestamp), "%Y%m%d_%H%M%S", &tm_now);
    }
    {
        /* Two runs in the same second get report_<time>_2.txt and so on. */
        int attempt;
        int fd = -1;
        for (attempt = 1; attempt <= 100 && fd < 0; attempt++) {
            int written = attempt == 1 ?
                snprintf(report_path, sizeof(report_path), "%s/report_%s.txt", log_dir, timestamp) :
                snprintf(report_path, sizeof(report_path), "%s/report_%s_%d.txt", log_dir,
                         timestamp, attempt);
            if (written < 0 || written >= (int)sizeof(report_path)) {
                log_message("ERROR", "Report path is too long");
                return -1;
            }
            fd = open(report_path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
            if (fd < 0 && errno != EEXIST) break;
        }
        report = fd < 0 ? NULL : fdopen(fd, "w");
        if (report == NULL && fd >= 0) close(fd);
    }
    if (report == NULL) {
        log_message("ERROR", "Unable to write report '%s': %s", report_path, strerror(errno));
        return -1;
    }
    fprintf(report, "Incoming report\n");
    fprintf(report, "Generated at: %s\n", generated_at);
    fprintf(report, "Incoming size: %lld bytes\n", (long long)incoming);
    fprintf(report, "Outgoing size: %lld bytes\n", (long long)outgoing);
    fprintf(report, "\nOutgoing files\n");
    fprintf(report, "===============\n");
    for (i = 0; i < list->count; i++) {
        const Item *item = &list->items[i];
        const char *incoming_extension;
        const char *outgoing_extension;

        if (!item->outgoing_completed) continue;
        incoming_extension = item->extension[0] == '\0' ? "(none)" : item->extension;
        outgoing_extension = extension_of(item->dst_path);
        if (*outgoing_extension == '\0') outgoing_extension = "(none)";
        fprintf(report, "Incoming: %s\n", item->src_path);
        fprintf(report, "Outgoing: %s\n", item->dst_path);
        fprintf(report, "Format: %s -> %s\n", incoming_extension, outgoing_extension);
        fprintf(report, "Size: %lld -> %lld bytes\n",
                (long long)item->incoming_size, (long long)item->outgoing_size);
        fprintf(report, "Processing time: %.3f seconds\n\n", item->processing_seconds);
        total_seconds += item->processing_seconds;
        outgoing_count++;
    }
    fprintf(report, "Summary\n");
    fprintf(report, "=======\n");
    fprintf(report, "Outgoing file count: %zu\n", outgoing_count);
    fprintf(report, "Total processing time: %.3f seconds\n", total_seconds);
    fprintf(report, "Average processing time: %.3f seconds\n",
            outgoing_count == 0 ? 0.0 : total_seconds / (double)outgoing_count);
    if (fclose(report) != 0) {
        log_message("ERROR", "Unable to finish report '%s': %s", report_path, strerror(errno));
        return -1;
    }
    log_message("INFO", "Report written: %s", report_path);
    prune_reports(log_dir);
    return 0;
}

/* Start-up banner: the incoming icon (a folder holding two linked nodes)
 * next to the name. Colour terminals get the icon as half-block pixels,
 * two pixels per character; others get the outline drawing.
 * Pixels: T tile, B folder back, F folder front, N big node, H its shine,
 * L link, S small node, . transparent. */
static const char *const banner_pixels[] = {
    "..TTTTTTTTTTTTTTTTTTTTTTTTTT..",
    ".TTTTTTTTTTTTTTTTTTTTTTTTTTTT.",
    "TTTTTTTTTTTTTTTTTTTTTTTTTTTTTT",
    "TTTTTTTTTTTTTTTTTTTTTTTTTTTTTT",
    "TTTTBBBBBBBBBTTTTTTTTTTTTTTTTT",
    "TTTBBBBBBBBBBBTTTTTTTTTTTTTTTT",
    "TTTBBBBNNNNNBBTTTTTTTTTTTTTTTT",
    "TTTBBBNHHNNNNFFFFFFFFFFFFFTTTT",
    "TTTBBNNHHNNNNNFFFFFFFFFFFFFTTT",
    "TTTBBNNNNNNNNNFFFFFFFFFFFFFTTT",
    "TTTBBNNNNNNNNNFFFFFFFFFFFFFTTT",
    "TTTBBNNNNNNNNNFFFFFFFFFFFFFTTT",
    "TTTBBBNNNNNNNLLFFFFFFFFFFFFTTT",
    "TTTBBBFNNNNNLLLLLFFFFFFFFFFTTT",
    "TTTBBBFFFFFFFFLLLLFFFFFFFFFTTT",
    "TTTBBBFFFFFFFFFLLLLSSSFFFFFTTT",
    "TTTBBBFFFFFFFFFFFLSSSSSFFFFTTT",
    "TTTBBBFFFFFFFFFFFFSSSSSFFFFTTT",
    "TTTBBBFFFFFFFFFFFFSSSSSFFFFTTT",
    "TTTBBBFFFFFFFFFFFFFSSSFFFFFTTT",
    "TTTBBBFFFFFFFFFFFFFFFFFFFFFTTT",
    "TTTBBBFFFFFFFFFFFFFFFFFFFFFTTT",
    "TTTBBBFFFFFFFFFFFFFFFFFFFFFTTT",
    "TTTTTTTTTTTTTTTTTTTTTTTTTTTTTT",
    ".TTTTTTTTTTTTTTTTTTTTTTTTTTTT.",
    "..TTTTTTTTTTTTTTTTTTTTTTTTTT..",
};
static const char *const banner_outline[] = {
    "╭────────────────────────────╮",
    "│                            │",
    "│                            │",
    "│   ┌─▄█████▄──┐             │",
    "│   │█████████ └─────────┐   │",
    "│   │█████████           │   │",
    "│   │ ▀████████▄▄        │   │",
    "│   │         ▀███▄▄▄▄   │   │",
    "│   │            ▀█████  │   │",
    "│   │             ▀███▀  │   │",
    "│   └────────────────────┘   │",
    "│                            │",
    "╰────────────────────────────╯",
};
static const char *const banner_word[] = {
    "▀                        ▀",
    "█ █▀▀▄ ▄▀▀▀ ▄▀▀▄ █▀▀▄▀▀▄ █ █▀▀▄ ▄▀▀█",
    "█ █  █ █    █  █ █  █  █ █ █  █ █  █",
    "█ █  █ ▀▄▄▄ ▀▄▄▀ █  █  █ █ █  █ ▀▄▄█",
    "                                ▄▄▄▀",
};
#define BANNER_ROWS (sizeof(banner_outline) / sizeof(banner_outline[0]))
#define BANNER_ICON_COLS 30
#define BANNER_WORD_ROWS (sizeof(banner_word) / sizeof(banner_word[0]))
#define BANNER_WORD_COLS 36
#define BANNER_WORD_TOP 2
#define BANNER_WIDTH 80

typedef enum { COLOR_NONE, COLOR_256, COLOR_24BIT } ColorMode;

typedef struct {
    int r, g, b;
} Rgb;

static Rgb rgb_mix(Rgb a, Rgb b, double t)
{
    Rgb c;
    c.r = (int)(a.r + (b.r - a.r) * t + 0.5);
    c.g = (int)(a.g + (b.g - a.g) * t + 0.5);
    c.b = (int)(a.b + (b.b - a.b) * t + 0.5);
    return c;
}

static int cube_level(int v)
{
    static const int levels[] = {0, 95, 135, 175, 215, 255};
    int best = 0;
    int i;
    for (i = 1; i < 6; i++) {
        if (abs(levels[i] - v) < abs(levels[best] - v)) best = i;
    }
    return best;
}

/* layer is 38 for the foreground and 48 for the background. */
static void set_color(ColorMode mode, int layer, Rgb c)
{
    if (mode == COLOR_24BIT) {
        printf("\033[%d;2;%d;%d;%dm", layer, c.r, c.g, c.b);
    } else {
        printf("\033[%d;5;%dm", layer,
               16 + 36 * cube_level(c.r) + 6 * cube_level(c.g) + cube_level(c.b));
    }
}

/* The tile runs green, blue and red like the icon: each corner has its own
 * colour and the tile fades to deep blue away from the corners. With only
 * 256 colours a smooth fade turns blotchy, so it is cut into three bands. */
static Rgb tile_color(int x, int y, ColorMode mode)
{
    const Rgb corners[4] = {{30, 175, 130}, {190, 70, 70}, {165, 60, 100}, {30, 175, 135}};
    const Rgb blue = {45, 60, 175};
    double u = (double)x / (BANNER_ICON_COLS - 1);
    double v = (double)y / (2 * BANNER_ROWS - 1);
    double w[4];
    double r = 0, g = 0, b = 0, strongest = 0;
    Rgb c;
    int i, nearest = 0;
    w[0] = (1 - u) * (1 - v);
    w[1] = u * (1 - v);
    w[2] = (1 - u) * v;
    w[3] = u * v;
    for (i = 0; i < 4; i++) {
        r += w[i] * corners[i].r;
        g += w[i] * corners[i].g;
        b += w[i] * corners[i].b;
        if (w[i] > strongest) {
            strongest = w[i];
            nearest = i;
        }
    }
    c.r = (int)r;
    c.g = (int)g;
    c.b = (int)b;
    if (mode == COLOR_256) {
        c = corners[nearest];
        return strongest > 0.75 ? c : strongest > 0.6 ? rgb_mix(c, blue, 0.5) : blue;
    }
    return rgb_mix(c, blue, strongest > 0.5 ? 2.0 * (1.0 - strongest) : 1.0);
}

/* Returns 0 for a transparent pixel. */
static int pixel_color(int x, int y, ColorMode mode, Rgb *out)
{
    static const Rgb back = {150, 195, 250};
    static const Rgb front = {100, 120, 205};
    static const Rgb node = {255, 55, 15};
    static const Rgb highlight = {255, 160, 120};
    static const Rgb small_node = {255, 130, 85};
    static const Rgb link = {255, 105, 75};
    switch (banner_pixels[y][x]) {
    case 'T': *out = tile_color(x, y, mode); return 1;
    case 'B': *out = back; return 1;
    case 'F': *out = front; return 1;
    case 'N': *out = node; return 1;
    case 'H': *out = highlight; return 1;
    case 'S': *out = small_node; return 1;
    case 'L': *out = link; return 1;
    default: return 0;
    }
}

static void print_icon_row(int row, ColorMode mode)
{
    int x;
    if (mode == COLOR_NONE) {
        fputs(banner_outline[row], stdout);
        return;
    }
    for (x = 0; x < BANNER_ICON_COLS; x++) {
        Rgb top, bottom;
        int has_top = pixel_color(x, 2 * row, mode, &top);
        int has_bottom = pixel_color(x, 2 * row + 1, mode, &bottom);
        if (has_top && has_bottom) {
            set_color(mode, 38, top);
            set_color(mode, 48, bottom);
            fputs("▀", stdout);
        } else if (has_top || has_bottom) {
            fputs("\033[49m", stdout);
            set_color(mode, 38, has_top ? top : bottom);
            fputs(has_top ? "▀" : "▄", stdout);
        } else {
            fputs("\033[0m ", stdout);
        }
    }
    fputs("\033[0m", stdout);
}

static Rgb word_color(int col)
{
    const Rgb from = {120, 185, 255};
    const Rgb middle = {175, 135, 240};
    const Rgb to = {255, 125, 85};
    double t = (double)col / (BANNER_WORD_COLS - 1);
    return t < 0.5 ? rgb_mix(from, middle, t * 2) : rgb_mix(middle, to, t * 2 - 1);
}

/* The name, coloured from blue to orange across its width. */
static void print_word_row(const char *art, ColorMode mode)
{
    const unsigned char *p = (const unsigned char *)art;
    int col = 0;
    while (*p != '\0') {
        int len = *p < 0x80 ? 1 : *p < 0xE0 ? 2 : *p < 0xF0 ? 3 : 4;
        if (mode != COLOR_NONE && *p != ' ') set_color(mode, 38, word_color(col));
        fwrite(p, 1, (size_t)len, stdout);
        p += len;
        col++;
    }
    if (mode != COLOR_NONE) fputs("\033[0m", stdout);
}

static int terminal_columns(void)
{
    struct winsize size;
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0) return size.ws_col;
    return 0;
}

/* Shown when a run starts. Pipes, logs and windows narrower than the banner
 * get the plain version line; NO_COLOR or TERM=dumb get the outline icon. */
static void print_banner(void)
{
    const char *term = getenv("TERM");
    const char *colorterm = getenv("COLORTERM");
    const char *no_color = getenv("NO_COLOR");
    ColorMode mode = COLOR_256;
    size_t row;

    if (!isatty(STDOUT_FILENO) || terminal_columns() < BANNER_WIDTH) {
        printf("\nincoming version %s, built with C\n", INCOMING_VERSION);
        return;
    }
    if ((no_color != NULL && no_color[0] != '\0') || term == NULL || strcmp(term, "dumb") == 0) {
        mode = COLOR_NONE;
    } else if (colorterm != NULL &&
               (strstr(colorterm, "truecolor") != NULL || strstr(colorterm, "24bit") != NULL)) {
        mode = COLOR_24BIT;
    }
    putchar('\n');
    for (row = 0; row < BANNER_ROWS; row++) {
        fputs("  ", stdout);
        print_icon_row((int)row, mode);
        if (row >= BANNER_WORD_TOP && row < BANNER_WORD_TOP + BANNER_WORD_ROWS) {
            fputs("    ", stdout);
            print_word_row(banner_word[row - BANNER_WORD_TOP], mode);
        } else if (row == 8) {
            printf(mode != COLOR_NONE ? "    \033[1mincoming version %s, built with C\033[0m" : "    incoming version %s, built with C",
                   INCOMING_VERSION);
        } else if (row == 9) {
            printf(mode != COLOR_NONE ? "    \033[2m%s\033[0m" : "    %s",
                   "convert images and videos, extract archives");
        } else if (row == 11) {
            printf(mode != COLOR_NONE ? "    \033[2mMade by %s\033[0m" : "    Made by %s",
                   INCOMING_VENDOR);
        } else if (row == 12) {
            printf(mode != COLOR_NONE ? "    \033[2m%s\033[0m" : "    %s",
                   &INCOMING_HOMEPAGE[sizeof("https://") - 1]);
        }
        putchar('\n');
    }
    putchar('\n');
}

static void print_version(void)
{
    printf("incoming version %s, built with C\n", INCOMING_VERSION);
    printf("Made by %s\n", INCOMING_VENDOR);
    printf("%s\n", INCOMING_HOMEPAGE);
}

static void print_usage(void)
{
    printf("incoming %s - convert images and videos, extract archives\n\n", INCOMING_VERSION);
    puts("Usage: incoming [options]");
    puts("  -i, --src_dir_path PATH  Source directory or file");
    puts("  -o, --dst_dir_path PATH  Destination directory");
    puts("  -p, --user_preset NAME   Preset in ~/.config/incoming/preset");
    puts("  -s, --settings            Open ~/.config/incoming");
    puts("  -d, --dummy               Create dummy files");
    puts("  -u, --unlink              Delete processed source files");
    puts("  -n, --dry-run             Show what would happen; change nothing");
    puts("  -j, --video_jobs N|auto   Videos converted at once (default: preset)");
    puts("  -J, --image_jobs N|auto   Images converted at once (default: preset, else auto)");
    puts("  -v, --version             Show version");
    puts("  -h, --help                Show this help");
    printf("\nMade by %s - %s\n", INCOMING_VENDOR, INCOMING_HOMEPAGE);
}

/* Whether an executable named name is on PATH. */
static int program_on_path(const char *name)
{
    const char *path = getenv("PATH");
    char candidate[MAX_PATH_LEN];

    while (path != NULL && *path != '\0') {
        const char *colon = strchr(path, ':');
        size_t length = colon == NULL ? strlen(path) : (size_t)(colon - path);
        /* An empty PATH entry means the current directory. */
        int written = length == 0 ?
            snprintf(candidate, sizeof(candidate), "./%s", name) :
            snprintf(candidate, sizeof(candidate), "%.*s/%s", (int)length, path, name);
        if (written > 0 && (size_t)written < sizeof(candidate) && access(candidate, X_OK) == 0) {
            return 1;
        }
        path = colon == NULL ? NULL : colon + 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    Config config;
    ItemList list = {0};
    int dummy = 0;
    int unlink_sources = 0;
    int open_settings = 0;
    int dry_run = 0;
    const char *user_preset = NULL;
    const char *video_jobs_option = NULL;
    const char *image_jobs_option = NULL;
    int i;
    struct stat source_info;
    char log_dir[MAX_PATH_LEN];
    char log_path[MAX_PATH_LEN];
    const char *home = getenv("HOME");
    const char *source_root = NULL;
    const char *log_filename;
    size_t failures = 0;
    char source_parent[MAX_PATH_LEN];
    const char *source_name = NULL;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--version") == 0) {
            print_version();
            return 0;
        }
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage();
            return 0;
        }
    }
    if (load_config(&config) != 0) return EXIT_FAILURE;
    if (home == NULL) return EXIT_FAILURE;
    if (config.custom_log_file_path[0] != '\0') {
        if (config.custom_log_file_path[0] == '/') {
            if (snprintf(log_dir, sizeof(log_dir), "%s", config.custom_log_file_path) >=
                (int)sizeof(log_dir)) {
                fprintf(stderr, "Custom log directory path is too long\n");
                return EXIT_FAILURE;
            }
        } else if (snprintf(log_dir, sizeof(log_dir), "%s/%s", home,
                            config.custom_log_file_path) >= (int)sizeof(log_dir)) {
            fprintf(stderr, "Custom log directory path is too long\n");
            return EXIT_FAILURE;
        }
    } else {
        if (snprintf(log_dir, sizeof(log_dir), "%s/.config/log", home) >= (int)sizeof(log_dir)) {
            fprintf(stderr, "Log directory path is too long\n");
            return EXIT_FAILURE;
        }
    }
    if (config.create_log_dst_dir && mkdir_p(log_dir) != 0) {
        fprintf(stderr, "Unable to create log directory '%s': %s\n", log_dir, strerror(errno));
        return EXIT_FAILURE;
    }
    log_filename = config.log_filename[0] == '\0' ? "ic_log.log" : config.log_filename;
    if (path_join(log_path, sizeof(log_path), log_dir, log_filename) != 0) {
        fprintf(stderr, "Log file path is too long\n");
        return EXIT_FAILURE;
    }
    log_file = open_log(log_path);
    if (log_file == NULL) {
        fprintf(stderr, "Unable to open log file '%s': %s\n", log_path, strerror(errno));
        return EXIT_FAILURE;
    }
    if (install_signal_handlers() != 0) {
        fclose(log_file);
        return EXIT_FAILURE;
    }
    {
        char preset_path[MAX_PATH_LEN];
        if (config.default_preset[0] == '/') {
            if (snprintf(preset_path, sizeof(preset_path), "%s", config.default_preset) >=
                (int)sizeof(preset_path)) {
                log_message("ERROR", "Default preset path is too long");
                fclose(log_file);
                return EXIT_FAILURE;
            }
        } else if (snprintf(preset_path, sizeof(preset_path), "%s/%s", home,
                            config.default_preset) >= (int)sizeof(preset_path)) {
            log_message("ERROR", "Default preset path is too long");
            fclose(log_file);
            return EXIT_FAILURE;
        }
        if (apply_preset_file(&config, preset_path) != 0) {
            fclose(log_file);
            return EXIT_FAILURE;
        }
    }
    for (i = 1; i < argc; i++) {
        if ((strcmp(argv[i], "-i") == 0 || strcmp(argv[i], "--src_dir_path") == 0) && i + 1 < argc) snprintf(config.src_dir, sizeof(config.src_dir), "%s", argv[++i]);
        else if ((strcmp(argv[i], "-o") == 0 || strcmp(argv[i], "--dst_dir_path") == 0) && i + 1 < argc) snprintf(config.dst_dir, sizeof(config.dst_dir), "%s", argv[++i]);
        else if ((strcmp(argv[i], "-p") == 0 || strcmp(argv[i], "--user_preset") == 0) && i + 1 < argc) user_preset = argv[++i];
        else if (strcmp(argv[i], "-d") == 0 || strcmp(argv[i], "--dummy") == 0) dummy = 1;
        else if (strcmp(argv[i], "-u") == 0 || strcmp(argv[i], "--unlink") == 0) unlink_sources = 1;
        else if (strcmp(argv[i], "-n") == 0 || strcmp(argv[i], "--dry-run") == 0) dry_run = 1;
        else if (strcmp(argv[i], "-s") == 0 || strcmp(argv[i], "--settings") == 0) open_settings = 1;
        else if ((strcmp(argv[i], "-j") == 0 || strcmp(argv[i], "--video_jobs") == 0) && i + 1 < argc) video_jobs_option = argv[++i];
        else if ((strcmp(argv[i], "-J") == 0 || strcmp(argv[i], "--image_jobs") == 0) && i + 1 < argc) image_jobs_option = argv[++i];
        else if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--version") == 0) { return 0; }
        else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) { return 0; }
        else { print_usage(); return 2; }
    }
    print_banner();
    if (open_settings) {
        char settings_dir[MAX_PATH_LEN];
        int can_open = home != NULL;
#if defined(__APPLE__)
        char *open_args[] = {"open", NULL, NULL};
#else
        char *open_args[] = {"xdg-open", NULL, NULL};
        const char *display = getenv("DISPLAY");
        const char *wayland = getenv("WAYLAND_DISPLAY");
        /* Without a desktop (SSH, servers) xdg-open would start a text browser or fail. */
        if ((display == NULL || display[0] == '\0') && (wayland == NULL || wayland[0] == '\0')) can_open = 0;
#endif
        snprintf(settings_dir, sizeof(settings_dir), "%s/.config/incoming", home == NULL ? "." : home);
        open_args[1] = settings_dir;
        printf("Settings: %s\n", settings_dir);
        fflush(stdout);
        if (can_open && run_process(open_args) != 0) log_message("ERROR", "Unable to open settings directory");
        return 0;
    }
    trim_trailing_slash(config.src_dir);
    trim_trailing_slash(config.dst_dir);
    if (config.src_dir[0] == '\0') {
        log_message("ERROR", "No input given: pass -i PATH or set src_dir_path in settings.json");
        fclose(log_file);
        return 2;
    }
    /* With no output given, use "[IC]<input>" next to the input, as for output == input. */
    if (config.dst_dir[0] == '\0' || strcmp(config.src_dir, config.dst_dir) == 0) {
        char parent[MAX_PATH_LEN];
        char *base;
        snprintf(parent, sizeof(parent), "%s", config.src_dir);
        base = strrchr(parent, '/');
        if (base != NULL) {
            *base = '\0';
            if (snprintf(config.dst_dir, sizeof(config.dst_dir), "%s/[IC]%s", parent, base + 1) >=
                (int)sizeof(config.dst_dir)) {
                log_message("ERROR", "Destination path is too long");
                fclose(log_file);
                return EXIT_FAILURE;
            }
        } else if (snprintf(config.dst_dir, sizeof(config.dst_dir), "[IC]%s", parent) >=
                   (int)sizeof(config.dst_dir)) {
            log_message("ERROR", "Destination path is too long");
            fclose(log_file);
            return EXIT_FAILURE;
        }
    }
    if (stat(config.src_dir, &source_info) != 0) {
        log_message("ERROR", "Unable to access source path '%s': %s",
                    config.src_dir, strerror(errno));
        fclose(log_file);
        return EXIT_FAILURE;
    }
    if (!S_ISREG(source_info.st_mode) && !S_ISDIR(source_info.st_mode)) {
        log_message("ERROR", "Source path is neither a regular file nor a directory: '%s'",
                    config.src_dir);
        fclose(log_file);
        return EXIT_FAILURE;
    }
    if (S_ISDIR(source_info.st_mode)) {
        source_root = config.src_dir;
    }
    if (!dry_run && mkdir_p(config.dst_dir) != 0) {
        log_message("ERROR", "Unable to create destination '%s': %s",
                    config.dst_dir, strerror(errno));
        fclose(log_file);
        return EXIT_FAILURE;
    }
    {
        struct stat destination_info;
        if (stat(config.dst_dir, &destination_info) == 0) {
            if (source_root != NULL && destination_info.st_dev == source_info.st_dev &&
                destination_info.st_ino == source_info.st_ino) {
                log_message("ERROR", "Source and destination are the same directory: '%s'",
                            config.src_dir);
                fclose(log_file);
                return EXIT_FAILURE;
            }
            /* Never feed earlier outputs back in when the destination is inside the source. */
            excluded_dir_dev = destination_info.st_dev;
            excluded_dir_ino = destination_info.st_ino;
            excluded_dir_set = 1;
        }
    }
    if (user_preset != NULL) {
        if (snprintf(config.default_preset, sizeof(config.default_preset),
                     "%s/.config/incoming/preset/%s.json", home, user_preset) >=
            (int)sizeof(config.default_preset)) {
            log_message("ERROR", "User preset path is too long");
            fclose(log_file);
            return EXIT_FAILURE;
        }
        if (apply_preset_file(&config, config.default_preset) != 0) {
            fclose(log_file);
            return EXIT_FAILURE;
        }
    }
    if (config.image_enabled && config.remove_gps_exif && !config.remove_all_exif &&
        !program_on_path("exiftool")) {
        /* Never write a photo with its location when the user asked for it to go. */
        log_message("WARNING", "remove_only_gps_exif_data needs exiftool, which is not installed; "
                    "removing all EXIF data instead");
        config.remove_all_exif = 1;
    }
    if (video_jobs_option != NULL) {
        char *end = NULL;
        long requested;
        if (strcmp(video_jobs_option, "auto") == 0) {
            snprintf(config.video_parallel_mode, sizeof(config.video_parallel_mode), "auto");
        } else {
            errno = 0;
            requested = strtol(video_jobs_option, &end, 10);
            if (errno != 0 || end == video_jobs_option || *end != '\0' ||
                requested < 1 || requested > MAX_VIDEO_JOBS) {
                log_message("ERROR", "--video_jobs must be auto or 1-%d", MAX_VIDEO_JOBS);
                fclose(log_file);
                return 2;
            }
            snprintf(config.video_parallel_mode, sizeof(config.video_parallel_mode), "fixed");
            config.video_jobs = (int)requested;
            if (config.video_max_jobs < config.video_jobs) config.video_max_jobs = config.video_jobs;
        }
    }
    if (image_jobs_option != NULL) {
        char *end = NULL;
        long requested;
        if (strcmp(image_jobs_option, "auto") == 0) {
            config.image_jobs = 0;
        } else {
            errno = 0;
            requested = strtol(image_jobs_option, &end, 10);
            if (errno != 0 || end == image_jobs_option || *end != '\0' ||
                requested < 1 || requested > MAX_VIDEO_JOBS) {
                log_message("ERROR", "--image_jobs must be auto or 1-%d", MAX_VIDEO_JOBS);
                fclose(log_file);
                return 2;
            }
            config.image_jobs = (int)requested;
        }
    }
    config.use_handbrake = 1;
    if (config.handbrake_preset[0] != '/' && config.handbrake_preset[0] != '\0') {
        char preset_path[MAX_PATH_LEN];
        if (snprintf(preset_path, sizeof(preset_path), "%s/%s", home,
                     config.handbrake_preset) >= (int)sizeof(preset_path)) {
            log_message("ERROR", "HandBrake preset path is too long");
            fclose(log_file);
            return EXIT_FAILURE;
        }
        snprintf(config.handbrake_preset, sizeof(config.handbrake_preset), "%s", preset_path);
    }
#if !defined(__APPLE__)
    if (config.video_enabled && !dummy && config.handbrake_preset[0] != '\0' &&
        access(config.handbrake_preset, R_OK) == 0) {
        char encoder[64];
        read_handbrake_encoder(&config, encoder, sizeof(encoder));
        config.encoder_fallback = software_encoder_for(encoder);
    }
#endif
    print_process_start(&config, log_path);
    if (S_ISREG(source_info.st_mode)) {
        const char *slash = strrchr(config.src_dir, '/');
        if (slash == NULL) {
            snprintf(source_parent, sizeof(source_parent), ".");
            source_name = config.src_dir;
        } else {
            snprintf(source_parent, sizeof(source_parent), "%.*s",
                     slash == config.src_dir ? 1 : (int)(slash - config.src_dir), config.src_dir);
            source_name = slash + 1;
        }
    }
    build_item_list(&config, source_parent, source_name, source_root != NULL,
                    !dummy && !dry_run, &list, &failures);
    log_message("INFO", "Incoming list (%zu files)", list.count);
    for (i = 0; (size_t)i < list.count; i++) {
        log_file_only("INFO", "Incoming: '%s' (%lld bytes)",
                    list.items[i].src_path, (long long)list.items[i].incoming_size);
    }
    if (dry_run) {
        print_plan(&list, &config, unlink_sources);
        free_items(&list);
        path_set_free(&reserved_outputs);
        fclose(log_file);
        return failures > 0 ? EXIT_FAILURE : EXIT_SUCCESS;
    }
    {
        size_t image_count = 0;
        size_t image_index = 0;
        struct timespec image_started_at;

        if (get_monotonic_time(&image_started_at) != 0) {
            free_items(&list);
            if (log_file != NULL) fclose(log_file);
            return EXIT_FAILURE;
        }
        int image_jobs;
        char image_jobs_reason[128];

        for (i = 0; (size_t)i < list.count && !terminate_requested; i++) {
            if (list.items[i].kind == KIND_IMAGE) image_count++;
        }
        image_jobs = decide_image_jobs(&config, image_count, image_jobs_reason, sizeof(image_jobs_reason));
        if (dummy || !config.image_enabled) image_jobs = 1;
        if (image_count > 0) log_message("INFO", "Image jobs: %d (%s)", image_jobs, image_jobs_reason);
        if (image_jobs > 1 && !terminate_requested) {
            config.image_single_thread = 1;
            failures += run_image_pool(&list, &config, image_jobs, image_count, unlink_sources);
            config.image_single_thread = 0;
        }
        for (i = 0; (size_t)i < list.count && !terminate_requested && image_jobs == 1; i++) {
            Item *item = &list.items[i];
            struct timespec item_started_at;
            struct timespec item_completed_at;
            if (item->kind != KIND_IMAGE) continue;
            if (get_monotonic_time(&item_started_at) != 0) {
                free_items(&list);
                if (log_file != NULL) fclose(log_file);
                return EXIT_FAILURE;
            }
            if (dummy && item->state == STATE_INCOMING) {
                if (mkdir_p(item->dst_dir) == 0 &&
                    write_dummy_file(item->dst_path) == 0) {
                    item->state = STATE_DUMMY;
                }
            } else if (process_image(item, &config) != 0) {
                failures++;
            }
            if (item->outgoing_completed) {
                if (get_monotonic_time(&item_completed_at) != 0) {
                    free_items(&list);
                    if (log_file != NULL) fclose(log_file);
                    return EXIT_FAILURE;
                }
                item->processing_seconds = elapsed_seconds(&item_started_at, &item_completed_at);
            }
            image_index++;
            print_progressbar(image_index, image_count);
            if (unlink_source_if_requested(item, unlink_sources) != 0) failures++;
        }
        if (print_job_done(&image_started_at) != 0) {
            free_items(&list);
            if (log_file != NULL) fclose(log_file);
            return EXIT_FAILURE;
        }
    }
    {
        size_t video_count = 0;
        size_t video_index = 0;
        int video_jobs;
        char jobs_reason[256];

        for (i = 0; (size_t)i < list.count && !terminate_requested; i++) {
            if (list.items[i].kind == KIND_VIDEO) video_count++;
        }
        video_jobs = decide_video_jobs(&config, video_count, jobs_reason, sizeof(jobs_reason));
        if (dummy || !config.video_enabled || !config.use_handbrake) video_jobs = 1;
        printf("Video Process (total: %zu, jobs: %d)\n", video_count, video_jobs);
        log_message("INFO", "Video jobs: %d (%s)", video_jobs, jobs_reason);
        if (video_count > 0 && config.encoder_fallback != NULL) {
            log_message("WARNING", "The HandBrake preset's encoder works only on macOS; using %s "
                        "(set VideoEncoder in %s to choose another)",
                        config.encoder_fallback, config.handbrake_preset);
        }
        if (video_count > 0 && config.video_enabled && !dummy && !program_on_path("HandBrakeCLI")) {
            log_message("ERROR", "HandBrakeCLI is not installed, so videos cannot be converted");
        }
        for (i = 0; (size_t)i < list.count && !terminate_requested; i++) {
            Item *item = &list.items[i];
            struct timespec item_started_at;
            struct timespec item_completed_at;
            if (item->kind == KIND_IMAGE) continue;
            if (get_monotonic_time(&item_started_at) != 0) {
                free_items(&list);
                if (log_file != NULL) fclose(log_file);
                return EXIT_FAILURE;
            }
            if (dummy && item->state == STATE_INCOMING) {
                if (mkdir_p(item->dst_dir) == 0 &&
                    write_dummy_file(item->dst_path) == 0) {
                    item->state = STATE_DUMMY;
                }
            } else if (item->kind == KIND_VIDEO && video_jobs > 1) {
                continue; /* converted together below */
            } else if (item->kind == KIND_VIDEO) {
                video_index++;
                printf("\n[%zu/%zu] Encoding: %s\n", video_index, video_count, item->name);
                fflush(stdout);
                if (process_video(item, &config) != 0) failures++;
            } else if (item->kind == KIND_ARCHIVE && item->state == STATE_UNZIPPED) {
                /* Already extracted while building the list. */
            } else if (item->state == STATE_INCOMING) {
                /* Other files, and archives that were not extracted, are copied as they are. */
                char output_path[MAX_PATH_LEN];
                struct stat info;
                if (mkdir_p(item->dst_dir) != 0) {
                    log_message("ERROR", "Unable to create destination directory '%s': %s",
                                item->dst_dir, strerror(errno));
                    failures++;
                } else if (reserve_output_path(item->dst_path, output_path, sizeof(output_path)) != 0) {
                    log_message("ERROR", "Output path is too long for '%s'", item->src_path);
                    failures++;
                } else if (unlink_sources && move_file(item->src_path, output_path) == 0 &&
                           lstat(output_path, &info) == 0) {
                    /* Same volume: moved in place of copy + delete; nothing left to unlink. */
                    mark_outgoing(item, output_path, info.st_size);
                    item->state = STATE_DELETED;
                    printf("✓ Moved: %s\n", item->src_path);
                    fflush(stdout);
                    log_message("INFO", "Moved source file '%s' to '%s'", item->src_path, output_path);
                } else if (copy_file(item->src_path, output_path) == 0 &&
                           require_regular_file(output_path, "copied output", &info) == 0) {
                    mark_outgoing(item, output_path, info.st_size);
                } else {
                    failures++;
                }
            }
            if (item->outgoing_completed) {
                if (get_monotonic_time(&item_completed_at) != 0) {
                    free_items(&list);
                    if (log_file != NULL) fclose(log_file);
                    return EXIT_FAILURE;
                }
                item->processing_seconds = elapsed_seconds(&item_started_at, &item_completed_at);
            }
            if (unlink_source_if_requested(item, unlink_sources) != 0) failures++;
        }
        if (video_jobs > 1 && !terminate_requested) {
            failures += run_video_pool(&list, &config, video_jobs, video_count, unlink_sources);
        }
    }
    {
        size_t outgoing_count = 0;

        for (i = 0; (size_t)i < list.count; i++) {
            if (list.items[i].outgoing_completed) outgoing_count++;
        }
        log_message("INFO", "Outgoing list (%zu files)", outgoing_count);
        for (i = 0; (size_t)i < list.count; i++) {
            const Item *item = &list.items[i];
            if (!item->outgoing_completed) continue;
            log_file_only("INFO", "Outgoing: '%s' (from '%s', %lld bytes)",
                        item->dst_path, item->src_path, (long long)item->outgoing_size);
        }
    }
    if (unlink_sources && source_root != NULL) {
        remove_empty_source_directories(source_root);
    }
    {
        off_t incoming = 0, outgoing = 0;
        for (i = 0; (size_t)i < list.count; i++) {
            incoming += list.items[i].incoming_size;
            if (list.items[i].outgoing_completed) outgoing += list.items[i].outgoing_size;
        }
        if (terminate_requested) {
            log_message("WARNING", "Termination requested; writing partial report");
        }
        print_result(incoming, outgoing);
        log_message("INFO", "Result incoming=%lld outgoing=%lld",
                    (long long)incoming, (long long)outgoing);
        if (write_report(log_dir, &list, incoming, outgoing) != 0) {
            free_items(&list);
            if (log_file != NULL) fclose(log_file);
            return EXIT_FAILURE;
        }
    }
    free_items(&list);
    path_set_free(&reserved_outputs);
    if (failures > 0) {
        log_message("ERROR", "%zu file(s) failed; see the log for details", failures);
    }
    if (log_file != NULL) fclose(log_file);
    if (terminate_requested) return 128 + terminate_requested;
    return failures > 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
