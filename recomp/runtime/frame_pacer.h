// Keeps the frame rate even: a device that cannot hold the target is locked to
// half of it instead of wandering between the two. No I/O, so it can be tested.
#ifndef RECOMP_FRAME_PACER_H
#define RECOMP_FRAME_PACER_H

#include <stdint.h>

enum { PACER_WINDOW = 90, PACER_LONGEST_HOLD = 32 };

typedef struct {
    int divisor;      // 1: full rate, 2: half rate (0 means not started)
    int frames, late, roomy;
    int hold;         // windows to stay at half rate; doubles after a failed return
    int waited;
} FramePacer;

// `work_ns` is the frame's time without the limiter's own wait. It includes the
// wait for vsync, so a frame is late only once it has missed a refresh: ordinary
// jitter around one refresh must never halve the rate. Returns the period the
// next frame should be held to.
static inline int64_t frame_pacer_period(FramePacer *p, int fps, int64_t work_ns) {
    const int64_t full = 1000000000LL / fps;
    if (!p->divisor) *p = (FramePacer){ .divisor = 1, .hold = 1 };
    ++p->frames;
    p->late += work_ns > full + full / 2;
    p->roomy += work_ns < full - full / 5;
    if (p->frames >= PACER_WINDOW) {
        if (p->divisor == 1) {
            if (p->late * 4 > p->frames) {
                // Straight back down after a return to full rate: wait longer next time.
                if (p->waited && p->hold < PACER_LONGEST_HOLD) p->hold *= 2;
                p->divisor = 2;
                p->waited = 0;
            } else if (p->waited && ++p->waited > 8) {
                p->waited = 0;
                p->hold = 1;
            }
        } else if (p->roomy * 20 >= p->frames * 19) {
            if (++p->waited >= p->hold) { p->divisor = 1; p->waited = 1; }
        } else p->waited = 0;
        p->frames = p->late = p->roomy = 0;
    }
    // Slightly early, so vsync decides the exact moment.
    return full * p->divisor - 500000;
}

#endif
