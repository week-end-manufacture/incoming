#include "common.h"
#include "files.h"
#include "log.h"
#include "paths.h"
#include "process.h"

PathSet reserved_outputs;

/*
 * Pick the output path for this run. An output never replaces a file that is
 * already in the destination (for example from an earlier run), and two
 * inputs that map to the same output (photo.png and photo.jpg both becoming
 * photo.jpg) never overwrite each other: later ones get " (1)", " (2)", ...
 */
int reserve_output_path(const char *desired, char *out, size_t out_size)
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
 * extension is kept so converters can still infer the output format. The
 * number keeps the pages of "a.tif" (see image.c) apart from "a-0.png".
 */
int temporary_output_path(const char *final_path, char *out, size_t out_size)
{
    static unsigned int number;
    const char *slash = strrchr(final_path, '/');
    int written;

    number++;
    if (slash == NULL) {
        written = snprintf(out, out_size, ".ic-partial-%ld-%u-%s", (long)getpid(), number, final_path);
    } else {
        written = snprintf(out, out_size, "%.*s/.ic-partial-%ld-%u-%s",
                           (int)(slash - final_path), final_path, (long)getpid(), number, slash + 1);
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
int commit_output(const char *temporary_path, char *final_path)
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

void discard_output(const char *temporary_path)
{
    if (unlink(temporary_path) != 0 && errno != ENOENT) {
        log_message("WARNING", "Unable to remove partial output '%s': %s",
                    temporary_path, strerror(errno));
    }
}

int mkdir_p(const char *path)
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
    (void)fchmod(output, info.st_mode & 0777);
#if defined(__linux__)
    {
        struct timespec times[2];
        times[0] = info.st_atim;
        times[1] = info.st_mtim;
        (void)futimens(output, times);
    }
#endif
}

/*
 * Copy into a temporary file and rename it into place, so an interrupted or
 * failed copy never leaves a truncated file under the final name.
 */
int copy_file(const char *source, char *destination)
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
int move_file(const char *source, const char *destination)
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

int write_dummy_file(const char *desired)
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

int require_regular_file(const char *path, const char *purpose, struct stat *info)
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

int read_file(const char *path, char **contents)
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

/* Replace the extension of name with new_extension and join it onto directory. */
int converted_output_path(const char *directory, const char *name,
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

/* Read the names in directory (except . and ..) before anything in it changes. */
int list_directory(const char *directory, PathStack *names)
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
void remove_tree(const char *root)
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

void format_size(off_t size, char *out, size_t out_size)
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

/*
 * Remove every empty directory below root (root itself stays). Directories
 * are collected first and removed deepest first, without recursion.
 */
void remove_empty_source_directories(const char *root)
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
