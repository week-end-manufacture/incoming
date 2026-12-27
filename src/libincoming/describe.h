/* One-line descriptions of a video: the source, what is planned, what came out. */
#ifndef INCOMING_DESCRIBE_H
#define INCOMING_DESCRIBE_H

#include "common.h"
#include "encode.h"
#include "ffmpeg.h"

#define DESCRIPTION_SIZE 256

/* A MediaInfo with width 0 is unknown; whatever is not known is left out. */
void describe_source(const MediaInfo *source, off_t size, char *out, size_t out_size);
void describe_target(const EncodeSettings *settings, const MediaInfo *source, const Picture *picture,
                     char *out, size_t out_size);
void describe_handbrake_target(const EncodeSettings *settings, const MediaInfo *source,
                               char *out, size_t out_size);
void describe_result(const MediaInfo *source, off_t source_size, const MediaInfo *result,
                     off_t result_size, char *out, size_t out_size);

#endif
