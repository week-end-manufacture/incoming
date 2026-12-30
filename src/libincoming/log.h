/* Timestamps, elapsed time and the log file. */
#ifndef INCOMING_LOG_H
#define INCOMING_LOG_H

#include "common.h"

#define ERROR_TEXT_SIZE 1024

extern FILE *log_file;

void format_current_timestamp(char *out, size_t out_size);
void log_message(const char *level, const char *format, ...);
void forget_error(void);
const char *first_error(void);
void log_file_only(const char *level, const char *format, ...);
int get_monotonic_time(struct timespec *out);
void format_elapsed_time(const struct timespec *started_at,
                         const struct timespec *completed_at,
                         char *out,
                         size_t out_size);
void format_duration(double seconds, char *out, size_t out_size);
double elapsed_seconds(const struct timespec *started_at,
                       const struct timespec *completed_at);
FILE *open_log(const char *path);

#endif
