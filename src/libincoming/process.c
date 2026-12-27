#include "common.h"
#include "process.h"
#include "log.h"
#include "paths.h"

volatile sig_atomic_t terminate_requested;
volatile sig_atomic_t active_child = -1;
volatile sig_atomic_t active_video_children[MAX_VIDEO_JOBS];

void arg_list_add(ArgList *list, const char *value)
{
    if (list->count + 1 >= list->capacity) {
        size_t next = list->capacity == 0 ? 64 : list->capacity * 2;
        char **argv = realloc(list->argv, next * sizeof(*argv));
        if (argv == NULL) {
            perror("realloc");
            exit(EXIT_FAILURE);
        }
        list->argv = argv;
        list->capacity = next;
    }
    list->argv[list->count++] = duplicate_string(value);
    list->argv[list->count] = NULL;
}

void arg_list_addf(ArgList *list, const char *format, ...)
{
    va_list args;
    char *value;
    int length;

    va_start(args, format);
    length = vsnprintf(NULL, 0, format, args);
    va_end(args);
    value = length < 0 ? NULL : malloc((size_t)length + 1);
    if (value == NULL) {
        perror("malloc");
        exit(EXIT_FAILURE);
    }
    va_start(args, format);
    vsnprintf(value, (size_t)length + 1, format, args);
    va_end(args);
    arg_list_add(list, value);
    free(value);
}

/* Add every entry of a NULL-terminated array. */
void arg_list_add_all(ArgList *list, const char *const values[])
{
    size_t i;
    for (i = 0; values[i] != NULL; i++) arg_list_add(list, values[i]);
}

void arg_list_free(ArgList *list)
{
    size_t i;
    for (i = 0; i < list->count; i++) free(list->argv[i]);
    free(list->argv);
    memset(list, 0, sizeof(*list));
}

static void handle_termination_signal(int signal_number)
{
    size_t index;
    terminate_requested = signal_number;
    if (active_child > 0) {
        kill((pid_t)active_child, SIGTERM);
    }
    for (index = 0; index < MAX_VIDEO_JOBS; index++) {
        if (active_video_children[index] > 0) kill((pid_t)active_video_children[index], SIGTERM);
    }
}

int install_signal_handlers(void)
{
    struct sigaction action;

    memset(&action, 0, sizeof(action));
    action.sa_handler = handle_termination_signal;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGTERM, &action, NULL) != 0 ||
        sigaction(SIGINT, &action, NULL) != 0) {
        log_message("ERROR", "Unable to install termination signal handlers: %s", strerror(errno));
        return -1;
    }
    return 0;
}

/*
 * fork() for a child that runs another program. A signal that arrives before
 * exec would only set the child's copy of terminate_requested and be lost
 * with it, so the program would run to its end; the child stops instead.
 */
pid_t fork_program(void)
{
    pid_t child = fork();

    if (child == 0) {
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        if (terminate_requested) _exit(128 + terminate_requested);
    }
    return child;
}

/* Child processes must never wait for keyboard input (e.g. unzip's overwrite prompt). */
void redirect_stdin_to_null(void)
{
    int null_fd = open("/dev/null", O_RDONLY);
    if (null_fd < 0) return;
    if (null_fd != STDIN_FILENO) {
        dup2(null_fd, STDIN_FILENO);
        close(null_fd);
    }
}

int run_process(char *const argv[])
{
    pid_t child = fork_program();
    int status;
    if (child < 0) return -1;
    if (child == 0) {
        redirect_stdin_to_null();
        execvp(argv[0], argv);
        perror(argv[0]);
        _exit(127);
    }
    active_child = child;
    if (terminate_requested) kill(child, SIGTERM);
    for (;;) {
        if (waitpid(child, &status, 0) >= 0) break;
        if (errno != EINTR) {
            active_child = -1;
            return -1;
        }
    }
    active_child = -1;
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/*
 * The first of names (NULL-terminated) that is installed, or the first name
 * when none is, so the error names the usual program.
 */
const char *first_program_on_path(const char *const names[])
{
    size_t i;

    for (i = 0; names[i] != NULL; i++) {
        if (program_on_path(names[i])) return names[i];
    }
    return names[0];
}

static long long monotonic_milliseconds(void)
{
    struct timespec now = {0};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (long long)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

/*
 * Run argv and keep the first out_size - 1 bytes of its standard output.
 * Standard error is discarded. Returns the exit status, or -1.
 */
int run_capture(char *const argv[], char *out, size_t out_size)
{
    return run_capture_within(argv, out, out_size, 0);
}

/* run_capture(), but a program still running after seconds is stopped; 0: no limit. */
int run_capture_within(char *const argv[], char *out, size_t out_size, int seconds)
{
    int pipe_fds[2];
    pid_t child;
    size_t used = 0;
    int status;
    int timed_out = 0;
    long long deadline = monotonic_milliseconds() + seconds * 1000LL;

    out[0] = '\0';
    if (pipe(pipe_fds) != 0) return -1;
    child = fork_program();
    if (child < 0) {
        close(pipe_fds[0]);
        close(pipe_fds[1]);
        return -1;
    }
    if (child == 0) {
        int null_fd = open("/dev/null", O_RDWR);
        close(pipe_fds[0]);
        if (null_fd >= 0) {
            dup2(null_fd, STDIN_FILENO);
            dup2(null_fd, STDERR_FILENO);
            if (null_fd > STDERR_FILENO) close(null_fd);
        }
        if (dup2(pipe_fds[1], STDOUT_FILENO) < 0) _exit(127);
        close(pipe_fds[1]);
        execvp(argv[0], argv);
        _exit(127);
    }
    close(pipe_fds[1]);
    active_child = child;
    if (terminate_requested) kill(child, SIGTERM);
    for (;;) {
        char chunk[512];
        ssize_t count;

        if (seconds > 0) {
            struct pollfd ready = {.fd = pipe_fds[0], .events = POLLIN};
            long long left = deadline - monotonic_milliseconds();
            int result = left > 0 ? poll(&ready, 1, (int)left) : 0;
            if (result < 0 && errno == EINTR) continue;
            if (result <= 0) {
                kill(child, SIGKILL);
                timed_out = 1;
                break;
            }
        }
        count = read(pipe_fds[0], chunk, sizeof(chunk));
        if (count == 0) break;
        if (count < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (used < out_size - 1) {
            size_t take = (size_t)count;
            if (take > out_size - 1 - used) take = out_size - 1 - used;
            memcpy(out + used, chunk, take);
            used += take;
        }
    }
    out[used] = '\0';
    close(pipe_fds[0]);
    while (waitpid(child, &status, 0) < 0) {
        if (errno != EINTR) {
            active_child = -1;
            return -1;
        }
    }
    active_child = -1;
    return !timed_out && WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/* Whether an executable named name is on PATH. */
int program_on_path(const char *name)
{
    const char *path = getenv("PATH");
    char candidate[MAX_PATH_LEN];

    while (path != NULL && *path != '\0') {
        const char *colon = strchr(path, ':');
        size_t length = colon == NULL ? strlen(path) : (size_t)(colon - path);
        /* An empty PATH entry means the current directory. */
        int written = length == 0 ?
            snprintf(candidate, sizeof(candidate), "./%s", name) :
            snprintf(candidate, sizeof(candidate), "%.*s/%s", (int)length, path, name);
        if (written > 0 && (size_t)written < sizeof(candidate) && access(candidate, X_OK) == 0) {
            return 1;
        }
        path = colon == NULL ? NULL : colon + 1;
    }
    return 0;
}
