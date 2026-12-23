// Host stand-in for Android's log: used only by the Linux harness build.
#ifndef HARNESS_ANDROID_LOG_H
#define HARNESS_ANDROID_LOG_H
#include <stdarg.h>
#include <stdio.h>
#undef ANDROID_LOG_INFO
enum { ANDROID_LOG_DEBUG = 3, ANDROID_LOG_INFO = 4, ANDROID_LOG_WARN = 5, ANDROID_LOG_ERROR = 6 };
static inline int __android_log_vprint(int p, const char *tag, const char *f, va_list a) {
    fprintf(stderr, "%c/%s: ", "???DIWEF"[p & 7], tag);
    int n = vfprintf(stderr, f, a);
    fputc('\n', stderr);
    return n;
}
static inline __attribute__((format(printf, 3, 4))) int __android_log_print(int p, const char *tag, const char *f, ...) {
    va_list a; va_start(a, f); int n = __android_log_vprint(p, tag, f, a); va_end(a); return n;
}
#endif
