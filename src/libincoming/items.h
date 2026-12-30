/* The list of files of a run, and checking an output before its source is deleted. */
#ifndef INCOMING_ITEMS_H
#define INCOMING_ITEMS_H

#include "common.h"

extern dev_t excluded_dir_dev;
extern ino_t excluded_dir_ino;
extern int excluded_dir_set;

void free_items(ItemList *list);
void build_item_list(const Config *config, const char *source_parent,
                     const char *source_name, int source_is_dir, int extract,
                     ItemList *list, size_t *failures);
int copy_item(Item *item, int unlink_sources);
int use_original(Item *item, char *output_path, int unlink_sources);
void keep_problem(Item *item);
void mark_outgoing(Item *item, const char *output_path, off_t size);
int unlink_source_if_requested(Item *item, int unlink_sources);

#endif
