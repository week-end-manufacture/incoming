#include "common.h"
#include "video.h"
#include "files.h"
#include "handbrake.h"
#include "items.h"
#include "log.h"
#include "process.h"
#include "system.h"

static int run_handbrake_with_progress(char *const argv[])
{
    int pipe_fds[2];
    pid_t child;
    struct timespec started_at;
    struct timespec completed_at;
    struct timespec last_refresh;
    struct timespec now;
    char line[1024];
    char chunk[1024];
    char last_status[128] = "Starting";
    size_t line_length = 0;
    unsigned int loader_index = 0;
    int pipe_eof = 0;
    int read_error = 0;
    int status;

    if (get_monotonic_time(&started_at) != 0) return -1;
    if (pipe(pipe_fds) != 0) return -1;
    child = fork();
    if (child < 0) {
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        return -1;
    }

    if (child == 0) {
        const char *executable = argv[0];
        char *child_argv[16];
        size_t argument_count = 0;
        close(pipe_fds[0]);
        redirect_stdin_to_null();
        if (dup2(pipe_fds[1], STDOUT_FILENO) < 0 || dup2(pipe_fds[1], STDERR_FILENO) < 0) {
            dprintf(pipe_fds[1], "incoming: cannot redirect HandBrake output: %s\n", strerror(errno));
            _exit(127);
        }
        close(pipe_fds[1]);

        while (argv[argument_count] != NULL && argument_count < sizeof(child_argv) / sizeof(child_argv[0]) - 1) {
            child_argv[argument_count] = argv[argument_count];
            argument_count++;
        }

        child_argv[0] = "incoming";
        child_argv[argument_count] = NULL;
        execvp(executable, child_argv);
        dprintf(STDERR_FILENO, "%s: %s\n", executable, strerror(errno));

        _exit(127);
    }

    close(pipe_fds[1]);
    active_child = child;

    if (terminate_requested) kill(child, SIGTERM);
    last_refresh = started_at;

    while (!pipe_eof) {
        struct pollfd output_fd = {pipe_fds[0], POLLIN, 0};
        long elapsed_ms;
        int poll_timeout;
        int poll_result;

        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
            read_error = 1;
            break;
        }
        elapsed_ms = (now.tv_sec - last_refresh.tv_sec) * 1000L +
                     (now.tv_nsec - last_refresh.tv_nsec) / 1000000L;
        poll_timeout = elapsed_ms >= 250 ? 0 : (int)(250 - elapsed_ms);
        poll_result = poll(&output_fd, 1, poll_timeout);
        if (poll_result < 0) {
            if (errno == EINTR) continue;
            read_error = 1;
            break;
        }

        if (poll_result > 0 && (output_fd.revents & (POLLIN | POLLHUP | POLLERR))) {
            ssize_t bytes_read = read(pipe_fds[0], chunk, sizeof(chunk));
            if (bytes_read > 0) {
                ssize_t index;
                for (index = 0; index < bytes_read; index++) {
                    char character = chunk[index];
                    if (character == '\r' || character == '\n') {
                        if (line_length > 0) {
                            char *progress;
                            line[line_length] = '\0';
                            progress = strstr(line, "Encoding: task");
                            if (progress != NULL) {
                                snprintf(last_status, sizeof(last_status), "%.127s", progress);
                            } else {
                                snprintf(last_status, sizeof(last_status), "%.127s", line);
                            }
                            line_length = 0;
                        }
                    } else if (line_length < sizeof(line) - 1) {
                        line[line_length++] = character;
                    }
                }
            } else if (bytes_read == 0) {
                pipe_eof = 1;
            } else if (errno != EINTR && errno != EAGAIN) {
                read_error = 1;
                break;
            }
        }

        if (clock_gettime(CLOCK_MONOTONIC, &now) != 0) {
            read_error = 1;
            break;
        }
        elapsed_ms = (now.tv_sec - last_refresh.tv_sec) * 1000L +
                     (now.tv_nsec - last_refresh.tv_nsec) / 1000000L;
        if (elapsed_ms >= 250) {
            printf("\r  ╰─  %c   [%-30.30s]", "\\|/-"[loader_index++ % 4], last_status);
            fflush(stdout);
            last_refresh = now;
        }
    }

    if (line_length > 0) {
        line[line_length] = '\0';
        snprintf(last_status, sizeof(last_status), "%.127s", line);
    }
    close(pipe_fds[0]);

    while (waitpid(child, &status, 0) < 0) {
        if (errno != EINTR) {
            active_child = -1;
            return -1;
        }
    }

    active_child = -1;

    if (get_monotonic_time(&completed_at) != 0) return -1;
    {
        char completed_timestamp[32];
        char processing_time[32];
        format_current_timestamp(completed_timestamp, sizeof(completed_timestamp));
        format_elapsed_time(&started_at, &completed_at, processing_time, sizeof(processing_time));
        int succeeded = WIFEXITED(status) && WEXITSTATUS(status) == 0 && !read_error;
        printf("\r  ╰─  %s [%s] (processing time: %s)%12s\n",
               succeeded ? "DONE" : "FAILED", completed_timestamp, processing_time, "");
    }
    
    fflush(stdout);
    
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        log_message("ERROR", "HandBrake process failed: %s", last_status);
        return -1;
    }

    if (read_error) {
        log_message("ERROR", "Unable to read HandBrake output");
        return -1;
    }

    return 0;
}

/*
 * Check the source and preset, create the destination directory and pick the
 * final and temporary output paths. Returns 1 when video conversion is off.
 */
static int prepare_video(Item *item, const Config *config,
                         char *output_path, char *temporary_path)
{
    struct stat info;

    if (!config->video_enabled) return 1;
    if (require_regular_file(item->src_path, "video source", &info) != 0) return -1;
    if (config->use_handbrake) {
        if (config->handbrake_preset[0] == '\0') {
            log_message("ERROR", "HandBrake preset path is not configured");
            return -1;
        }
        if (require_regular_file(config->handbrake_preset, "HandBrake preset", &info) != 0) return -1;
    }
    if (mkdir_p(item->dst_dir) != 0) {
        log_message("ERROR", "Unable to create destination directory '%s': %s",
                    item->dst_dir, strerror(errno));
        return -1;
    }
    if (converted_output_path(item->dst_dir, item->name, config->output_video_ext,
                              output_path, MAX_PATH_LEN) != 0 ||
        temporary_output_path(output_path, temporary_path, MAX_PATH_LEN) != 0) {
        log_message("ERROR", "Output path is too long for '%s'", item->src_path);
        return -1;
    }
    return 0;
}

/* Move a finished conversion into place, or throw away a failed one. */
static int finish_video(Item *item, char *output_path,
                        const char *temporary_path, int result)
{
    struct stat info;

    if (result != 0) {
        discard_output(temporary_path);
        log_message("ERROR", "Video conversion failed for '%s'", item->src_path);
        return -1;
    }
    if (require_regular_file(temporary_path, "video output", &info) != 0) {
        discard_output(temporary_path);
        return -1;
    }
    if (commit_output(temporary_path, output_path) != 0) return -1;
    mark_outgoing(item, output_path, info.st_size);
    return 0;
}

int process_video(Item *item, const Config *config)
{
    char output_path[MAX_PATH_LEN];
    char temporary_path[MAX_PATH_LEN];
    char *argv[HANDBRAKE_ARGC];
    int result = prepare_video(item, config, output_path, temporary_path);

    if (result != 0) return result > 0 ? 0 : -1;
    printf("%s ==> %s via incoming\n", item->name, config->output_video_ext);
    if (config->use_handbrake) {
        build_handbrake_argv(config, item->src_path, temporary_path, argv);
        result = run_handbrake_with_progress(argv);
    } else {
        argv[0] = "ffmpeg"; argv[1] = "-nostdin"; argv[2] = "-i"; argv[3] = item->src_path;
        argv[4] = temporary_path; argv[5] = NULL;
        result = run_process(argv);
    }
    return finish_video(item, output_path, temporary_path, result);
}

/*
 * Decide how many HandBrake jobs run at once and explain why in reason.
 *   off   - one at a time
 *   fixed - parallel_encoding.jobs
 *   auto  - only for a VideoToolbox (vt_*) encoder: encode engines x
 *           jobs_per_engine, kept to half the performance cores and one job
 *           per 2 GB of memory. A software encoder already uses every core,
 *           so auto runs one job for it.
 * Every mode is limited by max_jobs and by the number of videos.
 */
int decide_video_jobs(const Config *config, size_t video_count,
                      char *reason, size_t reason_size)
{
    int jobs = 1;

    if (strcmp(config->video_parallel_mode, "off") == 0) {
        snprintf(reason, reason_size, "off");
    } else if (strcmp(config->video_parallel_mode, "fixed") == 0) {
        jobs = config->video_jobs;
        snprintf(reason, reason_size, "fixed %d", config->video_jobs);
    } else if (!config->use_handbrake) {
        snprintf(reason, reason_size, "auto: ffmpeg runs one job");
    } else {
        char encoder[64];
        char chip[128];
        int engines;
        int cpu_limit;
        long long memory;
        int memory_limit;

        read_handbrake_encoder(config, encoder, sizeof(encoder));
        engines = detect_video_encode_engines(chip, sizeof(chip));
        if (config->video_encode_engines > 0) engines = config->video_encode_engines;
        if (config->encoder_fallback != NULL) {
            snprintf(reason, reason_size, "auto: %s instead of '%s' uses every core, one job",
                     config->encoder_fallback, encoder);
        } else if (strncmp(encoder, "vt_", 3) != 0) {
            snprintf(reason, reason_size, "auto: encoder '%s' is not VideoToolbox, one job",
                     encoder[0] == '\0' ? "unknown" : encoder);
        } else if (engines <= 0) {
            snprintf(reason, reason_size, "auto: %s, one job", chip);
        } else {
            jobs = engines * config->video_jobs_per_engine;
            cpu_limit = count_performance_cores() / 2;
            if (cpu_limit < 1) cpu_limit = 1;
            memory = physical_memory_bytes();
            memory_limit = memory > 0 ? (int)(memory / (2LL * 1024 * 1024 * 1024)) : jobs;
            if (memory_limit < 1) memory_limit = 1;
            if (jobs > cpu_limit) jobs = cpu_limit;
            if (jobs > memory_limit) jobs = memory_limit;
            snprintf(reason, reason_size,
                     "auto: %s, %d encode engine%s x %d per engine, cpu limit %d, memory limit %d",
                     chip, engines, engines == 1 ? "" : "s", config->video_jobs_per_engine,
                     cpu_limit, memory_limit);
        }
    }
    if (jobs > config->video_max_jobs) jobs = config->video_max_jobs;
    if (jobs > MAX_VIDEO_JOBS) jobs = MAX_VIDEO_JOBS;
    if (video_count > 0 && (size_t)jobs > video_count) jobs = (int)video_count;
    if (jobs < 1) jobs = 1;
    return jobs;
}

/* Bounded copy of a HandBrake status line (snprintf trips -Wrestrict here). */
static void copy_status(char *destination, size_t destination_size, const char *source)
{
    size_t length = strlen(source);
    if (length >= destination_size) length = destination_size - 1;
    memcpy(destination, source, length);
    destination[length] = '\0';
}

typedef struct {
    Item *item;
    pid_t pid;
    int fd;
    size_t number;
    char output_path[MAX_PATH_LEN];
    char temporary_path[MAX_PATH_LEN];
    char line[1024];
    size_t line_length;
    char last_status[128];
    double percent;
    int read_error;
    struct timespec started_at;
} VideoJob;

static int start_video_job(VideoJob *job, char *const argv[], size_t slot)
{
    int pipe_fds[2];
    pid_t child;

    if (pipe(pipe_fds) != 0) return -1;
    child = fork();
    if (child < 0) {
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        return -1;
    }
    if (child == 0) {
        close(pipe_fds[0]);
        redirect_stdin_to_null();
        if (dup2(pipe_fds[1], STDOUT_FILENO) < 0 || dup2(pipe_fds[1], STDERR_FILENO) < 0) _exit(127);
        close(pipe_fds[1]);
        execvp(argv[0], argv);
        dprintf(STDERR_FILENO, "%s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    close(pipe_fds[1]);
    fcntl(pipe_fds[0], F_SETFD, FD_CLOEXEC);
    job->pid = child;
    job->fd = pipe_fds[0];
    job->line_length = 0;
    job->percent = 0.0;
    job->read_error = 0;
    snprintf(job->last_status, sizeof(job->last_status), "Starting");
    active_video_children[slot] = child;
    if (terminate_requested) kill(child, SIGTERM);
    return 0;
}

/* Keep the latest HandBrake status line and its percentage. */
static void video_job_consume(VideoJob *job, const char *chunk, ssize_t length)
{
    ssize_t index;
    for (index = 0; index < length; index++) {
        char character = chunk[index];
        if (character == '\r' || character == '\n') {
            if (job->line_length > 0) {
                char *progress;
                job->line[job->line_length] = '\0';
                progress = strstr(job->line, "Encoding: task");
                if (progress != NULL) {
                    char *comma = strchr(progress, ',');
                    copy_status(job->last_status, sizeof(job->last_status), progress);
                    if (comma != NULL) job->percent = strtod(comma + 1, NULL);
                } else {
                    copy_status(job->last_status, sizeof(job->last_status), job->line);
                }
                job->line_length = 0;
            }
        } else if (job->line_length < sizeof(job->line) - 1) {
            job->line[job->line_length++] = character;
        }
    }
}

static int last_status_width;

static void clear_status_line(void)
{
    if (last_status_width > 0) {
        printf("\r%*s\r", last_status_width, "");
        last_status_width = 0;
    }
}

static void print_pool_status(VideoJob *jobs, int slots, unsigned int tick)
{
    char status[512];
    size_t used = 0;
    int slot;
    int written = snprintf(status, sizeof(status), "  ╰─  %c  ", "\\|/-"[tick % 4]);

    if (written > 0) used = (size_t)written;
    for (slot = 0; slot < slots && used < sizeof(status); slot++) {
        if (jobs[slot].pid <= 0) continue;
        written = snprintf(status + used, sizeof(status) - used, " [%zu] %5.1f%%",
                           jobs[slot].number, jobs[slot].percent);
        if (written < 0) break;
        used += (size_t)written;
    }
    if (used >= sizeof(status)) used = sizeof(status) - 1;
    printf("\r%s", status);
    if ((int)used < last_status_width) printf("%*s", last_status_width - (int)used, "");
    last_status_width = (int)used;
    fflush(stdout);
}

/* Reap a job whose output pipe closed and move its result into place. */
static int complete_video_job(VideoJob *job, size_t slot, size_t video_count, int unlink_sources)
{
    int status = 0;
    int result;
    struct timespec completed_at;
    char completed_timestamp[32];
    char processing_time[32];

    if (job->line_length > 0) {
        job->line[job->line_length] = '\0';
        copy_status(job->last_status, sizeof(job->last_status), job->line);
    }
    close(job->fd);
    while (waitpid(job->pid, &status, 0) < 0) {
        if (errno != EINTR) {
            status = -1;
            break;
        }
    }
    active_video_children[slot] = -1;
    job->pid = -1;
    result = (status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0 && !job->read_error) ? 0 : -1;
    if (result != 0) {
        log_message("ERROR", "HandBrake process failed: %s", job->last_status);
    }
    if (get_monotonic_time(&completed_at) != 0) completed_at = job->started_at;
    format_current_timestamp(completed_timestamp, sizeof(completed_timestamp));
    format_elapsed_time(&job->started_at, &completed_at, processing_time, sizeof(processing_time));
    clear_status_line();
    printf("[%zu/%zu] %s %s [%s] (processing time: %s)\n", job->number, video_count,
           result == 0 ? "DONE" : "FAILED", job->item->name, completed_timestamp, processing_time);
    fflush(stdout);
    result = finish_video(job->item, job->output_path, job->temporary_path, result);
    if (job->item->outgoing_completed) {
        job->item->processing_seconds = elapsed_seconds(&job->started_at, &completed_at);
    }
    if (unlink_source_if_requested(job->item, unlink_sources) != 0) result = -1;
    return result;
}

/*
 * Convert every video in list with up to `jobs` HandBrake processes at once.
 * Returns the number of failed videos.
 */
size_t run_video_pool(ItemList *list, const Config *config, int jobs,
                      size_t video_count, int unlink_sources)
{
    VideoJob pool[MAX_VIDEO_JOBS];
    size_t next = 0;
    size_t started = 0;
    size_t failures = 0;
    int active = 0;
    int slot;
    unsigned int tick = 0;

    for (slot = 0; slot < MAX_VIDEO_JOBS; slot++) {
        pool[slot].pid = -1;
        pool[slot].fd = -1;
        active_video_children[slot] = -1;
    }
    for (;;) {
        struct pollfd fds[MAX_VIDEO_JOBS];
        int fd_slots[MAX_VIDEO_JOBS];
        int fd_count = 0;
        int poll_result;

        /* Fill free slots. */
        while (active < jobs && !terminate_requested && next < list->count) {
            Item *item = &list->items[next++];
            VideoJob *job = NULL;
            char *argv[HANDBRAKE_ARGC];
            int prepared;

            if (item->kind != KIND_VIDEO) continue;
            for (slot = 0; slot < jobs; slot++) {
                if (pool[slot].pid <= 0) {
                    job = &pool[slot];
                    break;
                }
            }
            if (job == NULL) break;
            job->item = item;
            job->number = ++started;
            prepared = prepare_video(item, config, job->output_path, job->temporary_path);
            if (prepared != 0) {
                if (prepared < 0) failures++;
                continue;
            }
            clear_status_line();
            printf("[%zu/%zu] Encoding: %s ==> %s\n", job->number, video_count,
                   item->name, config->output_video_ext);
            fflush(stdout);
            build_handbrake_argv(config, item->src_path, job->temporary_path, argv);
            if (get_monotonic_time(&job->started_at) != 0 ||
                start_video_job(job, argv, (size_t)slot) != 0) {
                log_message("ERROR", "Unable to start HandBrake for '%s': %s",
                            item->src_path, strerror(errno));
                if (finish_video(item, job->output_path, job->temporary_path, -1) != 0) failures++;
                job->pid = -1;
                continue;
            }
            active++;
        }
        if (active == 0) break;

        for (slot = 0; slot < jobs; slot++) {
            if (pool[slot].pid <= 0) continue;
            fds[fd_count].fd = pool[slot].fd;
            fds[fd_count].events = POLLIN;
            fds[fd_count].revents = 0;
            fd_slots[fd_count] = slot;
            fd_count++;
        }
        poll_result = poll(fds, (nfds_t)fd_count, 250);
        if (poll_result < 0 && errno != EINTR) {
            for (slot = 0; slot < fd_count; slot++) pool[fd_slots[slot]].read_error = 1;
        }
        for (slot = 0; slot < fd_count; slot++) {
            VideoJob *job = &pool[fd_slots[slot]];
            int finished = 0;

            if (poll_result < 0) {
                finished = errno != EINTR;
            } else if (fds[slot].revents & (POLLIN | POLLHUP | POLLERR)) {
                char chunk[1024];
                ssize_t bytes_read = read(job->fd, chunk, sizeof(chunk));
                if (bytes_read > 0) {
                    video_job_consume(job, chunk, bytes_read);
                } else if (bytes_read == 0) {
                    finished = 1;
                } else if (errno != EINTR && errno != EAGAIN) {
                    job->read_error = 1;
                    finished = 1;
                }
            }
            if (finished) {
                if (complete_video_job(job, (size_t)fd_slots[slot], video_count, unlink_sources) != 0) {
                    failures++;
                }
                active--;
            }
        }
        if (active > 0) print_pool_status(pool, jobs, tick++);
    }
    clear_status_line();
    return failures;
}
