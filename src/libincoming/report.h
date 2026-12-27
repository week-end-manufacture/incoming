/* What a run prints and writes about itself: start, plan, result, report. */
#ifndef INCOMING_REPORT_H
#define INCOMING_REPORT_H

#include "common.h"
#include "video.h"

void print_process_start(const VideoEngine *engine, const char *log_path);
void print_plan(const ItemList *list, const Config *config, int unlink_sources);
void print_result(off_t incoming, off_t outgoing);
void print_image_summary(const ItemList *list, size_t image_count);
int write_report(const char *log_dir, const ItemList *list,
                 off_t incoming, off_t outgoing);
int print_job_done(const struct timespec *started_at);

#endif
