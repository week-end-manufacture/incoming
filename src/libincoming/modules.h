/* The versions of the programs a run uses, and what changed since the last run. */
#ifndef INCOMING_MODULES_H
#define INCOMING_MODULES_H

#include "common.h"

/*
 * Print and log the version of every program this run may start, and those
 * that differ from the last run. state_dir holds the versions of that run;
 * they are replaced by this run's when remember is set.
 */
void report_modules(const Config *config, const char *state_dir, int remember);

#endif
