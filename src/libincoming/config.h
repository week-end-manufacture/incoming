/* settings.json and preset files. */
#ifndef INCOMING_CONFIG_H
#define INCOMING_CONFIG_H

#include "common.h"
#include "json.h"

int setting_string(const JsonValue *root, const char *key, char *out, size_t out_size);
int parse_video_engine(const char *name, EngineChoice *engine);
int apply_preset_file(Config *config, const char *path);
void suggest_example_settings(void);
void announce_default_settings(const Config *config);
int resolve_config_path(const Config *config, const char *path, char *out, size_t out_size);
int load_config(Config *config);

#endif
