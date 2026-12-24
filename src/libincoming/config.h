/* settings.json and preset files. */
#ifndef INCOMING_CONFIG_H
#define INCOMING_CONFIG_H

#include "common.h"
#include "json.h"

int setting_string(const JsonValue *root, const char *key, char *out, size_t out_size);
int apply_preset_file(Config *config, const char *path);
int load_config(Config *config);

#endif
