#include "d3d9_internal.h"
#ifdef __aarch64__
#include <arm_neon.h>
#endif

// CPU-side layouts are the original D3DFORMAT layouts; GLES color textures
// use RGBA8. Decoding the DXT blocks also works on GPUs without S3TC support.
static const D3dFormat formats[] = {
    {20, 3, 1, 0, 0, GL_RGBA8}, {21, 4, 1, 0, 0, GL_RGBA8},
    {22, 4, 1, 0, 0, GL_RGBA8}, {23, 2, 1, 0, 0, GL_RGBA8},
    {24, 2, 1, 0, 0, GL_RGBA8}, {25, 2, 1, 0, 0, GL_RGBA8},
    {26, 2, 1, 0, 0, GL_RGBA8}, {28, 1, 1, 0, 0, GL_RGBA8},
    {29, 2, 1, 0, 0, GL_RGBA8}, {30, 2, 1, 0, 0, GL_RGBA8},
    {32, 4, 1, 0, 0, GL_RGBA8}, {33, 4, 1, 0, 0, GL_RGBA8},
    {50, 1, 1, 0, 0, GL_RGBA8}, {51, 2, 1, 0, 0, GL_RGBA8},
    {52, 1, 1, 0, 0, GL_RGBA8},
    {71, 4, 1, 1, 0, GL_DEPTH_COMPONENT32F},
    {73, 2, 1, 1, 0, GL_DEPTH_COMPONENT16},
    {75, 4, 1, 1, 1, GL_DEPTH24_STENCIL8},
    {77, 4, 1, 1, 0, GL_DEPTH_COMPONENT24},
    {79, 4, 1, 1, 1, GL_DEPTH24_STENCIL8},
    {80, 2, 1, 1, 0, GL_DEPTH_COMPONENT16},
    {0x31545844, 8, 4, 0, 0, GL_RGBA8},
    {0x32545844, 16, 4, 0, 0, GL_RGBA8},
    {0x33545844, 16, 4, 0, 0, GL_RGBA8},
    {0x34545844, 16, 4, 0, 0, GL_RGBA8},
    {0x35545844, 16, 4, 0, 0, GL_RGBA8},
};

const D3dFormat *d3d_format(uint32_t id) {
    for (unsigned i = 0; i < ARRAY_COUNT(formats); ++i)
        if (formats[i].id == id) return &formats[i];
    return NULL;
}

bool d3d_texture_format(const D3dFormat *format) {
    return format && !format->depth;
}

void d3d_argb(uint32_t c, float rgba[4]) {
    rgba[0] = ((c >> 16) & 255) / 255.0f;
    rgba[1] = ((c >> 8) & 255) / 255.0f;
    rgba[2] = (c & 255) / 255.0f;
    rgba[3] = (c >> 24) / 255.0f;
}

static uint8_t expand(unsigned x, unsigned bits) {
    return (x * 255 + ((1u << bits) - 1) / 2) / ((1u << bits) - 1);
}

static uint32_t u16(const uint8_t *p) { return p[0] | ((uint32_t)p[1] << 8); }

static void rgb565(unsigned p, uint8_t *out) {
    out[0] = expand(p >> 11, 5);
    out[1] = expand((p >> 5) & 63, 6);
    out[2] = expand(p & 31, 5);
    out[3] = 255;
}

static void decode_dxt(const D3dFormat *format, const uint8_t *src,
                       unsigned width, unsigned height, uint8_t *dst) {
    // FOURCC('D','X','T',digit) stores the variant in the high byte.
    unsigned kind = (format->id >> 24) - '0';
    for (unsigned y = 0; y < height; y += 4) {
        for (unsigned x = 0; x < width; x += 4, src += format->bytes) {
            const uint8_t *color = src + (kind == 1 ? 0 : 8);
            unsigned c0 = u16(color), c1 = u16(color + 2);
            uint8_t palette[4][4] = {{0}, {0}, {0, 0, 0, 255}, {0, 0, 0, 255}};
            rgb565(c0, palette[0]);
            rgb565(c1, palette[1]);
            bool transparent = kind == 1 && c0 <= c1;
            if (transparent) palette[3][3] = 0;
            for (unsigned c = 0; c < 3; ++c) {
                unsigned a = palette[0][c], b = palette[1][c];
                palette[2][c] = transparent ? (a + b) / 2 : (2 * a + b) / 3;
                if (!transparent) palette[3][c] = (a + 2 * b) / 3;
            }
            uint8_t alpha[8] = {src[0], src[1], 0, 0, 0, 0, 0, 255};
            uint64_t alpha_indices = 0;
            if (kind >= 4) {
                unsigned steps = src[0] > src[1] ? 7 : 5;
                for (unsigned i = 1; i < steps; ++i)
                    alpha[i + 1] = ((steps - i) * src[0] + i * src[1]) / steps;
                for (unsigned i = 0; i < 6; ++i)
                    alpha_indices |= (uint64_t)src[i + 2] << (8 * i);
            }
            for (unsigned by = 0; by < 4 && y + by < height; ++by) {
                for (unsigned bx = 0; bx < 4 && x + bx < width; ++bx) {
                    unsigned i = by * 4 + bx;
                    uint8_t *pixel = dst + ((size_t)(y + by) * width + x + bx) * 4;
                    memcpy(pixel, palette[(color[4 + by] >> (2 * bx)) & 3], 4);
                    if (kind == 2 || kind == 3)
                        pixel[3] = expand((src[i / 2] >> (i % 2 * 4)) & 15, 4);
                    if (kind >= 4) pixel[3] = alpha[(alpha_indices >> (3 * i)) & 7];
                }
            }
        }
    }
}

void d3d_decode(const D3dFormat *format, const uint8_t *src,
                unsigned width, unsigned height, uint8_t *rgba) {
    if (format->block == 4) {
        decode_dxt(format, src, width, height, rgba);
        return;
    }
    size_t pixels = (size_t)width * height;
    size_t i = 0;
    switch (format->id) {
    case 21: // A8R8G8B8 -> RGBA8
#ifdef __aarch64__
        for (; i + 16 <= pixels; i += 16, src += 64, rgba += 64) {
            uint8x16x4_t v = vld4q_u8(src);
            uint8x16x4_t o = {{ v.val[2], v.val[1], v.val[0], v.val[3] }};
            vst4q_u8(rgba, o);
        }
#endif
        for (; i < pixels; ++i, src += 4, rgba += 4) {
            rgba[0] = src[2]; rgba[1] = src[1]; rgba[2] = src[0]; rgba[3] = src[3];
        }
        return;
    case 22: // X8R8G8B8 -> RGBA8 (A = 255)
#ifdef __aarch64__
        {
            uint8x16_t opaque = vdupq_n_u8(255);
            for (; i + 16 <= pixels; i += 16, src += 64, rgba += 64) {
                uint8x16x4_t v = vld4q_u8(src);
                uint8x16x4_t o = {{ v.val[2], v.val[1], v.val[0], opaque }};
                vst4q_u8(rgba, o);
            }
        }
#endif
        for (; i < pixels; ++i, src += 4, rgba += 4) {
            rgba[0] = src[2]; rgba[1] = src[1]; rgba[2] = src[0]; rgba[3] = 255;
        }
        return;
    case 20: // R8G8B8 (BGR24) -> RGBA8
        for (; i < pixels; ++i, src += 3, rgba += 4) {
            rgba[0] = src[2]; rgba[1] = src[1]; rgba[2] = src[0]; rgba[3] = 255;
        }
        return;
    case 32: // A8B8G8R8 -> RGBA8
        memcpy(rgba, src, pixels * 4);
        return;
    case 33: // X8B8G8R8 -> RGBA8 (A = 255)
        for (; i < pixels; ++i, src += 4, rgba += 4) {
            rgba[0] = src[0]; rgba[1] = src[1]; rgba[2] = src[2]; rgba[3] = 255;
        }
        return;
    case 23: // R5G6B5
        for (; i < pixels; ++i, src += 2, rgba += 4) rgb565(u16(src), rgba);
        return;
    case 24: // X1R5G5B5
        for (; i < pixels; ++i, src += 2, rgba += 4) {
            unsigned p = u16(src);
            rgba[0] = expand((p >> 10) & 31, 5);
            rgba[1] = expand((p >> 5) & 31, 5);
            rgba[2] = expand(p & 31, 5);
            rgba[3] = 255;
        }
        return;
    case 25: // A1R5G5B5
        for (; i < pixels; ++i, src += 2, rgba += 4) {
            unsigned p = u16(src);
            rgba[0] = expand((p >> 10) & 31, 5);
            rgba[1] = expand((p >> 5) & 31, 5);
            rgba[2] = expand(p & 31, 5);
            rgba[3] = p & 0x8000 ? 255 : 0;
        }
        return;
    case 26: // A4R4G4B4
        for (; i < pixels; ++i, src += 2, rgba += 4) {
            unsigned p = u16(src);
            rgba[0] = expand((p >> 8) & 15, 4);
            rgba[1] = expand((p >> 4) & 15, 4);
            rgba[2] = expand(p & 15, 4);
            rgba[3] = expand(p >> 12, 4);
        }
        return;
    case 30: // X4R4G4B4
        for (; i < pixels; ++i, src += 2, rgba += 4) {
            unsigned p = u16(src);
            rgba[0] = expand((p >> 8) & 15, 4);
            rgba[1] = expand((p >> 4) & 15, 4);
            rgba[2] = expand(p & 15, 4);
            rgba[3] = 255;
        }
        return;
    case 28: // A8
        for (; i < pixels; ++i, ++src, rgba += 4) {
            rgba[0] = 255; rgba[1] = 255; rgba[2] = 255; rgba[3] = src[0];
        }
        return;
    case 29: // A8R3G3B2
        for (; i < pixels; ++i, src += 2, rgba += 4) {
            unsigned p = u16(src);
            rgba[0] = expand((p >> 5) & 7, 3);
            rgba[1] = expand((p >> 2) & 7, 3);
            rgba[2] = expand(p & 3, 2);
            rgba[3] = p >> 8;
        }
        return;
    case 50: // L8
        for (; i < pixels; ++i, ++src, rgba += 4) {
            rgba[0] = rgba[1] = rgba[2] = src[0]; rgba[3] = 255;
        }
        return;
    case 51: // A8L8
        for (; i < pixels; ++i, src += 2, rgba += 4) {
            rgba[0] = rgba[1] = rgba[2] = src[0]; rgba[3] = src[1];
        }
        return;
    case 52: // A4L4
        for (; i < pixels; ++i, ++src, rgba += 4) {
            unsigned p = src[0];
            rgba[0] = rgba[1] = rgba[2] = expand(p & 15, 4);
            rgba[3] = expand(p >> 4, 4);
        }
        return;
    default:
        memset(rgba, 0, pixels * 4);
        return;
    }
}

void d3d_encode(const D3dFormat *format, const uint8_t *rgba,
                unsigned width, unsigned height, uint8_t *dst) {
    size_t pixels = (size_t)width * height;
    for (size_t i = 0; i < pixels; ++i, rgba += 4, dst += format->bytes) {
        unsigned r = rgba[0], g = rgba[1], b = rgba[2], a = rgba[3], p;
        switch (format->id) {
        case 20: case 21: case 22:
            dst[0] = b; dst[1] = g; dst[2] = r;
            if (format->id != 20) dst[3] = format->id == 21 ? a : 255;
            break;
        case 32: case 33:
            dst[0] = r; dst[1] = g; dst[2] = b; dst[3] = format->id == 32 ? a : 255;
            break;
        case 23: p = (r >> 3) << 11 | (g >> 2) << 5 | (b >> 3); goto word;
        case 24: case 25:
            p = (a >> 7) << 15 | (r >> 3) << 10 | (g >> 3) << 5 | (b >> 3);
            goto word;
        case 26: case 30:
            p = (a >> 4) << 12 | (r >> 4) << 8 | (g >> 4) << 4 | (b >> 4);
            goto word;
        case 28: dst[0] = a; break;
        case 29: p = (a << 8) | (r >> 5) << 5 | (g >> 5) << 2 | (b >> 6); goto word;
        case 50: dst[0] = r; break;
        case 51: dst[0] = r; dst[1] = a; break;
        case 52: dst[0] = (a & 0xf0) | (r >> 4); break;
        default: break;
        }
        continue;
word:
        dst[0] = p;
        dst[1] = p >> 8;
    }
}
