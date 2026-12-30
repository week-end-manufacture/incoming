/*
 * Included first by every source file: the feature macros must come before any
 * system header. Also holds the types shared by the whole program.
 */
#ifndef INCOMING_COMMON_H
#define INCOMING_COMMON_H

#if defined(__linux__)
#define _GNU_SOURCE
#elif defined(__APPLE__)
#define _DARWIN_C_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <poll.h>
#include <time.h>
#include <unistd.h>
#include <sys/wait.h>
#if defined(__APPLE__)
#include <copyfile.h>
#include <sys/sysctl.h>
#elif defined(__linux__)
#include <sched.h>
#include <sys/syscall.h>
#ifndef RENAME_NOREPLACE
#define RENAME_NOREPLACE 1 /* <linux/fs.h>; older musl headers lack it */
#endif
#endif

#define MAX_PATH_LEN 4096
#define MAX_VIDEO_JOBS 16
#define MAX_ARCHIVE_DEPTH 3

typedef enum { KIND_VIDEO, KIND_IMAGE, KIND_ARCHIVE, KIND_OTHER } Kind;
typedef enum { STATE_INCOMING, STATE_OUTGOING, STATE_UNZIPPED, STATE_DELETED, STATE_DUMMY } State;

/* What was written for an image or video: its conversion, or the source itself. */
typedef enum { OUTPUT_CONVERTED, OUTPUT_KEPT_ORIGINAL, OUTPUT_COPIED } OutputKind;

typedef struct {
    char *src_dir;
    char *dst_dir;
    char *name;
    char *extension;
    char *src_path;
    char *dst_path;
    Kind kind;
    State state;
    off_t incoming_size;
    off_t outgoing_size;
    double processing_seconds;
    int outgoing_completed;
    OutputKind output;
    char *change;        /* what the conversion of an image or video changed, for the report, or NULL */
    char *problem;       /* the first error met while handling it, for the report, or NULL */
    int archive_depth;
} Item;

typedef struct {
    Item *items;
    size_t count;
    size_t capacity;
} ItemList;

typedef enum { ENGINE_HANDBRAKE, ENGINE_FFMPEG } EngineChoice; /* the first is the default */

typedef struct {
    char src_dir[MAX_PATH_LEN];
    char dst_dir[MAX_PATH_LEN];
    char defaults_dir[MAX_PATH_LEN]; /* installed settings used without a settings.json; or empty */
    char default_preset[MAX_PATH_LEN];
    char handbrake_preset[MAX_PATH_LEN];
    char encode_settings[MAX_PATH_LEN]; /* preset with "ffmpeg" settings; empty: none */
    char log_filename[MAX_PATH_LEN];
    char custom_log_file_path[MAX_PATH_LEN];
    char image_ext[MAX_PATH_LEN];
    char video_ext[MAX_PATH_LEN];
    char output_image_ext[32];
    char output_video_ext[32];
    int image_enabled;
    int video_enabled;
    int archive_enabled;
    int output_quality;
    int remove_all_exif;
    int remove_gps_exif;
    EngineChoice video_engine; /* video_process.video_engine or --video_engine */
    int hw_decode;       /* decode on the media engine (macOS) */
    char handbrake_encoder[64];      /* the preset's VideoEncoder, e.g. "vt_h265" */
    char handbrake_preset_name[256]; /* set when HandBrakeCLI must be told which preset to use */
    const char *encoder_fallback; /* software encoder used instead of VideoToolbox, or NULL */
    char video_parallel_mode[16];
    int video_jobs;
    int video_encode_engines;
    int video_jobs_per_engine;
    int video_max_jobs;
    int process_hidden;
    int keep_original_if_larger;
    int create_log_dst_dir;
    int image_jobs;          /* 0: auto */
    int image_single_thread; /* set while images convert in parallel */
} Config;

#endif
