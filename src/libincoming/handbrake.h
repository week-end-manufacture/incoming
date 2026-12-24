/* The HandBrakeCLI command line. */
#ifndef INCOMING_HANDBRAKE_H
#define INCOMING_HANDBRAKE_H

#include "common.h"
#include "process.h"

/* The speed preset of the software encoders that replace VideoToolbox. */
#define SOFTWARE_SPEED "fast"

const char *software_encoder_for(const char *encoder);
double software_quality(const char *encoder);
void build_handbrake_command(ArgList *command, const Config *config,
                             const char *source, const char *output);
void read_handbrake_choice(Config *config);

#endif
