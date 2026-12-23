#include "recomp_profile.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef __ANDROID__
#include <android/log.h>
#else
#define ANDROID_LOG_INFO 4
#endif

atomic_bool recomp_boot_counting;
_Atomic uint64_t recomp_boot_counts[BOOT_COUNTER_COUNT];
bool recomp_audit_draws;

static bool requested_counts;
static uint64_t started;
static atomic_bool first_archive;
static atomic_bool guest_presented;

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

// Copy of everything logged, readable over USB: files/logs/game.log, with the
// previous session kept beside it. Flushed per line so a crash loses nothing.
static FILE *_Atomic log_file;
static _Atomic long log_room = 8l << 20;

void recomp_log_open(const char *path) {
    char old[1024];
    snprintf(old, sizeof(old), "%s.previous", path);
    rename(path, old);
    FILE *file = fopen(path, "w");
    if (file) setvbuf(file, NULL, _IOLBF, 4096);
    atomic_store(&log_file, file);
}

static void log_to_file(int priority, const char *tag, const char *format, va_list ap) {
    FILE *file = atomic_load(&log_file);
    if (!file || atomic_load(&log_room) <= 0) return;
    char text[2048];
    vsnprintf(text, sizeof(text), format, ap);
    struct timespec ts;
    struct tm local;
    clock_gettime(CLOCK_REALTIME, &ts);
    localtime_r(&ts.tv_sec, &local);
    int wrote = fprintf(file, "%02d:%02d:%02d.%03ld %c/%s: %s\n", local.tm_hour, local.tm_min, local.tm_sec,
                        ts.tv_nsec / 1000000, "??VDIWEFS"[priority & 7], tag, text);
    if (wrote > 0 && atomic_fetch_sub(&log_room, wrote) <= wrote) fputs("log is full\n", file);
}

int recomp_android_log(int priority, const char *tag, const char *format, ...) {
    recomp_boot_count(BOOT_LOG_WRITES, 1);
    va_list ap;
    va_start(ap, format);
    log_to_file(priority, tag, format, ap);
    va_end(ap);
    va_start(ap, format);
#ifdef __ANDROID__
    int rc = __android_log_vprint(priority, tag, format, ap);
#else
    (void)priority;
    (void)tag;
    int rc = vfprintf(stderr, format, ap);
    fputc('\n', stderr);
#endif
    va_end(ap);
    return rc;
}

void recomp_boot_profile_options(bool count, bool draw_audit) {
    requested_counts = count;
    recomp_audit_draws = draw_audit;
}

static bool env_enabled(const char *name) {
    const char *value = getenv(name);
    return value && strcmp(value, "1") == 0;
}

void recomp_boot_profile_begin(void) {
    for (unsigned i = 0; i < BOOT_COUNTER_COUNT; ++i)
        atomic_store_explicit(&recomp_boot_counts[i], 0, memory_order_relaxed);
    atomic_store(&first_archive, false);
    atomic_store(&guest_presented, false);
    started = now_ms();
    recomp_audit_draws |= env_enabled("TOD_TRACE_DRAWS");
    atomic_store(&recomp_boot_counting, requested_counts || env_enabled("TOD_BOOT_PROFILE"));
    recomp_boot_mark("native-start");
}

static uint64_t count(BootCounter counter) {
    return atomic_load_explicit(&recomp_boot_counts[counter], memory_order_relaxed);
}

void recomp_boot_mark(const char *stage) {
    if (!started) return;
    uint64_t elapsed = now_ms() - started;
    if (atomic_load(&recomp_boot_counting)) {
        recomp_android_log(ANDROID_LOG_INFO, "recomp",
            "Boot %-21s +%"PRIu64"ms dispatch=%"PRIu64" open=%"PRIu64" read=%"PRIu64
            " read_bytes=%"PRIu64" seek=%"PRIu64" write=%"PRIu64
            " h2o_open=%"PRIu64" h2o_map=%"PRIu64" h2o_read=%"PRIu64
            " h2o_bytes=%"PRIu64" h2o_seek=%"PRIu64
            " alloc=%"PRIu64" free=%"PRIu64" debug=%"PRIu64" log_writes=%"PRIu64,
            stage, elapsed, count(BOOT_LOOKUP), count(BOOT_OPEN), count(BOOT_READ),
            count(BOOT_READ_BYTES), count(BOOT_SEEK), count(BOOT_WRITE),
            count(BOOT_H2O_OPEN), count(BOOT_H2O_MAP), count(BOOT_H2O_READ),
            count(BOOT_H2O_BYTES), count(BOOT_H2O_SEEK), count(BOOT_HEAP_ALLOC),
            count(BOOT_HEAP_FREE), count(BOOT_GUEST_DEBUG), count(BOOT_LOG_WRITES));
    } else {
        recomp_android_log(ANDROID_LOG_INFO, "recomp", "Boot %s +%"PRIu64"ms", stage, elapsed);
    }
}

void recomp_boot_first_archive(void) {
    if (!atomic_exchange(&first_archive, true)) recomp_boot_mark("first-h2o-open");
}

void recomp_boot_presented(void) {
    if (!atomic_exchange(&guest_presented, true)) recomp_boot_mark("first-present");
}

bool recomp_boot_has_presented(void) {
    return atomic_load(&guest_presented);
}
