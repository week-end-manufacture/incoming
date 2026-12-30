/* One-line descriptions of videos and images: the source, what is planned, what came out. */
#ifndef INCOMING_DESCRIBE_H
#define INCOMING_DESCRIBE_H

#include "common.h"
#include "encode.h"
#include "ffmpeg.h"

#define DESCRIPTION_SIZE 256

/* A MediaInfo with width 0 is unknown; whatever is not known is left out. */
void describe_source(const MediaInfo *source, off_t size, char *out, size_t out_size);
/* The part of the settings that every video shares: "H.265 | CRF 24". */
void describe_encoding(const EncodeSettings *settings, char *out, size_t out_size);
void describe_target(const EncodeSettings *settings, const MediaInfo *source, const Picture *picture,
                     char *out, size_t out_size);
void describe_handbrake_target(const EncodeSettings *settings, const MediaInfo *source,
                               char *out, size_t out_size);
void describe_result(const MediaInfo *source, off_t source_size, const MediaInfo *result,
                     off_t result_size, char *out, size_t out_size);

/* Width and height of an image before and after its conversion; 0: unknown. */
typedef struct {
    int source_width;
    int source_height;
    int result_width;
    int result_height;
} ImageSizes;

long long size_change_percent(off_t before, off_t after);
void describe_size_change(off_t before, off_t after, char *out, size_t out_size);
void image_format_name(const char *extension, char *out, size_t out_size);
void describe_image_target(const char *extension, int quality, char *out, size_t out_size);
void describe_image_result(const Item *item, const ImageSizes *sizes, size_t pages,
                           char *out, size_t out_size);
void describe_unconverted_image(const Item *item, const ImageSizes *sizes, off_t converted_size,
                                char *out, size_t out_size);
void describe_kept_video(const MediaInfo *source, off_t source_size, off_t converted_size,
                         char *out, size_t out_size);

#endif
