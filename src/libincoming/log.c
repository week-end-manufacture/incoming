#include "common.h"
#include "log.h"

FILE *log_file;

void format_current_timestamp(char *out, size_t out_size)
{
    time_t now = time(NULL);
    struct tm tm_now;

    localtime_r(&now, &tm_now);
    strftime(out, out_size, "%Y-%m-%d %H:%M:%S", &tm_now);
}

static char error_text[ERROR_TEXT_SIZE];

/*
 * The first ERROR logged since forget_error(), or "": the first one names the
 * cause, those after it what the cause led to.
 */
const char *first_error(void)
{
    return error_text;
}

void forget_error(void)
{
    error_text[0] = '\0';
}

void log_message(const char *level, const char *format, ...)
{
    char timestamp[32];
    time_t now = time(NULL);
    struct tm tm_now;
    va_list args;

    localtime_r(&now, &tm_now);
    strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", &tm_now);
    if (error_text[0] == '\0' && strcmp(level, "ERROR") == 0) {
        va_start(args, format);
        vsnprintf(error_text, sizeof(error_text), format, args);
        va_end(args);
    }
    va_start(args, format);
    vfprintf(stderr, format, args);
    fputc('\n', stderr);
    va_end(args);
    if (log_file != NULL) {
        fprintf(log_file, "[%s|%s|incoming] ", timestamp, level);
        va_start(args, format);
        vfprintf(log_file, format, args);
        fputc('\n', log_file);
        fflush(log_file);
        va_end(args);
    }
}

void log_file_only(const char *level, const char *format, ...)
{
    char timestamp[32];
    time_t now;
    struct tm tm_now;
    va_list args;

    if (log_file == NULL) return;
    now = time(NULL);
    localtime_r(&now, &tm_now);
    strftime(timestamp, sizeof(timestamp), "%Y-%m-%d %H:%M:%S", &tm_now);
    fprintf(log_file, "[%s|%s|incoming] ", timestamp, level);
    va_start(args, format);
    vfprintf(log_file, format, args);
    va_end(args);
    fputc('\n', log_file);
    fflush(log_file);
}

int get_monotonic_time(struct timespec *out)
{
    if (clock_gettime(CLOCK_MONOTONIC, out) != 0) {
        log_message("ERROR", "Unable to read monotonic clock: %s", strerror(errno));
        return -1;
    }
    return 0;
}

void format_elapsed_time(const struct timespec *started_at,
                         const struct timespec *completed_at,
                         char *out,
                         size_t out_size)
{
    time_t seconds = completed_at->tv_sec - started_at->tv_sec;

    if (completed_at->tv_nsec < started_at->tv_nsec) seconds--;
    if (seconds < 0) seconds = 0;
    snprintf(out, out_size, "%02lld:%02lld:%02lld",
             (long long)(seconds / 3600),
             (long long)((seconds % 3600) / 60),
             (long long)(seconds % 60));
}

/* "1h 11m 19s", "2.1s" below a minute, "<0.1s" */
void format_duration(double seconds, char *out, size_t out_size)
{
    long long whole;

    if (seconds < 0) seconds = 0; /* the clock was set back */
    whole = (long long)seconds;
    if (whole >= 3600) {
        snprintf(out, out_size, "%lldh %lldm %llds", whole / 3600, whole % 3600 / 60, whole % 60);
    } else if (whole >= 60) {
        snprintf(out, out_size, "%lldm %llds", whole / 60, whole % 60);
    } else if (seconds > 0 && seconds < 0.1) {
        snprintf(out, out_size, "<0.1s");
    } else if (seconds > (double)whole) {
        /* Cut, not rounded, so that 59.99 never becomes "60.0s". */
        snprintf(out, out_size, "%lld.%llds", whole, (long long)((seconds - (double)whole) * 10));
    } else {
        snprintf(out, out_size, "%llds", whole);
    }
}

double elapsed_seconds(const struct timespec *started_at,
                       const struct timespec *completed_at)
{
    return (double)(completed_at->tv_sec - started_at->tv_sec) +
           (double)(completed_at->tv_nsec - started_at->tv_nsec) / 1000000000.0;
}

#define LOG_ROTATE_BYTES (10L * 1024 * 1024)
#define LOG_KEEP_ROTATED 5

/*
 * Once the log passes LOG_ROTATE_BYTES it becomes "<log>.1"; older copies
 * move up to "<log>.5" and the oldest is dropped.
 */
static void rotate_log(const char *path)
{
    struct stat info;
    char older[MAX_PATH_LEN];
    char newer[MAX_PATH_LEN];
    int n;

    if (lstat(path, &info) != 0 || !S_ISREG(info.st_mode) || info.st_size < LOG_ROTATE_BYTES) return;
    for (n = LOG_KEEP_ROTATED - 1; n >= 1; n--) {
        if (snprintf(newer, sizeof(newer), "%s.%d", path, n) >= (int)sizeof(newer) ||
            snprintf(older, sizeof(older), "%s.%d", path, n + 1) >= (int)sizeof(older)) return;
        if (rename(newer, older) != 0 && errno != ENOENT) return;
    }
    if (snprintf(newer, sizeof(newer), "%s.1", path) >= (int)sizeof(newer)) return;
    rename(path, newer);
}

/* Open the log for appending; a new log is readable by its owner only. */
FILE *open_log(const char *path)
{
    FILE *file;
    int fd;

    rotate_log(path);
    fd = open(path, O_WRONLY | O_APPEND | O_CREAT, 0600);
    if (fd < 0) return NULL;
    /* Converters started later must not inherit the log file. */
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    file = fdopen(fd, "a");
    if (file == NULL) close(fd);
    return file;
}
