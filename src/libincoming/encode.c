#include "common.h"
#include "encode.h"
#include "json.h"
#include "log.h"

/* Whether name is one of the entries of "a,b,c". */
int name_in_list(const char *name, const char *list)
{
    size_t length = strlen(name);

    while (*list != '\0') {
        size_t entry = strcspn(list, ",");
        if (entry == length && strncasecmp(list, name, length) == 0) return 1;
        list += entry;
        if (*list == ',') list++;
    }
    return 0;
}

/*
 * The software encoder for the format an encoder name stands for, or NULL.
 * Used where VideoToolbox does not exist and for encoders ffmpeg lacks.
 */
const char *software_encoder_for(const char *encoder)
{
    int ten_bit = strstr(encoder, "10bit") != NULL;

    if (strstr(encoder, "264") != NULL) return ten_bit ? "x264_10bit" : "x264";
    if (strstr(encoder, "265") != NULL) return ten_bit ? "x265_10bit" : "x265";
    if (strstr(encoder, "av1") != NULL) return ten_bit ? "svt_av1_10bit" : "svt_av1";
    return NULL;
}

/* The constant quality that replaces another encoder's, which has another scale. */
double software_quality(const char *encoder)
{
    return strncmp(encoder, "x264", 4) == 0 ? 22 : strncmp(encoder, "svt_av1", 7) == 0 ? 30 : 24;
}

/* The constant quality to encode with; negative: the bitrate counts instead. */
double constant_quality(const EncodeSettings *settings)
{
#if defined(__APPLE__) && !defined(__aarch64__)
    /* Intel Macs have no constant quality mode; HandBrake uses the bitrate there. */
    if (strncmp(settings->encoder, "vt_", 3) == 0) return -1;
#endif
    return settings->quality;
}

/* Encode with a software encoder at its usual speed and quality instead. */
void use_software_encoder(EncodeSettings *settings, const char *encoder)
{
    snprintf(settings->encoder, sizeof(settings->encoder), "%s", encoder);
    snprintf(settings->speed, sizeof(settings->speed), "%s",
             strncmp(encoder, "svt_av1", 7) == 0 ? "8" : SOFTWARE_SPEED);
    settings->quality = software_quality(encoder);
    settings->tune[0] = '\0';
    settings->profile[0] = '\0';
    settings->level[0] = '\0';
    settings->options[0] = '\0';
}

#if defined(__APPLE__)
static void use_hardware_encoder(EncodeSettings *settings, const char *encoder)
{
    snprintf(settings->encoder, sizeof(settings->encoder), "%s", encoder);
    snprintf(settings->speed, sizeof(settings->speed), "speed");
    settings->quality = 50;
}
#endif

/* H.265 at the source's size and frame rate, every audio track, AAC copied. */
void default_encode_settings(EncodeSettings *settings, const char *output_extension)
{
    memset(settings, 0, sizeof(*settings));
#if defined(__APPLE__)
    use_hardware_encoder(settings, "vt_h265");
#else
    use_software_encoder(settings, "x265");
#endif
    settings->bitrate = 6000;
    settings->rate_mode = RATE_VARIABLE;
    settings->matroska = strcasecmp(output_extension, ".mkv") == 0;
    settings->chapters = 1;
    settings->metadata = 1;
    settings->crop_mode = CROP_NONE;
    settings->modulus = 2;
    settings->separate_limits = 0;
    settings->audio_count = 1;
    snprintf(settings->audio[0].encoder, sizeof(settings->audio[0].encoder), "copy:aac");
    snprintf(settings->audio[0].mixdown, sizeof(settings->audio[0].mixdown), "7point1");
    settings->audio[0].bitrate = 320;
    settings->audio_selection = SELECT_ALL;
    snprintf(settings->audio_copy, sizeof(settings->audio_copy), "aac");
#if defined(__APPLE__)
    snprintf(settings->audio_fallback, sizeof(settings->audio_fallback), "ca_aac");
#else
    snprintf(settings->audio_fallback, sizeof(settings->audio_fallback), "av_aac");
#endif
    settings->subtitle_selection = SELECT_NONE;
}

/* A number between low and high; anything else keeps *out and is reported. */
static void read_range(const JsonValue *object, const char *key, double low, double high, double *out)
{
    const JsonValue *value = json_find(object, key);

    if (value == NULL || value->type == JSON_NULL) return;
    if (value->type == JSON_NUMBER && value->number >= low && value->number <= high) {
        *out = value->number;
        return;
    }
    log_message("WARNING", "ffmpeg.%s must be a number from %g to %g; using %g", key, low, high, *out);
}

static int read_switch(const JsonValue *object, const char *key, int fallback)
{
    const JsonValue *value = json_find(object, key);
    if (value == NULL || value->type == JSON_NULL) return fallback;
    if (value->type == JSON_BOOL) return value->boolean;
    log_message("WARNING", "ffmpeg.%s must be true or false; using %s", key, fallback ? "true" : "false");
    return fallback;
}

/* Whether a preset has video settings of its own; older ones only name a HandBrake preset. */
int has_encode_settings(const JsonValue *preset)
{
    return json_find(json_find_object(preset, "ffmpeg"), "codec") != NULL;
}

/* Read video_process.ffmpeg of a preset file. Returns -1 when it cannot be used. */
int load_encode_settings(const char *path, const char *output_extension, EncodeSettings *settings)
{
    JsonValue *root = NULL;
    const JsonValue *object;
    const JsonValue *codec;
    const JsonValue *speed;
    double number;
    double ten_bit = 8;
    char name[32];

    default_encode_settings(settings, output_extension);
    if (read_json_file(path, &root) != 0) return -1;
    object = json_find_object(root, "ffmpeg");
    codec = json_find(object, "codec");
    if (codec == NULL || codec->type != JSON_STRING ||
        (strcmp(codec->string, "h264") != 0 && strcmp(codec->string, "h265") != 0 &&
         strcmp(codec->string, "av1") != 0)) {
        log_message("ERROR", "ffmpeg.codec must be h264, h265 or av1");
        json_free(root);
        return -1;
    }
    read_range(object, "bit_depth", 8, 10, &ten_bit);
    snprintf(name, sizeof(name), "%s%s", codec->string, ten_bit > 8 ? "_10bit" : "");
    use_software_encoder(settings, software_encoder_for(name));
    read_range(object, "software_quality", 0, 63, &settings->quality);
    speed = json_find(object, "software_speed");
    if (speed != NULL && speed->type == JSON_STRING && speed->string[0] != '\0') {
        snprintf(settings->speed, sizeof(settings->speed), "%s", speed->string);
    }
#if defined(__APPLE__)
    /* VideoToolbox encodes H.264 only in 8 bits, and no AV1. */
    if (read_switch(object, "hardware_encoder", 1) &&
        (strcmp(name, "h264") == 0 || strncmp(name, "h265", 4) == 0)) {
        char encoder[40];
        snprintf(encoder, sizeof(encoder), "vt_%s", name);
        use_hardware_encoder(settings, encoder);
        read_range(object, "hardware_quality", 1, 100, &settings->quality);
    }
#endif
    number = 0;
    read_range(object, "max_width", 0, 16384, &number);
    settings->max_width = (int)number;
    number = 0;
    read_range(object, "max_height", 0, 16384, &number);
    settings->max_height = (int)number;
    read_range(object, "max_frame_rate", 0, 300, &settings->frame_rate);
    if (settings->frame_rate > 0) settings->rate_mode = RATE_PEAK;
    if (read_switch(object, "crop_black_borders", 0)) settings->crop_mode = CROP_AUTO;
    settings->deinterlace = read_switch(object, "deinterlace", 0);
    if (read_switch(object, "subtitles", 0)) settings->subtitle_selection = SELECT_ALL;
    number = settings->audio[0].bitrate;
    read_range(object, "audio_bitrate", 32, 1536, &number);
    settings->audio[0].bitrate = (int)number;
    json_free(root);
    return 0;
}
