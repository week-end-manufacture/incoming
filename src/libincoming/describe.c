#include "common.h"
#include "describe.h"
#include "files.h"
#include "paths.h"

/* Add a field to a line of fields separated by " | ". */
static void add_field(char *line, size_t size, const char *format, ...)
    __attribute__((format(printf, 3, 4)));

static void add_field(char *line, size_t size, const char *format, ...)
{
    size_t used = strlen(line);
    va_list args;

    if (used > 0 && used + 3 < size) {
        memcpy(line + used, " | ", 4);
        used += 3;
    }
    va_start(args, format);
    vsnprintf(line + used, size - used, format, args);
    va_end(args);
}

/* ---- names and numbers ---------------------------------------------------- */

/* The usual name of a format, from ffprobe's codec name or HandBrake's encoder name. */
static const char *format_name(const char *name)
{
    static const char *const names[][2] = {
        {"264", "H.264"}, {"265", "H.265"}, {"hevc", "H.265"}, {"av1", "AV1"},
        {"vp9", "VP9"}, {"VP9", "VP9"}, {"vp8", "VP8"}, {"VP8", "VP8"},
        {"msmpeg4", "MS MPEG-4"}, {"mpeg4", "MPEG-4"}, {"mpeg2", "MPEG-2"}, {"mpeg1", "MPEG-1"},
        {"prores", "ProRes"}, {"mjpeg", "Motion JPEG"}, {"vc1", "VC-1"}, {"wmv", "WMV"},
        {"theora", "Theora"}, {"dvvideo", "DV"},
    };
    size_t i;

    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strstr(name, names[i][0]) != NULL) return names[i][1];
    }
    return name;
}

/* "yuv420p10le" and "p010le" hold 10 bits per color; names without "le" or "be" hold 8. */
static int pixel_format_bits(const char *pixel_format)
{
    size_t length = strlen(pixel_format);
    const char *end;
    int bits;

    if (length < 4) return 8;
    end = pixel_format + length - 2;
    if (strcmp(end, "le") != 0 && strcmp(end, "be") != 0) return 8;
    if (end[-1] < '0' || end[-1] > '9') return 8;
    bits = end[-1] - '0' + (end[-2] >= '0' && end[-2] <= '9' ? (end[-2] - '0') * 10 : 0);
    return bits >= 9 && bits <= 16 ? bits : 8;
}

/* "H.265", or "H.265 10-bit" when it is more than the usual 8. */
static void format_codec(const char *name, int bits, char *out, size_t out_size)
{
    if (bits > 8) snprintf(out, out_size, "%.31s %d-bit", format_name(name), bits);
    else snprintf(out, out_size, "%.31s", format_name(name));
}

static void format_media_codec(const MediaInfo *info, char *out, size_t out_size)
{
    format_codec(info->codec, pixel_format_bits(info->pixel_format), out, out_size);
}

static void format_target_codec(const EncodeSettings *settings, char *out, size_t out_size)
{
    format_codec(settings->encoder, strstr(settings->encoder, "12bit") != NULL ? 12 :
                 strstr(settings->encoder, "10bit") != NULL ? 10 : 8, out, out_size);
}

/* 59.94, 30, 23.98 */
static void format_frame_rate(double rate, char *out, size_t out_size)
{
    size_t length;

    snprintf(out, out_size, "%.2f", rate);
    length = strlen(out);
    while (length > 0 && out[length - 1] == '0') out[--length] = '\0';
    if (length > 0 && out[length - 1] == '.') out[--length] = '\0';
}

/* The whole file's bits per second, which is what its size comes from; 0: unknown. */
static double bit_rate(const MediaInfo *info, off_t size)
{
    return info->duration > 0 && size > 0 ? (double)size * 8 / info->duration : 0;
}

static const char *bit_rate_unit(double rate)
{
    return rate >= 999500 ? "Mbps" : "kbps";
}

static void format_bit_rate(double rate, char *out, size_t out_size)
{
    if (rate >= 999500) snprintf(out, out_size, "%.1f", rate / 1000000);
    else snprintf(out, out_size, "%.0f", rate / 1000);
}

/* Rounded; no "-0%", and nothing but an empty file is "-100%". */
long long size_change_percent(off_t before, off_t after)
{
    double change;

    if (before <= 0) return 0;
    change = 100.0 * ((double)after - (double)before) / (double)before;
    if (change < -99 && after > 0) return -99;
    return (long long)(change < 0 ? change - 0.5 : change + 0.5);
}

/* "3.15 GB -> 1.18 GB (-63%)" */
void describe_size_change(off_t before, off_t after, char *out, size_t out_size)
{
    char old_size[32];
    char new_size[32];
    long long change = size_change_percent(before, after);

    format_size(before, old_size, sizeof(old_size));
    format_size(after, new_size, sizeof(new_size));
    if (before <= 0) snprintf(out, out_size, "%s -> %s", old_size, new_size);
    else snprintf(out, out_size, change == 0 ? "%s -> %s (%lld%%)" : "%s -> %s (%+lld%%)",
                  old_size, new_size, change);
}

/* ---- the lines ------------------------------------------------------------ */

static void add_quality(const EncodeSettings *settings, char *out, size_t out_size)
{
    double quality = constant_quality(settings);

    if (quality < 0) {
        char rate[32];
        format_bit_rate(settings->bitrate * 1000.0, rate, sizeof(rate));
        add_field(out, out_size, "average %s %s", rate, bit_rate_unit(settings->bitrate * 1000.0));
    } else if (strncmp(settings->encoder, "x26", 3) == 0 || strncmp(settings->encoder, "svt_", 4) == 0) {
        /* Lower is better there, unlike for the hardware encoders. */
        add_field(out, out_size, "CRF %g", quality);
    } else {
        add_field(out, out_size, "quality %g", quality);
    }
}

void describe_encoding(const EncodeSettings *settings, char *out, size_t out_size)
{
    char codec[64];

    out[0] = '\0';
    format_target_codec(settings, codec, sizeof(codec));
    add_field(out, out_size, "%s", codec);
    add_quality(settings, out, out_size);
}

void describe_source(const MediaInfo *source, off_t size, char *out, size_t out_size)
{
    char text[64];
    double rate = bit_rate(source, size);

    out[0] = '\0';
    if (source->width > 0) {
        format_media_codec(source, text, sizeof(text));
        if (text[0] != '\0') add_field(out, out_size, "%s", text);
        add_field(out, out_size, "%dx%d", source->width, source->height);
        if (!source->frame_rate_unknown) {
            format_frame_rate(source->frame_rate, text, sizeof(text));
            add_field(out, out_size, "%s fps", text);
        }
        if (rate > 0) {
            format_bit_rate(rate, text, sizeof(text));
            add_field(out, out_size, "%s %s", text, bit_rate_unit(rate));
        }
    }
    format_size(size, text, sizeof(text));
    add_field(out, out_size, "%s", text);
}

/* What ffmpeg is told to make; the picture is exactly the one it encodes. */
void describe_target(const EncodeSettings *settings, const MediaInfo *source, const Picture *picture,
                     char *out, size_t out_size)
{
    char text[64];

    out[0] = '\0';
    format_target_codec(settings, text, sizeof(text));
    add_field(out, out_size, "%s", text);
    add_field(out, out_size, "%dx%d", picture->width, picture->height);
    if (!source->frame_rate_unknown || settings->rate_mode == RATE_CONSTANT) {
        format_frame_rate(picture->frame_rate, text, sizeof(text));
        add_field(out, out_size, "%s fps", text);
    }
    add_quality(settings, out, out_size);
}

/*
 * What HandBrake is told to make. It works out the picture itself, so where
 * the preset limits or crops it, the limit is shown and not a guess.
 */
void describe_handbrake_target(const EncodeSettings *settings, const MediaInfo *source,
                               char *out, size_t out_size)
{
    int known = source->width > 0;
    int width_limited = settings->max_width > 0 && (!known || source->width > settings->max_width);
    int height_limited = settings->max_height > 0 && (!known || source->height > settings->max_height);
    int finds_borders = settings->crop_mode == CROP_AUTO || settings->crop_mode == CROP_LOOSE;
    char text[64];

    out[0] = '\0';
    format_target_codec(settings, text, sizeof(text));
    add_field(out, out_size, "%s", text);

    if (settings->size_unknown) {
        add_field(out, out_size, "size set by the preset");
    } else if (width_limited && height_limited) {
        add_field(out, out_size, "max %dx%d", settings->max_width, settings->max_height);
    } else if (width_limited) {
        add_field(out, out_size, "max width %d", settings->max_width);
    } else if (height_limited) {
        add_field(out, out_size, "max height %d", settings->max_height);
    } else if (known) {
        Picture picture;
        expected_picture(settings, source, &picture);
        add_field(out, out_size, "%s%dx%d", finds_borders ? "max " : "", picture.width, picture.height);
    }
    if (finds_borders) add_field(out, out_size, "black borders cropped");

    /* With a variable rate HandBrake keeps the source's, whatever VideoFramerate says. */
    if (settings->frame_rate > 0 && settings->rate_mode == RATE_CONSTANT) {
        format_frame_rate(settings->frame_rate, text, sizeof(text));
        add_field(out, out_size, "%s fps", text);
    } else if (settings->frame_rate > 0 && settings->rate_mode == RATE_PEAK &&
               (!known || limits_frame_rate(settings, source))) {
        format_frame_rate(settings->frame_rate, text, sizeof(text));
        add_field(out, out_size, "max %s fps", text);
    } else if (known && !source->frame_rate_unknown) {
        format_frame_rate(source->frame_rate, text, sizeof(text));
        add_field(out, out_size, "%s fps", text);
    }
    add_quality(settings, out, out_size);
}

/* "H.264 -> H.265 | 3840x2160 | 60.1 -> 22.4 Mbps | 3.15 GB -> 1.18 GB (-63%)" */
void describe_result(const MediaInfo *source, off_t source_size, const MediaInfo *result,
                     off_t result_size, char *out, size_t out_size)
{
    char before[64];
    char after[64];

    out[0] = '\0';
    if (source->width > 0 && result->width > 0) {
        double old_rate = bit_rate(source, source_size);
        double new_rate = bit_rate(result, result_size);

        format_media_codec(source, before, sizeof(before));
        format_media_codec(result, after, sizeof(after));
        if (before[0] != '\0' && after[0] != '\0') add_field(out, out_size, "%s -> %s", before, after);

        if (source->width == result->width && source->height == result->height) {
            add_field(out, out_size, "%dx%d", result->width, result->height);
        } else {
            add_field(out, out_size, "%dx%d -> %dx%d", source->width, source->height,
                      result->width, result->height);
        }
        /* Averages differ a little when the source has a variable frame rate. */
        if (!source->frame_rate_unknown && !result->frame_rate_unknown &&
            (result->frame_rate < source->frame_rate * 0.99 ||
             result->frame_rate > source->frame_rate * 1.01)) {
            format_frame_rate(source->frame_rate, before, sizeof(before));
            format_frame_rate(result->frame_rate, after, sizeof(after));
            add_field(out, out_size, "%s -> %s fps", before, after);
        }
        if (old_rate > 0 && new_rate > 0) {
            const char *old_unit = bit_rate_unit(old_rate);
            const char *new_unit = bit_rate_unit(new_rate);
            int same_unit = strcmp(old_unit, new_unit) == 0;
            format_bit_rate(old_rate, before, sizeof(before));
            format_bit_rate(new_rate, after, sizeof(after));
            add_field(out, out_size, "%s%s%s -> %s %s", before, same_unit ? "" : " ",
                      same_unit ? "" : old_unit, after, new_unit);
        }
    }
    describe_size_change(source_size, result_size, before, sizeof(before));
    add_field(out, out_size, "%s", before);
}

static void add_kept_note(off_t converted_size, char *out, size_t out_size)
{
    char size[32];

    format_size(converted_size, size, sizeof(size));
    add_field(out, out_size, "original kept, converted it would be %s", size);
}

/* "H.264 | 1920x1080 | 30 fps | 2.0 Mbps | 2.38 MB | original kept, converted it would be 2.67 MB" */
void describe_kept_video(const MediaInfo *source, off_t source_size, off_t converted_size,
                         char *out, size_t out_size)
{
    describe_source(source, source_size, out, out_size);
    add_kept_note(converted_size, out, out_size);
}

/* ---- images --------------------------------------------------------------- */

/* The usual name of the format an extension stands for: ".jpg" is "JPEG". */
void image_format_name(const char *extension, char *out, size_t out_size)
{
    static const char *const names[][2] = {
        {"jpg", "JPEG"}, {"jpe", "JPEG"}, {"jfif", "JPEG"}, {"tif", "TIFF"}, {"webp", "WebP"},
    };
    size_t i;

    if (*extension == '.') extension++;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strcasecmp(extension, names[i][0]) == 0) {
            snprintf(out, out_size, "%s", names[i][1]);
            return;
        }
    }
    snprintf(out, out_size, "%.15s", *extension == '\0' ? "unknown" : extension);
    for (i = 0; out[i] != '\0'; i++) {
        if (out[i] >= 'a' && out[i] <= 'z') out[i] = (char)(out[i] - 'a' + 'A');
    }
}

/* "JPEG | quality 85"; formats without loss have no such quality. */
void describe_image_target(const char *extension, int quality, char *out, size_t out_size)
{
    static const char *const lossy[] = {"JPEG", "WebP", "HEIC", "HEIF", "AVIF"};
    char format[16];
    size_t i;

    image_format_name(extension, format, sizeof(format));
    out[0] = '\0';
    add_field(out, out_size, "%s", format);
    for (i = 0; i < sizeof(lossy) / sizeof(lossy[0]); i++) {
        if (strcmp(format, lossy[i]) == 0) add_field(out, out_size, "quality %d", quality);
    }
}

/* "PNG -> JPEG | 4032x3024 | 9.59 MB -> 3.06 MB (-68%)"; with several pages, the first one's sizes. */
void describe_image_result(const Item *item, const ImageSizes *sizes, size_t pages,
                           char *out, size_t out_size)
{
    char before[64];
    char after[64];

    out[0] = '\0';
    image_format_name(item->extension, before, sizeof(before));
    image_format_name(extension_of(item->dst_path), after, sizeof(after));
    add_field(out, out_size, "%s -> %s", before, after);
    if (pages > 1) add_field(out, out_size, "%zu pages", pages);
    if (sizes->source_width > 0 && sizes->result_width > 0) {
        if (sizes->source_width == sizes->result_width && sizes->source_height == sizes->result_height) {
            add_field(out, out_size, "%dx%d", sizes->result_width, sizes->result_height);
        } else {
            add_field(out, out_size, "%dx%d -> %dx%d", sizes->source_width, sizes->source_height,
                      sizes->result_width, sizes->result_height);
        }
    }
    describe_size_change(item->incoming_size, item->outgoing_size, before, sizeof(before));
    add_field(out, out_size, "%s", before);
}

/*
 * An image whose source was used. converted_size is what the conversion came
 * to: "JPEG | 800x600 | 14.48 KB | original kept, converted it would be 24.29 KB";
 * 0: there was none.
 */
void describe_unconverted_image(const Item *item, const ImageSizes *sizes, off_t converted_size,
                                char *out, size_t out_size)
{
    char text[32];

    out[0] = '\0';
    image_format_name(item->extension, text, sizeof(text));
    add_field(out, out_size, "%s", text);
    if (sizes->source_width > 0) add_field(out, out_size, "%dx%d", sizes->source_width, sizes->source_height);
    format_size(item->incoming_size, text, sizeof(text));
    add_field(out, out_size, "%s", text);
    if (converted_size > 0) add_kept_note(converted_size, out, out_size);
    else add_field(out, out_size, "copied as it is, not converted");
}
