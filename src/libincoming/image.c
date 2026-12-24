#include "common.h"
#include "image.h"
#include "files.h"
#include "items.h"
#include "log.h"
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

int process_image(Item *item, const Config *config)
{
    char output_path[MAX_PATH_LEN];
    char temporary_path[MAX_PATH_LEN];
    int prepared = prepare_image(item, config, output_path, temporary_path);

    if (prepared != 0) return prepared > 0 ? 0 : -1;
    return finish_image(item, output_path, temporary_path,
                        convert_image(item, config, temporary_path));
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
