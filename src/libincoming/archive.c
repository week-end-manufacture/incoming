#include "common.h"
#include "archive.h"
#include "files.h"
#include "log.h"
#include "paths.h"
#include "process.h"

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
int archive_folder_path(const Item *item, char *out, size_t out_size)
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
 * Extract an archive into "<name>_<type>" next to it. The archive is first
 * extracted into a new, empty hidden folder; links and special files are
 * removed there, and only then is the result moved into place (merged into
 * a folder an earlier run left). Extraction runs non-interactively.
 */
int extract_archive(Item *item, char *directory, size_t directory_size)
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
