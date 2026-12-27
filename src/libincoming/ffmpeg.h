/* Encoding with ffmpeg. Settings from a HandBrake preset give what HandBrake would. */
#ifndef INCOMING_FFMPEG_H
#define INCOMING_FFMPEG_H

#include "common.h"
#include "encode.h"
#include "process.h"

#define MAX_MEDIA_TRACKS 32

typedef struct {
    int index;             /* stream number in the file */
    char codec[32];
    char profile[32];
    char language[16];
    int channels;
    int sample_rate;
    double duration;       /* seconds, as the file states it; 0: unknown */
    double frames;         /* 0: the file does not say */
} MediaTrack;

/* What ffprobe says about a source file. */
typedef struct {
    double duration;       /* seconds; 0: unknown */
    int video_index;
    char codec[32];
    int width;             /* as shown, that is after rotation */
    int height;
    int rotated;           /* the file asks players to rotate or flip it */
    double pixel_aspect;
    double frame_rate;
    int frame_rate_unknown; /* frame_rate is only an assumption */
    char pixel_format[32];
    char color_primaries[24]; /* empty: the file does not say */
    char color_transfer[24];
    char color_matrix[24];
    int interlaced;
    MediaTrack audio[MAX_MEDIA_TRACKS];
    int audio_count;
    MediaTrack subtitles[MAX_MEDIA_TRACKS];
    int subtitle_count;
} MediaInfo;

/* The picture an encoder is given. */
typedef struct {
    int width;
    int height;
    double frame_rate;
} Picture;

/* What the installed ffmpeg can do. */
typedef struct {
    char *encoders;
    int has_fps_mode;
    int has_prio_speed;    /* hevc_videotoolbox, from ffmpeg 6.0 */
} FfmpegBuild;

int ffmpeg_installed(void);
int read_ffmpeg_build(FfmpegBuild *build);
void free_ffmpeg_build(FfmpegBuild *build);
const char *ffmpeg_video_encoder(const char *encoder);
int ffmpeg_has_encoder(const FfmpegBuild *build, const char *name);
int probe_media(const char *path, MediaInfo *info, int seconds);
void expected_picture(const EncodeSettings *settings, const MediaInfo *info, Picture *picture);
double copied_audio_gaps(const EncodeSettings *settings, const MediaInfo *info);
int limits_frame_rate(const EncodeSettings *settings, const MediaInfo *info);
void build_ffmpeg_command(ArgList *command, const EncodeSettings *settings,
                          const FfmpegBuild *build, const MediaInfo *info,
                          const char *source, const char *output, int hw_decode,
                          Picture *picture);

#endif
