/* Video conversion, one at a time or in a pool. */
#ifndef INCOMING_VIDEO_H
#define INCOMING_VIDEO_H

#include "common.h"

int process_video(Item *item, const Config *config);
int decide_video_jobs(const Config *config, size_t video_count,
                      char *reason, size_t reason_size);
size_t run_video_pool(ItemList *list, const Config *config, int jobs,
                      size_t video_count, int unlink_sources);

#endif
