#include "common.h"
#include "modules.h"
#include "log.h"
#include "paths.h"
#include "process.h"
#include "version.h"

#define VERSION_SIZE 64
#define VERSION_OUTPUT_SIZE 2048
#define VERSION_TIMEOUT_SECONDS 5.0
#define STATE_FILENAME "module_versions.txt"
#define NOT_INSTALLED "-" /* in the state file */

/* The programs, in the order they are shown. */
enum {
    MODULE_INCOMING, MODULE_HANDBRAKE, MODULE_FFMPEG, MODULE_IMAGEMAGICK,
    MODULE_EXIFTOOL, MODULE_UNZIP, MODULE_7ZIP, MODULE_UNRAR, MODULE_COUNT
};

typedef struct {
    const char *key;         /* its name in the state file */
    const char *label;
    const char *programs[4]; /* the first one installed is used */
    const char *option;      /* makes it print its version; NULL: it does so without one */
    const char *marker;      /* the version follows this text at the start of a line */
    int optional;            /* a run works without it, so it is not listed when missing */
} Module;

/* The program names are the ones image.c, archive.c and the video engines look for. */
static const Module modules[MODULE_COUNT] = {
    {"incoming", "incoming", {NULL}, NULL, NULL, 0},
    {"handbrake", "HandBrake", {"HandBrakeCLI", NULL}, "--version", "HandBrake ", 0},
    {"ffmpeg", "ffmpeg", {"ffmpeg", NULL}, "-version", "ffmpeg version ", 0},
    {"imagemagick", "ImageMagick", {"magick", "convert", NULL}, "-version", "Version: ImageMagick ", 0},
    {"exiftool", "ExifTool", {"exiftool", NULL}, "-ver", "", 1},
    {"unzip", "UnZip", {"unzip", NULL}, "-v", "UnZip ", 0},
    {"7zip", "7-Zip", {"7z", "7zz", "7za", NULL}, NULL, "7-Zip ", 0},
    {"unrar", "UnRAR", {"unrar", NULL}, NULL, "UNRAR ", 1}, /* 7-Zip reads RAR too */
};

typedef struct {
    int used;                    /* this run may start it */
    int installed;
    char version[VERSION_SIZE];  /* empty: it did not say */
    char previous[VERSION_SIZE]; /* of the last run that used it; empty: none */
    pid_t pid;
    int fd;
    size_t length;
    char output[VERSION_OUTPUT_SIZE];
} ModuleState;

/* ---- asking the programs -------------------------------------------------- */

/* Copy the word at text: only characters a version has, so no terminal codes. */
static void copy_version(const char *text, char *out)
{
    size_t length = 0;

    while (length + 1 < VERSION_SIZE &&
           ((*text >= '0' && *text <= '9') || (*text >= 'a' && *text <= 'z') ||
            (*text >= 'A' && *text <= 'Z') || (*text != '\0' && strchr(".-+~_:/", *text) != NULL))) {
        out[length++] = *text++;
    }
    out[length] = '\0';
}

/*
 * The first word after marker that is not in brackets: 7-Zip writes
 * "7-Zip (z) 25.01 (arm64)" and older ones "7-Zip [64] 16.02".
 */
static void find_version(const char *output, const char *marker, char *version)
{
    size_t marker_length = strlen(marker);
    const char *line = output;

    version[0] = '\0';
    while (line != NULL && strncmp(line, marker, marker_length) != 0) {
        line = strchr(line, '\n');
        if (line != NULL) line++;
    }
    if (line == NULL) return;
    line += marker_length;
    while (*line == '(' || *line == '[') {
        line += strcspn(line, " \n");
        line += strspn(line, " ");
    }
    if ((*line >= '0' && *line <= '9') || (*line >= 'a' && *line <= 'z') ||
        (*line >= 'A' && *line <= 'Z')) {
        copy_version(line, version);
    }
}

/* Start the program with its version option, its output going to state->fd. */
static void start_version_query(const Module *module, ModuleState *state)
{
    const char *program = first_program_on_path(module->programs);
    char *argv[] = {(char *)program, (char *)module->option, NULL};
    int pipe_fds[2];

    state->installed = program_on_path(program);
    if (!state->installed || terminate_requested || pipe(pipe_fds) != 0) return;
    fcntl(pipe_fds[0], F_SETFD, FD_CLOEXEC);
    state->pid = fork_program();
    if (state->pid == 0) {
        int null_fd = open("/dev/null", O_RDWR);
        if (null_fd >= 0) {
            dup2(null_fd, STDIN_FILENO);
            dup2(null_fd, STDERR_FILENO);
            if (null_fd > STDERR_FILENO) close(null_fd);
        }
        if (dup2(pipe_fds[1], STDOUT_FILENO) < 0) _exit(127);
        if (pipe_fds[1] != STDOUT_FILENO) close(pipe_fds[1]);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(pipe_fds[1]);
    if (state->pid < 0) close(pipe_fds[0]);
    else state->fd = pipe_fds[0];
}

/* Read what is there; output beyond the buffer is dropped, so the program can finish. */
static void read_version_output(ModuleState *state)
{
    char chunk[4096];
    ssize_t count = read(state->fd, chunk, sizeof(chunk));

    if (count > 0) {
        size_t room = sizeof(state->output) - 1 - state->length;
        size_t take = (size_t)count < room ? (size_t)count : room;
        memcpy(state->output + state->length, chunk, take);
        state->length += take;
    } else if (count == 0 || errno != EINTR) {
        close(state->fd);
        state->fd = -1;
    }
}

static double seconds_since(const struct timespec *started_at)
{
    struct timespec now;
    return get_monotonic_time(&now) == 0 ? elapsed_seconds(started_at, &now) :
                                           VERSION_TIMEOUT_SECONDS;
}

/* Wait for a program that closed its output; stop it when its time is up. */
static void finish_version_query(ModuleState *state, const struct timespec *started_at)
{
    const struct timespec pause = {0, 5 * 1000 * 1000};
    int status;

    for (;;) {
        pid_t finished = waitpid(state->pid, &status, WNOHANG);
        if (finished == state->pid || (finished < 0 && errno != EINTR)) return;
        if (terminate_requested || seconds_since(started_at) >= VERSION_TIMEOUT_SECONDS) break;
        nanosleep(&pause, NULL);
    }
    kill(state->pid, SIGKILL);
    while (waitpid(state->pid, &status, 0) < 0 && errno == EINTR) {
    }
}

/*
 * Ask every used program at once, so the start takes only as long as the
 * slowest. One that hangs is given up after VERSION_TIMEOUT_SECONDS.
 */
static void read_versions(ModuleState *states)
{
    struct timespec started_at;
    int i;

    if (get_monotonic_time(&started_at) != 0) return;
    fflush(stdout);
    fflush(stderr);
    for (i = 0; i < MODULE_COUNT; i++) {
        if (!states[i].used || modules[i].programs[0] == NULL) continue;
        start_version_query(&modules[i], &states[i]);
        if (states[i].pid <= 0) continue;
        active_video_children[i] = states[i].pid; /* the signal handler stops these */
        if (terminate_requested) kill(states[i].pid, SIGTERM);
    }
    while (!terminate_requested) {
        struct pollfd fds[MODULE_COUNT];
        int owners[MODULE_COUNT];
        nfds_t count = 0;
        nfds_t n;
        double left = VERSION_TIMEOUT_SECONDS - seconds_since(&started_at);

        for (i = 0; i < MODULE_COUNT; i++) {
            if (states[i].fd < 0) continue;
            fds[count].fd = states[i].fd;
            fds[count].events = POLLIN;
            fds[count].revents = 0;
            owners[count++] = i;
        }
        if (count == 0 || left <= 0) break;
        if (poll(fds, count, (int)(left * 1000) + 1) < 0 && errno != EINTR) break;
        for (n = 0; n < count; n++) {
            if (fds[n].revents != 0) read_version_output(&states[owners[n]]);
        }
    }
    for (i = 0; i < MODULE_COUNT; i++) {
        if (states[i].pid <= 0) continue;
        finish_version_query(&states[i], &started_at);
        active_video_children[i] = -1;
        if (states[i].fd >= 0) close(states[i].fd);
        states[i].fd = -1;
        find_version(states[i].output, modules[i].marker, states[i].version);
    }
}

/* ---- the last run --------------------------------------------------------- */

/* The state file has one "key version" line per program; '#' starts a comment. */
static void read_previous_versions(const char *path, ModuleState *states)
{
    char line[256];
    struct stat info;
    FILE *file;
    int fd = open(path, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    int i;

    if (fd < 0) return; /* the first run */
    file = fstat(fd, &info) == 0 && S_ISREG(info.st_mode) ? fdopen(fd, "r") : NULL;
    if (file == NULL) {
        close(fd);
        return;
    }
    while (fgets(line, sizeof(line), file) != NULL) {
        char *space = strchr(line, ' ');
        if (line[0] == '#' || space == NULL) continue;
        *space = '\0';
        for (i = 0; i < MODULE_COUNT; i++) {
            if (strcmp(line, modules[i].key) == 0) copy_version(space + 1, states[i].previous);
        }
    }
    fclose(file);
}

/* What the state file is to say about a program: what is known now, else what it said. */
static const char *version_to_remember(const ModuleState *state)
{
    if (!state->used) return state->previous;
    if (!state->installed) return NOT_INSTALLED;
    return state->version[0] != '\0' ? state->version : state->previous;
}

/* Replaced in one step, so a run that is stopped here leaves the old file. */
static int write_versions(const char *path, const ModuleState *states)
{
    char temporary[MAX_PATH_LEN];
    FILE *file;
    int fd;
    int i;
    int failed;

    if (snprintf(temporary, sizeof(temporary), "%s.XXXXXX", path) >= (int)sizeof(temporary)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    fd = mkstemp(temporary);
    if (fd < 0) return -1;
    file = fdopen(fd, "w");
    if (file == NULL) {
        close(fd);
        unlink(temporary);
        return -1;
    }
    fputs("# Written by incoming, to tell when a program it uses has changed.\n", file);
    for (i = 0; i < MODULE_COUNT; i++) {
        const char *version = version_to_remember(&states[i]);
        if (version[0] != '\0') fprintf(file, "%s %s\n", modules[i].key, version);
    }
    failed = ferror(file);
    if (fclose(file) != 0) failed = 1;
    if (!failed && rename(temporary, path) == 0) return 0;
    fd = errno;
    unlink(temporary);
    errno = fd;
    return -1;
}

/* ---- the report ----------------------------------------------------------- */

static int module_used(const Config *config, int module)
{
    switch (module) {
    case MODULE_HANDBRAKE: return config->video_enabled && config->video_engine == ENGINE_HANDBRAKE;
    case MODULE_FFMPEG: return config->video_enabled; /* its ffprobe reads and checks HandBrake's videos too */
    case MODULE_IMAGEMAGICK: return config->image_enabled;
    case MODULE_EXIFTOOL: return config->image_enabled && config->remove_gps_exif;
    case MODULE_UNZIP:
    case MODULE_7ZIP:
    case MODULE_UNRAR: return config->archive_enabled;
    default: return 1;
    }
}

static const char *version_text(const ModuleState *state)
{
    if (!state->installed) return "not installed";
    return state->version[0] != '\0' ? state->version : "unknown version";
}

/* A version that could not be read is no change; the next run compares again. */
static int module_changed(const ModuleState *state)
{
    const char *now = version_to_remember(state);
    return state->used && state->previous[0] != '\0' && strcmp(state->previous, now) != 0;
}

void report_modules(const Config *config, const char *state_dir, int remember)
{
    ModuleState *states = calloc(MODULE_COUNT, sizeof(*states));
    char path[MAX_PATH_LEN];
    int has_path = path_join(path, sizeof(path), state_dir, STATE_FILENAME) == 0;
    int changes = 0;
    int differs = 0;
    int i;

    if (states == NULL) return;
    for (i = 0; i < MODULE_COUNT; i++) {
        states[i].used = module_used(config, i);
        states[i].fd = -1;
    }
    states[MODULE_INCOMING].installed = 1;
    snprintf(states[MODULE_INCOMING].version, VERSION_SIZE, "%s", INCOMING_VERSION);
    if (has_path) read_previous_versions(path, states);
    read_versions(states);
    if (terminate_requested) {
        free(states);
        return;
    }

    printf("\nModules\n");
    for (i = 0; i < MODULE_COUNT; i++) {
        const ModuleState *state = &states[i];
        /* The banner has just shown incoming's own version. */
        if (i == MODULE_INCOMING || !state->used || (!state->installed && modules[i].optional)) continue;
        printf("- %-12s %s\n", modules[i].label, version_text(state));
        log_file_only("INFO", "Module: %s %s", modules[i].label, version_text(state));
    }
    for (i = 0; i < MODULE_COUNT; i++) {
        const ModuleState *state = &states[i];
        const char *previous = strcmp(state->previous, NOT_INSTALLED) == 0 ? "not installed" :
                                                                             state->previous;
        if (strcmp(version_to_remember(state), state->previous) != 0) differs = 1;
        if (!module_changed(state)) continue;
        if (changes++ == 0) printf("\nChanged since the last run\n");
        printf("- %-12s %s -> %s\n", modules[i].label, previous, version_text(state));
        log_file_only("INFO", "Module changed since the last run: %s %s -> %s",
                      modules[i].label, previous, version_text(state));
    }
    if (remember && differs && (!has_path || write_versions(path, states) != 0)) {
        log_message("WARNING", "Unable to save the module versions in '%s': %s",
                    state_dir, has_path ? strerror(errno) : "path is too long");
    }
    free(states);
}
