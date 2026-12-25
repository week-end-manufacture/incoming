/* What a HandBrake preset asks for, read so that another encoder can do it. */
#ifndef INCOMING_HBPRESET_H
#define INCOMING_HBPRESET_H

#include "common.h"
#include "encode.h"
#include "json.h"

const JsonValue *find_handbrake_preset(const JsonValue *root);
int load_handbrake_preset(const char *path, EncodeSettings *settings);

#endif
