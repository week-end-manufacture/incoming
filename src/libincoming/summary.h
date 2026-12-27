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
    FileTotal missing;   /* the sources without an output, except skipped ones */
    FileTotal skipped;   /* images or videos whose processing is off */
    size_t converted;
    size_t kept;         /* originals used because converting made them larger */
    size_t copied;
    size_t dummies;
    size_t extracted;    /* archives */
    size_t removed;      /* sources deleted or moved by --unlink */
} RunSummary;

/* How the run went, as far as the list of files does not tell. */
typedef struct {
    time_t started_at;
    time_t completed_at;
    int interrupted;
    int unlink_sources;
    const char *report_path; /* empty: none was written */
    const char *log_path;
} RunInfo;

void summarize_items(const ItemList *list, const Config *config, RunSummary *summary);
void print_summary(const ItemList *list, const Config *config, const RunSummary *summary, const RunInfo *run);

#endif
