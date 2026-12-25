#include "common.h"
#include "system.h"
#include "paths.h"

/*
 * Hardware video encode engines in this Mac's media engine. Apple silicon:
 * the base and Pro chips have one, Max chips two and Ultra chips (two Max
 * dies) four. Intel Macs encode through one Quick Sync or T2 engine. Other
 * systems have no VideoToolbox encoder, so 0.
 */
int detect_video_encode_engines(char *chip, size_t chip_size)
{
#if defined(__APPLE__)
    char brand[256];
    size_t length = sizeof(brand);

    if (sysctlbyname("machdep.cpu.brand_string", brand, &length, NULL, 0) != 0) {
        snprintf(chip, chip_size, "unknown Mac");
        return 1;
    }
    brand[sizeof(brand) - 1] = '\0';
    snprintf(chip, chip_size, "%s", brand);
    if (strncmp(brand, "Apple ", 6) == 0) {
        if (strstr(brand, " Ultra") != NULL) return 4;
        if (strstr(brand, " Max") != NULL) return 2;
    }
    return 1;
#else
    snprintf(chip, chip_size, "no VideoToolbox");
    return 0;
#endif
}

#if defined(__linux__)
/*
 * The first number in a cgroup v2 file of this process, taking the smallest
 * over its cgroup and every parent, since each level can set a limit. For
 * cpu.max ("quota period") the result is in whole CPUs, rounded up. Returns
 * 0 when there is no limit, which is also the case under cgroup v1.
 */
static long long cgroup_limit(const char *file)
{
    char group[MAX_PATH_LEN] = "";
    char path[MAX_PATH_LEN + 64];
    char line[MAX_PATH_LEN];
    long long smallest = 0;
    FILE *stream = fopen("/proc/self/cgroup", "re");

    if (stream == NULL) return 0;
    while (fgets(line, sizeof(line), stream) != NULL) {
        if (strncmp(line, "0::", 3) != 0) continue;
        line[strcspn(line, "\n")] = '\0';
        snprintf(group, sizeof(group), "%s", line + 3);
        break;
    }
    fclose(stream);
    if (group[0] != '/') return 0;
    trim_trailing_slash(group);
    for (;;) {
        char *slash;
        long long value;
        long long period;
        int fields;

        snprintf(path, sizeof(path), "/sys/fs/cgroup%s/%s", strcmp(group, "/") == 0 ? "" : group, file);
        stream = fopen(path, "re");
        if (stream != NULL) {
            /* An unlimited level reads "max", which matches no number. */
            fields = fscanf(stream, "%lld %lld", &value, &period);
            fclose(stream);
            if (fields == 2 && period > 0) value = (value + period - 1) / period;
            if (fields >= 1 && value > 0 && (smallest == 0 || value < smallest)) smallest = value;
        }
        slash = strrchr(group, '/');
        if (slash == NULL || group[1] == '\0') break;
        if (slash == group) slash[1] = '\0';
        else *slash = '\0';
    }
    return smallest;
}
#endif

/*
 * Performance cores (Apple silicon) or online CPUs. On Linux, only the CPUs
 * this process may use: a container or systemd limit, or taskset, can allow
 * far fewer than the machine has.
 */
int count_performance_cores(void)
{
    long online;
#if defined(__linux__)
    cpu_set_t allowed;
    long long quota;
#endif
#if defined(__APPLE__)
    int cores = 0;
    size_t length = sizeof(cores);
    if (sysctlbyname("hw.perflevel0.physicalcpu", &cores, &length, NULL, 0) == 0 && cores > 0) {
        return cores;
    }
#endif
    online = sysconf(_SC_NPROCESSORS_ONLN);
#if defined(__linux__)
    if (sched_getaffinity(0, sizeof(allowed), &allowed) == 0 && CPU_COUNT(&allowed) > 0) {
        online = CPU_COUNT(&allowed);
    }
    quota = cgroup_limit("cpu.max");
    if (quota > 0 && quota < online) online = (long)quota;
#endif
    return online > 0 ? (int)online : 1;
}

long long physical_memory_bytes(void)
{
#if defined(__APPLE__)
    unsigned long long memory = 0;
    size_t length = sizeof(memory);
    if (sysctlbyname("hw.memsize", &memory, &length, NULL, 0) == 0) return (long long)memory;
    return 0;
#else
    long pages = sysconf(_SC_PHYS_PAGES);
    long page_size = sysconf(_SC_PAGESIZE);
    long long memory = pages <= 0 || page_size <= 0 ? 0 : (long long)pages * page_size;
#if defined(__linux__)
    long long limit = cgroup_limit("memory.max");
    if (limit > 0 && (memory == 0 || limit < memory)) memory = limit;
#endif
    return memory;
#endif
}
