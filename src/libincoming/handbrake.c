#include "common.h"
#include "handbrake.h"
#include "config.h"
#include "hbpreset.h"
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

/* The constant quality that replaces a VideoToolbox one, which has another scale. */
double software_quality(const char *encoder)
{
    return strncmp(encoder, "x264", 4) == 0 ? 22 : 24;
}

void build_handbrake_command(ArgList *command, const Config *config,
                             const char *source, const char *output)
{
    arg_list_add(command, "HandBrakeCLI");
    arg_list_add(command, "-i");
    arg_list_add(command, source);
    arg_list_add(command, "-o");
    arg_list_add(command, output);
    arg_list_add(command, "--preset-import-file");
    arg_list_add(command, config->handbrake_preset);
    if (config->handbrake_preset_name[0] != '\0') {
        /*
         * HandBrakeCLI uses an imported preset by itself only when it is marked
         * as the default one; otherwise it converts with its built-in preset.
         */
        arg_list_add(command, "--preset");
        arg_list_add(command, config->handbrake_preset_name);
    }
#if defined(__APPLE__)
    /*
     * HandBrakeCLI resets the preset's VideoHWDecode to software decoding
     * unless this flag is given, so without it only the encoder runs on the
     * media engine. Sources VideoToolbox cannot decode fall back to software.
     */
    if (config->handbrake_hw_decode) {
        arg_list_add(command, "--enable-hw-decoding");
        arg_list_add(command, "videotoolbox");
    }
#else
    if (config->encoder_fallback != NULL) {
        arg_list_add(command, "--encoder");
        arg_list_add(command, config->encoder_fallback);
        arg_list_add(command, "--encoder-preset");
        arg_list_add(command, SOFTWARE_SPEED);
        arg_list_add(command, "--quality");
        arg_list_addf(command, "%g", software_quality(config->encoder_fallback));
    }
#endif
}

/* Fill in handbrake_encoder, handbrake_preset_name and encoder_fallback from the preset file. */
void read_handbrake_choice(Config *config)
{
    JsonValue *root = NULL;
    const JsonValue *preset;
    const JsonValue *is_default;

    config->handbrake_encoder[0] = '\0';
    config->handbrake_preset_name[0] = '\0';
    if (config->handbrake_preset[0] == '\0' || access(config->handbrake_preset, R_OK) != 0) return;
    if (read_json_file(config->handbrake_preset, &root) != 0) return;
    preset = find_handbrake_preset(root);
    is_default = json_find(preset, "Default");
    if (setting_string(preset, "VideoEncoder", config->handbrake_encoder,
                       sizeof(config->handbrake_encoder)) != 0) {
        config->handbrake_encoder[0] = '\0';
    }
    if ((is_default == NULL || is_default->type != JSON_BOOL || !is_default->boolean) &&
        setting_string(preset, "PresetName", config->handbrake_preset_name,
                       sizeof(config->handbrake_preset_name)) != 0) {
        config->handbrake_preset_name[0] = '\0';
    }
    json_free(root);
#if !defined(__APPLE__)
    config->encoder_fallback = software_encoder_for(config->handbrake_encoder);
#endif
}
