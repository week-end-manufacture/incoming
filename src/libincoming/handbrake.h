/* The HandBrakeCLI command line. */
#ifndef INCOMING_HANDBRAKE_H
#define INCOMING_HANDBRAKE_H

#include "common.h"
#include "process.h"

void build_handbrake_command(ArgList *command, const Config *config,
                             const char *source, const char *output);
void read_handbrake_choice(Config *config);

#endif
