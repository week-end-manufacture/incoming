/* Video conversion with HandBrakeCLI or ffmpeg, several files at a time. */
#ifndef INCOMING_VIDEO_H
#define INCOMING_VIDEO_H

#include "common.h"
#include "ffmpeg.h"
#include "hbpreset.h"

/* The program that converts the videos of this run, and what it needs to know. */
typedef struct {
    const Config *config;
    int use_ffmpeg;
    int unusable;             /* ffmpeg was chosen but cannot convert; the log says why */
    char settings_source[MAX_PATH_LEN];
    int has_settings;         /* settings are known; HandBrake can also run without them */
    EncodeSettings settings;
    FfmpegBuild ffmpeg;       /* only with use_ffmpeg */
} VideoEngine;

void select_video_engine(VideoEngine *engine, const Config *config);
void read_handbrake_settings(VideoEngine *engine);
void free_video_engine(VideoEngine *engine);
const char *video_engine_name(const VideoEngine *engine);
int decide_video_jobs(const VideoEngine *engine, size_t video_count,
                      char *reason, size_t reason_size);
size_t run_video_pool(ItemList *list, const VideoEngine *engine, int jobs,
                      size_t video_count, int unlink_sources);

#endif
