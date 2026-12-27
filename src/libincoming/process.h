/* Child processes and termination signals. */
#ifndef INCOMING_PROCESS_H
#define INCOMING_PROCESS_H

#include "common.h"

extern volatile sig_atomic_t terminate_requested;
extern volatile sig_atomic_t active_child;
extern volatile sig_atomic_t active_video_children[MAX_VIDEO_JOBS];

/* A command line under construction; list.argv is ready for execvp(). */
typedef struct {
    char **argv;
    size_t count;
    size_t capacity;
} ArgList;

void arg_list_add(ArgList *list, const char *value);
void arg_list_addf(ArgList *list, const char *format, ...) __attribute__((format(printf, 2, 3)));
void arg_list_add_all(ArgList *list, const char *const values[]);
void arg_list_free(ArgList *list);

int install_signal_handlers(void);
pid_t fork_program(void);
void redirect_stdin_to_null(void);
int run_process(char *const argv[]);
int run_capture(char *const argv[], char *out, size_t out_size);
int run_capture_within(char *const argv[], char *out, size_t out_size, int seconds);
int program_on_path(const char *name);
const char *first_program_on_path(const char *const names[]);

#endif
