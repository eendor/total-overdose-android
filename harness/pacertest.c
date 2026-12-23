// clang-18 -Irecomp/runtime harness/pacertest.c -o pacertest && ./pacertest
#include "frame_pacer.h"
#include <stdio.h>
static int switches;
static int run(FramePacer *p, int frames, int64_t work, int64_t spike, int every) {
    for (int i = 0; i < frames; ++i) {
        int before = p->divisor;
        frame_pacer_period(p, 60, every && i % every == 0 ? spike : work);
        switches += before && before != p->divisor;
    }
    return p->divisor;
}
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); return 1; } } while (0)
int main(void) {
    const int64_t ms = 1000000;
    FramePacer p = {0};
    CHECK(run(&p, 3600, 8 * ms, 60 * ms, 30) == 1 && switches == 0);   // hitches do not halve the rate
    CHECK(run(&p, 3600, 17 * ms, 23 * ms, 2) == 1 && switches == 0);   // vsync jitter is not slowness
    CHECK(run(&p, 600, 33 * ms, 0, 0) == 2 && switches == 1);          // misses refreshes: settle at half
    CHECK(run(&p, 3600, 15 * ms, 0, 0) == 2 && switches == 1);         // borderline: stay there
    CHECK(run(&p, 600, 6 * ms, 0, 0) == 1 && switches == 2);           // clear headroom: return
    // Fast at half rate, slow at full rate must not oscillate.
    p = (FramePacer){0}; switches = 0;
    for (int i = 0; i < 36000; ++i) run(&p, 1, p.divisor == 2 ? 10 * ms : 33 * ms, 0, 0);
    CHECK(switches <= 40);
    printf("pacer ok, %d switches in the worst case over 36000 frames\n", switches);
    return 0;
}
