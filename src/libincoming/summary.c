#include "common.h"
#include "summary.h"
#include "describe.h"
#include "files.h"
#include "log.h"

#define SUMMARY_FAILED 5
#define LABEL_WIDTH 10

static void add_file(FileTotal *total, off_t bytes)
{
    total->files++;
    total->bytes += bytes;
}

ItemResult item_result(const Item *item, const RunInfo *run)
{
    if (item->state == STATE_UNZIPPED) return RESULT_EXTRACTED;
    if (item->outgoing_completed) return RESULT_WRITTEN;
    if (item->state == STATE_DUMMY) return RESULT_DUMMY;
    if ((item->kind == KIND_IMAGE && !run->config->image_enabled) ||
        (item->kind == KIND_VIDEO && !run->config->video_enabled)) return RESULT_SKIPPED;
    return run->interrupted && item->problem == NULL ? RESULT_UNFINISHED : RESULT_FAILED;
}

void summarize_items(const ItemList *list, const RunInfo *run, RunSummary *summary)
{
    size_t i;

    memset(summary, 0, sizeof(*summary));
    for (i = 0; i < list->count; i++) {
        const Item *item = &list->items[i];
        ItemResult result = item_result(item, run);

        if (result == RESULT_EXTRACTED) {
            summary->extracted++;
            continue;
        }
        add_file(&summary->incoming, item->incoming_size);
        if (result == RESULT_DUMMY) summary->dummies++;
        if (result == RESULT_SKIPPED) add_file(&summary->skipped, item->incoming_size);
        if (result == RESULT_FAILED) add_file(&summary->failed, item->incoming_size);
        if (result == RESULT_UNFINISHED) add_file(&summary->unfinished, item->incoming_size);
        if (result != RESULT_WRITTEN) continue;
        add_file(&summary->outgoing, item->outgoing_size);
        add_file(&summary->compared, item->incoming_size);
        if (item->state == STATE_DELETED) summary->removed++;
        if ((item->kind != KIND_IMAGE && item->kind != KIND_VIDEO) || item->output == OUTPUT_COPIED) summary->copied++;
        else if (item->output == OUTPUT_KEPT_ORIGINAL) summary->kept++;
        else summary->converted++;
    }
}

/* ---- text ------------------------------------------------------------------ */

/* Widths that line up the sizes and numbers of files of every line. */
typedef struct {
    int size;
    int files;
} Columns;

static void widen_columns(Columns *columns, off_t bytes, size_t files)
{
    char size[32];
    int width;

    format_size(bytes, size, sizeof(size));
    width = (int)strlen(size);
    if (width > columns->size) columns->size = width;
    width = snprintf(NULL, 0, "%zu", files);
    if (width > columns->files) columns->files = width;
}

/* "  incoming   34.78 GB   25 files"; the caller ends the line. */
static void write_total(FILE *out, const char *label, const FileTotal *total, const Columns *columns)
{
    char size[32];

    format_size(total->bytes, size, sizeof(size));
    fprintf(out, "  %-*s %*s   %*zu %s", LABEL_WIDTH, label, columns->size, size, columns->files, total->files,
            total->files == 1 ? "file" : "files");
}

/* Add "23 converted" to a list like "23 converted · 2 kept"; nothing when count is 0. */
static void add_count(char *text, size_t text_size, size_t count, const char *what)
{
    size_t length = strlen(text);

    if (count == 0) return;
    snprintf(text + length, text_size - length, "%s%zu %s", length > 0 ? " · " : "", count, what);
}

/* The start with its date; the end with one only when it is on another day. */
static void print_time(const RunInfo *run)
{
    struct tm start;
    struct tm end;
    char started[32];
    char completed[32];
    char duration[48];
    int same_day;

    localtime_r(&run->started_at, &start);
    localtime_r(&run->completed_at, &end);
    same_day = start.tm_year == end.tm_year && start.tm_yday == end.tm_yday;
    strftime(started, sizeof(started), "%Y-%m-%d %H:%M:%S", &start);
    strftime(completed, sizeof(completed), same_day ? "%H:%M:%S" : "%Y-%m-%d %H:%M:%S", &end);
    format_duration(difftime(run->completed_at, run->started_at), duration, sizeof(duration));
    printf("  %-*s %s → %s  (%s)\n", LABEL_WIDTH, "time", started, completed, duration);
}

/* A path as it can be typed in a shell, with "~" for the home directory. */
static void print_path(const char *label, const char *path)
{
    const char *home = getenv("HOME");
    size_t length = home == NULL ? 0 : strlen(home);

    while (length > 0 && home[length - 1] == '/') length--;
    if (length > 0 && strncmp(path, home, length) == 0 && path[length] == '/') {
        printf("  %-*s ~%s\n", LABEL_WIDTH, label, path + length);
    } else {
        printf("  %-*s %s\n", LABEL_WIDTH, label, path);
    }
}

/* The names of the first files that ended this way. */
static void write_names(FILE *out, const ItemList *list, const RunInfo *run, ItemResult result, size_t count)
{
    size_t shown = 0;
    size_t i;

    for (i = 0; i < list->count && shown < SUMMARY_FAILED; i++) {
        if (item_result(&list->items[i], run) != result) continue;
        fprintf(out, "  %-*s %s\n", LABEL_WIDTH, "", list->items[i].name);
        shown++;
    }
    if (count > shown) fprintf(out, "  %-*s and %zu more, see the report\n", LABEL_WIDTH, "", count - shown);
}

const char *skipped_reason(const Config *config)
{
    return config->image_enabled ? "video processing is off" :
           config->video_enabled ? "image processing is off" : "image and video processing is off";
}

/*
 * The lines about files and sizes, for the screen and the report. With named,
 * files without an output are named too. They are left out of the comparison,
 * so a failed video never looks like space that was saved.
 */
void write_totals(FILE *out, const RunSummary *summary, const RunInfo *run, const ItemList *named)
{
    off_t difference = summary->compared.bytes - summary->outgoing.bytes;
    int compared = summary->converted + summary->kept > 0;
    size_t unremoved = summary->outgoing.files - summary->removed;
    Columns columns = {0, 0};
    char size[32];
    char text[160] = "";

    if (difference < 0) difference = -difference;
    widen_columns(&columns, summary->incoming.bytes, summary->incoming.files);
    widen_columns(&columns, summary->outgoing.bytes, summary->outgoing.files);
    widen_columns(&columns, summary->skipped.bytes, summary->skipped.files);
    widen_columns(&columns, summary->failed.bytes, summary->failed.files);
    widen_columns(&columns, summary->unfinished.bytes, summary->unfinished.files);
    if (compared) widen_columns(&columns, difference, 0);

    write_total(out, "incoming", &summary->incoming, &columns);
    if (summary->extracted > 0) {
        fprintf(out, "  (%zu %s extracted)", summary->extracted, summary->extracted == 1 ? "archive" : "archives");
    }
    fputc('\n', out);
    if (summary->dummies > 0) {
        fprintf(out, "  %-*s %zu dummy %s\n", LABEL_WIDTH, "outgoing", summary->dummies,
                summary->dummies == 1 ? "file" : "files");
    } else {
        write_total(out, "outgoing", &summary->outgoing, &columns);
        add_count(text, sizeof(text), summary->converted, "converted");
        add_count(text, sizeof(text), summary->kept, "kept");
        add_count(text, sizeof(text), summary->copied, "copied");
        if (text[0] != '\0') fprintf(out, "  (%s)", text);
        fputc('\n', out);
    }
    if (compared) {
        long long percent = size_change_percent(summary->compared.bytes, summary->outgoing.bytes);
        format_size(difference, size, sizeof(size));
        fprintf(out, "  %-*s %*s   %s%lld%%\n", LABEL_WIDTH,
                summary->outgoing.bytes > summary->compared.bytes ? "added" : "saved", columns.size, size,
                percent > 0 ? "+" : "", percent);
    }
    if (summary->skipped.files > 0) {
        write_total(out, "skipped", &summary->skipped, &columns);
        fprintf(out, "  (%s)\n", skipped_reason(run->config));
    }
    if (summary->failed.files > 0) {
        write_total(out, "failed", &summary->failed, &columns);
        fputc('\n', out);
        if (named != NULL) write_names(out, named, run, RESULT_FAILED, summary->failed.files);
    }
    if (summary->unfinished.files > 0) {
        write_total(out, "unfinished", &summary->unfinished, &columns);
        fputc('\n', out);
        if (named != NULL) write_names(out, named, run, RESULT_UNFINISHED, summary->unfinished.files);
    }
    if (run->unlink_sources && summary->outgoing.files > 0) {
        fprintf(out, "  %-*s %zu removed", LABEL_WIDTH, "sources", summary->removed);
        if (unremoved > 0) fprintf(out, " · %zu kept%s", unremoved, named != NULL ? ", see the report" : "");
        fputc('\n', out);
    }
}

/*
 * The end of a run:
 *
 *   Summary
 *     incoming   34.78 GB   25 files
 *     outgoing   16.58 GB   25 files  (23 converted · 2 kept)
 *     saved      18.20 GB   -52%
 *     time       2026-12-27 13:15:02 → 14:26:21  (1h 11m 19s)
 *     report     ~/.config/log/report_20261227_142621.txt
 */
void print_summary(const ItemList *list, const RunSummary *summary, const RunInfo *run)
{
    printf("\nSummary%s\n", run->interrupted ? " (interrupted)" : "");
    write_totals(stdout, summary, run, list);
    print_time(run);
    if (run->report_path[0] != '\0') print_path("report", run->report_path);
    if (summary->failed.files + summary->unfinished.files > 0 ||
        (run->unlink_sources && summary->removed < summary->outgoing.files)) print_path("log", run->log_path);
    fflush(stdout);
}
