#include "common.h"
#include "report.h"
#include "archive.h"
#include "describe.h"
#include "files.h"
#include "log.h"
#include "paths.h"
#include "version.h"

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

/* ---- the report ------------------------------------------------------------ */

/* The parts of the report that list files, in their order. */
typedef enum { PART_VIDEOS, PART_IMAGES, PART_COPIED, PART_DUMMIES, PART_EXTRACTED, PART_SKIPPED,
               PART_UNFINISHED, PART_NONE } ReportPart;

typedef struct {
    FILE *out;
    const RunInfo *run;
    char source_root[MAX_PATH_LEN]; /* a single file: the folder it is in */
} Report;

static ReportPart report_part(const Item *item, const RunInfo *run)
{
    switch (item_result(item, run)) {
    case RESULT_WRITTEN:
        if (item->output == OUTPUT_COPIED) return PART_COPIED;
        return item->kind == KIND_VIDEO ? PART_VIDEOS : item->kind == KIND_IMAGE ? PART_IMAGES : PART_COPIED;
    case RESULT_DUMMY: return PART_DUMMIES;
    case RESULT_EXTRACTED: return PART_EXTRACTED;
    case RESULT_SKIPPED: return PART_SKIPPED;
    case RESULT_UNFINISHED: return PART_UNFINISHED;
    case RESULT_FAILED: break;
    }
    return PART_NONE; /* a problem, listed first */
}

/* File names may hold line breaks and escape codes; none of them may shape the report. */
static void put_text(FILE *out, const char *text)
{
    for (; *text != '\0'; text++) {
        unsigned char c = (unsigned char)*text;
        fputc(c < 0x20 || c == 0x7f ? '?' : c, out);
    }
}

/* The part of path below root, or all of it when it is elsewhere. */
static const char *path_below(const char *path, const char *root)
{
    size_t length = strlen(root);

    if (length > 0 && root[length - 1] == '/') length--;
    return strncmp(path, root, length) == 0 && path[length] == '/' ? path + length + 1 : path;
}

static void put_heading(FILE *out, const char *text, char line)
{
    size_t i;

    fprintf(out, "%s\n", text);
    for (i = 0; i < strlen(text); i++) fputc(line, out);
    fputc('\n', out);
}

static void put_field(FILE *out, const char *label, const char *value)
{
    fprintf(out, "%-12s ", label);
    put_text(out, value);
    fputc('\n', out);
}

/* When, from where, to where and with which settings. */
static void write_run(const Report *report, const RunSummary *summary, const ItemList *list, const VideoEngine *engine)
{
    const RunInfo *run = report->run;
    const Config *config = run->config;
    FILE *out = report->out;
    char text[MAX_PATH_LEN + DESCRIPTION_SIZE];
    size_t kinds[4] = {0, 0, 0, 0};
    size_t problems = 0;
    struct tm when;
    size_t i;

    for (i = 0; i < list->count; i++) {
        kinds[list->items[i].kind]++;
        if (list->items[i].problem != NULL || item_result(&list->items[i], run) == RESULT_FAILED) problems++;
    }
    put_heading(out, "incoming report", '=');
    if (summary->failed.files > 0) {
        snprintf(text, sizeof(text), "%s, %zu %s failed", run->interrupted ? "interrupted" : "completed",
                 summary->failed.files, summary->failed.files == 1 ? "file" : "files");
    } else {
        snprintf(text, sizeof(text), "%s%s", run->interrupted ? "interrupted" : "completed",
                 problems > 0 ? ", with problems" : "");
    }
    put_field(out, "Status", text);
    localtime_r(&run->started_at, &when);
    strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S %z", &when);
    put_field(out, "Started", text);
    localtime_r(&run->completed_at, &when);
    strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S %z", &when);
    put_field(out, "Finished", text);
    format_duration(difftime(run->completed_at, run->started_at), text, sizeof(text));
    put_field(out, "Duration", text);
    fputc('\n', out);
    put_field(out, "Source", config->src_dir);
    put_field(out, "Destination", config->dst_dir);
    if (run->unlink_sources) put_field(out, "Options", "--unlink (sources are removed once their output is checked)");
    put_field(out, "Preset", config->default_preset);
    if (kinds[KIND_IMAGE] > 0 && config->image_enabled) {
        describe_image_target(config->output_image_ext, config->output_quality, text, sizeof(text));
        put_field(out, "Images", text);
    }
    if (kinds[KIND_VIDEO] > 0 && config->video_enabled) {
        char encoding[DESCRIPTION_SIZE] = "";
        if (engine->has_settings) describe_encoding(&engine->settings, encoding, sizeof(encoding));
        snprintf(text, sizeof(text), "%s%s%s | %s", encoding, encoding[0] != '\0' ? " | " : "",
                 video_engine_name(engine), engine->settings_source);
        put_field(out, "Videos", text);
    }
    put_field(out, "Log", run->log_path);
    put_field(out, "Version", INCOMING_VERSION);
}

static void write_problems(const Report *report, const Item *const *items, size_t count)
{
    char heading[64];
    size_t problems = 0;
    size_t i;

    for (i = 0; i < count; i++) {
        if (items[i]->problem != NULL || item_result(items[i], report->run) == RESULT_FAILED) problems++;
    }
    if (problems == 0) return;
    snprintf(heading, sizeof(heading), "Problems | %zu %s", problems, problems == 1 ? "file" : "files");
    fputc('\n', report->out);
    put_heading(report->out, heading, '-');
    for (i = 0; i < count; i++) {
        const Item *item = items[i];
        ItemResult result = item_result(item, report->run);

        if (item->problem == NULL && result != RESULT_FAILED) continue;
        fputs("  ", report->out);
        put_text(report->out, path_below(item->src_path, report->source_root));
        fprintf(report->out, "\n    %s: ", result == RESULT_FAILED ? "failed" :
                item->kind == KIND_ARCHIVE && result == RESULT_WRITTEN ? "copied, not extracted" :
                result == RESULT_WRITTEN && item->state != STATE_DELETED ? "output written, source kept" : "problem");
        put_text(report->out, item->problem != NULL ? item->problem : "see the log");
        fputc('\n', report->out);
    }
}

/* One file: what it was and became, then how, for files that were converted. */
static void write_file(const Report *report, const Item *item, ReportPart part)
{
    const char *source = path_below(item->src_path, report->source_root);
    const char *output = path_below(item->dst_path, report->run->config->dst_dir);
    char text[64];

    fputs("  ", report->out);
    put_text(report->out, source);
    if (part <= PART_DUMMIES && strcmp(source, output) != 0) {
        fputs(" -> ", report->out);
        put_text(report->out, output);
    }
    if (part > PART_IMAGES) {
        format_size(item->incoming_size, text, sizeof(text));
        fprintf(report->out, " | %s\n", text);
        return;
    }
    fputs("\n    ", report->out);
    if (item->change != NULL) {
        put_text(report->out, item->change);
    } else {
        describe_size_change(item->incoming_size, item->outgoing_size, text, sizeof(text));
        fputs(text, report->out);
    }
    format_duration(item->processing_seconds, text, sizeof(text));
    fprintf(report->out, " | %s\n", text);
}

static void write_part(const Report *report, const Item *const *items, size_t count, ReportPart part)
{
    static const char *const titles[] = {"Videos", "Images", "Copied as they are", "Dummy files",
                                         "Extracted archives", "Skipped", "Unfinished"};
    char heading[256];
    char sizes[96];
    FileTotal incoming = {0, 0};
    off_t outgoing = 0;
    double seconds = 0;
    size_t used;
    size_t i;

    for (i = 0; i < count; i++) {
        if (report_part(items[i], report->run) != part) continue;
        incoming.files++;
        incoming.bytes += items[i]->incoming_size;
        outgoing += items[i]->outgoing_size;
        seconds += items[i]->processing_seconds;
    }
    if (incoming.files == 0) return;
    if (part <= PART_IMAGES) describe_size_change(incoming.bytes, outgoing, sizes, sizeof(sizes));
    else format_size(incoming.bytes, sizes, sizeof(sizes));
    snprintf(heading, sizeof(heading), "%s | %zu %s | %s", titles[part], incoming.files,
             incoming.files == 1 ? "file" : "files", sizes);
    used = strlen(heading);
    if (part <= PART_IMAGES) {
        char duration[48];
        format_duration(seconds, duration, sizeof(duration));
        snprintf(heading + used, sizeof(heading) - used, " | %s of processing", duration);
    } else if (part == PART_SKIPPED) {
        snprintf(heading + used, sizeof(heading) - used, " | %s", skipped_reason(report->run->config));
    }
    fputc('\n', report->out);
    put_heading(report->out, heading, '-');
    for (i = 0; i < count; i++) {
        if (report_part(items[i], report->run) == part) write_file(report, items[i], part);
    }
}

static int compare_sources(const void *left, const void *right)
{
    return strcmp((*(const Item *const *)left)->src_path, (*(const Item *const *)right)->src_path);
}

/* Create "report_<time>.txt" in log_dir; a run that ends in the same second gets "_2" and so on. */
static FILE *create_report(const char *log_dir, time_t completed_at, char *path, size_t path_size)
{
    char timestamp[32];
    struct tm when;
    int attempt;
    int fd = -1;
    FILE *file;

    localtime_r(&completed_at, &when);
    strftime(timestamp, sizeof(timestamp), "%Y%m%d_%H%M%S", &when);
    for (attempt = 1; attempt <= 100 && fd < 0; attempt++) {
        int written = attempt == 1 ?
            snprintf(path, path_size, "%s/report_%s.txt", log_dir, timestamp) :
            snprintf(path, path_size, "%s/report_%s_%d.txt", log_dir, timestamp, attempt);
        if (written < 0 || (size_t)written >= path_size) {
            log_message("ERROR", "Report path is too long");
            return NULL;
        }
        fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
        if (fd < 0 && errno != EEXIST) break;
    }
    file = fd < 0 ? NULL : fdopen(fd, "w");
    if (file == NULL) {
        log_message("ERROR", "Unable to write report '%s': %s", path, strerror(errno));
        if (fd >= 0) close(fd);
    }
    return file;
}

/*
 * Write the report into log_dir: the run and its totals first, then problems,
 * then every file. Its path goes to report_path, or "" when it failed.
 */
int write_report(const char *log_dir, const ItemList *list, const RunSummary *summary, const RunInfo *run,
                 const VideoEngine *engine, char *report_path, size_t report_path_size)
{
    Report report = {NULL, run, ""};
    const Item **items = malloc((list->count + 1) * sizeof(*items));
    struct stat source;
    int part;
    int failed;
    size_t i;

    if (items == NULL) {
        perror("malloc");
        exit(EXIT_FAILURE);
    }
    report.out = create_report(log_dir, run->completed_at, report_path, report_path_size);
    if (report.out == NULL) {
        free(items);
        report_path[0] = '\0';
        return -1;
    }
    for (i = 0; i < list->count; i++) items[i] = &list->items[i];
    qsort(items, list->count, sizeof(*items), compare_sources);
    snprintf(report.source_root, sizeof(report.source_root), "%s", run->config->src_dir);
    if (stat(run->config->src_dir, &source) != 0 || !S_ISDIR(source.st_mode)) {
        char *slash = strrchr(report.source_root, '/');
        if (slash != NULL) *slash = '\0';
    }

    write_run(&report, summary, list, engine);
    fputc('\n', report.out);
    put_heading(report.out, "Summary", '-');
    write_totals(report.out, summary, run, NULL);
    write_problems(&report, items, list->count);
    for (part = 0; part < PART_NONE; part++) write_part(&report, items, list->count, (ReportPart)part);
    free(items);

    /* A full disk may show only now; half a report would pass for a whole one. */
    failed = ferror(report.out);
    if (fclose(report.out) != 0 || failed) {
        log_message("ERROR", "Unable to finish report '%s': %s", report_path, strerror(errno));
        unlink(report_path);
        report_path[0] = '\0';
        return -1;
    }
    log_file_only("INFO", "Report written: %s", report_path);
    prune_reports(log_dir);
    return 0;
}
