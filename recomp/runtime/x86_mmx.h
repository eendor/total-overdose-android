// MMX integer operations on 64-bit values (register files hold cpu->mm[]).
#ifndef RECOMP_X86_MMX_H
#define RECOMP_X86_MMX_H

#include <stdint.h>
#include <string.h>

typedef union {
    uint64_t q;
    uint32_t u32[2]; int32_t i32[2];
    uint16_t u16[4]; int16_t i16[4];
    uint8_t  u8[8];  int8_t  i8[8];
} Mmx;

static inline int32_t mmx_clamp(int32_t v, int32_t lo, int32_t hi) { return v < lo ? lo : v > hi ? hi : v; }

// r.lane[i] = expression over a and b
#define MMX_EACH(name, lane, n, expression) \
    static inline uint64_t mmx_##name(uint64_t x, uint64_t y) { \
        Mmx a = { .q = x }, b = { .q = y }, r; \
        (void)a; (void)b; \
        for (int i = 0; i < (n); ++i) r.lane[i] = (__typeof__(r.lane[0]))(expression); \
        return r.q; \
    }
MMX_EACH(paddb, u8, 8, a.u8[i] + b.u8[i])
MMX_EACH(paddw, u16, 4, a.u16[i] + b.u16[i])
MMX_EACH(paddd, u32, 2, a.u32[i] + b.u32[i])
MMX_EACH(psubb, u8, 8, a.u8[i] - b.u8[i])
MMX_EACH(psubw, u16, 4, a.u16[i] - b.u16[i])
MMX_EACH(psubd, u32, 2, a.u32[i] - b.u32[i])
MMX_EACH(paddsb, i8, 8, mmx_clamp(a.i8[i] + b.i8[i], -128, 127))
MMX_EACH(paddsw, i16, 4, mmx_clamp(a.i16[i] + b.i16[i], -32768, 32767))
MMX_EACH(psubsb, i8, 8, mmx_clamp(a.i8[i] - b.i8[i], -128, 127))
MMX_EACH(psubsw, i16, 4, mmx_clamp(a.i16[i] - b.i16[i], -32768, 32767))
MMX_EACH(paddusb, u8, 8, mmx_clamp(a.u8[i] + b.u8[i], 0, 255))
MMX_EACH(paddusw, u16, 4, mmx_clamp(a.u16[i] + b.u16[i], 0, 65535))
MMX_EACH(psubusb, u8, 8, mmx_clamp(a.u8[i] - b.u8[i], 0, 255))
MMX_EACH(psubusw, u16, 4, mmx_clamp(a.u16[i] - b.u16[i], 0, 65535))
MMX_EACH(pmullw, u16, 4, (uint32_t)(a.i16[i] * b.i16[i]))
MMX_EACH(pmulhw, u16, 4, (uint32_t)(a.i16[i] * b.i16[i]) >> 16)
MMX_EACH(pmaddwd, u32, 2, (uint32_t)(a.i16[2 * i] * b.i16[2 * i]) +
                          (uint32_t)(a.i16[2 * i + 1] * b.i16[2 * i + 1]))
MMX_EACH(pcmpeqb, u8, 8, a.u8[i] == b.u8[i] ? 0xff : 0)
MMX_EACH(pcmpeqw, u16, 4, a.u16[i] == b.u16[i] ? 0xffff : 0)
MMX_EACH(pcmpeqd, u32, 2, a.u32[i] == b.u32[i] ? 0xffffffffu : 0)
MMX_EACH(pcmpgtb, u8, 8, a.i8[i] > b.i8[i] ? 0xff : 0)
MMX_EACH(pcmpgtw, u16, 4, a.i16[i] > b.i16[i] ? 0xffff : 0)
MMX_EACH(pcmpgtd, u32, 2, a.i32[i] > b.i32[i] ? 0xffffffffu : 0)
MMX_EACH(punpcklbw, u8, 8, i & 1 ? b.u8[i / 2] : a.u8[i / 2])
MMX_EACH(punpckhbw, u8, 8, i & 1 ? b.u8[4 + i / 2] : a.u8[4 + i / 2])
MMX_EACH(punpcklwd, u16, 4, i & 1 ? b.u16[i / 2] : a.u16[i / 2])
MMX_EACH(punpckhwd, u16, 4, i & 1 ? b.u16[2 + i / 2] : a.u16[2 + i / 2])
MMX_EACH(punpckldq, u32, 2, i ? b.u32[0] : a.u32[0])
MMX_EACH(punpckhdq, u32, 2, i ? b.u32[1] : a.u32[1])
MMX_EACH(packsswb, i8, 8, mmx_clamp(i < 4 ? a.i16[i] : b.i16[i - 4], -128, 127))
MMX_EACH(packuswb, u8, 8, mmx_clamp(i < 4 ? a.i16[i] : b.i16[i - 4], 0, 255))
MMX_EACH(packssdw, i16, 4, mmx_clamp(i < 2 ? a.i32[i] : b.i32[i - 2], -32768, 32767))
// Shift counts are the whole 64-bit operand.
MMX_EACH(psllw, u16, 4, y > 15 ? 0 : a.u16[i] << y)
MMX_EACH(pslld, u32, 2, y > 31 ? 0 : a.u32[i] << y)
MMX_EACH(psrlw, u16, 4, y > 15 ? 0 : a.u16[i] >> y)
MMX_EACH(psrld, u32, 2, y > 31 ? 0 : a.u32[i] >> y)
MMX_EACH(psraw, i16, 4, a.i16[i] >> (y > 15 ? 15 : y))
MMX_EACH(psrad, i32, 2, a.i32[i] >> (y > 31 ? 31 : y))
#undef MMX_EACH
static inline uint64_t mmx_psllq(uint64_t x, uint64_t y) { return y > 63 ? 0 : x << y; }
static inline uint64_t mmx_psrlq(uint64_t x, uint64_t y) { return y > 63 ? 0 : x >> y; }
static inline uint64_t mmx_pand(uint64_t x, uint64_t y) { return x & y; }
static inline uint64_t mmx_pandn(uint64_t x, uint64_t y) { return ~x & y; }
static inline uint64_t mmx_por(uint64_t x, uint64_t y) { return x | y; }
static inline uint64_t mmx_pxor(uint64_t x, uint64_t y) { return x ^ y; }

#endif
