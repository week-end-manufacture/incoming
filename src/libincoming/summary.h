/* What a run came to: counted from the list of files, shown at the end. */
#ifndef INCOMING_SUMMARY_H
#define INCOMING_SUMMARY_H

#include "common.h"

typedef struct {
    size_t files;
    off_t bytes;
} FileTotal;

typedef struct {
    FileTotal incoming;  /* without the archives that were extracted: their files are in the list */
    FileTotal outgoing;
    FileTotal compared;  /* the sources that have an output: what outgoing is compared with */
    FileTotal failed;
    FileTotal unfinished; /* not reached or stopped halfway, in an interrupted run */
    FileTotal skipped;   /* images or videos whose processing is off */
    size_t converted;
    size_t kept;         /* originals used because converting made them larger */
    size_t copied;
    size_t dummies;
    size_t extracted;    /* archives */
    size_t removed;      /* sources deleted or moved by --unlink */
} RunSummary;

typedef enum { RESULT_WRITTEN, RESULT_DUMMY, RESULT_EXTRACTED, RESULT_SKIPPED, RESULT_FAILED, RESULT_UNFINISHED } ItemResult;

/* How the run went, as far as the list of files does not tell. */
typedef struct {
    const Config *config;
    time_t started_at;
    time_t completed_at;
    int interrupted;
    int unlink_sources;
    const char *report_path; /* empty: none was written */
    const char *log_path;
} RunInfo;

ItemResult item_result(const Item *item, const RunInfo *run);
void summarize_items(const ItemList *list, const RunInfo *run, RunSummary *summary);
const char *skipped_reason(const Config *config);
void write_totals(FILE *out, const RunSummary *summary, const RunInfo *run, const ItemList *named);
void print_summary(const ItemList *list, const RunSummary *summary, const RunInfo *run);

#endif
