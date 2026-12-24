/* ZIP, RAR and 7z extraction. */
#ifndef INCOMING_ARCHIVE_H
#define INCOMING_ARCHIVE_H

#include "common.h"

int archive_folder_path(const Item *item, char *out, size_t out_size);
int extract_archive(Item *item, char *directory, size_t directory_size);

#endif
