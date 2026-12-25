/* "incoming config": show and change settings.json and the presets. */
#ifndef INCOMING_CONFIGCMD_H
#define INCOMING_CONFIGCMD_H

#include "common.h"

/* argv holds what follows "config". Returns the exit status. */
int run_config_command(int argc, char **argv);

#endif
