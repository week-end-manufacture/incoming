#include "common.h"
#include "video.h"
#include "describe.h"
#include "encode.h"
#include "ffmpeg.h"
#include "files.h"
#include "handbrake.h"
#include "items.h"
#include "log.h"
#include "paths.h"
#include "process.h"
#include "system.h"

/* Lines of ffmpeg output kept in the log per video; a damaged file can print thousands. */
#define MAX_LOGGED_MESSAGES 20
/* Seconds ffprobe gets for what is only shown; no conversion waits longer for it. */
#define DESCRIBE_SECONDS 10

/* ---- choosing the engine -------------------------------------------------- */

/*
 * Where the settings come from: the preset's own "ffmpeg" settings, else the
 * HandBrake preset file it names, else the built-in ones. When ffmpeg stands
 * in for HandBrake, the HandBrake preset comes first. Only the file is read;
 * HandBrake itself need not be installed.
 */
static int load_settings(VideoEngine *engine, char *reason, size_t reason_size)
{
    const Config *config = engine->config;
    EncodeSettings *settings = &engine->settings;
    int has_handbrake_preset = config->handbrake_preset[0] != '\0' &&
                               access(config->handbrake_preset, F_OK) == 0;

    if (config->encode_settings[0] != '\0' &&
        (config->video_engine == ENGINE_FFMPEG || !has_handbrake_preset)) {
        snprintf(engine->settings_source, sizeof(engine->settings_source), "%s", config->encode_settings);
        if (load_encode_settings(config->encode_settings, config->output_video_ext, settings) != 0) {
            snprintf(reason, reason_size, "its settings are not valid");
            return -1;
        }
        return 0;
    }
    if (!has_handbrake_preset) {
        snprintf(engine->settings_source, sizeof(engine->settings_source), "built-in settings");
        default_encode_settings(settings, config->output_video_ext);
        return 0;
    }
    snprintf(engine->settings_source, sizeof(engine->settings_source), "%s", config->handbrake_preset);
    if (load_handbrake_preset(config->handbrake_preset, settings) != 0) {
        snprintf(reason, reason_size, "the HandBrake preset cannot be read");
        return -1;
    }
    return 0;
}

/*
 * Load what ffmpeg needs. Returns 0 when it can do everything the settings
 * ask for, 1 when it has to leave something out or use another encoder
 * (named in reason), and -1 when it cannot convert (reason says why).
 */
static int load_ffmpeg_engine(VideoEngine *engine, char *reason, size_t reason_size)
{
    EncodeSettings *settings = &engine->settings;
    const char *encoder;
    int result = 0;

    if (load_settings(engine, reason, reason_size) != 0) return -1;
    if (read_ffmpeg_build(&engine->ffmpeg) != 0) {
        snprintf(reason, reason_size, "ffmpeg does not start");
        return -1;
    }
    encoder = ffmpeg_video_encoder(settings->encoder);
#if !defined(__APPLE__)
    if (strncmp(settings->encoder, "vt_", 3) == 0) {
        const char *software = software_encoder_for(settings->encoder);
        log_message("WARNING", "The encoder '%s' works only on macOS; using %s", settings->encoder, software);
        use_software_encoder(settings, software);
        encoder = ffmpeg_video_encoder(software);
    }
#endif
    if (encoder == NULL || !ffmpeg_has_encoder(&engine->ffmpeg, encoder)) {
        const char *software = software_encoder_for(settings->encoder);
        const char *replacement = software == NULL ? NULL : ffmpeg_video_encoder(software);
        if (replacement == NULL || !ffmpeg_has_encoder(&engine->ffmpeg, replacement)) {
            snprintf(reason, reason_size, "this ffmpeg has no encoder for '%s' (%s)", settings->encoder,
                     replacement != NULL ? replacement : "unknown format");
            return -1;
        }
        snprintf(reason, reason_size, "it has no encoder '%s', only %s", settings->encoder, replacement);
        use_software_encoder(settings, software);
        result = 1;
    }
    if (settings->unsupported[0] != '\0') {
        size_t used = strlen(reason);
        snprintf(reason + used, reason_size - used, "%sit cannot apply %s", used > 0 ? "; " : "",
                 settings->unsupported);
        result = 1;
    }
    return result;
}

/* Make engine convert with ffmpeg; returns what load_ffmpeg_engine() does. */
static int use_ffmpeg_engine(VideoEngine *engine, char *reason, size_t reason_size)
{
    int result = -1;

    if (!ffmpeg_installed()) {
        snprintf(reason, reason_size, "ffmpeg and ffprobe are not both installed");
    } else {
        result = load_ffmpeg_engine(engine, reason, reason_size);
    }
    engine->use_ffmpeg = 1;
    engine->unusable = result < 0;
    engine->has_settings = result >= 0;
    return result;
}

/*
 * What HandBrake is going to do, to show it; after read_handbrake_choice().
 * HandBrakeCLI reads the preset itself, so a preset that says less than
 * expected here is no error.
 */
void read_handbrake_settings(VideoEngine *engine)
{
    const Config *config = engine->config;

    if (config->handbrake_encoder[0] == '\0') return;
    if (load_handbrake_preset(config->handbrake_preset, &engine->settings) != 0) return;
    if (config->encoder_fallback != NULL) {
        use_software_encoder(&engine->settings, config->encoder_fallback);
    }
    engine->has_settings = 1;
}

/*
 * HandBrake, unless the preset or -e asks for ffmpeg. ffmpeg is never replaced
 * by HandBrake, so an update of HandBrake cannot reach its results. ffmpeg
 * stands in for a HandBrake that is not installed.
 */
void select_video_engine(VideoEngine *engine, const Config *config)
{
    char reason[1024] = "";
    int result;

    memset(engine, 0, sizeof(*engine));
    engine->config = config;
    snprintf(engine->settings_source, sizeof(engine->settings_source), "%s", config->handbrake_preset);
    if (!config->video_enabled) return;
    if (config->video_engine == ENGINE_HANDBRAKE) {
        if (program_on_path("HandBrakeCLI") || !ffmpeg_installed()) return;
        log_message("WARNING", "HandBrakeCLI is not installed; using ffmpeg instead");
    }
    result = use_ffmpeg_engine(engine, reason, sizeof(reason));
    if (result < 0) log_message("ERROR", "ffmpeg cannot convert the videos: %s", reason);
    if (result > 0) log_message("WARNING", "ffmpeg converts, but %s", reason);
}

void free_video_engine(VideoEngine *engine)
{
    free_ffmpeg_build(&engine->ffmpeg);
}

const char *video_engine_name(const VideoEngine *engine)
{
    return engine->use_ffmpeg ? "ffmpeg" : "HandBrake";
}

/* ---- one video ------------------------------------------------------------ */

typedef struct {
    Item *item;
    const VideoEngine *engine;
    ArgList command;
    MediaInfo source;    /* width 0: unknown */
    Picture picture;     /* what ffmpeg encodes */
    int hw_decode;       /* the running ffmpeg decodes on the media engine */
    double duration;     /* of the source, for ffmpeg's percentage; 0: unknown */
    pid_t pid;
    int fd;
    size_t number;
    char output_path[MAX_PATH_LEN];
    char temporary_path[MAX_PATH_LEN];
    char line[1024];
    size_t line_length;
    char last_status[128];
    char speed[24];
    double percent;
    int read_error;
    int messages;        /* lines ffmpeg wrote besides its progress */
    struct timespec started_at;
} VideoJob;

/*
 * Check the source and preset, create the destination directory and pick the
 * final and temporary output paths. Returns 1 when video conversion is off.
 */
static int prepare_video(VideoJob *job, const VideoEngine *engine)
{
    const Config *config = engine->config;
    const Item *item = job->item;
    struct stat info;

    if (!config->video_enabled) return 1;
    if (engine->unusable) {
        log_message("ERROR", "Video conversion failed for '%s'", item->src_path);
        return -1;
    }
    if (require_regular_file(item->src_path, "video source", &info) != 0) return -1;
    if (!engine->use_ffmpeg) {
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
                              job->output_path, MAX_PATH_LEN) != 0 ||
        temporary_output_path(job->output_path, job->temporary_path, MAX_PATH_LEN) != 0) {
        log_message("ERROR", "Output path is too long for '%s'", item->src_path);
        return -1;
    }
    return 0;
}

/*
 * The engine of the run, except for a video whose copied audio has gaps:
 * HandBrake closes those, so all sound after a gap comes too early, or it
 * drops frames to keep up. ffmpeg keeps them. stand_in is loaded by the first
 * such video.
 */
static void choose_job_engine(VideoJob *job, const VideoEngine *engine, VideoEngine *stand_in)
{
    char reason[1024] = "";
    double gaps;

    job->engine = engine;
    if (engine->use_ffmpeg) return;
    probe_media(job->item->src_path, &job->source, DESCRIBE_SECONDS);
    if (!engine->has_settings) return;
    gaps = copied_audio_gaps(&engine->settings, &job->source);
    if (gaps <= 0) return;
    if (stand_in->config == NULL) {
        stand_in->config = engine->config;
        if (use_ffmpeg_engine(stand_in, reason, sizeof(reason)) != 0) {
            log_message("WARNING", "ffmpeg %s: %s", stand_in->unusable ?
                        "cannot convert videos with gaps in their audio" :
                        "converts videos with gaps in their audio, but", reason);
        }
    }
    if (stand_in->unusable) {
        log_message("WARNING", "'%s' has gaps of %.1f s in its audio, which HandBrake closes; "
                    "the sound of the output may not match its picture", job->item->src_path, gaps);
        return;
    }
    log_message("WARNING", "'%s' has gaps of %.1f s in its audio, which HandBrake would close; "
                "converting it with ffmpeg", job->item->src_path, gaps);
    job->engine = stand_in;
}

/* Build the command that converts the job's item into its temporary file. */
static int build_video_command(VideoJob *job, int hw_decode)
{
    const VideoEngine *engine = job->engine;
    size_t i;
    char text[2048];
    size_t used = 0;

    arg_list_free(&job->command);
    job->hw_decode = 0;
    job->duration = 0;
    if (engine->use_ffmpeg) {
        if (probe_media(job->item->src_path, &job->source, 0) != 0) {
            log_message("ERROR", "ffprobe finds no readable video in '%s'", job->item->src_path);
            return -1;
        }
#if defined(__APPLE__)
        job->hw_decode = hw_decode;
#endif
        job->duration = job->source.duration;
        build_ffmpeg_command(&job->command, &engine->settings, &engine->ffmpeg, &job->source,
                             job->item->src_path, job->temporary_path, hw_decode, &job->picture);
    } else {
        build_handbrake_command(&job->command, engine->config, job->item->src_path, job->temporary_path);
    }
    text[0] = '\0';
    for (i = 0; i < job->command.count && used < sizeof(text) - 1; i++) {
        int written = snprintf(text + used, sizeof(text) - used, " %s", job->command.argv[i]);
        if (written < 0) break;
        used += (size_t)written;
    }
    log_file_only("INFO", "Video command:%s", text);
    return 0;
}

/* Show the source as it is and what the settings make of it, before the encoder starts. */
static void print_video_plan(const VideoJob *job)
{
    const VideoEngine *engine = job->engine;
    char text[DESCRIPTION_SIZE];

    describe_source(&job->source, job->item->incoming_size, text, sizeof(text));
    printf("  ASIS  %s\n", text);
    log_file_only("INFO", "Video ASIS '%s': %s", job->item->src_path, text);
    if (engine->has_settings) {
        if (engine->use_ffmpeg) {
            describe_target(&engine->settings, &job->source, &job->picture, text, sizeof(text));
        } else {
            describe_handbrake_target(&engine->settings, &job->source, text, sizeof(text));
        }
        printf("  TOBE  %s\n", text);
        log_file_only("INFO", "Video TOBE '%s': %s", job->item->src_path, text);
    }
    fflush(stdout);
}

/*
 * Whether the source is the better output: smaller, in the same container and
 * with the same picture, in the same format or in H.264, which plays wherever
 * the others do. Not when the conversion had more to do than save space.
 */
static int is_original_better(const VideoJob *job, const MediaInfo *output, off_t size)
{
    const Item *item = job->item;
    const MediaInfo *source = &job->source;
    const EncodeSettings *settings = &job->engine->settings;
    int plain_h264 = strcmp(source->codec, "h264") == 0 &&
                     (strcmp(source->pixel_format, "yuv420p") == 0 || strcmp(source->pixel_format, "yuvj420p") == 0);

    return job->engine->config->keep_original_if_larger && size > item->incoming_size &&
           strcasecmp(item->extension, extension_of(job->output_path)) == 0 &&
           source->width > 0 && source->width == output->width && source->height == output->height &&
           source->frame_rate <= output->frame_rate * 1.01 && !source->interlaced &&
           (plain_h264 || (source->codec[0] != '\0' && strcmp(source->codec, output->codec) == 0)) &&
           job->engine->has_settings && settings->metadata;
}

/* Show what became of the video, with what ffprobe read from the conversion of that size. */
static void print_video_result(const VideoJob *job, const MediaInfo *output, off_t converted_size)
{
    Item *item = job->item;
    char text[DESCRIPTION_SIZE];

    if (item->output == OUTPUT_KEPT_ORIGINAL) {
        describe_kept_video(&job->source, item->incoming_size, converted_size, text, sizeof(text));
    } else {
        describe_result(&job->source, item->incoming_size, output, item->outgoing_size, text, sizeof(text));
    }
    printf("  %s\n", text);
    fflush(stdout);
    log_file_only("INFO", "Video result '%s': %s", item->dst_path, text);
    set_string(&item->change, text);
}

/* Move a finished conversion into place, or throw away a failed one. */
static int finish_video(VideoJob *job, int result, int unlink_sources)
{
    Item *item = job->item;
    const char *temporary_path = job->temporary_path;
    MediaInfo output;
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
    probe_media(temporary_path, &output, DESCRIBE_SECONDS);
    if (is_original_better(job, &output, info.st_size)) {
        discard_output(temporary_path);
        if (use_original(item, job->output_path, unlink_sources) != 0) return -1;
        item->output = OUTPUT_KEPT_ORIGINAL;
    } else {
        if (commit_output(temporary_path, job->output_path) != 0) return -1;
        mark_outgoing(item, job->output_path, info.st_size);
    }
    print_video_result(job, &output, info.st_size);
    return 0;
}

/* ---- how many at once ------------------------------------------------------ */

/*
 * Decide how many videos are converted at once and explain why in reason.
 *   off   - one at a time
 *   fixed - parallel_encoding.jobs
 *   auto  - only for a VideoToolbox (vt_*) encoder: encode engines x
 *           jobs_per_engine, kept to half the performance cores and one job
 *           per 2 GB of memory. A software encoder already uses every core,
 *           so auto runs one job for it.
 * Every mode is limited by max_jobs and by the number of videos.
 */
int decide_video_jobs(const VideoEngine *engine, size_t video_count,
                      char *reason, size_t reason_size)
{
    const Config *config = engine->config;
    int jobs = 1;

    if (strcmp(config->video_parallel_mode, "off") == 0) {
        snprintf(reason, reason_size, "off");
    } else if (strcmp(config->video_parallel_mode, "fixed") == 0) {
        jobs = config->video_jobs;
        snprintf(reason, reason_size, "fixed %d", config->video_jobs);
    } else {
        const char *encoder = engine->use_ffmpeg ? engine->settings.encoder : config->handbrake_encoder;
        char chip[128];
        int engines;
        int cpu_limit;
        long long memory;
        int memory_limit;

        engines = detect_video_encode_engines(chip, sizeof(chip));
        if (config->video_encode_engines > 0) engines = config->video_encode_engines;
        if (!engine->use_ffmpeg && config->encoder_fallback != NULL) {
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

/* ---- running videos -------------------------------------------------------- */

static int start_video_job(VideoJob *job, size_t slot)
{
    char *const *argv = job->command.argv;
    int pipe_fds[2];
    pid_t child;

    if (pipe(pipe_fds) != 0) {
        log_message("ERROR", "Unable to start %s: %s", argv[0], strerror(errno));
        return -1;
    }
    child = fork_program();
    if (child < 0) {
        log_message("ERROR", "Unable to start %s: %s", argv[0], strerror(errno));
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
    job->speed[0] = '\0';
    snprintf(job->last_status, sizeof(job->last_status), "Starting");
    active_video_children[slot] = child;
    if (terminate_requested) kill(child, SIGTERM);
    return 0;
}

/* Bounded copy of a status line (snprintf trips -Wrestrict here). */
static void copy_status(char *destination, size_t destination_size, const char *source)
{
    size_t length = strlen(source);
    if (length >= destination_size) length = destination_size - 1;
    memcpy(destination, source, length);
    destination[length] = '\0';
}

/* "Encoding: task 1 of 1, 50.00 % (120.00 fps, avg 118.00 fps, ETA 00h01m02s)" */
static void read_handbrake_line(VideoJob *job)
{
    char *progress = strstr(job->line, "Encoding: task");

    if (progress != NULL) {
        char *comma = strchr(progress, ',');
        char *details = strchr(progress, '(');
        copy_status(job->last_status, sizeof(job->last_status), progress);
        if (comma != NULL) job->percent = strtod(comma + 1, NULL);
        if (details != NULL) {
            copy_status(job->speed, sizeof(job->speed), details + 1);
            job->speed[strcspn(job->speed, ",)")] = '\0';
        }
    } else {
        copy_status(job->last_status, sizeof(job->last_status), job->line);
    }
}

/*
 * ffmpeg -progress prints blocks of "key=value"; anything else is an error
 * message, which goes to the log and explains a failure.
 */
static void read_ffmpeg_line(VideoJob *job)
{
    static const char *const keys[] = {
        "frame=", "stream_", "bitrate=", "total_size=", "out_time=", "out_time_ms=",
        "dup_frames=", "drop_frames=", "speed=", "progress=",
    };
    const char *line = job->line;
    size_t i;

    while (*line == ' ') line++;
    if (strncmp(line, "out_time_us=", 12) == 0) {
        double seconds = strtod(line + 12, NULL) / 1000000.0;
        if (job->duration > 0 && seconds > 0) {
            job->percent = seconds >= job->duration ? 100.0 : 100.0 * seconds / job->duration;
        }
        return;
    }
    if (strncmp(line, "fps=", 4) == 0) {
        double fps = strtod(line + 4, NULL);
        if (fps > 0) snprintf(job->speed, sizeof(job->speed), "%.2f fps", fps);
        return;
    }
    for (i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) {
        if (strncmp(line, keys[i], strlen(keys[i])) == 0) return;
    }
    /* The last line of a failure says only this; keep the one with the cause. */
    if (strcmp(line, "Conversion failed!") == 0) return;
    copy_status(job->last_status, sizeof(job->last_status), line);
    if (job->messages++ < MAX_LOGGED_MESSAGES) {
        log_file_only("WARNING", "ffmpeg, '%s': %s", job->item->src_path, line);
    }
}

/* Split a job's output into lines and keep its latest status. */
static void video_job_consume(VideoJob *job, const char *chunk, ssize_t length)
{
    ssize_t index;
    for (index = 0; index < length; index++) {
        char character = chunk[index];
        if (character == '\r' || character == '\n') {
            if (job->line_length > 0) {
                job->line[job->line_length] = '\0';
                if (job->engine->use_ffmpeg) read_ffmpeg_line(job);
                else read_handbrake_line(job);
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
        fflush(stdout); /* before anything on standard error */
        last_status_width = 0;
    }
}

static void print_pool_status(VideoJob *jobs, int slots, int active, unsigned int tick)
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
        /* One job alone leaves room for its speed. */
        if (active == 1 && jobs[slot].speed[0] != '\0' && used < sizeof(status)) {
            written = snprintf(status + used, sizeof(status) - used, " (%s)", jobs[slot].speed);
            if (written < 0) break;
            used += (size_t)written;
        }
    }
    if (used >= sizeof(status)) used = sizeof(status) - 1;
    printf("\r%s", status);
    if ((int)used < last_status_width) printf("%*s", last_status_width - (int)used, "");
    last_status_width = (int)used;
    fflush(stdout);
}

/* Reap a job whose output pipe closed. Returns 0 when the converter succeeded. */
static int reap_video_job(VideoJob *job, size_t slot)
{
    int status = 0;

    if (job->line_length > 0) video_job_consume(job, "\n", 1);
    close(job->fd);
    while (waitpid(job->pid, &status, 0) < 0) {
        if (errno != EINTR) {
            status = -1;
            break;
        }
    }
    active_video_children[slot] = -1;
    job->pid = -1;
    return status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0 && !job->read_error ? 0 : -1;
}

/*
 * The media engine refuses some files it seems to support, and a damaged one
 * can stop it halfway. Like HandBrake, decode those in software instead.
 * Returns 0 when the job is running again.
 */
static int retry_in_software(VideoJob *job, size_t slot)
{
    if (!job->hw_decode || terminate_requested) return -1;
    log_message("WARNING", "Hardware decoding failed for '%s' (%s); trying again in software",
                job->item->src_path, job->last_status);
    discard_output(job->temporary_path);
    if (build_video_command(job, 0) != 0) return -1;
    return start_video_job(job, slot);
}

/* Move a finished job's result into place, or report its failure. */
static int complete_video_job(VideoJob *job, int result,
                              size_t video_count, int unlink_sources)
{
    struct timespec completed_at;
    char completed_timestamp[32];
    char processing_time[32];

    clear_status_line();
    forget_error();
    if (result != 0 && terminate_requested) {
        log_message("WARNING", "Stopped while converting '%s'", job->item->src_path);
    } else if (result != 0) {
        log_message("ERROR", "%s process failed: %s", video_engine_name(job->engine), job->last_status);
    }
    if (get_monotonic_time(&completed_at) != 0) completed_at = job->started_at;
    format_current_timestamp(completed_timestamp, sizeof(completed_timestamp));
    format_elapsed_time(&job->started_at, &completed_at, processing_time, sizeof(processing_time));
    printf("[%zu/%zu] %s %s [%s] (processing time: %s)\n", job->number, video_count,
           result == 0 ? "DONE" : "FAILED", job->item->name, completed_timestamp, processing_time);
    fflush(stdout);
    result = finish_video(job, result, unlink_sources);
    if (job->item->outgoing_completed) {
        job->item->processing_seconds = elapsed_seconds(&job->started_at, &completed_at);
    }
    if (unlink_source_if_requested(job->item, unlink_sources) != 0) result = -1;
    keep_problem(job->item);
    return result;
}

/*
 * Convert every video in list with up to `jobs` processes at once. Returns
 * the number of failed videos.
 */
size_t run_video_pool(ItemList *list, const VideoEngine *engine, int jobs,
                      size_t video_count, int unlink_sources)
{
    VideoJob *pool = calloc(MAX_VIDEO_JOBS, sizeof(*pool));
    VideoEngine stand_in;    /* ffmpeg in a run with HandBrake; config NULL: not needed yet */
    size_t next = 0;
    size_t started = 0;
    size_t failures = 0;
    int active = 0;
    int slot;
    unsigned int tick = 0;

    if (pool == NULL) {
        perror("calloc");
        exit(EXIT_FAILURE);
    }
    memset(&stand_in, 0, sizeof(stand_in));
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
            job->messages = 0;
            forget_error();
            prepared = prepare_video(job, engine);
            if (prepared != 0) {
                if (prepared < 0) failures++;
                keep_problem(item);
                continue;
            }
            clear_status_line();
            printf("[%zu/%zu] Encoding: %s ==> %s\n", job->number, video_count,
                   item->name, engine->config->output_video_ext);
            fflush(stdout);
            choose_job_engine(job, engine, &stand_in);
            prepared = get_monotonic_time(&job->started_at) != 0 ||
                       build_video_command(job, engine->config->hw_decode) != 0 ? -1 : 0;
            if (prepared == 0) print_video_plan(job);
            if (prepared != 0 || start_video_job(job, (size_t)slot) != 0) {
                if (finish_video(job, -1, unlink_sources) != 0) failures++;
                keep_problem(item);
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
                int result = reap_video_job(job, (size_t)fd_slots[slot]);
                if (result != 0 && retry_in_software(job, (size_t)fd_slots[slot]) == 0) continue;
                if (complete_video_job(job, result, video_count, unlink_sources) != 0) failures++;
                active--;
            }
        }
        if (active > 0) print_pool_status(pool, jobs, active, tick++);
    }
    clear_status_line();
    for (slot = 0; slot < MAX_VIDEO_JOBS; slot++) arg_list_free(&pool[slot].command);
    free_video_engine(&stand_in);
    free(pool);
    return failures;
}
