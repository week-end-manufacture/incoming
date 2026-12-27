#include "common.h"
#include "exif.h"

#define SEGMENT_MAX 65535

static unsigned int read_number(const unsigned char *data, int size, int big_endian)
{
    unsigned int value = 0;
    int i;

    for (i = 0; i < size; i++) value = value << 8 | data[big_endian ? i : size - 1 - i];
    return value;
}

/* Say in the EXIF data that the picture is upright, as every converted one is. */
static void set_upright(unsigned char *exif, size_t length)
{
    int big_endian = exif[0] == 'M';
    size_t directory = read_number(exif + 4, 4, big_endian);
    size_t entries;
    size_t i;

    if (directory > length - 2) return;
    entries = read_number(exif + directory, 2, big_endian);
    for (i = 0; i < entries && directory + 2 + (i + 1) * 12 <= length; i++) {
        unsigned char *entry = exif + directory + 2 + i * 12;
        if (read_number(entry, 2, big_endian) != 0x0112 || read_number(entry + 2, 2, big_endian) != 3) continue;
        entry[8] = big_endian ? 0 : 1;
        entry[9] = big_endian ? 1 : 0;
    }
}

/*
 * ImageMagick 6, and 7 up to some version, reads the EXIF data of HEIC, AVIF
 * and WebP files but writes it to a JPEG without the "Exif" in front. No
 * program finds it there: the date and camera seem lost, and exiftool cannot
 * remove the location. Add the missing part. Returns -1 when the file could
 * not be read or written; a file with nothing to repair is left alone.
 */
int repair_jpeg_exif(const char *path)
{
    static const unsigned char name[6] = {'E', 'x', 'i', 'f', 0, 0};
    unsigned char *data = NULL;
    struct stat info;
    size_t size;
    size_t position = 2;
    FILE *file = fopen(path, "r+b");
    int result = -1;

    if (file == NULL) return -1;
    if (fstat(fileno(file), &info) != 0) goto done;
    if (info.st_size < 4) {
        result = 0;
        goto done;
    }
    size = (size_t)info.st_size;
    /* The new part goes in the middle, so there is room for it at the end. */
    data = malloc(size + sizeof(name));
    if (data == NULL || fread(data, 1, size, file) != size) goto done;
    result = 0;
    if (data[0] != 0xFF || data[1] != 0xD8) goto done;
    /* The segments before the picture itself, which starts with FF DA. */
    while (position + 4 <= size && data[position] == 0xFF && data[position + 1] != 0xDA) {
        size_t length = read_number(data + position + 2, 2, 1); /* with its own two bytes */
        unsigned char *content = data + position + 4;

        if (length < 2 || length > size - position - 2) break;
        if (data[position + 1] == 0xE1 && length >= 2 + 14 &&
            (memcmp(content, "MM\0*", 4) == 0 || memcmp(content, "II*\0", 4) == 0) &&
            length + sizeof(name) <= SEGMENT_MAX) {
            size_t start = position + 4;
            set_upright(content, length - 2);
            memmove(content + sizeof(name), content, size - start);
            memcpy(content, name, sizeof(name));
            length += sizeof(name);
            data[position + 2] = (unsigned char)(length >> 8);
            data[position + 3] = (unsigned char)(length & 0xFF);
            size += sizeof(name);
            if (fseek(file, (long)position, SEEK_SET) != 0 ||
                fwrite(data + position, 1, size - position, file) != size - position) result = -1;
            break;
        }
        position += 2 + length;
    }
done:
    free(data);
    if (fclose(file) != 0) result = -1;
    return result;
}
