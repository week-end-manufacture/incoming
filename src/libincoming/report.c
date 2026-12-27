#include "common.h"
#include "report.h"
#include "archive.h"
#include "describe.h"
#include "files.h"
#include "log.h"
#include "paths.h"

int print_job_done(const struct timespec *started_at)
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

void print_process_start(const VideoEngine *engine, const char *log_path)
{
    const Config *config = engine->config;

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
           "\n\t\t==> %s (with %s, settings: [%s])"
           "\n\t- archive process: %s"
           "\n\t\t.zip,.rar,.7z ==> %s\n\n",
           config->src_dir, config->dst_dir, log_path, config->default_preset,
           config->image_enabled ? "True" : "False", config->image_ext,
           config->output_image_ext, config->output_quality,
           config->video_enabled ? "True" : "False", config->video_ext,
           config->output_video_ext, video_engine_name(engine), engine->settings_source,
           config->archive_enabled ? "True" : "False",
           config->archive_enabled ? "extracted to <name>_<type>" : "copied as they are");
}

/*
 * --dry-run: show what each file would become, changing nothing. Paths get
 * the same " (N)" suffix a real run would give them next to existing files.
 */
void print_plan(const ItemList *list, const Config *config, int unlink_sources)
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

/* ---- images --------------------------------------------------------------- */

#define SUMMARY_FORMATS 12
#define SUMMARY_LARGER 5

/* The converted images of one source format. */
typedef struct {
    char change[40]; /* "PNG -> JPEG" */
    size_t count;
    off_t incoming;
    off_t outgoing;
} ImageGroup;

static void add_to_group(ImageGroup *group, const Item *item)
{
    group->count++;
    group->incoming += item->incoming_size;
    group->outgoing += item->outgoing_size;
}

static void print_group(const ImageGroup *group, int name_width, int count_width)
{
    char sizes[DESCRIPTION_SIZE];

    describe_size_change(group->incoming, group->outgoing, sizes, sizeof(sizes));
    printf("  %-*s | %*zu %s | %s\n", name_width, group->change, count_width, group->count,
           group->count == 1 ? "file " : "files", sizes);
}

/* List the images that grew, the ones that grew most first. */
static void print_larger_images(const ItemList *list)
{
    const Item *largest[SUMMARY_LARGER];
    size_t shown = 0;
    size_t count = 0;
    size_t i;

    for (i = 0; i < list->count; i++) {
        const Item *item = &list->items[i];
        off_t growth = item->outgoing_size - item->incoming_size;
        size_t place;

        if (item->kind != KIND_IMAGE || !item->outgoing_completed ||
            size_change_percent(item->incoming_size, item->outgoing_size) <= 0) continue;
        count++;
        if (shown < SUMMARY_LARGER) shown++;
        else if (growth <= largest[shown - 1]->outgoing_size - largest[shown - 1]->incoming_size) continue;
        for (place = shown - 1; place > 0 &&
             growth > largest[place - 1]->outgoing_size - largest[place - 1]->incoming_size; place--) {
            largest[place] = largest[place - 1];
        }
        largest[place] = item;
    }
    if (count == 0) return;
    printf("  Larger than the source: %zu %s\n", count, count == 1 ? "file" : "files");
    for (i = 0; i < shown; i++) {
        char sizes[DESCRIPTION_SIZE];
        describe_size_change(largest[i]->incoming_size, largest[i]->outgoing_size, sizes, sizeof(sizes));
        printf("    %s | %s\n", largest[i]->name, sizes);
    }
    if (count > shown) printf("    and %zu more, see the report\n", count - shown);
}

/*
 * What the image conversion changed: the one image in full, or a line for
 * each source format. Every image has its own line in the log and report.
 */
void print_image_summary(const ItemList *list, size_t image_count)
{
    ImageGroup groups[SUMMARY_FORMATS];
    ImageGroup total = {"Total", 0, 0, 0};
    size_t group_count = 0;
    size_t kept = 0;
    size_t copied = 0;
    int name_width = 0;
    int count_width;
    size_t i;
    size_t j;

    for (i = 0; i < list->count; i++) {
        const Item *item = &list->items[i];
        char before[16];
        char after[16];
        char change[40];

        if (item->kind != KIND_IMAGE || !item->outgoing_completed) continue;
        if (image_count == 1) {
            if (item->change != NULL) printf("  %s\n", item->change);
            fflush(stdout);
            return;
        }
        if (item->output == OUTPUT_COPIED) {
            copied++;
            continue;
        }
        if (item->output == OUTPUT_KEPT_ORIGINAL) kept++;
        image_format_name(item->extension, before, sizeof(before));
        image_format_name(extension_of(item->dst_path), after, sizeof(after));
        snprintf(change, sizeof(change), "%s -> %s", before, after);
        for (j = 0; j < group_count && strcmp(groups[j].change, change) != 0; j++) {}
        if (j == SUMMARY_FORMATS) {
            /* More formats than lines: the last line takes the rest. */
            j--;
            snprintf(groups[j].change, sizeof(groups[j].change), "Other -> %s", after);
        } else if (j == group_count) {
            memset(&groups[j], 0, sizeof(groups[j]));
            memcpy(groups[j].change, change, sizeof(change));
            group_count++;
        }
        add_to_group(&groups[j], item);
        add_to_group(&total, item);
    }
    if (copied > 0) {
        printf("  Copied as they are, ImageMagick cannot read them: %zu %s\n", copied,
               copied == 1 ? "file" : "files");
    }
    if (group_count == 0) {
        fflush(stdout);
        return;
    }
    count_width = snprintf(NULL, 0, "%zu", total.count);
    for (j = 0; j < group_count; j++) {
        int width = (int)strlen(groups[j].change);
        if (width > name_width) name_width = width;
    }
    for (j = 0; j < group_count; j++) print_group(&groups[j], name_width, count_width);
    if (group_count > 1) print_group(&total, name_width, count_width);
    if (kept > 0) {
        printf("  Original kept, as converting made it larger: %zu %s\n", kept, kept == 1 ? "file" : "files");
    }
    print_larger_images(list);
    fflush(stdout);
}

void print_result(off_t incoming, off_t outgoing)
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

#define REPORT_KEEP 100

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

int write_report(const char *log_dir, const ItemList *list,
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
        if (item->change != NULL) {
            fprintf(report, "%s: %s\n", item->kind == KIND_IMAGE ? "Image" : "Video", item->change);
        }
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
