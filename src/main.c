/* incoming: the command-line program. Everything else is in libincoming/. */
#include "libincoming/common.h"
#include "libincoming/banner.h"
#include "libincoming/config.h"
#include "libincoming/files.h"
#include "libincoming/handbrake.h"
#include "libincoming/image.h"
#include "libincoming/items.h"
#include "libincoming/log.h"
#include "libincoming/paths.h"
#include "libincoming/process.h"
#include "libincoming/report.h"
#include "libincoming/video.h"
#include "libincoming/version.h"

static void print_version(void)
{
    printf("incoming version %s, built with C\n", INCOMING_VERSION);
    printf("Made by %s\n", INCOMING_VENDOR);
    printf("%s\n", INCOMING_HOMEPAGE);
}

static void print_usage(void)
{
    printf("incoming %s - convert images and videos, extract archives\n\n", INCOMING_VERSION);
    puts("Usage: incoming [options]");
    puts("  -i, --src_dir_path PATH  Source directory or file");
    puts("  -o, --dst_dir_path PATH  Destination directory");
    puts("  -p, --user_preset NAME   Preset in ~/.config/incoming/preset");
    puts("  -s, --settings            Open ~/.config/incoming");
    puts("  -d, --dummy               Create dummy files");
    puts("  -u, --unlink              Delete processed source files");
    puts("  -n, --dry-run             Show what would happen; change nothing");
    puts("  -j, --video_jobs N|auto   Videos converted at once (default: preset)");
    puts("  -J, --image_jobs N|auto   Images converted at once (default: preset, else auto)");
    puts("  -v, --version             Show version");
    puts("  -h, --help                Show this help");
    printf("\nMade by %s - %s\n", INCOMING_VENDOR, INCOMING_HOMEPAGE);
}

int main(int argc, char **argv)
{
    Config config;
    ItemList list = {0};
    int dummy = 0;
    int unlink_sources = 0;
    int open_settings = 0;
    int dry_run = 0;
    const char *user_preset = NULL;
    const char *video_jobs_option = NULL;
    const char *image_jobs_option = NULL;
    int i;
    struct stat source_info;
    char log_dir[MAX_PATH_LEN];
    char log_path[MAX_PATH_LEN];
    const char *home = getenv("HOME");
    const char *source_root = NULL;
    const char *log_filename;
    size_t failures = 0;
    char source_parent[MAX_PATH_LEN];
    const char *source_name = NULL;

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--version") == 0) {
            print_version();
            return 0;
        }
        if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) {
            print_usage();
            return 0;
        }
    }
    if (load_config(&config) != 0) return EXIT_FAILURE;
    if (home == NULL) return EXIT_FAILURE;
    if (config.custom_log_file_path[0] != '\0') {
        if (config.custom_log_file_path[0] == '/') {
            if (snprintf(log_dir, sizeof(log_dir), "%s", config.custom_log_file_path) >=
                (int)sizeof(log_dir)) {
                fprintf(stderr, "Custom log directory path is too long\n");
                return EXIT_FAILURE;
            }
        } else if (snprintf(log_dir, sizeof(log_dir), "%s/%s", home,
                            config.custom_log_file_path) >= (int)sizeof(log_dir)) {
            fprintf(stderr, "Custom log directory path is too long\n");
            return EXIT_FAILURE;
        }
    } else {
        if (snprintf(log_dir, sizeof(log_dir), "%s/.config/log", home) >= (int)sizeof(log_dir)) {
            fprintf(stderr, "Log directory path is too long\n");
            return EXIT_FAILURE;
        }
    }
    if (config.create_log_dst_dir && mkdir_p(log_dir) != 0) {
        fprintf(stderr, "Unable to create log directory '%s': %s\n", log_dir, strerror(errno));
        return EXIT_FAILURE;
    }
    log_filename = config.log_filename[0] == '\0' ? "ic_log.log" : config.log_filename;
    if (path_join(log_path, sizeof(log_path), log_dir, log_filename) != 0) {
        fprintf(stderr, "Log file path is too long\n");
        return EXIT_FAILURE;
    }
    log_file = open_log(log_path);
    if (log_file == NULL) {
        fprintf(stderr, "Unable to open log file '%s': %s\n", log_path, strerror(errno));
        return EXIT_FAILURE;
    }
    if (install_signal_handlers() != 0) {
        fclose(log_file);
        return EXIT_FAILURE;
    }
    {
        char preset_path[MAX_PATH_LEN];
        if (config.default_preset[0] == '/') {
            if (snprintf(preset_path, sizeof(preset_path), "%s", config.default_preset) >=
                (int)sizeof(preset_path)) {
                log_message("ERROR", "Default preset path is too long");
                fclose(log_file);
                return EXIT_FAILURE;
            }
        } else if (snprintf(preset_path, sizeof(preset_path), "%s/%s", home,
                            config.default_preset) >= (int)sizeof(preset_path)) {
            log_message("ERROR", "Default preset path is too long");
            fclose(log_file);
            return EXIT_FAILURE;
        }
        if (apply_preset_file(&config, preset_path) != 0) {
            fclose(log_file);
            return EXIT_FAILURE;
        }
    }
    for (i = 1; i < argc; i++) {
        if ((strcmp(argv[i], "-i") == 0 || strcmp(argv[i], "--src_dir_path") == 0) && i + 1 < argc) snprintf(config.src_dir, sizeof(config.src_dir), "%s", argv[++i]);
        else if ((strcmp(argv[i], "-o") == 0 || strcmp(argv[i], "--dst_dir_path") == 0) && i + 1 < argc) snprintf(config.dst_dir, sizeof(config.dst_dir), "%s", argv[++i]);
        else if ((strcmp(argv[i], "-p") == 0 || strcmp(argv[i], "--user_preset") == 0) && i + 1 < argc) user_preset = argv[++i];
        else if (strcmp(argv[i], "-d") == 0 || strcmp(argv[i], "--dummy") == 0) dummy = 1;
        else if (strcmp(argv[i], "-u") == 0 || strcmp(argv[i], "--unlink") == 0) unlink_sources = 1;
        else if (strcmp(argv[i], "-n") == 0 || strcmp(argv[i], "--dry-run") == 0) dry_run = 1;
        else if (strcmp(argv[i], "-s") == 0 || strcmp(argv[i], "--settings") == 0) open_settings = 1;
        else if ((strcmp(argv[i], "-j") == 0 || strcmp(argv[i], "--video_jobs") == 0) && i + 1 < argc) video_jobs_option = argv[++i];
        else if ((strcmp(argv[i], "-J") == 0 || strcmp(argv[i], "--image_jobs") == 0) && i + 1 < argc) image_jobs_option = argv[++i];
        else if (strcmp(argv[i], "-v") == 0 || strcmp(argv[i], "--version") == 0) { return 0; }
        else if (strcmp(argv[i], "-h") == 0 || strcmp(argv[i], "--help") == 0) { return 0; }
        else { print_usage(); return 2; }
    }
    print_banner();
    if (open_settings) {
        char settings_dir[MAX_PATH_LEN];
        int can_open = home != NULL;
#if defined(__APPLE__)
        char *open_args[] = {"open", NULL, NULL};
#else
        char *open_args[] = {"xdg-open", NULL, NULL};
        const char *display = getenv("DISPLAY");
        const char *wayland = getenv("WAYLAND_DISPLAY");
        /* Without a desktop (SSH, servers) xdg-open would start a text browser or fail. */
        if ((display == NULL || display[0] == '\0') && (wayland == NULL || wayland[0] == '\0')) can_open = 0;
#endif
        snprintf(settings_dir, sizeof(settings_dir), "%s/.config/incoming", home == NULL ? "." : home);
        open_args[1] = settings_dir;
        printf("Settings: %s\n", settings_dir);
        fflush(stdout);
        if (can_open && run_process(open_args) != 0) log_message("ERROR", "Unable to open settings directory");
        return 0;
    }
    trim_trailing_slash(config.src_dir);
    trim_trailing_slash(config.dst_dir);
    if (config.src_dir[0] == '\0') {
        log_message("ERROR", "No input given: pass -i PATH or set src_dir_path in settings.json");
        fclose(log_file);
        return 2;
    }
    /* With no output given, use "[IC]<input>" next to the input, as for output == input. */
    if (config.dst_dir[0] == '\0' || strcmp(config.src_dir, config.dst_dir) == 0) {
        char parent[MAX_PATH_LEN];
        char *base;
        snprintf(parent, sizeof(parent), "%s", config.src_dir);
        base = strrchr(parent, '/');
        if (base != NULL) {
            *base = '\0';
            if (snprintf(config.dst_dir, sizeof(config.dst_dir), "%s/[IC]%s", parent, base + 1) >=
                (int)sizeof(config.dst_dir)) {
                log_message("ERROR", "Destination path is too long");
                fclose(log_file);
                return EXIT_FAILURE;
            }
        } else if (snprintf(config.dst_dir, sizeof(config.dst_dir), "[IC]%s", parent) >=
                   (int)sizeof(config.dst_dir)) {
            log_message("ERROR", "Destination path is too long");
            fclose(log_file);
            return EXIT_FAILURE;
        }
    }
    if (stat(config.src_dir, &source_info) != 0) {
        log_message("ERROR", "Unable to access source path '%s': %s",
                    config.src_dir, strerror(errno));
        fclose(log_file);
        return EXIT_FAILURE;
    }
    if (!S_ISREG(source_info.st_mode) && !S_ISDIR(source_info.st_mode)) {
        log_message("ERROR", "Source path is neither a regular file nor a directory: '%s'",
                    config.src_dir);
        fclose(log_file);
        return EXIT_FAILURE;
    }
    if (S_ISDIR(source_info.st_mode)) {
        source_root = config.src_dir;
    }
    if (!dry_run && mkdir_p(config.dst_dir) != 0) {
        log_message("ERROR", "Unable to create destination '%s': %s",
                    config.dst_dir, strerror(errno));
        fclose(log_file);
        return EXIT_FAILURE;
    }
    {
        struct stat destination_info;
        if (stat(config.dst_dir, &destination_info) == 0) {
            if (source_root != NULL && destination_info.st_dev == source_info.st_dev &&
                destination_info.st_ino == source_info.st_ino) {
                log_message("ERROR", "Source and destination are the same directory: '%s'",
                            config.src_dir);
                fclose(log_file);
                return EXIT_FAILURE;
            }
            /* Never feed earlier outputs back in when the destination is inside the source. */
            excluded_dir_dev = destination_info.st_dev;
            excluded_dir_ino = destination_info.st_ino;
            excluded_dir_set = 1;
        }
    }
    if (user_preset != NULL) {
        if (snprintf(config.default_preset, sizeof(config.default_preset),
                     "%s/.config/incoming/preset/%s.json", home, user_preset) >=
            (int)sizeof(config.default_preset)) {
            log_message("ERROR", "User preset path is too long");
            fclose(log_file);
            return EXIT_FAILURE;
        }
        if (apply_preset_file(&config, config.default_preset) != 0) {
            fclose(log_file);
            return EXIT_FAILURE;
        }
    }
    if (config.image_enabled && config.remove_gps_exif && !config.remove_all_exif &&
        !program_on_path("exiftool")) {
        /* Never write a photo with its location when the user asked for it to go. */
        log_message("WARNING", "remove_only_gps_exif_data needs exiftool, which is not installed; "
                    "removing all EXIF data instead");
        config.remove_all_exif = 1;
    }
    if (video_jobs_option != NULL) {
        char *end = NULL;
        long requested;
        if (strcmp(video_jobs_option, "auto") == 0) {
            snprintf(config.video_parallel_mode, sizeof(config.video_parallel_mode), "auto");
        } else {
            errno = 0;
            requested = strtol(video_jobs_option, &end, 10);
            if (errno != 0 || end == video_jobs_option || *end != '\0' ||
                requested < 1 || requested > MAX_VIDEO_JOBS) {
                log_message("ERROR", "--video_jobs must be auto or 1-%d", MAX_VIDEO_JOBS);
                fclose(log_file);
                return 2;
            }
            snprintf(config.video_parallel_mode, sizeof(config.video_parallel_mode), "fixed");
            config.video_jobs = (int)requested;
            if (config.video_max_jobs < config.video_jobs) config.video_max_jobs = config.video_jobs;
        }
    }
    if (image_jobs_option != NULL) {
        char *end = NULL;
        long requested;
        if (strcmp(image_jobs_option, "auto") == 0) {
            config.image_jobs = 0;
        } else {
            errno = 0;
            requested = strtol(image_jobs_option, &end, 10);
            if (errno != 0 || end == image_jobs_option || *end != '\0' ||
                requested < 1 || requested > MAX_VIDEO_JOBS) {
                log_message("ERROR", "--image_jobs must be auto or 1-%d", MAX_VIDEO_JOBS);
                fclose(log_file);
                return 2;
            }
            config.image_jobs = (int)requested;
        }
    }
    config.use_handbrake = 1;
    if (config.handbrake_preset[0] != '/' && config.handbrake_preset[0] != '\0') {
        char preset_path[MAX_PATH_LEN];
        if (snprintf(preset_path, sizeof(preset_path), "%s/%s", home,
                     config.handbrake_preset) >= (int)sizeof(preset_path)) {
            log_message("ERROR", "HandBrake preset path is too long");
            fclose(log_file);
            return EXIT_FAILURE;
        }
        snprintf(config.handbrake_preset, sizeof(config.handbrake_preset), "%s", preset_path);
    }
#if !defined(__APPLE__)
    if (config.video_enabled && !dummy && config.handbrake_preset[0] != '\0' &&
        access(config.handbrake_preset, R_OK) == 0) {
        char encoder[64];
        read_handbrake_encoder(&config, encoder, sizeof(encoder));
        config.encoder_fallback = software_encoder_for(encoder);
    }
#endif
    print_process_start(&config, log_path);
    if (S_ISREG(source_info.st_mode)) {
        const char *slash = strrchr(config.src_dir, '/');
        if (slash == NULL) {
            snprintf(source_parent, sizeof(source_parent), ".");
            source_name = config.src_dir;
        } else {
            snprintf(source_parent, sizeof(source_parent), "%.*s",
                     slash == config.src_dir ? 1 : (int)(slash - config.src_dir), config.src_dir);
            source_name = slash + 1;
        }
    }
    build_item_list(&config, source_parent, source_name, source_root != NULL,
                    !dummy && !dry_run, &list, &failures);
    log_message("INFO", "Incoming list (%zu files)", list.count);
    for (i = 0; (size_t)i < list.count; i++) {
        log_file_only("INFO", "Incoming: '%s' (%lld bytes)",
                    list.items[i].src_path, (long long)list.items[i].incoming_size);
    }
    if (dry_run) {
        print_plan(&list, &config, unlink_sources);
        free_items(&list);
        path_set_free(&reserved_outputs);
        fclose(log_file);
        return failures > 0 ? EXIT_FAILURE : EXIT_SUCCESS;
    }
    {
        size_t image_count = 0;
        size_t image_index = 0;
        struct timespec image_started_at;

        if (get_monotonic_time(&image_started_at) != 0) {
            free_items(&list);
            if (log_file != NULL) fclose(log_file);
            return EXIT_FAILURE;
        }
        int image_jobs;
        char image_jobs_reason[128];

        for (i = 0; (size_t)i < list.count && !terminate_requested; i++) {
            if (list.items[i].kind == KIND_IMAGE) image_count++;
        }
        image_jobs = decide_image_jobs(&config, image_count, image_jobs_reason, sizeof(image_jobs_reason));
        if (dummy || !config.image_enabled) image_jobs = 1;
        if (image_count > 0) log_message("INFO", "Image jobs: %d (%s)", image_jobs, image_jobs_reason);
        if (image_jobs > 1 && !terminate_requested) {
            config.image_single_thread = 1;
            failures += run_image_pool(&list, &config, image_jobs, image_count, unlink_sources);
            config.image_single_thread = 0;
        }
        for (i = 0; (size_t)i < list.count && !terminate_requested && image_jobs == 1; i++) {
            Item *item = &list.items[i];
            struct timespec item_started_at;
            struct timespec item_completed_at;
            if (item->kind != KIND_IMAGE) continue;
            if (get_monotonic_time(&item_started_at) != 0) {
                free_items(&list);
                if (log_file != NULL) fclose(log_file);
                return EXIT_FAILURE;
            }
            if (dummy && item->state == STATE_INCOMING) {
                if (mkdir_p(item->dst_dir) == 0 &&
                    write_dummy_file(item->dst_path) == 0) {
                    item->state = STATE_DUMMY;
                }
            } else if (process_image(item, &config) != 0) {
                failures++;
            }
            if (item->outgoing_completed) {
                if (get_monotonic_time(&item_completed_at) != 0) {
                    free_items(&list);
                    if (log_file != NULL) fclose(log_file);
                    return EXIT_FAILURE;
                }
                item->processing_seconds = elapsed_seconds(&item_started_at, &item_completed_at);
            }
            image_index++;
            print_progressbar(image_index, image_count);
            if (unlink_source_if_requested(item, unlink_sources) != 0) failures++;
        }
        if (print_job_done(&image_started_at) != 0) {
            free_items(&list);
            if (log_file != NULL) fclose(log_file);
            return EXIT_FAILURE;
        }
    }
    {
        size_t video_count = 0;
        size_t video_index = 0;
        int video_jobs;
        char jobs_reason[256];

        for (i = 0; (size_t)i < list.count && !terminate_requested; i++) {
            if (list.items[i].kind == KIND_VIDEO) video_count++;
        }
        video_jobs = decide_video_jobs(&config, video_count, jobs_reason, sizeof(jobs_reason));
        if (dummy || !config.video_enabled || !config.use_handbrake) video_jobs = 1;
        printf("Video Process (total: %zu, jobs: %d)\n", video_count, video_jobs);
        log_message("INFO", "Video jobs: %d (%s)", video_jobs, jobs_reason);
        if (video_count > 0 && config.encoder_fallback != NULL) {
            log_message("WARNING", "The HandBrake preset's encoder works only on macOS; using %s "
                        "(set VideoEncoder in %s to choose another)",
                        config.encoder_fallback, config.handbrake_preset);
        }
        if (video_count > 0 && config.video_enabled && !dummy && !program_on_path("HandBrakeCLI")) {
            log_message("ERROR", "HandBrakeCLI is not installed, so videos cannot be converted");
        }
        for (i = 0; (size_t)i < list.count && !terminate_requested; i++) {
            Item *item = &list.items[i];
            struct timespec item_started_at;
            struct timespec item_completed_at;
            if (item->kind == KIND_IMAGE) continue;
            if (get_monotonic_time(&item_started_at) != 0) {
                free_items(&list);
                if (log_file != NULL) fclose(log_file);
                return EXIT_FAILURE;
            }
            if (dummy && item->state == STATE_INCOMING) {
                if (mkdir_p(item->dst_dir) == 0 &&
                    write_dummy_file(item->dst_path) == 0) {
                    item->state = STATE_DUMMY;
                }
            } else if (item->kind == KIND_VIDEO && video_jobs > 1) {
                continue; /* converted together below */
            } else if (item->kind == KIND_VIDEO) {
                video_index++;
                printf("\n[%zu/%zu] Encoding: %s\n", video_index, video_count, item->name);
                fflush(stdout);
                if (process_video(item, &config) != 0) failures++;
            } else if (item->kind == KIND_ARCHIVE && item->state == STATE_UNZIPPED) {
                /* Already extracted while building the list. */
            } else if (item->state == STATE_INCOMING) {
                /* Other files, and archives that were not extracted, are copied as they are. */
                char output_path[MAX_PATH_LEN];
                struct stat info;
                if (mkdir_p(item->dst_dir) != 0) {
                    log_message("ERROR", "Unable to create destination directory '%s': %s",
                                item->dst_dir, strerror(errno));
                    failures++;
                } else if (reserve_output_path(item->dst_path, output_path, sizeof(output_path)) != 0) {
                    log_message("ERROR", "Output path is too long for '%s'", item->src_path);
                    failures++;
                } else if (unlink_sources && move_file(item->src_path, output_path) == 0 &&
                           lstat(output_path, &info) == 0) {
                    /* Same volume: moved in place of copy + delete; nothing left to unlink. */
                    mark_outgoing(item, output_path, info.st_size);
                    item->state = STATE_DELETED;
                    printf("✓ Moved: %s\n", item->src_path);
                    fflush(stdout);
                    log_message("INFO", "Moved source file '%s' to '%s'", item->src_path, output_path);
                } else if (copy_file(item->src_path, output_path) == 0 &&
                           require_regular_file(output_path, "copied output", &info) == 0) {
                    mark_outgoing(item, output_path, info.st_size);
                } else {
                    failures++;
                }
            }
            if (item->outgoing_completed) {
                if (get_monotonic_time(&item_completed_at) != 0) {
                    free_items(&list);
                    if (log_file != NULL) fclose(log_file);
                    return EXIT_FAILURE;
                }
                item->processing_seconds = elapsed_seconds(&item_started_at, &item_completed_at);
            }
            if (unlink_source_if_requested(item, unlink_sources) != 0) failures++;
        }
        if (video_jobs > 1 && !terminate_requested) {
            failures += run_video_pool(&list, &config, video_jobs, video_count, unlink_sources);
        }
    }
    {
        size_t outgoing_count = 0;

        for (i = 0; (size_t)i < list.count; i++) {
            if (list.items[i].outgoing_completed) outgoing_count++;
        }
        log_message("INFO", "Outgoing list (%zu files)", outgoing_count);
        for (i = 0; (size_t)i < list.count; i++) {
            const Item *item = &list.items[i];
            if (!item->outgoing_completed) continue;
            log_file_only("INFO", "Outgoing: '%s' (from '%s', %lld bytes)",
                        item->dst_path, item->src_path, (long long)item->outgoing_size);
        }
    }
    if (unlink_sources && source_root != NULL) {
        remove_empty_source_directories(source_root);
    }
    {
        off_t incoming = 0, outgoing = 0;
        for (i = 0; (size_t)i < list.count; i++) {
            incoming += list.items[i].incoming_size;
            if (list.items[i].outgoing_completed) outgoing += list.items[i].outgoing_size;
        }
        if (terminate_requested) {
            log_message("WARNING", "Termination requested; writing partial report");
        }
        print_result(incoming, outgoing);
        log_message("INFO", "Result incoming=%lld outgoing=%lld",
                    (long long)incoming, (long long)outgoing);
        if (write_report(log_dir, &list, incoming, outgoing) != 0) {
            free_items(&list);
            if (log_file != NULL) fclose(log_file);
            return EXIT_FAILURE;
        }
    }
    free_items(&list);
    path_set_free(&reserved_outputs);
    if (failures > 0) {
        log_message("ERROR", "%zu file(s) failed; see the log for details", failures);
    }
    if (log_file != NULL) fclose(log_file);
    if (terminate_requested) return 128 + terminate_requested;
    return failures > 0 ? EXIT_FAILURE : EXIT_SUCCESS;
}
