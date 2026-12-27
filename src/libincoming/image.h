/* Image conversion with ImageMagick, one at a time or in a pool. */
#ifndef INCOMING_IMAGE_H
#define INCOMING_IMAGE_H

#include "common.h"

int is_animated_image(const char *path);
int process_image(Item *item, const Config *config, int unlink_sources);
int decide_image_jobs(const Config *config, size_t image_count, char *reason, size_t reason_size);
size_t run_image_pool(ItemList *list, const Config *config, int jobs,
                      size_t image_count, int unlink_sources);
void print_progressbar(size_t iteration, size_t total);

#endif
