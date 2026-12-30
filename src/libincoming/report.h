/* What a run prints and writes about itself: start, plan, images, report. */
#ifndef INCOMING_REPORT_H
#define INCOMING_REPORT_H

#include "common.h"
#include "summary.h"
#include "video.h"

void print_process_start(const VideoEngine *engine, const char *log_path);
void print_plan(const ItemList *list, const Config *config, int unlink_sources);
void print_image_summary(const ItemList *list, size_t image_count);
int write_report(const char *log_dir, const ItemList *list, const RunSummary *summary, const RunInfo *run,
                 const VideoEngine *engine, char *report_path, size_t report_path_size);
int print_job_done(const struct timespec *started_at);

#endif
