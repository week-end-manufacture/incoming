#include "common.h"
#include "summary.h"
#include "describe.h"
#include "files.h"

#define SUMMARY_MISSING 5
#define LABEL_WIDTH 10

static void add_file(FileTotal *total, off_t bytes)
{
    total->files++;
    total->bytes += bytes;
}

static int has_output(const Item *item)
{
    return item->outgoing_completed || item->state == STATE_DUMMY;
}

static int is_skipped(const Item *item, const Config *config)
{
    return !has_output(item) && ((item->kind == KIND_IMAGE && !config->image_enabled) ||
                                 (item->kind == KIND_VIDEO && !config->video_enabled));
}

/* A source that should have an output, but has none. */
static int is_missing(const Item *item, const Config *config)
{
    return item->state != STATE_UNZIPPED && !has_output(item) && !is_skipped(item, config);
}

void summarize_items(const ItemList *list, const Config *config, RunSummary *summary)
{
    size_t i;

    memset(summary, 0, sizeof(*summary));
    for (i = 0; i < list->count; i++) {
        const Item *item = &list->items[i];

        if (item->state == STATE_UNZIPPED) {
            summary->extracted++;
            continue;
        }
        add_file(&summary->incoming, item->incoming_size);
        if (item->state == STATE_DUMMY) summary->dummies++;
        if (is_skipped(item, config)) add_file(&summary->skipped, item->incoming_size);
        if (is_missing(item, config)) add_file(&summary->missing, item->incoming_size);
        if (!item->outgoing_completed) continue;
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
static void print_total(const char *label, const FileTotal *total, const Columns *columns)
{
    char size[32];

    format_size(total->bytes, size, sizeof(size));
    printf("  %-*s %*s   %*zu %s", LABEL_WIDTH, label, columns->size, size, columns->files, total->files,
           total->files == 1 ? "file" : "files");
}

/* Add "23 converted" to a list like "23 converted · 2 kept"; nothing when count is 0. */
static void add_count(char *text, size_t text_size, size_t count, const char *what)
{
    size_t length = strlen(text);

    if (count == 0) return;
    snprintf(text + length, text_size - length, "%s%zu %s", length > 0 ? " · " : "", count, what);
}

/* "1h 11m 19s" */
static void format_duration(long long seconds, char *out, size_t out_size)
{
    if (seconds < 0) seconds = 0; /* the clock was set back */
    if (seconds >= 3600) {
        snprintf(out, out_size, "%lldh %lldm %llds", seconds / 3600, seconds % 3600 / 60, seconds % 60);
    } else if (seconds >= 60) {
        snprintf(out, out_size, "%lldm %llds", seconds / 60, seconds % 60);
    } else {
        snprintf(out, out_size, "%llds", seconds);
    }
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
    format_duration((long long)difftime(run->completed_at, run->started_at), duration, sizeof(duration));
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

static void print_missing_names(const ItemList *list, const Config *config, size_t count)
{
    size_t shown = 0;
    size_t i;

    for (i = 0; i < list->count && shown < SUMMARY_MISSING; i++) {
        if (!is_missing(&list->items[i], config)) continue;
        printf("  %-*s %s\n", LABEL_WIDTH, "", list->items[i].name);
        shown++;
    }
    if (count > shown) printf("  %-*s and %zu more, see the log\n", LABEL_WIDTH, "", count - shown);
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
 *
 * Files without an output are left out of the comparison and have their own
 * lines, so a failed video never looks like space that was saved.
 */
void print_summary(const ItemList *list, const Config *config, const RunSummary *summary, const RunInfo *run)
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
    widen_columns(&columns, summary->missing.bytes, summary->missing.files);
    if (compared) widen_columns(&columns, difference, 0);

    printf("\nSummary%s\n", run->interrupted ? " (interrupted)" : "");
    print_total("incoming", &summary->incoming, &columns);
    if (summary->extracted > 0) {
        printf("  (%zu %s extracted)", summary->extracted, summary->extracted == 1 ? "archive" : "archives");
    }
    putchar('\n');
    if (summary->dummies > 0) {
        printf("  %-*s %zu dummy %s\n", LABEL_WIDTH, "outgoing", summary->dummies,
               summary->dummies == 1 ? "file" : "files");
    } else {
        print_total("outgoing", &summary->outgoing, &columns);
        add_count(text, sizeof(text), summary->converted, "converted");
        add_count(text, sizeof(text), summary->kept, "kept");
        add_count(text, sizeof(text), summary->copied, "copied");
        if (text[0] != '\0') printf("  (%s)", text);
        putchar('\n');
    }
    if (compared) {
        long long percent = size_change_percent(summary->compared.bytes, summary->outgoing.bytes);
        format_size(difference, size, sizeof(size));
        printf("  %-*s %*s   %s%lld%%\n", LABEL_WIDTH,
               summary->outgoing.bytes > summary->compared.bytes ? "added" : "saved", columns.size, size,
               percent > 0 ? "+" : "", percent);
    }
    if (summary->skipped.files > 0) {
        print_total("skipped", &summary->skipped, &columns);
        printf("  (%s processing is off)\n", config->image_enabled ? "video" :
               config->video_enabled ? "image" : "image and video");
    }
    if (summary->missing.files > 0) {
        print_total(run->interrupted ? "unfinished" : "failed", &summary->missing, &columns);
        putchar('\n');
        print_missing_names(list, config, summary->missing.files);
    }
    if (run->unlink_sources && summary->outgoing.files > 0) {
        printf("  %-*s %zu removed", LABEL_WIDTH, "sources", summary->removed);
        if (unremoved > 0) printf(" · %zu kept, see the log", unremoved);
        putchar('\n');
    }
    print_time(run);
    if (run->report_path[0] != '\0') print_path("report", run->report_path);
    if (summary->missing.files > 0 || (run->unlink_sources && unremoved > 0)) print_path("log", run->log_path);
    fflush(stdout);
}
