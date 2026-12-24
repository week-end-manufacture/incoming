/* The HandBrakeCLI command line. */
#ifndef INCOMING_HANDBRAKE_H
#define INCOMING_HANDBRAKE_H

#include "common.h"

const char *software_encoder_for(const char *encoder);
void build_handbrake_argv(const Config *config, const char *source,
                          const char *temporary_path, char **argv);
void read_handbrake_encoder(const Config *config, char *encoder, size_t encoder_size);

#endif
