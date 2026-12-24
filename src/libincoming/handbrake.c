#include "common.h"
#include "handbrake.h"
#include "config.h"
#include "json.h"

#if !defined(__APPLE__)
/*
 * VideoToolbox encoders (vt_*) exist only on macOS; HandBrakeCLI stops with
 * "Unknown video codec" elsewhere. The software encoder for the same format,
 * or NULL when the preset's encoder needs no replacement.
 */
const char *software_encoder_for(const char *encoder)
{
    if (strncmp(encoder, "vt_", 3) != 0) return NULL;
    if (strcmp(encoder, "vt_h264") == 0) return "x264";
    if (strcmp(encoder, "vt_h265_10bit") == 0) return "x265_10bit";
    return "x265";
}
#endif

/* argv must hold at least HANDBRAKE_ARGC entries. */
void build_handbrake_argv(const Config *config, const char *source,
                          const char *temporary_path, char **argv)
{
    argv[0] = "HandBrakeCLI"; argv[1] = "-i"; argv[2] = (char *)source;
    argv[3] = "-o"; argv[4] = (char *)temporary_path; argv[5] = "--preset-import-file";
    argv[6] = (char *)config->handbrake_preset; argv[7] = NULL;
#if defined(__APPLE__)
    /*
     * HandBrakeCLI resets the preset's VideoHWDecode to software decoding
     * unless this flag is given, so without it only the encoder runs on the
     * media engine. Sources VideoToolbox cannot decode fall back to software.
     */
    if (config->handbrake_hw_decode) {
        argv[7] = "--enable-hw-decoding"; argv[8] = "videotoolbox"; argv[9] = NULL;
    }
#else
    if (config->encoder_fallback != NULL) {
        /* The preset's quality is on VideoToolbox's 0-100 scale, so set x264/x265's own. */
        argv[7] = "--encoder"; argv[8] = (char *)config->encoder_fallback;
        argv[9] = "--encoder-preset"; argv[10] = "fast";
        argv[11] = "--quality"; argv[12] = strcmp(config->encoder_fallback, "x264") == 0 ? "22" : "24";
        argv[13] = NULL;
    }
#endif
}

/* The HandBrake preset's VideoEncoder, e.g. "vt_h265". */
void read_handbrake_encoder(const Config *config, char *encoder, size_t encoder_size)
{
    JsonValue *preset = NULL;
    encoder[0] = '\0';
    if (config->handbrake_preset[0] == '\0') return;
    if (read_json_file(config->handbrake_preset, &preset) != 0) return;
    if (setting_string(preset, "VideoEncoder", encoder, encoder_size) != 0) encoder[0] = '\0';
    json_free(preset);
}
