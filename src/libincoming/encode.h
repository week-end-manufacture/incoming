/*
 * How videos are to be encoded, whichever file said so: the preset's own
 * "ffmpeg" settings (here) or a HandBrake preset (hbpreset.h).
 */
#ifndef INCOMING_ENCODE_H
#define INCOMING_ENCODE_H

#include "common.h"
#include "json.h"

/* The speed preset of the software encoders that replace VideoToolbox. */
#define SOFTWARE_SPEED "fast"

#define MAX_AUDIO_TARGETS 8

typedef enum { SELECT_NONE, SELECT_FIRST, SELECT_ALL } TrackSelection;
typedef enum { CROP_AUTO, CROP_LOOSE, CROP_NONE, CROP_CUSTOM } CropMode;
typedef enum { RATE_VARIABLE, RATE_PEAK, RATE_CONSTANT } RateMode;

/* One entry of the preset's AudioList. */
typedef struct {
    char encoder[32];     /* "copy:aac", "ca_aac", "av_aac", ... */
    char mixdown[16];     /* "stereo", "5point1", ... */
    int bitrate;          /* kbit/s */
    int sample_rate;      /* 0: same as source */
} AudioTarget;

typedef struct {
    char encoder[32];     /* "vt_h265", "x264", ...; see ffmpeg_video_encoder() */
    char speed[32];       /* VideoPreset */
    char tune[64];
    char profile[32];     /* empty: automatic */
    char level[16];       /* empty: automatic */
    char options[1024];   /* VideoOptionExtra */
    double quality;       /* constant quality; negative: use bitrate */
    int bitrate;          /* kbit/s */
    double frame_rate;    /* 0: same as source */
    RateMode rate_mode;

    int matroska;         /* MKV instead of MP4 */
    int optimize;         /* MP4 index at the front */
    int chapters;
    int metadata;

    CropMode crop_mode;
    int crop[4];          /* top, bottom, left, right */
    int max_width;        /* 0: no limit */
    int max_height;
    int modulus;
    int square_pixels;
    int separate_limits;  /* limit width and height each on its own; the pixels change shape */
    int deinterlace;      /* deinterlace interlaced sources */
    int deinterlace_all;  /* ... and everything else too */

    AudioTarget audio[MAX_AUDIO_TARGETS];
    int audio_count;
    int secondary_first_only; /* tracks after the first use only audio[0] */
    TrackSelection audio_selection;
    char audio_languages[256];    /* "kor,eng"; empty: any */
    char audio_copy[256];         /* codecs "copy" may pass through: "aac,ac3" */
    char audio_fallback[32];

    TrackSelection subtitle_selection;
    char subtitle_languages[256];

    int size_unknown;     /* settings only HandBrake can apply change the size */
    char unsupported[256]; /* settings only HandBrake can apply; empty: none */
} EncodeSettings;

int name_in_list(const char *name, const char *list);
void default_encode_settings(EncodeSettings *settings, const char *output_extension);
int has_encode_settings(const JsonValue *preset);
int load_encode_settings(const char *path, const char *output_extension, EncodeSettings *settings);
const char *software_encoder_for(const char *encoder);
void use_software_encoder(EncodeSettings *settings, const char *encoder);
double software_quality(const char *encoder);
double constant_quality(const EncodeSettings *settings);

#endif
