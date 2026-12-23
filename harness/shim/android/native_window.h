#ifndef HARNESS_NATIVE_WINDOW_H
#define HARNESS_NATIVE_WINDOW_H
// The harness renders to a pbuffer; no window is ever attached.
typedef struct ANativeWindow ANativeWindow;
static inline int ANativeWindow_getWidth(ANativeWindow *w)  { (void)w; return 0; }
static inline int ANativeWindow_getHeight(ANativeWindow *w) { (void)w; return 0; }
static inline void ANativeWindow_acquire(ANativeWindow *w)  { (void)w; }
static inline void ANativeWindow_release(ANativeWindow *w)  { (void)w; }
#endif
