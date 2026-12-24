/* What this machine offers: CPU cores, memory and video encode engines. */
#ifndef INCOMING_SYSTEM_H
#define INCOMING_SYSTEM_H

#include "common.h"

int detect_video_encode_engines(char *chip, size_t chip_size);
int count_performance_cores(void);
long long physical_memory_bytes(void);

#endif
