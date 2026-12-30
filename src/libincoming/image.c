#include "common.h"
#include "image.h"
#include "describe.h"
#include "encode.h"
#include "exif.h"
#include "files.h"
#include "items.h"
#include "log.h"
#include "paths.h"
#include "process.h"
#include "system.h"

/*
 * Resource limits for ImageMagick, so a crafted image (a "decompression
 * bomb") fails instead of exhausting memory, disk or time.
 */
static const char *const image_limits[][2] = {
    {"memory", "2GiB"}, {"map", "4GiB"}, {"disk", "16GiB"},
    {"width", "64KP"}, {"height", "64KP"}, {"area", "1GP"}, {"time", "600"},
};

/* Seconds ImageMagick gets to tell the sizes, which are only shown. */
#define SIZES_SECONDS 10

/* Add the resource limits to a command. Returns the new number of arguments. */
static int add_image_limits(char **argv, int argc)
{
    size_t limit;

    for (limit = 0; limit < sizeof(image_limits) / sizeof(image_limits[0]); limit++) {
        argv[argc++] = "-limit";
        argv[argc++] = (char *)image_limits[limit][0];
        argv[argc++] = (char *)image_limits[limit][1];
    }
    return argc;
}

/* ImageMagick 6 (Debian 12, Ubuntu 24.04 and older) has convert and identify, but no magick. */
static int has_only_convert(void)
{
    return !program_on_path("magick") && program_on_path("convert");
}

/* A WebP, AVIF or HEIC file that is an animation, by what its first bytes say. */
int is_animated_image(const char *path)
{
    unsigned char head[21];
    size_t length;
    FILE *file;

    if (!name_in_list(extension_of(path) + (*extension_of(path) == '.'), "webp,avif,heic,heif")) return 0;
    file = fopen(path, "rb");
    if (file == NULL) return 0;
    length = fread(head, 1, sizeof(head), file);
    fclose(file);
    if (length < sizeof(head)) return 0;
    if (memcmp(head, "RIFF", 4) == 0 && memcmp(head + 8, "WEBPVP8X", 8) == 0) return (head[20] & 0x02) != 0;
    return memcmp(head + 4, "ftyp", 4) == 0 &&
           (memcmp(head + 8, "avis", 4) == 0 || memcmp(head + 8, "hevc", 4) == 0 ||
            memcmp(head + 8, "hevx", 4) == 0 || memcmp(head + 8, "msf1", 4) == 0);
}

/*
 * Formats that not every ImageMagick can read. On Ubuntu, for example, the
 * HEVC decoder for HEIC is a package of its own, and only trying tells.
 */
static int may_lack_decoder(const char *extension)
{
    return name_in_list(extension + (*extension == '.'), "heic,heif,avif,webp,jxl,jp2");
}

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
    } else if (strcmp(coder, "heif") == 0) {
        snprintf(coder, sizeof(coder), "heic");
    }
    written = snprintf(out, out_size, "%s:%s", coder, path);
    return written >= 0 && (size_t)written < out_size ? 0 : -1;
}

/*
 * An image with several pages, such as a scanned TIFF, does not fit in one
 * JPEG or PNG. ImageMagick then writes a file for each page and puts "-0",
 * "-1", ... in front of the extension. This is such a path, with the page
 * number at least digits long.
 */
static int page_path(const char *path, size_t page, int digits, char *out, size_t out_size)
{
    const char *extension = extension_of(path);
    int written = snprintf(out, out_size, "%.*s-%0*zu%s", (int)(extension - path), path,
                           digits, page, extension);
    return written >= 0 && (size_t)written < out_size ? 0 : -1;
}

/* How many pages ImageMagick wrote instead of path itself; 0: path is one file. */
static size_t count_pages(const char *path)
{
    char page[MAX_PATH_LEN];
    size_t count = 0;

    if (path_exists(path)) return 0;
    while (page_path(path, count, 1, page, sizeof(page)) == 0 && path_exists(page)) count++;
    return count;
}

/* Remove what a conversion wrote, whether one file or pages. */
static void discard_image(const char *temporary_path)
{
    char page[MAX_PATH_LEN];
    size_t i;

    discard_output(temporary_path);
    for (i = 0; page_path(temporary_path, i, 1, page, sizeof(page)) == 0 && path_exists(page); i++) {
        discard_output(page);
        if (path_exists(page)) break;
    }
}

/* Remove the GPS data from one written file. */
static int remove_gps_data(const char *path)
{
    char *argv[] = {"exiftool", "-q", "-q", "-overwrite_original",
                    "-gps:all=", "-xmp:gps*=", (char *)path, NULL};
    return run_process(argv);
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
    char before[16];
    char after[16];
    int repair;
    int remove_gps;
    char *argv[40];
    int argc = 0;
    int status;

    if (image_input_argument(item->src_path, item->extension, input, sizeof(input)) != 0) {
        log_message("ERROR", "Unable to name an ImageMagick decoder for '%s'", item->src_path);
        return -1;
    }
    snprintf(quality, sizeof(quality), "%d", config->output_quality);
    argv[argc++] = has_only_convert() ? "convert" : "magick";
    argc = add_image_limits(argv, argc);
    if (config->image_single_thread) {
        /* Several images convert at once; one thread each avoids oversubscribing the cores. */
        argv[argc++] = "-limit";
        argv[argc++] = "thread";
        argv[argc++] = "1";
    }
    if (strncmp(input, "tiff:", 5) == 0) {
        /* The layers Photoshop keeps in a TIFF are no pages of it. */
        argv[argc++] = "-define";
        argv[argc++] = "tiff:ignore-layers=true";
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
        discard_image(temporary_path);
        argv[0] = "convert";
        status = run_process(argv);
    }
    if (status != 0) {
        discard_image(temporary_path);
        if (may_lack_decoder(item->extension)) return -1; /* see finish_image() */
        log_message("ERROR", status == 127 ?
                    "Image conversion failed for '%s' (install ImageMagick)" :
                    "Image conversion failed for '%s'", item->src_path);
        return -1;
    }
    image_format_name(item->extension, before, sizeof(before));
    image_format_name(extension_of(temporary_path), after, sizeof(after));
    repair = strcmp(after, "JPEG") == 0 && strcmp(before, "JPEG") != 0;
    remove_gps = config->remove_gps_exif && !config->remove_all_exif;
    if (repair || remove_gps) {
        size_t pages = count_pages(temporary_path);
        size_t page = 0;

        do {
            char path[MAX_PATH_LEN];
            if (pages == 0) snprintf(path, sizeof(path), "%s", temporary_path);
            else if (page_path(temporary_path, page, 1, path, sizeof(path)) != 0) path[0] = '\0';
            /* First the repair: exiftool finds no location in data that it cannot read. */
            if (path[0] == '\0' || (repair && repair_jpeg_exif(path) != 0)) {
                discard_image(temporary_path);
                log_message("ERROR", "Unable to finish the image of '%s'; it was not written",
                            item->src_path);
                return -1;
            }
            if (remove_gps && remove_gps_data(path) != 0) {
                discard_image(temporary_path);
                log_message("ERROR", "Unable to remove GPS data from '%s'; it was not written",
                            item->src_path);
                return -1;
            }
        } while (++page < pages);
    }
    return 0;
}

/*
 * The sizes of a source and its converted image, from their headers alone
 * (-ping), in one go. Nothing depends on them, so whatever goes wrong only
 * leaves them unknown.
 */
static void read_image_sizes(const Item *item, const char *temporary_path, ImageSizes *sizes)
{
    char source[MAX_PATH_LEN + 32];
    char result[MAX_PATH_LEN + 32];
    char page[MAX_PATH_LEN];
    char output[4096];
    char *argv[40];
    int argc = 0;
    char *last;
    ImageSizes found = {0, 0, 0, 0};

    memset(sizes, 0, sizeof(*sizes));
    if (count_pages(temporary_path) > 0) {
        if (page_path(temporary_path, 0, 1, page, sizeof(page)) != 0) return;
        temporary_path = page;
    }
    if (terminate_requested ||
        image_input_argument(item->src_path, item->extension, source, sizeof(source)) != 0 ||
        image_input_argument(temporary_path, extension_of(temporary_path), result, sizeof(result)) != 0) return;
    if (!has_only_convert()) argv[argc++] = "magick";
    argv[argc++] = "identify";
    argc = add_image_limits(argv, argc);
    argv[argc++] = "-ping";
    argv[argc++] = "-format";
    argv[argc++] = "%w %h\\n";
    argv[argc++] = source;
    argv[argc++] = result;
    argv[argc] = NULL;
    if (run_capture_within(argv, output, sizeof(output), SIZES_SECONDS) != 0) return;
    /* One line per page: the first is the source's, the last the result's (its first page). */
    while (output[0] != '\0' && output[strlen(output) - 1] == '\n') output[strlen(output) - 1] = '\0';
    last = strrchr(output, '\n');
    if (last == NULL || strlen(output) >= sizeof(output) - 2 ||
        sscanf(output, "%d %d", &found.source_width, &found.source_height) != 2 ||
        sscanf(last + 1, "%d %d", &found.result_width, &found.result_height) != 2 ||
        found.source_width <= 0 || found.source_height <= 0 ||
        found.result_width <= 0 || found.result_height <= 0) return;
    *sizes = found;
}

/*
 * Move the pages of one image into place as "name-1.jpg", "name-2.jpg", ...
 * (with leading zeros, so that they sort in order). All or none: a source may
 * be deleted only when every page of it has been written.
 */
static int commit_pages(Item *item, const char *output_path, const char *temporary_path, size_t pages)
{
    PathStack written = {0};
    int digits = snprintf(NULL, 0, "%zu", pages);
    off_t total = 0;
    size_t i;

    for (i = 0; i < pages; i++) {
        char page[MAX_PATH_LEN];
        char desired[MAX_PATH_LEN];
        char final_path[MAX_PATH_LEN];
        struct stat info;

        if (page_path(temporary_path, i, 1, page, sizeof(page)) != 0 ||
            require_regular_file(page, "image output", &info) != 0) break;
        if (info.st_size == 0) {
            log_message("ERROR", "Page %zu of '%s' came out empty", i + 1, item->src_path);
            break;
        }
        if (page_path(output_path, i + 1, digits, desired, sizeof(desired)) != 0 ||
            reserve_output_path(desired, final_path, sizeof(final_path)) != 0) {
            log_message("ERROR", "Output path is too long for '%s'", item->src_path);
            break;
        }
        if (commit_output(page, final_path) != 0) break;
        path_stack_push(&written, final_path);
        total += info.st_size;
    }
    if (i < pages) {
        char page[MAX_PATH_LEN];
        for (; i < pages; i++) {
            if (page_path(temporary_path, i, 1, page, sizeof(page)) == 0) discard_output(page);
        }
        for (i = 0; i < written.count; i++) discard_output(written.paths[i]);
        path_stack_free(&written);
        return -1;
    }
    mark_outgoing(item, written.paths[0], total);
    for (i = 0; i < pages; i++) {
        log_file_only("INFO", "Page %zu of '%s': '%s'", i + 1, item->src_path, written.paths[i]);
    }
    path_stack_free(&written);
    return 0;
}

/*
 * Whether the source is the better output: it has the format asked for and is
 * smaller. Not when metadata is to go, as the source still has it.
 */
static int is_original_better(const Item *item, const Config *config, const char *output_path, off_t size)
{
    char before[16];
    char after[16];

    if (!config->keep_original_if_larger || config->remove_all_exif || config->remove_gps_exif ||
        size <= item->incoming_size) return 0;
    image_format_name(item->extension, before, sizeof(before));
    image_format_name(extension_of(output_path), after, sizeof(after));
    return strcmp(before, after) == 0;
}

/*
 * Move a finished image into place, or throw away a failed one. When the
 * source is of a format that ImageMagick may be unable to read, it is copied
 * as it is, so that no photo is missing from the output; but never with
 * metadata that the user wants removed.
 */
static int finish_image(Item *item, const Config *config, char *output_path, const char *temporary_path,
                        int result, const ImageSizes *sizes, int unlink_sources)
{
    struct stat info;
    char text[DESCRIPTION_SIZE];
    size_t pages;

    if (result != 0) {
        discard_image(temporary_path);
        if (terminate_requested || !may_lack_decoder(item->extension)) return -1;
        if (config->remove_all_exif || config->remove_gps_exif) {
            log_message("ERROR", "'%s' was not converted, and not copied either, as its metadata is to be removed",
                        item->src_path);
            return -1;
        }
        log_message("WARNING", "ImageMagick cannot convert '%s'; copying it as it is", item->src_path);
        if (copy_item(item, unlink_sources) != 0) return -1;
        item->output = OUTPUT_COPIED;
        describe_unconverted_image(item, sizes, 0, text, sizeof(text));
        set_string(&item->change, text);
        return 0;
    }
    pages = count_pages(temporary_path);
    if (pages > 0) {
        if (commit_pages(item, output_path, temporary_path, pages) != 0) return -1;
    } else {
        if (require_regular_file(temporary_path, "image output", &info) != 0) {
            discard_output(temporary_path);
            return -1;
        }
        if (is_original_better(item, config, output_path, info.st_size)) {
            discard_output(temporary_path);
            if (use_original(item, output_path, unlink_sources) != 0) return -1;
            item->output = OUTPUT_KEPT_ORIGINAL;
        } else {
            if (commit_output(temporary_path, output_path) != 0) return -1;
            mark_outgoing(item, output_path, info.st_size);
        }
    }
    if (item->output == OUTPUT_KEPT_ORIGINAL) {
        describe_unconverted_image(item, sizes, info.st_size, text, sizeof(text));
    } else {
        describe_image_result(item, sizes, pages, text, sizeof(text));
    }
    set_string(&item->change, text);
    log_file_only("INFO", "Image result '%s': %s", item->dst_path, text);
    return 0;
}

int process_image(Item *item, const Config *config, int unlink_sources)
{
    char output_path[MAX_PATH_LEN];
    char temporary_path[MAX_PATH_LEN];
    ImageSizes sizes = {0, 0, 0, 0};
    int prepared = prepare_image(item, config, output_path, temporary_path);
    int result;

    if (prepared != 0) return prepared > 0 ? 0 : -1;
    result = convert_image(item, config, temporary_path);
    if (result == 0) read_image_sizes(item, temporary_path, &sizes);
    return finish_image(item, config, output_path, temporary_path, result, &sizes, unlink_sources);
}

/*
 * How many images convert at once: image_process.parallel_jobs or
 * --image_jobs, or by default one per performance core, at most one per GB
 * of memory, 16 and the number of images.
 */
int decide_image_jobs(const Config *config, size_t image_count, char *reason, size_t reason_size)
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

/* What a worker passes back; far smaller than a pipe holds, so writing it never waits. */
typedef struct {
    ImageSizes sizes;
    char error[ERROR_TEXT_SIZE]; /* why it failed, or "" */
} WorkerAnswer;

typedef struct {
    Item *item;
    pid_t pid;
    int answer_fd; /* the worker writes a WorkerAnswer here; -1: none */
    char output_path[MAX_PATH_LEN];
    char temporary_path[MAX_PATH_LEN];
    struct timespec started_at;
} ImageJob;

/*
 * Convert every image in list with up to `jobs` worker processes. The main
 * process picks the output names (so two images never get the same one) and
 * moves each result into place; a worker only runs the converters into its
 * temporary file and passes back the image sizes or its error. Returns the number of
 * failed images.
 */
size_t run_image_pool(ItemList *list, const Config *config, int jobs,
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
            int answer_pipe[2] = {-1, -1};

            if (item->kind != KIND_IMAGE) continue;
            for (slot = 0; slot < jobs; slot++) {
                if (pool[slot].pid <= 0) {
                    job = &pool[slot];
                    break;
                }
            }
            if (job == NULL) break;
            job->item = item;
            forget_error();
            prepared = prepare_image(item, config, job->output_path, job->temporary_path);
            if (prepared != 0 || get_monotonic_time(&job->started_at) != 0) {
                if (prepared < 0) failures++;
                keep_problem(item);
                done++;
                print_progressbar(done, image_count);
                continue;
            }
            if (pipe(answer_pipe) == 0) {
                /* A converter that outlives its worker must not keep the pipe open. */
                fcntl(answer_pipe[0], F_SETFD, FD_CLOEXEC);
                fcntl(answer_pipe[1], F_SETFD, FD_CLOEXEC);
            } else {
                answer_pipe[0] = answer_pipe[1] = -1;
            }
            fflush(stdout);
            fflush(stderr);
            if (log_file != NULL) fflush(log_file);
            child = fork();
            if (child < 0) {
                log_message("ERROR", "Unable to start an image worker for '%s': %s",
                            item->src_path, strerror(errno));
                if (answer_pipe[0] >= 0) {
                    close(answer_pipe[0]);
                    close(answer_pipe[1]);
                }
                keep_problem(item);
                discard_image(job->temporary_path);
                failures++;
                done++;
                continue;
            }
            if (child == 0) {
                WorkerAnswer answer;
                int failed;
                int i;
                /* The worker's own converter is the only child it must stop on a signal. */
                for (i = 0; i < MAX_VIDEO_JOBS; i++) active_video_children[i] = -1;
                memset(&answer, 0, sizeof(answer));
                failed = convert_image(item, config, job->temporary_path) != 0;
                if (answer_pipe[1] >= 0) {
                    if (failed) snprintf(answer.error, sizeof(answer.error), "%s", first_error());
                    else read_image_sizes(item, job->temporary_path, &answer.sizes);
                    if (write(answer_pipe[1], &answer, sizeof(answer)) < 0) _exit(failed); /* only shown */
                }
                _exit(failed);
            }
            if (answer_pipe[1] >= 0) close(answer_pipe[1]);
            job->answer_fd = answer_pipe[0];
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
            WorkerAnswer answer;
            int result;

            if (job->pid != finished) continue;
            job->pid = -1;
            active_video_children[slot] = -1;
            active--;
            result = WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
            memset(&answer, 0, sizeof(answer));
            if (job->answer_fd >= 0) {
                /* The worker is gone, so this never waits. */
                if (read(job->answer_fd, &answer, sizeof(answer)) != (ssize_t)sizeof(answer)) {
                    memset(&answer, 0, sizeof(answer));
                }
                close(job->answer_fd);
            }
            forget_error();
            if (finish_image(job->item, config, job->output_path, job->temporary_path, result, &answer.sizes,
                             unlink_sources) != 0) {
                failures++;
                /* The worker met the cause; it is in the log already. */
                if (answer.error[0] != '\0' && !terminate_requested) set_string(&job->item->problem, answer.error);
            }
            if (job->item->outgoing_completed && get_monotonic_time(&completed_at) == 0) {
                job->item->processing_seconds = elapsed_seconds(&job->started_at, &completed_at);
            }
            done++;
            print_progressbar(done, image_count);
            if (unlink_source_if_requested(job->item, unlink_sources) != 0) failures++;
            keep_problem(job->item);
            break;
        }
    }
    return failures;
}

void print_progressbar(size_t iteration, size_t total)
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
