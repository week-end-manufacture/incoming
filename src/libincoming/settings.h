/* Every setting of settings.json and the presets: where it is, what it accepts. */
#ifndef INCOMING_SETTINGS_H
#define INCOMING_SETTINGS_H

#include "common.h"
#include "json.h"

/* The files that are converted unless the preset says otherwise. */
#define DEFAULT_IMAGE_INPUTS "jpg,jpeg,png,bmp,tiff,tif,heic,heif,avif,webp"
#define DEFAULT_VIDEO_INPUTS "asf,avi,flv,mkv,mov,mp4,mpeg,ts,webm,wmv,m4v,mpg,mts,m2ts,vob,evo"
/* What the preset can choose from. */
#define IMAGE_TYPES "jpg,jpeg,png,webp,avif,heic,heif,tiff,tif,bmp,gif,jp2,jxl"
#define VIDEO_TYPES DEFAULT_VIDEO_INPUTS ",3gp,mxf,ogv"

/* Room for the text of any value. */
#define SETTING_SIZE MAX_PATH_LEN

typedef enum { FILE_SETTINGS, FILE_PRESET } SettingFile;

typedef enum {
    VALUE_BOOL,
    VALUE_INTEGER,
    VALUE_NUMBER,
    VALUE_CHOICE,    /* one of choices */
    VALUE_EXTENSION, /* one of choices, with or without the dot */
    VALUE_EXTENSION_LIST, /* some of choices, such as "jpg,png" */
    VALUE_FILENAME,
    VALUE_PATH,      /* a file or folder; relative to the working directory */
    VALUE_LOG_PATH,  /* a folder; relative to the home folder */
    VALUE_JSON_PATH  /* an existing JSON file; relative to the home folder */
} ValueType;

typedef struct {
    SettingFile file;
    const char *section;   /* object it is written to, e.g. "video_process.parallel_encoding" */
    const char *key;
    int only_in_section;   /* found nowhere else in the file */
    ValueType type;
    const char *choices;   /* "auto,fixed,off" */
    double low, high;
    const char *zero_name; /* what 0 means, accepted in its place; or NULL */
    const char *fallback;  /* used when the file does not say; "" is none */
    const char *help;
} Setting;

extern const Setting settings_table[];
extern const size_t settings_count;

const Setting *find_setting(const char *name);
const char *setting_group(const Setting *setting);
void setting_name(const Setting *setting, char *out, size_t out_size);
void setting_accepts(const Setting *setting, char *out, size_t out_size);
const JsonValue *setting_section(const Setting *setting, const JsonValue *root);
const JsonValue *setting_member(const Setting *setting, const JsonValue *root);
int parse_extension_list(const char *input, const char *choices, char *out, size_t out_size);
int read_setting(const Setting *setting, const JsonValue *value, char *out, size_t out_size);
int parse_setting(const Setting *setting, const char *input, char *out, size_t out_size,
                  char *error, size_t error_size);
char *setting_literal(const Setting *setting, const char *value);
void suggest_settings(const char *name);

#endif
