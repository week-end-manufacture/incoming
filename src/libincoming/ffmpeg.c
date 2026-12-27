#include "common.h"
#include "ffmpeg.h"
#include "json.h"
#include "log.h"
#include "process.h"

#define PROBE_OUTPUT_SIZE (512 * 1024)
#define CROP_SAMPLES 10
#define LARGEST_SIDE 16384
/* Seconds; the start and end of a track without gaps can be off by a few frames. */
#define SMALLEST_AUDIO_GAP 0.5

/*
 * The containers a video file may really be, whatever its name says. Without
 * this ffmpeg follows the content, so a "video.mp4" that is a playlist could
 * make it read other files or open network addresses.
 */
static const char *const input_safety[] = {
    "-protocol_whitelist", "file",
    "-format_whitelist",
    "mov,matroska,webm,avi,flv,live_flv,asf,mpegts,mpegtsraw,mpeg,mpegvideo,m4v,h264,hevc,av1,"
    "ivf,obu,ogg,mxf,dv,rm,nut,wtv,gxf,vob",
    NULL
};

/* ---- the installed ffmpeg ------------------------------------------------- */

int ffmpeg_installed(void)
{
    return program_on_path("ffmpeg") && program_on_path("ffprobe");
}

int read_ffmpeg_build(FfmpegBuild *build)
{
    char *options[] = {"ffmpeg", "-nostdin", "-hide_banner", "-v", "error", "-h", "long", NULL};
    char *hevc[] = {"ffmpeg", "-nostdin", "-hide_banner", "-v", "error", "-h", "encoder=hevc_videotoolbox", NULL};
    char *encoders[] = {"ffmpeg", "-nostdin", "-hide_banner", "-v", "error", "-encoders", NULL};

    build->encoders = malloc(PROBE_OUTPUT_SIZE);
    if (build->encoders == NULL) return -1;
    /*
     * Ask this ffmpeg what it understands instead of comparing version
     * numbers. 5.1 renamed -vsync, and later versions dropped the old name.
     */
    build->has_fps_mode = run_capture(options, build->encoders, PROBE_OUTPUT_SIZE) != 0 ||
                          strstr(build->encoders, "-fps_mode") != NULL ||
                          strstr(build->encoders, "-vsync") == NULL;
    build->has_prio_speed = run_capture(hevc, build->encoders, PROBE_OUTPUT_SIZE) == 0 &&
                            strstr(build->encoders, "-prio_speed") != NULL;
    if (run_capture(encoders, build->encoders, PROBE_OUTPUT_SIZE) != 0) {
        free_ffmpeg_build(build);
        return -1;
    }
    return 0;
}

void free_ffmpeg_build(FfmpegBuild *build)
{
    free(build->encoders);
    build->encoders = NULL;
}

/* "-encoders" prints one encoder per line: " V....D libx264    description". */
int ffmpeg_has_encoder(const FfmpegBuild *build, const char *name)
{
    size_t length = strlen(name);
    const char *found = build->encoders;

    while (found != NULL && (found = strstr(found, name)) != NULL) {
        if (found > build->encoders && found[-1] == ' ' && found[length] == ' ') return 1;
        found += length;
    }
    return 0;
}

/*
 * The ffmpeg encoder for EncodeSettings.encoder, or NULL. The names there are
 * the ones HandBrake presets use, since those tell bit depths apart.
 */
const char *ffmpeg_video_encoder(const char *encoder)
{
    static const char *const names[][2] = {
        {"vt_h264", "h264_videotoolbox"},
        {"vt_h265", "hevc_videotoolbox"}, {"vt_h265_10bit", "hevc_videotoolbox"},
        {"x264", "libx264"}, {"x264_10bit", "libx264"},
        {"x265", "libx265"}, {"x265_10bit", "libx265"}, {"x265_12bit", "libx265"},
        {"svt_av1", "libsvtav1"}, {"svt_av1_10bit", "libsvtav1"},
    };
    size_t i;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcmp(encoder, names[i][0]) == 0) return names[i][1];
    }
    return NULL;
}

/* ---- reading the source --------------------------------------------------- */

/* Unlike json_find(), looks only at object's own members. */
static const JsonValue *member(const JsonValue *object, const char *key)
{
    const JsonValue *child = object == NULL ? NULL : object->child;
    for (; child != NULL; child = child->next) {
        if (child->key != NULL && strcmp(child->key, key) == 0) return child;
    }
    return NULL;
}

static const char *member_text(const JsonValue *object, const char *key)
{
    const JsonValue *value = member(object, key);
    return value != NULL && value->type == JSON_STRING ? value->string : "";
}

/* ffprobe writes some numbers as numbers and others as strings. */
static double member_number(const JsonValue *object, const char *key)
{
    const JsonValue *value = member(object, key);
    if (value == NULL) return 0;
    return value->type == JSON_NUMBER ? value->number :
           value->type == JSON_STRING ? strtod(value->string, NULL) : 0;
}

/* "30000/1001" or "16:9"; 0 when unknown. */
static double member_ratio(const JsonValue *object, const char *key)
{
    double numerator = 0;
    double denominator = 0;
    char separator;

    if (sscanf(member_text(object, key), "%lf%c%lf", &numerator, &separator, &denominator) != 3 ||
        numerator <= 0 || denominator <= 0) return 0;
    return numerator / denominator;
}

static void add_track(MediaTrack *tracks, int *count, const JsonValue *stream)
{
    MediaTrack *track;
    if (*count >= MAX_MEDIA_TRACKS) return;
    track = &tracks[(*count)++];
    track->index = (int)member_number(stream, "index");
    snprintf(track->codec, sizeof(track->codec), "%.31s", member_text(stream, "codec_name"));
    snprintf(track->profile, sizeof(track->profile), "%.31s", member_text(stream, "profile"));
    snprintf(track->language, sizeof(track->language), "%.15s",
             member_text(member(stream, "tags"), "language"));
    track->channels = (int)member_number(stream, "channels");
    track->sample_rate = (int)member_number(stream, "sample_rate");
    track->duration = member_number(stream, "duration");
    track->frames = member_number(stream, "nb_frames");
}

static void read_color(const JsonValue *stream, const char *key, char *out, size_t out_size)
{
    const char *value = member_text(stream, key);
    if (strcmp(value, "unknown") == 0 || strcmp(value, "unspecified") == 0 ||
        strcmp(value, "reserved") == 0) value = "";
    snprintf(out, out_size, "%s", value);
}

static void read_video_stream(MediaInfo *info, const JsonValue *stream)
{
    const JsonValue *rotation = json_find(member(stream, "side_data_list"), "rotation");
    const char *order = member_text(stream, "field_order");
    int turns;

    info->video_index = (int)member_number(stream, "index");
    snprintf(info->codec, sizeof(info->codec), "%.31s", member_text(stream, "codec_name"));
    info->width = (int)member_number(stream, "width");
    info->height = (int)member_number(stream, "height");
    snprintf(info->pixel_format, sizeof(info->pixel_format), "%.31s", member_text(stream, "pix_fmt"));
    read_color(stream, "color_primaries", info->color_primaries, sizeof(info->color_primaries));
    read_color(stream, "color_transfer", info->color_transfer, sizeof(info->color_transfer));
    read_color(stream, "color_space", info->color_matrix, sizeof(info->color_matrix));
    info->pixel_aspect = member_ratio(stream, "sample_aspect_ratio");
    if (info->pixel_aspect <= 0) info->pixel_aspect = 1;
    info->frame_rate = member_ratio(stream, "avg_frame_rate");
    if (info->frame_rate < 1 || info->frame_rate > 1000) {
        info->frame_rate = member_ratio(stream, "r_frame_rate");
    }
    if (info->frame_rate < 1 || info->frame_rate > 1000) {
        info->frame_rate = 30;
        info->frame_rate_unknown = 1;
    }
    info->interlaced = strcmp(order, "tt") == 0 || strcmp(order, "bb") == 0 ||
                       strcmp(order, "tb") == 0 || strcmp(order, "bt") == 0;
    /* A display matrix can also only mirror the picture, which reads as rotation 0. */
    info->rotated = rotation != NULL;
    turns = rotation != NULL && rotation->type == JSON_NUMBER ? (int)rotation->number : 0;
    if (turns % 180 != 0) {
        int width = info->width;
        info->width = info->height;
        info->height = width;
        info->pixel_aspect = 1 / info->pixel_aspect;
    }
}

static void clear_media_info(MediaInfo *info)
{
    memset(info, 0, sizeof(*info));
    info->video_index = -1;
}

/*
 * Returns -1, with info empty (width 0), when the file has no video ffmpeg can
 * read or ffprobe takes longer than seconds (0: no limit).
 */
int probe_media(const char *path, MediaInfo *info, int seconds)
{
    ArgList command = {0};
    JsonValue *root = NULL;
    const JsonValue *streams;
    const JsonValue *stream;
    char error[128];
    char *output = malloc(PROBE_OUTPUT_SIZE);
    int status;

    clear_media_info(info);
    if (output == NULL) return -1;
    arg_list_add(&command, "ffprobe");
    arg_list_add(&command, "-v");
    arg_list_add(&command, "error");
    arg_list_add_all(&command, input_safety);
    /* Everything: the names -show_entries takes differ between versions. */
    arg_list_add(&command, "-show_format");
    arg_list_add(&command, "-show_streams");
    arg_list_add(&command, "-of");
    arg_list_add(&command, "json");
    arg_list_addf(&command, "file:%s", path);
    status = run_capture_within(command.argv, output, PROBE_OUTPUT_SIZE, seconds);
    arg_list_free(&command);
    if (status == 0) root = json_parse(output, error, sizeof(error));
    free(output);
    if (root == NULL) return -1;

    info->duration = member_number(member(root, "format"), "duration");
    streams = member(root, "streams");
    for (stream = streams == NULL ? NULL : streams->child; stream != NULL; stream = stream->next) {
        const char *type = member_text(stream, "codec_type");
        if (strcmp(type, "video") == 0) {
            /* Cover art is a video stream too. */
            if (info->video_index < 0 && member_number(member(stream, "disposition"), "attached_pic") == 0) {
                read_video_stream(info, stream);
            }
        } else if (strcmp(type, "audio") == 0) {
            add_track(info->audio, &info->audio_count, stream);
        } else if (strcmp(type, "subtitle") == 0) {
            add_track(info->subtitles, &info->subtitle_count, stream);
        }
    }
    json_free(root);
    if (info->video_index >= 0 && info->width > 0 && info->height > 0 &&
        info->width <= LARGEST_SIDE && info->height <= LARGEST_SIDE) return 0;
    clear_media_info(info);
    return -1;
}

/* ---- picture -------------------------------------------------------------- */

static int compare_ints(const void *left, const void *right)
{
    int a = *(const int *)left;
    int b = *(const int *)right;
    return (a > b) - (a < b);
}

/* The black borders of a few frames at one point of the source. */
static int sample_crop(const char *source, const MediaInfo *info, double position, int border[4])
{
    ArgList command = {0};
    char output[8192];
    const char *line;
    int x = -1, y = -1, width = 0, height = 0;
    int status;

    arg_list_add(&command, "ffmpeg");
    arg_list_add(&command, "-nostdin");
    arg_list_add(&command, "-v");
    arg_list_add(&command, "error");
    arg_list_add(&command, "-ss");
    arg_list_addf(&command, "%.3f", position);
    arg_list_add_all(&command, input_safety);
    arg_list_add(&command, "-i");
    arg_list_addf(&command, "file:%s", source);
    arg_list_add(&command, "-map");
    arg_list_addf(&command, "0:%d", info->video_index);
    arg_list_add(&command, "-frames:v");
    arg_list_add(&command, "4");
    arg_list_add(&command, "-vf");
    arg_list_add(&command, "cropdetect=24:2:0,metadata=mode=print:file='pipe\\:1'");
    arg_list_add(&command, "-f");
    arg_list_add(&command, "null");
    arg_list_add(&command, "-");
    status = run_capture(command.argv, output, sizeof(output));
    arg_list_free(&command);
    if (status != 0) return -1;
    for (line = output; line != NULL; line = strchr(line, '\n')) {
        if (*line == '\n') line++;
        sscanf(line, "lavfi.cropdetect.x=%d", &x);
        sscanf(line, "lavfi.cropdetect.y=%d", &y);
        sscanf(line, "lavfi.cropdetect.w=%d", &width);
        sscanf(line, "lavfi.cropdetect.h=%d", &height);
    }
    /* An almost black frame says nothing about borders. */
    if (x < 0 || y < 0 || width < info->width / 2 || height < info->height / 2 ||
        x + width > info->width || y + height > info->height) return -1;
    border[0] = y;
    border[1] = info->height - y - height;
    border[2] = x;
    border[3] = info->width - x - width;
    return 0;
}

/*
 * HandBrake's rule for automatic cropping: look at ten points of the film
 * and take the median border of each side, but the smallest one when several
 * points show clearly more picture (films that change their aspect ratio).
 */
static void detect_crop(const char *source, const MediaInfo *info, int loose, int crop[4])
{
    int samples[4][CROP_SAMPLES];
    int sorted[4][CROP_SAMPLES];
    int count = 0;
    int larger = 0;
    int side;
    int i;

    memset(crop, 0, 4 * sizeof(crop[0]));
    for (i = 0; i < CROP_SAMPLES && !terminate_requested; i++) {
        int border[4];
        if (sample_crop(source, info, info->duration * (i + 1) / (CROP_SAMPLES + 1), border) != 0) continue;
        for (side = 0; side < 4; side++) samples[side][count] = border[side];
        count++;
    }
    if (count < 3) return;
    memcpy(sorted, samples, sizeof(sorted));
    for (side = 0; side < 4; side++) qsort(sorted[side], (size_t)count, sizeof(int), compare_ints);
    for (i = 0; i < count; i++) {
        for (side = 0; side < 4; side++) {
            if (samples[side][i] < sorted[side][count / 2] - 9) {
                larger++;
                break;
            }
        }
    }
    for (side = 0; side < 4; side++) {
        crop[side] = sorted[side][loose || larger >= 4 ? 0 : count / 2] & ~1;
    }
}

static int round_down(double value, int modulus)
{
    return (int)value / modulus * modulus;
}

static int round_nearest(double value, int modulus)
{
    return (int)(value / modulus + 0.5) * modulus;
}

/*
 * The output size, as HandBrake computes it: never larger than the source,
 * inside max_width x max_height, with the shape kept. With "auto" pixels
 * (separate_limits) a 1080x1920 video limited to 1920x1080 is stored as
 * 1080x1080 and shown in its own shape, which keeps more detail than 608x1080.
 */
static void output_size(const EncodeSettings *settings, const MediaInfo *info,
                        int source_width, int source_height, int *width, int *height)
{
    int modulus = settings->modulus;
    int max_width = settings->max_width;
    int max_height = settings->max_height;
    double shape = (double)source_width / source_height;
    double wanted_width = source_width;

    if (settings->square_pixels) {
        wanted_width *= info->pixel_aspect;
        shape *= info->pixel_aspect;
        if (wanted_width > source_width) wanted_width = source_width;
    }
    if (max_width <= 0 || max_width > source_width) max_width = source_width;
    if (max_height <= 0 || max_height > source_height) max_height = source_height;
    max_width = round_down(max_width, modulus);
    max_height = round_down(max_height, modulus);
    if (settings->separate_limits) {
        *width = max_width < 32 ? 32 : max_width;
        *height = max_height < 32 ? 32 : max_height;
        return;
    }
    *width = round_nearest(wanted_width, modulus);
    *height = settings->square_pixels ? round_nearest(*width / shape, modulus) :
                                        round_nearest(source_height, modulus);
    if (*width > max_width) {
        *width = max_width;
        if (settings->max_width > 0 || settings->square_pixels) {
            *height = round_nearest(*width / shape, modulus);
        }
    }
    if (*height > max_height) {
        *height = max_height;
        if (settings->max_height > 0 || settings->square_pixels) {
            *width = round_nearest(*height * shape, modulus);
            if (*width > max_width) *width = max_width;
        }
    }
    if (*width < 32) *width = 32;
    if (*height < 32) *height = 32;
}

static void add_filter(char *filters, size_t size, const char *format, ...)
    __attribute__((format(printf, 3, 4)));

static void add_filter(char *filters, size_t size, const char *format, ...)
{
    size_t used = strlen(filters);
    va_list args;

    if (used > 0 && used + 1 < size) {
        filters[used++] = ',';
        filters[used] = '\0';
    }
    va_start(args, format);
    vsnprintf(filters + used, size - used, format, args);
    va_end(args);
}

int limits_frame_rate(const EncodeSettings *settings, const MediaInfo *info)
{
    return settings->frame_rate > 0 && info->frame_rate > settings->frame_rate + 0.01;
}

static double output_frame_rate(const EncodeSettings *settings, const MediaInfo *info)
{
    if (settings->frame_rate > 0 && settings->rate_mode == RATE_CONSTANT) return settings->frame_rate;
    return limits_frame_rate(settings, info) ? settings->frame_rate : info->frame_rate;
}

static int is_rgb(const char *pixel_format)
{
    static const char *const names[] = {"rgb", "bgr", "gbr", "argb", "abgr", "0rgb", "0bgr", "pal8"};
    size_t i;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strncmp(pixel_format, names[i], strlen(names[i])) == 0) return 1;
    }
    return 0;
}

/*
 * A source that does not name its colors gets the ones HandBrake assumes for
 * its size, so that every player shows the result the same way.
 */
static void add_color_filter(const MediaInfo *info, char *filters, size_t size)
{
    int hd = info->width >= 1280 || info->height >= 720 || (info->width > 720 && info->height > 576);
    int pal = info->frame_rate > 24.99 && info->frame_rate < 25.01;
    const char *primaries = hd ? "bt709" : pal ? "bt470bg" : "smpte170m";
    const char *matrix = hd ? "bt709" : "smpte170m";

    if (is_rgb(info->pixel_format)) {
        add_filter(filters, size, "scale=out_color_matrix=%s:out_range=tv,format=yuv444p", matrix);
    } else {
        if (info->color_primaries[0] != '\0' && info->color_transfer[0] != '\0' &&
            info->color_matrix[0] != '\0') return;
        if (info->color_matrix[0] != '\0') matrix = info->color_matrix;
    }
    add_filter(filters, size, "setparams=color_primaries=%s:color_trc=%s:colorspace=%s",
               info->color_primaries[0] != '\0' ? info->color_primaries : primaries,
               info->color_transfer[0] != '\0' ? info->color_transfer : "bt709", matrix);
}

/*
 * The picture inside the borders in crop (top, bottom, left, right), scaled as
 * the settings ask. Borders that leave no picture are set to 0.
 */
static void plan_picture(const EncodeSettings *settings, const MediaInfo *info, int crop[4],
                         Picture *picture)
{
    int width = info->width - crop[2] - crop[3];
    int height = info->height - crop[0] - crop[1];

    if (crop[0] < 0 || crop[1] < 0 || crop[2] < 0 || crop[3] < 0 || width < 32 || height < 32) {
        memset(crop, 0, 4 * sizeof(crop[0]));
        width = info->width;
        height = info->height;
    }
    output_size(settings, info, width, height, &picture->width, &picture->height);
    picture->frame_rate = output_frame_rate(settings, info);
}

/* What the settings make of a source, as far as that is known without looking for black borders. */
void expected_picture(const EncodeSettings *settings, const MediaInfo *info, Picture *picture)
{
    int crop[4] = {0, 0, 0, 0};

    if (settings->crop_mode == CROP_CUSTOM) memcpy(crop, settings->crop, sizeof(crop));
    plan_picture(settings, info, crop, picture);
}

/* Everything that happens to the picture between decoder and encoder. */
static void video_filters(const EncodeSettings *settings, const MediaInfo *info,
                          const char *source, char *filters, size_t size, Picture *picture)
{
    int crop[4] = {0, 0, 0, 0};
    int cropped_width;
    int cropped_height;

    filters[0] = '\0';
    add_color_filter(info, filters, size);
    if (settings->deinterlace_all || (settings->deinterlace && info->interlaced)) {
        add_filter(filters, size, "bwdif=mode=send_frame:deint=%s",
                   settings->deinterlace_all ? "all" : "interlaced");
    }
    if (settings->rate_mode == RATE_CONSTANT || limits_frame_rate(settings, info)) {
        add_filter(filters, size, "fps=%.6f", output_frame_rate(settings, info));
    }

    if (settings->crop_mode == CROP_CUSTOM) {
        memcpy(crop, settings->crop, sizeof(crop));
    } else if (settings->crop_mode != CROP_NONE && info->duration > 0) {
        detect_crop(source, info, settings->crop_mode == CROP_LOOSE, crop);
    }
    plan_picture(settings, info, crop, picture);
    cropped_width = info->width - crop[2] - crop[3];
    cropped_height = info->height - crop[0] - crop[1];
    if (cropped_width != info->width || cropped_height != info->height) {
        add_filter(filters, size, "crop=%d:%d:%d:%d", cropped_width, cropped_height, crop[2], crop[0]);
    }
    if (picture->width != cropped_width || picture->height != cropped_height) {
        /* scale also adjusts the pixel aspect ratio, so the shape stays exact. */
        add_filter(filters, size, "scale=%d:%d:flags=lanczos+accurate_rnd", picture->width,
                   picture->height);
    }
    if (settings->square_pixels && info->pixel_aspect != 1) add_filter(filters, size, "setsar=1");
}

/* ---- video encoder -------------------------------------------------------- */

/*
 * An H.264 level also limits the bit rate. ffmpeg's -level only writes the
 * number into the file; HandBrake applies the limits as well.
 */
static int h264_level_limits(const EncodeSettings *settings, int *rate, int *buffer)
{
    static const struct { const char *name; int rate; int buffer; } levels[] = {
        {"1.0", 64, 175}, {"1b", 128, 350}, {"1.1", 192, 500}, {"1.2", 384, 1000},
        {"1.3", 768, 2000}, {"2.0", 2000, 2000}, {"2.1", 4000, 4000}, {"2.2", 4000, 4000},
        {"3.0", 10000, 10000}, {"3.1", 14000, 14000}, {"3.2", 20000, 20000},
        {"4.0", 20000, 25000}, {"4.1", 50000, 62500}, {"4.2", 50000, 62500},
        {"5.0", 135000, 135000}, {"5.1", 240000, 240000}, {"5.2", 240000, 240000},
        {"6.0", 240000, 240000}, {"6.1", 480000, 480000}, {"6.2", 800000, 800000},
    };
    /* High profile may use 1.25 times as much, High 10 three times; ultrafast stays below High. */
    int quarters = strcmp(settings->encoder, "x264_10bit") == 0 ? 12 :
                   strcasecmp(settings->profile, "baseline") == 0 ||
                   strcasecmp(settings->profile, "main") == 0 ||
                   strcasecmp(settings->speed, "ultrafast") == 0 ? 4 : 5;
    size_t i;

    for (i = 0; i < sizeof(levels) / sizeof(levels[0]); i++) {
        if (strcmp(settings->level, levels[i].name) == 0) {
            *rate = levels[i].rate * quarters / 4;
            *buffer = levels[i].buffer * quarters / 4;
            return 0;
        }
    }
    return -1;
}

static void add_video_encoder(ArgList *command, const EncodeSettings *settings,
                              const FfmpegBuild *build, const MediaInfo *info, int hw_frames)
{
    const char *encoder = ffmpeg_video_encoder(settings->encoder);
    int videotoolbox = strncmp(settings->encoder, "vt_", 3) == 0;
    int ten_bit = strstr(settings->encoder, "10bit") != NULL;
    int twelve_bit = strstr(settings->encoder, "12bit") != NULL;
    int hevc = strstr(settings->encoder, "265") != NULL;
    int rounded_rate = (int)(output_frame_rate(settings, info) + 0.5);
    double quality = constant_quality(settings);

    arg_list_add(command, "-c:v");
    arg_list_add(command, encoder);
    if (videotoolbox) {
        /* hw_frames stay on the media engine, which already holds them in the right format. */
        if (!hw_frames) {
            arg_list_add(command, "-pix_fmt");
            arg_list_add(command, ten_bit ? "p010le" : "nv12");
        }
        arg_list_add(command, "-profile:v");
        arg_list_add(command, settings->profile[0] != '\0' ? settings->profile : ten_bit ? "main10" : "main");
        if (!hevc && settings->level[0] != '\0') {
            arg_list_add(command, "-level:v");
            arg_list_add(command, settings->level);
        }
        if (quality >= 0) {
            arg_list_add(command, "-q:v");
            arg_list_addf(command, "%g", quality);
        }
        if (strcasecmp(settings->speed, "speed") == 0 && build->has_prio_speed) {
            arg_list_add(command, "-prio_speed");
            arg_list_add(command, "1");
        }
        /* ffmpeg turns B-frames off unless asked; HandBrake leaves them on. */
        arg_list_add(command, "-bf");
        arg_list_add(command, "2");
        arg_list_add(command, "-g");
        arg_list_addf(command, "%d", rounded_rate * 10 + 1);
    } else {
        arg_list_add(command, "-pix_fmt");
        arg_list_add(command, twelve_bit ? "yuv420p12le" : ten_bit ? "yuv420p10le" : "yuv420p");
        if (settings->speed[0] != '\0') {
            arg_list_add(command, "-preset");
            arg_list_add(command, settings->speed);
        }
        if (quality >= 0) {
            arg_list_add(command, "-crf");
            arg_list_addf(command, "%g", quality);
        }
        arg_list_add(command, "-g");
        arg_list_addf(command, "%d", rounded_rate * 10);
        if (strcmp(encoder, "libsvtav1") == 0) {
            const char *tune = strstr(settings->tune, "ssim") != NULL ? "2" :
                               strstr(settings->tune, "psnr") != NULL ? "1" : "0";
            arg_list_add(command, "-svtav1-params");
            arg_list_addf(command, "tune=%s%s%s%s", tune,
                          strstr(settings->tune, "fastdecode") != NULL ? ":fast-decode=1" : "",
                          settings->options[0] == '\0' ? "" : ":", settings->options);
        } else {
            char extra[128] = "";
            int rate;
            int buffer;

            arg_list_add(command, "-keyint_min");
            arg_list_addf(command, "%d", rounded_rate);
            if (settings->tune[0] != '\0') {
                arg_list_add(command, "-tune");
                arg_list_add(command, settings->tune);
            }
            if (settings->profile[0] != '\0') {
                arg_list_add(command, "-profile:v");
                arg_list_add(command, settings->profile);
            }
            if (hevc) {
                snprintf(extra, sizeof(extra), "log-level=error%s%s",
                         settings->level[0] == '\0' ? "" : ":level-idc=", settings->level);
            } else if (settings->level[0] != '\0') {
                arg_list_add(command, "-level:v");
                arg_list_add(command, settings->level);
                if (h264_level_limits(settings, &rate, &buffer) == 0 &&
                    strstr(settings->options, "vbv-") == NULL) {
                    snprintf(extra, sizeof(extra), "vbv-maxrate=%d:vbv-bufsize=%d", rate, buffer);
                }
            }
            if (extra[0] != '\0' || settings->options[0] != '\0') {
                arg_list_add(command, hevc ? "-x265-params" : "-x264-params");
                arg_list_addf(command, "%s%s%s", extra,
                              extra[0] != '\0' && settings->options[0] != '\0' ? ":" : "",
                              settings->options);
            }
        }
    }
    if (quality < 0) {
        arg_list_add(command, "-b:v");
        arg_list_addf(command, "%dk", settings->bitrate);
    }
    /* Apple players only open HEVC in MP4 under this name. */
    if (hevc && !settings->matroska) {
        arg_list_add(command, "-tag:v");
        arg_list_add(command, "hvc1");
    }
}

/* ---- audio ---------------------------------------------------------------- */

typedef struct {
    const char *encoder;    /* ffmpeg's name; NULL: leave the track out */
    const char *arguments[5];
    int max_channels;
    int low;                /* kbit/s allowed per channel, or in total when total is set */
    int high;
    int total;
} AudioEncoder;

/* HandBrake's audio encoder names and bit rate limits (at 44.1 and 48 kHz). */
static AudioEncoder find_audio_encoder(const char *name, const FfmpegBuild *build, int matroska)
{
    AudioEncoder aac = {"aac", {NULL}, 8, 32, 256, 0};
    AudioEncoder apple = {"aac_at", {"-aac_at_mode", "cvbr", "-aac_at_quality", "0", NULL}, 8, 32, 160, 0};
    AudioEncoder ac3 = {"ac3", {NULL}, 6, 224, 640, 1};
    AudioEncoder eac3 = {"eac3", {NULL}, 6, 224, 6144, 1};
    AudioEncoder mp3 = {"libmp3lame", {NULL}, 2, 32, 320, 1};
    AudioEncoder opus = {"libopus", {NULL}, 8, 6, 256, 0};
    AudioEncoder flac = {"flac", {NULL}, 8, 0, 0, 0};
    AudioEncoder none = {NULL, {NULL}, 0, 0, 0, 0};
    AudioEncoder found = aac;

    if (strcasecmp(name, "none") == 0) return none;
    if (strcasecmp(name, "ca_aac") == 0) found = apple;
    else if (strcasecmp(name, "ac3") == 0) found = ac3;
    else if (strcasecmp(name, "eac3") == 0) found = eac3;
    else if (strcasecmp(name, "mp3") == 0) found = mp3;
    else if (strcasecmp(name, "opus") == 0) found = opus;
    else if (strncasecmp(name, "flac", 4) == 0 && matroska) found = flac;
    /* Everything else, HE-AAC included, becomes plain AAC from the encoder that is there. */
    return ffmpeg_has_encoder(build, found.encoder) ? found : aac;
}

/* The codec a "copy:..." name passes through, in ffprobe's spelling. */
static int track_matches(const MediaTrack *track, const char *codec)
{
    if (strcasecmp(codec, "dtshd") == 0) {
        return strcmp(track->codec, "dts") == 0 && strncmp(track->profile, "DTS-HD", 6) == 0;
    }
    if (strcasecmp(codec, "dts") == 0) {
        return strcmp(track->codec, "dts") == 0 && strncmp(track->profile, "DTS-HD", 6) != 0;
    }
    return strcasecmp(track->codec, codec) == 0;
}

static int may_copy(const EncodeSettings *settings, const AudioTarget *target, const MediaTrack *track)
{
    static const char *const mp4_codecs = "aac,ac3,eac3,dts,truehd,mp3,opus";
    const char *copy = settings->audio_copy;

    if (strncasecmp(target->encoder, "copy", 4) != 0) return 0;
    if (!settings->matroska && !name_in_list(track->codec, mp4_codecs)) return 0;
    if (target->encoder[4] == ':') return track_matches(track, target->encoder + 5);
    while (*copy != '\0') {
        char codec[16];
        size_t length = strcspn(copy, ",");
        if (length < sizeof(codec)) {
            memcpy(codec, copy, length);
            codec[length] = '\0';
            if (track_matches(track, codec)) return 1;
        }
        copy += length;
        if (*copy == ',') copy++;
    }
    return 0;
}

/*
 * Seconds of an AAC track that hold no sound: every frame lasts equally long,
 * so a track that claims more than its frames add up to has gaps between
 * them. 0 when there are none or the file does not count its frames, which
 * only MP4 and MOV files do.
 */
static double audio_gaps(const MediaTrack *track)
{
    int samples = strncmp(track->profile, "HE-AAC", 6) == 0 ? 2048 :
                  strcmp(track->profile, "LC") == 0 ? 1024 : 0;
    double gaps;

    if (strcmp(track->codec, "aac") != 0 || samples == 0 || track->sample_rate <= 0 ||
        track->frames <= 0) return 0;
    gaps = track->duration - track->frames * samples / track->sample_rate;
    return gaps >= SMALLEST_AUDIO_GAP ? gaps : 0;
}

/* The longest audio_gaps() of the tracks these settings copy instead of encoding. */
double copied_audio_gaps(const EncodeSettings *settings, const MediaInfo *info)
{
    double longest = 0;
    int i;
    int j;

    for (i = 0; i < info->audio_count; i++) {
        double gaps = audio_gaps(&info->audio[i]);
        for (j = 0; j < settings->audio_count; j++) {
            if (gaps > longest && may_copy(settings, &settings->audio[j], &info->audio[i])) longest = gaps;
        }
    }
    return longest;
}

/* The encoder when a track cannot be copied: the same codec if there is one. */
static const char *encoder_instead_of_copy(const EncodeSettings *settings, const char *encoder)
{
    if (strncasecmp(encoder, "copy", 4) != 0) return encoder;
    if (strcasecmp(encoder, "copy:aac") == 0) {
#if defined(__APPLE__)
        return "ca_aac";
#else
        return "av_aac";
#endif
    }
    if (strcasecmp(encoder, "copy:ac3") == 0 || strcasecmp(encoder, "copy:eac3") == 0 ||
        strcasecmp(encoder, "copy:mp3") == 0) return encoder + 5;
    if (strcasecmp(encoder, "copy:flac") == 0) return "flac24";
    return settings->audio_fallback;
}

static int output_channels(const char *mixdown, int source_channels, int max_channels)
{
    int wanted = strcasecmp(mixdown, "mono") == 0 ? 1 :
                 strcasecmp(mixdown, "stereo") == 0 || strncasecmp(mixdown, "dpl", 3) == 0 ? 2 :
                 strcasecmp(mixdown, "5point1") == 0 ? 6 :
                 strcasecmp(mixdown, "6point1") == 0 ? 7 : 8;
    /* HandBrake makes 5.1 of anything between stereo and 6.1. */
    int available = source_channels <= 2 ? source_channels :
                    source_channels <= 6 ? 6 : source_channels == 7 ? 7 : 8;

    if (wanted > max_channels) wanted = max_channels;
    return available < wanted ? available : wanted;
}

/* The highest of HandBrake's bit rate steps that is not above the wanted one. */
static int output_bitrate(const AudioEncoder *encoder, int wanted, int channels, int sample_rate)
{
    static const int steps[] = {
        6, 12, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 576,
        640, 768, 960, 1152, 1344, 1536,
    };
    int full_channels = channels > 5 ? channels - 1 : channels; /* without the bass channel */
    int counted = strcmp(encoder->encoder, "aac_at") == 0 ? full_channels : channels;
    int low = encoder->total ? encoder->low : encoder->low * counted;
    int high = encoder->total ? encoder->high : encoder->high * counted;
    int result = steps[0];
    size_t i;

    if (encoder->high == 0) return 0;
    if (strcmp(encoder->encoder, "ac3") == 0 || strcmp(encoder->encoder, "eac3") == 0) {
        low = 224 * full_channels / 5;
    }
    if (strcmp(encoder->encoder, "aac_at") == 0 && channels == 1) high = 256;
    if (wanted <= 0) wanted = full_channels * 80;
    /* Low sample rates carry less: half below 32 kHz, a quarter below 16 kHz. */
    if (sample_rate > 0 && sample_rate < 32000) {
        int shift = sample_rate < 16000 ? 2 : 1;
        low >>= shift;
        high >>= shift;
        if (strcmp(encoder->encoder, "aac_at") == 0) high = full_channels * (sample_rate < 22050 ? 24 : 64);
    }
    if (wanted > high) wanted = high;
    if (wanted < low) wanted = low;
    for (i = 0; i < sizeof(steps) / sizeof(steps[0]); i++) {
        if (steps[i] <= wanted) result = steps[i];
    }
    return result;
}

static int output_sample_rate(const char *encoder, int wanted, int source)
{
    int rate = wanted > 0 ? wanted : source;
    if (strcmp(encoder, "libopus") == 0) return 48000;
    if (strcmp(encoder, "flac") == 0) return rate;
    if (rate > 48000 || rate <= 0) rate = 48000;
    if (rate < 32000 && (strcmp(encoder, "ac3") == 0 || strcmp(encoder, "eac3") == 0)) rate = 32000;
    return rate;
}

static int wanted_language(const MediaTrack *track, const char *languages)
{
    return languages[0] == '\0' || name_in_list(track->language, languages);
}

/* Kept even when the preset drops the other metadata. */
static void add_language(ArgList *command, char type, int number, const MediaTrack *track)
{
    if (track->language[0] == '\0') return;
    arg_list_addf(command, "-metadata:s:%c:%d", type, number);
    arg_list_addf(command, "language=%s", track->language);
}

/* Add one output track; returns the number of tracks added (0 or 1). */
static int add_audio_track(ArgList *command, const EncodeSettings *settings, const FfmpegBuild *build,
                           const AudioTarget *target, const MediaTrack *track, int number)
{
    AudioEncoder encoder;
    int channels;
    int bitrate;
    size_t i;

    if (may_copy(settings, target, track)) {
        arg_list_add(command, "-map");
        arg_list_addf(command, "0:%d", track->index);
        arg_list_addf(command, "-c:a:%d", number);
        arg_list_add(command, "copy");
        add_language(command, 'a', number, track);
        return 1;
    }
    encoder = find_audio_encoder(encoder_instead_of_copy(settings, target->encoder), build,
                                 settings->matroska);
    if (encoder.encoder == NULL) return 0;
    channels = output_channels(target->mixdown, track->channels, encoder.max_channels);
    arg_list_add(command, "-map");
    arg_list_addf(command, "0:%d", track->index);
    arg_list_addf(command, "-c:a:%d", number);
    arg_list_add(command, encoder.encoder);
    for (i = 0; encoder.arguments[i] != NULL; i += 2) {
        arg_list_addf(command, "%s:a:%d", encoder.arguments[i], number);
        arg_list_add(command, encoder.arguments[i + 1]);
    }
    arg_list_addf(command, "-ac:a:%d", number);
    arg_list_addf(command, "%d", channels);
    {
        int rate = output_sample_rate(encoder.encoder, target->sample_rate, track->sample_rate);
        if (rate != track->sample_rate && rate > 0) {
            arg_list_addf(command, "-ar:a:%d", number);
            arg_list_addf(command, "%d", rate);
        }
        bitrate = output_bitrate(&encoder, target->bitrate, channels, rate);
    }
    if (bitrate > 0) {
        arg_list_addf(command, "-b:a:%d", number);
        arg_list_addf(command, "%dk", bitrate);
    }
    /* Fill gaps and a late start with silence, so sound and picture stay together. */
    arg_list_addf(command, "-filter:a:%d", number);
    arg_list_addf(command, "aresample=async=1:first_pts=0%s",
                  channels == 2 && track->channels > 2 && strncasecmp(target->mixdown, "dpl", 3) == 0 ?
                  (strcasecmp(target->mixdown, "dpl1") == 0 ? ":matrix_encoding=dolby" :
                                                              ":matrix_encoding=dplii") : "");
    add_language(command, 'a', number, track);
    return 1;
}

static void add_audio(ArgList *command, const EncodeSettings *settings, const FfmpegBuild *build,
                      const MediaInfo *info, const char *source)
{
    const char *languages = settings->audio_languages;
    int number = 0;
    int used = 0;
    int i;

    if (settings->audio_selection == SELECT_NONE) return;
    /* Better a track in another language than none. */
    for (i = 0; i < info->audio_count; i++) {
        if (info->audio[i].channels > 0 && wanted_language(&info->audio[i], languages)) break;
    }
    if (i == info->audio_count) languages = "";
    for (i = 0; i < info->audio_count; i++) {
        const MediaTrack *track = &info->audio[i];
        int target;

        if (!wanted_language(track, languages)) continue;
        if (track->channels <= 0 || track->codec[0] == '\0' || strcmp(track->codec, "unknown") == 0) {
            /* For example the spatial audio track of an iPhone next to its stereo track. */
            log_message("WARNING", "Leaving out an audio track of '%s' that ffmpeg cannot read "
                        "(stream %d)", source, track->index);
            continue;
        }
        for (target = 0; target < settings->audio_count; target++) {
            if (used > 0 && target > 0 && settings->secondary_first_only) break;
            number += add_audio_track(command, settings, build, &settings->audio[target], track, number);
        }
        used++;
        if (settings->audio_selection == SELECT_FIRST) break;
    }
}

/* ---- subtitles ------------------------------------------------------------ */

static void add_subtitles(ArgList *command, const EncodeSettings *settings, const MediaInfo *info,
                          const char *source)
{
    static const char *const text_codecs = "subrip,srt,ass,ssa,mov_text,webvtt,text";
    int number = 0;
    int i;

    if (settings->subtitle_selection == SELECT_NONE) return;
    for (i = 0; i < info->subtitle_count; i++) {
        const MediaTrack *track = &info->subtitles[i];
        int text = name_in_list(track->codec, text_codecs);

        if (!wanted_language(track, settings->subtitle_languages)) continue;
        if (!text && (!settings->matroska || track->codec[0] == '\0')) {
            log_message("WARNING", "Leaving out a subtitle track of '%s': %s does not fit in MP4",
                        source, track->codec[0] == '\0' ? "this format" : track->codec);
            continue;
        }
        arg_list_add(command, "-map");
        arg_list_addf(command, "0:%d", track->index);
        arg_list_addf(command, "-c:s:%d", number);
        arg_list_add(command, !settings->matroska ? "mov_text" :
                     strcmp(track->codec, "mov_text") == 0 ? "srt" : "copy");
        add_language(command, 's', number, track);
        number++;
        if (settings->subtitle_selection == SELECT_FIRST) break;
    }
}

/* ---- the whole command ---------------------------------------------------- */

/* picture tells what the encoder gets. */
void build_ffmpeg_command(ArgList *command, const EncodeSettings *settings,
                          const FfmpegBuild *build, const MediaInfo *info,
                          const char *source, const char *output, int hw_decode,
                          Picture *picture)
{
    static const char *const start[] = {
        "ffmpeg", "-nostdin", "-hide_banner", "-v", "error", "-nostats", "-progress", "pipe:1", "-y", NULL
    };
    char filters[512];
    int hw_frames = 0;

    video_filters(settings, info, source, filters, sizeof(filters), picture);
    arg_list_add_all(command, start);
#if defined(__APPLE__)
    if (hw_decode) {
        arg_list_add(command, "-hwaccel");
        arg_list_add(command, "videotoolbox");
        /*
         * When the encoder takes the decoder's frames as they are, they never
         * leave the media engine. Filters, rotation and a change of bit depth
         * need them in memory.
         */
        hw_frames = strncmp(settings->encoder, "vt_", 3) == 0 && filters[0] == '\0' && !info->rotated &&
                    strcmp(info->pixel_format, strstr(settings->encoder, "10bit") != NULL ?
                           "yuv420p10le" : "yuv420p") == 0;
        if (hw_frames) {
            arg_list_add(command, "-hwaccel_output_format");
            arg_list_add(command, "videotoolbox_vld");
        }
    }
#else
    (void)hw_decode;
#endif
    arg_list_add_all(command, input_safety);
    arg_list_add(command, "-i");
    arg_list_addf(command, "file:%s", source);

    arg_list_add(command, "-map");
    arg_list_addf(command, "0:%d", info->video_index);
    if (filters[0] != '\0') {
        arg_list_add(command, "-filter:v");
        arg_list_add(command, filters);
    }
    add_video_encoder(command, settings, build, info, hw_frames);
    /*
     * Every frame keeps its own time, on HandBrake's clock. Without this ffmpeg
     * makes the frame rate constant for MP4, repeating a frame for every tick.
     */
    arg_list_add(command, "-enc_time_base:v");
    arg_list_add(command, "1:90000");
    arg_list_add(command, build->has_fps_mode ? "-fps_mode:v" : "-vsync");
    arg_list_add(command, "vfr");
    add_audio(command, settings, build, info, source);
    add_subtitles(command, settings, info, source);

    arg_list_add(command, "-map_metadata");
    arg_list_add(command, settings->metadata ? "0" : "-1");
    arg_list_add(command, "-map_chapters");
    arg_list_add(command, settings->chapters ? "0" : "-1");
    arg_list_add(command, "-max_muxing_queue_size");
    arg_list_add(command, "4096");
    if (settings->matroska) {
        arg_list_add(command, "-f");
        arg_list_add(command, "matroska");
    } else {
        if (settings->optimize) {
            arg_list_add(command, "-movflags");
            arg_list_add(command, "+faststart");
        }
        arg_list_add(command, "-f");
        arg_list_add(command, "mp4");
    }
    arg_list_addf(command, "file:%s", output);
}
