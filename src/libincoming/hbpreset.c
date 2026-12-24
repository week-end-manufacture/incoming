#include "common.h"
#include "hbpreset.h"
#include "log.h"

static void read_text(const JsonValue *preset, const char *key, char *out, size_t out_size)
{
    const JsonValue *value = json_find(preset, key);
    if (value != NULL && value->type == JSON_STRING) snprintf(out, out_size, "%s", value->string);
}

/* Numbers may be written as strings, as in "VideoFramerate": "30". */
static double read_number(const JsonValue *preset, const char *key, double fallback)
{
    const JsonValue *value = json_find(preset, key);
    char *end;
    double number;

    if (value == NULL) return fallback;
    if (value->type == JSON_NUMBER) return value->number;
    if (value->type != JSON_STRING) return fallback;
    number = strtod(value->string, &end);
    return end == value->string ? fallback : number;
}

static int read_int(const JsonValue *preset, const char *key, int fallback)
{
    double number = read_number(preset, key, fallback);
    return number >= -1000000.0 && number <= 1000000.0 ? (int)number : fallback;
}

static int read_flag(const JsonValue *preset, const char *key, int fallback)
{
    const JsonValue *value = json_find(preset, key);
    if (value == NULL) return fallback;
    if (value->type == JSON_BOOL) return value->boolean;
    if (value->type == JSON_NUMBER) return value->number != 0;
    return fallback;
}

/* An array of strings as "a,b,c", without prefix in front of each. */
static void read_list(const JsonValue *preset, const char *key, const char *prefix,
                      char *out, size_t out_size)
{
    const JsonValue *list = json_find(preset, key);
    const JsonValue *entry;
    size_t used = 0;

    out[0] = '\0';
    if (list == NULL || list->type != JSON_ARRAY) return;
    for (entry = list->child; entry != NULL; entry = entry->next) {
        const char *text = entry->type == JSON_STRING ? entry->string : NULL;
        int written;
        if (text == NULL) continue;
        if (strncmp(text, prefix, strlen(prefix)) == 0) text += strlen(prefix);
        written = snprintf(out + used, out_size - used, "%s%s", used == 0 ? "" : ",", text);
        if (written < 0 || (size_t)written >= out_size - used) {
            out[used] = '\0';
            return;
        }
        used += (size_t)written;
    }
}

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

static void add_unsupported(EncodeSettings *settings, const char *what)
{
    size_t used = strlen(settings->unsupported);
    if (used + strlen(what) + 3 > sizeof(settings->unsupported)) return;
    snprintf(settings->unsupported + used, sizeof(settings->unsupported) - used, "%s%s",
             used == 0 ? "" : ", ", what);
}

static int is_set(const JsonValue *preset, const char *key, const char *off)
{
    char value[128] = "";
    read_text(preset, key, value, sizeof(value));
    return value[0] != '\0' && strcasecmp(value, off) != 0;
}

/* Name every setting that changes the picture or sound and has no equivalent here. */
static void find_unsupported(const JsonValue *preset, EncodeSettings *settings)
{
    static const char *const filters[] = {
        "PictureDenoiseFilter", "PictureSharpenFilter", "PictureDeblockPreset",
        "PictureChromaSmoothPreset", "PictureColorspacePreset", "PictureDetelecine",
    };
    char text[64] = "";
    size_t i;

    for (i = 0; i < sizeof(filters) / sizeof(filters[0]); i++) {
        if (is_set(preset, filters[i], "off")) add_unsupported(settings, filters[i]);
    }
    if (is_set(preset, "PicturePadMode", "none")) add_unsupported(settings, "PicturePadMode");
    if (is_set(preset, "PictureRotate", "angle=0:hflip=0") &&
        is_set(preset, "PictureRotate", "disable=1")) add_unsupported(settings, "PictureRotate");
    if (is_set(preset, "PicturePAR", "auto") && is_set(preset, "PicturePAR", "loose") &&
        is_set(preset, "PicturePAR", "strict") && is_set(preset, "PicturePAR", "off")) {
        add_unsupported(settings, "PicturePAR");
    }
    if (read_flag(preset, "PictureItuPAR", 0)) add_unsupported(settings, "PictureItuPAR");
    if (read_flag(preset, "PictureAllowUpscaling", 0)) {
        add_unsupported(settings, "PictureAllowUpscaling");
    }
    if (read_int(preset, "PictureForceWidth", 0) > 0 || read_int(preset, "PictureForceHeight", 0) > 0) {
        add_unsupported(settings, "PictureForceWidth/Height");
    }
    if (!read_flag(preset, "PictureUseMaximumSize", 1)) {
        add_unsupported(settings, "PictureUseMaximumSize off");
    }
    if (!read_flag(preset, "PictureKeepRatio", 1)) add_unsupported(settings, "PictureKeepRatio off");
    if (read_flag(preset, "VideoGrayScale", 0)) add_unsupported(settings, "VideoGrayScale");
    if (read_int(preset, "VideoColorMatrixCodeOverride", 0) != 0) {
        add_unsupported(settings, "VideoColorMatrixCodeOverride");
    }
    if (read_flag(preset, "x264UseAdvancedOptions", 0)) {
        add_unsupported(settings, "x264UseAdvancedOptions");
    }
    if (settings->quality < 0 && read_flag(preset, "VideoMultiPass", 0) &&
        strncmp(settings->encoder, "vt_", 3) != 0) {
        add_unsupported(settings, "VideoMultiPass");
    }
    read_text(preset, "SubtitleBurnBehavior", text, sizeof(text));
    if (settings->subtitle_selection != SELECT_NONE && text[0] != '\0' &&
        strcasecmp(text, "none") != 0 && strcasecmp(text, "foreign") != 0) {
        add_unsupported(settings, "SubtitleBurnBehavior");
    }
    for (i = 0; i < (size_t)settings->audio_count; i++) {
        const char *mixdown = settings->audio[i].mixdown;
        if (strcasecmp(mixdown, "left_only") == 0 || strcasecmp(mixdown, "right_only") == 0) {
            add_unsupported(settings, "AudioMixdown left_only/right_only");
            break;
        }
    }
}

static TrackSelection read_selection(const JsonValue *preset, const char *key, TrackSelection fallback)
{
    char text[16] = "";
    read_text(preset, key, text, sizeof(text));
    if (strcasecmp(text, "none") == 0) return SELECT_NONE;
    if (strcasecmp(text, "first") == 0) return SELECT_FIRST;
    if (strcasecmp(text, "all") == 0) return SELECT_ALL;
    return fallback;
}

static void read_audio(const JsonValue *preset, EncodeSettings *settings)
{
    const JsonValue *list = json_find(preset, "AudioList");
    const JsonValue *entry;

    settings->audio_selection = read_selection(preset, "AudioTrackSelectionBehavior", SELECT_FIRST);
    settings->secondary_first_only = read_flag(preset, "AudioSecondaryEncoderMode", 0);
    read_list(preset, "AudioLanguageList", "", settings->audio_languages,
              sizeof(settings->audio_languages));
    if (name_in_list("any", settings->audio_languages)) settings->audio_languages[0] = '\0';
    read_list(preset, "AudioCopyMask", "copy:", settings->audio_copy, sizeof(settings->audio_copy));
    snprintf(settings->audio_fallback, sizeof(settings->audio_fallback), "av_aac");
    read_text(preset, "AudioEncoderFallback", settings->audio_fallback,
              sizeof(settings->audio_fallback));
    if (list == NULL || list->type != JSON_ARRAY) return;
    for (entry = list->child; entry != NULL && settings->audio_count < MAX_AUDIO_TARGETS;
         entry = entry->next) {
        AudioTarget *target = &settings->audio[settings->audio_count];
        double rate;
        if (entry->type != JSON_OBJECT) continue;
        snprintf(target->encoder, sizeof(target->encoder), "av_aac");
        read_text(entry, "AudioEncoder", target->encoder, sizeof(target->encoder));
        read_text(entry, "AudioMixdown", target->mixdown, sizeof(target->mixdown));
        target->bitrate = read_int(entry, "AudioBitrate", 0);
        if (read_flag(entry, "AudioTrackQualityEnable", 0)) {
            add_unsupported(settings, "AudioTrackQualityEnable");
        }
        if (read_number(entry, "AudioTrackGainSlider", 0) != 0) {
            add_unsupported(settings, "AudioTrackGainSlider");
        }
        if (read_number(entry, "AudioTrackDRCSlider", 0) != 0) {
            add_unsupported(settings, "AudioTrackDRCSlider");
        }
        /* "auto", "48" (kHz) or 48000. */
        rate = read_number(entry, "AudioSamplerate", 0);
        if (rate > 0 && rate < 1000) rate *= 1000;
        target->sample_rate = rate >= 8000 && rate <= 192000 ? (int)(rate + 0.5) : 0;
        settings->audio_count++;
    }
}

static void clear_if_auto(char *value)
{
    if (strcasecmp(value, "auto") == 0 || strcasecmp(value, "none") == 0) value[0] = '\0';
}

static const JsonValue *find_in_preset_list(const JsonValue *list, int default_only)
{
    const JsonValue *entry;

    if (list == NULL || list->type != JSON_ARRAY) return NULL;
    for (entry = list->child; entry != NULL; entry = entry->next) {
        const JsonValue *found = entry;
        if (entry->type != JSON_OBJECT) continue;
        if (read_flag(entry, "Folder", 0)) {
            found = find_in_preset_list(json_find(entry, "ChildrenArray"), default_only);
        } else if (default_only && !read_flag(entry, "Default", 0)) {
            found = NULL;
        }
        if (found != NULL) return found;
    }
    return NULL;
}

/*
 * The preset to use from a file exported from HandBrake, which can hold many
 * in folders: the one marked as default, as HandBrakeCLI does, or the first.
 */
const JsonValue *find_handbrake_preset(const JsonValue *root)
{
    const JsonValue *list = json_find(root, "PresetList");
    const JsonValue *preset = find_in_preset_list(list, 1);

    if (preset == NULL) preset = find_in_preset_list(list, 0);
    return preset != NULL ? preset : root;
}

/* Defaults follow HandBrake's own for keys an older version did not write. */
int load_handbrake_preset(const char *path, EncodeSettings *settings)
{
    JsonValue *root = NULL;
    const JsonValue *preset;
    char text[64];
    int quality_type;

    memset(settings, 0, sizeof(*settings));
    if (read_json_file(path, &root) != 0) return -1;
    preset = find_handbrake_preset(root);

    read_text(preset, "VideoEncoder", settings->encoder, sizeof(settings->encoder));
    read_text(preset, "VideoPreset", settings->speed, sizeof(settings->speed));
    read_text(preset, "VideoTune", settings->tune, sizeof(settings->tune));
    read_text(preset, "VideoProfile", settings->profile, sizeof(settings->profile));
    read_text(preset, "VideoLevel", settings->level, sizeof(settings->level));
    read_text(preset, "VideoOptionExtra", settings->options, sizeof(settings->options));
    clear_if_auto(settings->tune);
    clear_if_auto(settings->profile);
    clear_if_auto(settings->level);

    quality_type = read_int(preset, "VideoQualityType", 2);
    settings->quality = quality_type == 1 ? -1 : read_number(preset, "VideoQualitySlider", -1);
    settings->bitrate = read_int(preset, "VideoAvgBitrate", 0);
    if (settings->bitrate <= 0) settings->bitrate = 6000;

    /* "auto" and "Same as source" are no number, so they read as 0. */
    settings->frame_rate = read_number(preset, "VideoFramerate", 0);
    if (settings->frame_rate < 1 || settings->frame_rate > 300) settings->frame_rate = 0;
    /* HandBrake's names for the NTSC rates are rounded. */
    if (settings->frame_rate > 23.9 && settings->frame_rate < 24) settings->frame_rate = 24000 / 1001.0;
    if (settings->frame_rate > 29.9 && settings->frame_rate < 30) settings->frame_rate = 30000 / 1001.0;
    if (settings->frame_rate > 59.9 && settings->frame_rate < 60) settings->frame_rate = 60000 / 1001.0;
    text[0] = '\0';
    read_text(preset, "VideoFramerateMode", text, sizeof(text));
    settings->rate_mode = strcasecmp(text, "cfr") == 0 ? RATE_CONSTANT :
                          strcasecmp(text, "pfr") == 0 ? RATE_PEAK : RATE_VARIABLE;

    text[0] = '\0';
    read_text(preset, "FileFormat", text, sizeof(text));
    settings->matroska = strstr(text, "mkv") != NULL;
    if (strstr(text, "webm") != NULL) add_unsupported(settings, "FileFormat webm");
    settings->optimize = read_flag(preset, "Optimize", read_flag(preset, "Mp4HttpOptimize", 0));
    settings->chapters = read_flag(preset, "ChapterMarkers", 1);
    settings->metadata = read_flag(preset, "MetadataPassthrough", 1);

    {
        /* Presets from before PictureCropMode only have the PictureAutoCrop switch. */
        int crop = read_int(preset, "PictureCropMode", read_flag(preset, "PictureAutoCrop", 1) ? 0 : 3);
        settings->crop_mode = crop == 0 ? CROP_AUTO : crop == 1 ? CROP_LOOSE :
                              crop == 3 ? CROP_CUSTOM : CROP_NONE;
    }
    settings->crop[0] = read_int(preset, "PictureTopCrop", 0);
    settings->crop[1] = read_int(preset, "PictureBottomCrop", 0);
    settings->crop[2] = read_int(preset, "PictureLeftCrop", 0);
    settings->crop[3] = read_int(preset, "PictureRightCrop", 0);
    settings->max_width = read_int(preset, "PictureWidth", 0);
    settings->max_height = read_int(preset, "PictureHeight", 0);
    settings->modulus = read_int(preset, "PictureModulus", 2);
    if (settings->modulus < 2 || settings->modulus > 64) settings->modulus = 2;
    settings->modulus &= ~1;
    text[0] = '\0';
    read_text(preset, "PicturePAR", text, sizeof(text));
    settings->square_pixels = strcasecmp(text, "off") == 0;
    settings->separate_limits = text[0] == '\0' || strcasecmp(text, "auto") == 0;
    text[0] = '\0';
    read_text(preset, "PictureDeinterlaceFilter", text, sizeof(text));
    settings->deinterlace = text[0] != '\0' && strcasecmp(text, "off") != 0;
    settings->deinterlace_all = settings->deinterlace && !is_set(preset, "PictureCombDetectPreset", "off");

    read_audio(preset, settings);
    settings->subtitle_selection = read_selection(preset, "SubtitleTrackSelectionBehavior", SELECT_NONE);
    read_list(preset, "SubtitleLanguageList", "", settings->subtitle_languages,
              sizeof(settings->subtitle_languages));
    if (name_in_list("any", settings->subtitle_languages)) settings->subtitle_languages[0] = '\0';
    find_unsupported(preset, settings);
    json_free(root);
    if (settings->encoder[0] == '\0') {
        log_message("ERROR", "HandBrake preset '%s' names no VideoEncoder", path);
        return -1;
    }
    return 0;
}
