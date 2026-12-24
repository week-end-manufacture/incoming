/* Child processes and termination signals. */
#ifndef INCOMING_PROCESS_H
#define INCOMING_PROCESS_H

#include "common.h"

extern volatile sig_atomic_t terminate_requested;
extern volatile sig_atomic_t active_child;
extern volatile sig_atomic_t active_video_children[MAX_VIDEO_JOBS];

int install_signal_handlers(void);
void redirect_stdin_to_null(void);
int run_process(char *const argv[]);
int run_capture(char *const argv[], char *out, size_t out_size);
int program_on_path(const char *name);
const char *first_program_on_path(const char *const names[]);

#endif
