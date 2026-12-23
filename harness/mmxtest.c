// Compares recomp/runtime/x86_mmx.h with the host CPU's own MMX instructions.
// clang-18 -mmmx -Irecomp/runtime harness/mmxtest.c -o /tmp/mmxtest && /tmp/mmxtest
#include "x86_mmx.h"
#include <stdio.h>
#include <stdlib.h>
#define OP(n) static uint64_t cpu_##n(uint64_t a, uint64_t b) { \
    __asm__("movq %0, %%mm0\n\tmovq %1, %%mm1\n\t" #n " %%mm1, %%mm0\n\tmovq %%mm0, %0\n\temms" \
            : "+m"(a) : "m"(b) : "mm0", "mm1"); return a; }
#define LIST(X) X(paddb) X(paddw) X(paddd) X(psubb) X(psubw) X(psubd) X(paddsb) X(paddsw) X(psubsb) X(psubsw) \
    X(paddusb) X(paddusw) X(psubusb) X(psubusw) X(pmullw) X(pmulhw) X(pmaddwd) X(pcmpeqb) X(pcmpeqw) X(pcmpeqd) \
    X(pcmpgtb) X(pcmpgtw) X(pcmpgtd) X(punpcklbw) X(punpckhbw) X(punpcklwd) X(punpckhwd) X(punpckldq) X(punpckhdq) \
    X(packsswb) X(packuswb) X(packssdw) X(psllw) X(pslld) X(psllq) X(psrlw) X(psrld) X(psrlq) X(psraw) X(psrad) \
    X(pand) X(pandn) X(por) X(pxor)
LIST(OP)
static uint64_t rnd(void) {
    static const uint64_t edge[] = {0, ~0ull, 0x8000800080008000ull, 0x7fff7fff7fff7fffull, 0x8080808080808080ull,
                                    0x0001000100010001ull, 0x8000000080000000ull, 0x7fffffff7fffffffull};
    if (rand() % 6 == 0) return edge[rand() % 8];
    return (uint64_t)rand() << 42 ^ (uint64_t)rand() << 21 ^ (uint64_t)rand();
}
int main(void) {
    int bad = 0, count = 0;
#define RUN(n) for (int i = 0; i < 20000; ++i) { \
        uint64_t a = rnd(), b = rnd(); if (#n[1] == 's' && (#n[2] == 'l' || #n[2] == 'r') && i % 8) b = (uint64_t)(rand() % 70); \
        if (cpu_##n(a, b) != mmx_##n(a, b)) { printf("%s %016lx %016lx\n", #n, a, b); ++bad; break; } } ++count;
    LIST(RUN)
    printf("%d operations, %d wrong\n", count, bad);
    return bad != 0;
}
