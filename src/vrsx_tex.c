/* SPDX-License-Identifier: MIT */
#include "vrsx_internal.h"
#include <stdlib.h>
#include <string.h>

#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

static inline uint8_t expand5(uint8_t v) { return (uint8_t)((v << 3) | (v >> 2)); }
static inline uint8_t expand6(uint8_t v) { return (uint8_t)((v << 2) | (v >> 4)); }
static inline uint8_t expand4(uint8_t v) { return (uint8_t)((v << 4) | v); }

static uint8_t f16_to_u8(uint16_t h) {
    uint32_t sign = (h >> 15) & 1u;
    uint32_t exp  = (h >> 10) & 0x1Fu;
    uint32_t frac = h & 0x3FFu;
    if (sign || exp == 0u) return 0u;
    if (exp == 31u) return 255u;
    /* Convert positive FP16 to float and clamp [0, 1] -> [0, 255] */
    uint32_t f_bits = ((exp + 112u) << 23) | (frac << 13);
    float f = vrsx_u32_to_f32(f_bits);
    if (f <= 0.0f) return 0u;
    if (f >= 1.0f) return 255u;
    return (uint8_t)(f * 255.0f + 0.5f);
}

bool vrsx_tex_is_dxt(uint8_t raw_format) {
    uint8_t base = vrsx_tex_base_format(raw_format);
    return base == VRSX_TEX_FMT_COMPRESSED_DXT1 ||
           base == VRSX_TEX_FMT_COMPRESSED_DXT23 ||
           base == VRSX_TEX_FMT_COMPRESSED_DXT45;
}

uint32_t vrsx_tex_element_bytes(uint8_t raw_format) {
    switch (vrsx_tex_base_format(raw_format)) {
    case VRSX_TEX_FMT_B8:                return 1u;
    case VRSX_TEX_FMT_A1R5G5B5:
    case VRSX_TEX_FMT_A4R4G4B4:
    case VRSX_TEX_FMT_R5G6B5:
    case VRSX_TEX_FMT_R5G5B5A1:
    case VRSX_TEX_FMT_G8B8:
    case VRSX_TEX_FMT_DEPTH16:
    case VRSX_TEX_FMT_X16:               return 2u;
    case VRSX_TEX_FMT_A8R8G8B8:
    case VRSX_TEX_FMT_D8R8G8B8:
    case VRSX_TEX_FMT_DEPTH24_D8:
    case VRSX_TEX_FMT_Y16_X16:           return 4u;
    case VRSX_TEX_FMT_W16_Z16_Y16_X16_F: return 8u;
    case VRSX_TEX_FMT_COMPRESSED_DXT1:   return 8u;
    case VRSX_TEX_FMT_COMPRESSED_DXT23:
    case VRSX_TEX_FMT_COMPRESSED_DXT45:  return 16u;
    default:                             return 0u;
    }
}

static inline uint32_t morton_spread16(uint32_t v) {
    v &= 0xFFFFu;
    v = (v | (v << 8)) & 0x00FF00FFu;
    v = (v | (v << 4)) & 0x0F0F0F0Fu;
    v = (v | (v << 2)) & 0x33333333u;
    v = (v | (v << 1)) & 0x55555555u;
    return v;
}

static inline bool is_pow2(uint32_t v) {
    return v != 0u && (v & (v - 1u)) == 0u;
}

VrsxResult vrsx_tex_unswizzle_2d(const void *src, uint32_t width, uint32_t height,
                                 uint32_t bpp, void *dst) {
    if (!src || !dst || width == 0u || height == 0u ||
        !is_pow2(width) || !is_pow2(height) ||
        (bpp != 1u && bpp != 2u && bpp != 4u && bpp != 8u)) {
        return VRSX_ERR_INVALID_ARG;
    }
    uint32_t min_dim = (width < height) ? width : height;
    uint32_t min_bits = 0u;
    for (uint32_t t = min_dim; t > 1u; t >>= 1) min_bits++;
    const uint32_t low_mask   = (1u << min_bits) - 1u;
    const uint32_t high_shift = min_bits * 2u;

    const uint8_t *s = (const uint8_t *)src;
    uint8_t *d = (uint8_t *)dst;

    for (uint32_t y = 0; y < height; ++y) {
        const uint32_t sy_low = morton_spread16(y & low_mask) << 1; /* NV47: x is even bit, y is odd bit */
        const uint32_t sy_hi  = (width < height) ? ((y >> min_bits) << high_shift) : 0u;
        uint8_t *drow = d + (size_t)y * width * bpp;
        for (uint32_t x = 0; x < width; ++x) {
            uint32_t idx = morton_spread16(x & low_mask) | sy_low | sy_hi |
                           ((width > height) ? ((x >> min_bits) << high_shift) : 0u);
            memcpy(drow + (size_t)x * bpp, s + (size_t)idx * bpp, bpp);
        }
    }
    return VRSX_OK;
}

static void convert_argb8_be_row_to_rgba8(const uint8_t *src, uint8_t *dst,
                                          uint32_t width, bool force_opaque) {
    uint32_t x = 0u;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    uint8x8_t v255 = vdup_n_u8(255u);
    for (; x + 8u <= width; x += 8u) {
        uint8x8x4_t argb = vld4_u8(src + (size_t)x * 4u);
        uint8x8x4_t rgba;
        rgba.val[0] = argb.val[1]; /* R */
        rgba.val[1] = argb.val[2]; /* G */
        rgba.val[2] = argb.val[3]; /* B */
        rgba.val[3] = force_opaque ? v255 : argb.val[0]; /* A */
        vst4_u8(dst + (size_t)x * 4u, rgba);
    }
#endif
    for (; x < width; ++x) {
        const uint8_t *p = src + (size_t)x * 4u;
        uint8_t *q = dst + (size_t)x * 4u;
        q[0] = p[1];
        q[1] = p[2];
        q[2] = p[3];
        q[3] = force_opaque ? 255u : p[0];
    }
}

VrsxResult vrsx_tex_decode_rgba8(const void *src, uint8_t raw_format,
                                 uint32_t width, uint32_t height, uint32_t pitch_bytes,
                                 uint8_t *out_rgba8) {
    if (!src || !out_rgba8 || width == 0u || height == 0u) {
        return VRSX_ERR_INVALID_ARG;
    }
    uint8_t base = vrsx_tex_base_format(raw_format);
    if (vrsx_tex_is_dxt(raw_format)) {
        return VRSX_ERR_UNSUPPORTED;
    }
    uint32_t bpp = vrsx_tex_element_bytes(raw_format);
    if (bpp == 0u) return VRSX_ERR_UNSUPPORTED;

    const uint8_t *linear_src = (const uint8_t *)src;
    uint8_t *tmp_unswizzled = NULL;
    uint32_t row_pitch = pitch_bytes ? pitch_bytes : (width * bpp);

    if (!vrsx_tex_is_linear(raw_format)) {
        tmp_unswizzled = (uint8_t *)malloc((size_t)width * height * bpp);
        if (!tmp_unswizzled) return VRSX_ERR_OUT_OF_MEMORY;
        VrsxResult ur = vrsx_tex_unswizzle_2d(src, width, height, bpp, tmp_unswizzled);
        if (ur != VRSX_OK) {
            free(tmp_unswizzled);
            return ur;
        }
        linear_src = tmp_unswizzled;
        row_pitch  = width * bpp;
    }

    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t *srow = linear_src + (size_t)y * row_pitch;
        uint8_t *drow = out_rgba8 + (size_t)y * width * 4u;

        switch (base) {
        case VRSX_TEX_FMT_A8R8G8B8:
            convert_argb8_be_row_to_rgba8(srow, drow, width, false);
            break;
        case VRSX_TEX_FMT_D8R8G8B8:
            convert_argb8_be_row_to_rgba8(srow, drow, width, true);
            break;
        case VRSX_TEX_FMT_B8:
            for (uint32_t x = 0; x < width; ++x) {
                uint8_t v = srow[x];
                drow[x * 4u + 0u] = v;
                drow[x * 4u + 1u] = v;
                drow[x * 4u + 2u] = v;
                drow[x * 4u + 3u] = 255u;
            }
            break;
        case VRSX_TEX_FMT_G8B8:
            for (uint32_t x = 0; x < width; ++x) {
                uint8_t g = srow[x * 2u + 0u];
                uint8_t b = srow[x * 2u + 1u];
                drow[x * 4u + 0u] = 0u;
                drow[x * 4u + 1u] = g;
                drow[x * 4u + 2u] = b;
                drow[x * 4u + 3u] = 255u;
            }
            break;
        case VRSX_TEX_FMT_R5G6B5:
            for (uint32_t x = 0; x < width; ++x) {
                uint16_t v = (uint16_t)((srow[x * 2u] << 8) | srow[x * 2u + 1u]);
                drow[x * 4u + 0u] = expand5((uint8_t)((v >> 11) & 0x1Fu));
                drow[x * 4u + 1u] = expand6((uint8_t)((v >> 5) & 0x3Fu));
                drow[x * 4u + 2u] = expand5((uint8_t)(v & 0x1Fu));
                drow[x * 4u + 3u] = 255u;
            }
            break;
        case VRSX_TEX_FMT_A1R5G5B5:
            for (uint32_t x = 0; x < width; ++x) {
                uint16_t v = (uint16_t)((srow[x * 2u] << 8) | srow[x * 2u + 1u]);
                drow[x * 4u + 0u] = expand5((uint8_t)((v >> 10) & 0x1Fu));
                drow[x * 4u + 1u] = expand5((uint8_t)((v >> 5) & 0x1Fu));
                drow[x * 4u + 2u] = expand5((uint8_t)(v & 0x1Fu));
                drow[x * 4u + 3u] = (v & 0x8000u) ? 255u : 0u;
            }
            break;
        case VRSX_TEX_FMT_R5G5B5A1:
            for (uint32_t x = 0; x < width; ++x) {
                uint16_t v = (uint16_t)((srow[x * 2u] << 8) | srow[x * 2u + 1u]);
                drow[x * 4u + 0u] = expand5((uint8_t)((v >> 11) & 0x1Fu));
                drow[x * 4u + 1u] = expand5((uint8_t)((v >> 6) & 0x1Fu));
                drow[x * 4u + 2u] = expand5((uint8_t)((v >> 1) & 0x1Fu));
                drow[x * 4u + 3u] = (v & 1u) ? 255u : 0u;
            }
            break;
        case VRSX_TEX_FMT_A4R4G4B4:
            for (uint32_t x = 0; x < width; ++x) {
                uint16_t v = (uint16_t)((srow[x * 2u] << 8) | srow[x * 2u + 1u]);
                drow[x * 4u + 0u] = expand4((uint8_t)((v >> 8) & 0x0Fu));
                drow[x * 4u + 1u] = expand4((uint8_t)((v >> 4) & 0x0Fu));
                drow[x * 4u + 2u] = expand4((uint8_t)(v & 0x0Fu));
                drow[x * 4u + 3u] = expand4((uint8_t)((v >> 12) & 0x0Fu));
            }
            break;
        case VRSX_TEX_FMT_W16_Z16_Y16_X16_F:
            for (uint32_t x = 0; x < width; ++x) {
                const uint8_t *p = srow + (size_t)x * 8u;
                uint16_t r = (uint16_t)((p[0] << 8) | p[1]);
                uint16_t g = (uint16_t)((p[2] << 8) | p[3]);
                uint16_t b = (uint16_t)((p[4] << 8) | p[5]);
                uint16_t a = (uint16_t)((p[6] << 8) | p[7]);
                drow[x * 4u + 0u] = f16_to_u8(r);
                drow[x * 4u + 1u] = f16_to_u8(g);
                drow[x * 4u + 2u] = f16_to_u8(b);
                drow[x * 4u + 3u] = f16_to_u8(a);
            }
            break;
        default:
            free(tmp_unswizzled);
            return VRSX_ERR_UNSUPPORTED;
        }
    }

    free(tmp_unswizzled);
    return VRSX_OK;
}

VrsxResult vrsx_tex_extract_dxt(const void *src, uint8_t raw_format,
                                uint32_t width, uint32_t height, uint32_t pitch_bytes,
                                uint8_t *out_dxt) {
    if (!src || !out_dxt || width == 0u || height == 0u || !vrsx_tex_is_dxt(raw_format)) {
        return VRSX_ERR_INVALID_ARG;
    }
    uint32_t blk_bytes = vrsx_tex_element_bytes(raw_format);
    uint32_t bw = (width + 3u) / 4u;
    uint32_t bh = (height + 3u) / 4u;
    size_t tight_row = (size_t)bw * blk_bytes;
    size_t src_row = (vrsx_tex_is_linear(raw_format) && pitch_bytes >= tight_row)
                     ? pitch_bytes : tight_row;

    const uint8_t *s = (const uint8_t *)src;
    if (src_row == tight_row) {
        memcpy(out_dxt, s, tight_row * bh);
    } else {
        for (uint32_t by = 0; by < bh; ++by) {
            memcpy(out_dxt + (size_t)by * tight_row, s + (size_t)by * src_row, tight_row);
        }
    }
    return VRSX_OK;
}

VrsxResult vrsx_tex_downsample_2x_rgba8(const uint8_t *src_rgba8, uint32_t width, uint32_t height,
                                        uint8_t *out_rgba8) {
    if (!src_rgba8 || !out_rgba8 || width < 2u || height < 2u) {
        return VRSX_ERR_INVALID_ARG;
    }
    uint32_t nw = width >> 1;
    uint32_t nh = height >> 1;
    for (uint32_t y = 0; y < nh; ++y) {
        const uint8_t *r0 = src_rgba8 + (size_t)(y * 2u) * width * 4u;
        const uint8_t *r1 = src_rgba8 + (size_t)(y * 2u + 1u) * width * 4u;
        uint8_t *dst = out_rgba8 + (size_t)y * nw * 4u;
        uint32_t x = 0u;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
        uint32_t vec_end = nw & ~3u;
        for (; x < vec_end; x += 4u) {
            uint32x4_t a03 = vreinterpretq_u32_u8(vld1q_u8(r0 + (size_t)x * 8u));
            uint32x4_t a47 = vreinterpretq_u32_u8(vld1q_u8(r0 + (size_t)x * 8u + 16u));
            uint32x4_t b03 = vreinterpretq_u32_u8(vld1q_u8(r1 + (size_t)x * 8u));
            uint32x4_t b47 = vreinterpretq_u32_u8(vld1q_u8(r1 + (size_t)x * 8u + 16u));
            uint32x4x2_t p0 = vuzpq_u32(a03, a47);
            uint32x4x2_t p1 = vuzpq_u32(b03, b47);
            uint8x16_t p00 = vreinterpretq_u8_u32(p0.val[0]);
            uint8x16_t p10 = vreinterpretq_u8_u32(p0.val[1]);
            uint8x16_t p01 = vreinterpretq_u8_u32(p1.val[0]);
            uint8x16_t p11 = vreinterpretq_u8_u32(p1.val[1]);
            uint16x8_t sum_lo = vaddq_u16(vaddl_u8(vget_low_u8(p00), vget_low_u8(p10)),
                                          vaddl_u8(vget_low_u8(p01), vget_low_u8(p11)));
            uint16x8_t sum_hi = vaddq_u16(vaddl_u8(vget_high_u8(p00), vget_high_u8(p10)),
                                          vaddl_u8(vget_high_u8(p01), vget_high_u8(p11)));
            vst1q_u8(dst + (size_t)x * 4u,
                     vcombine_u8(vrshrn_n_u16(sum_lo, 2), vrshrn_n_u16(sum_hi, 2)));
        }
#endif
        for (; x < nw; ++x) {
            const uint8_t *p00 = r0 + (size_t)(x * 2u) * 4u;
            const uint8_t *p10 = p00 + 4u;
            const uint8_t *p01 = r1 + (size_t)(x * 2u) * 4u;
            const uint8_t *p11 = p01 + 4u;
            for (uint32_t c = 0; c < 4u; ++c) {
                dst[x * 4u + c] = (uint8_t)((p00[c] + p10[c] + p01[c] + p11[c] + 2u) >> 2);
            }
        }
    }
    return VRSX_OK;
}

uint64_t vrsx_tex_hash_bytes(const void *data, size_t bytes) {
    uint64_t h = 0xCBF29CE484222325ull;
    if (!data || bytes == 0u) return h;
    const uint8_t *p = (const uint8_t *)data;
    if (bytes <= 16384u) {
        for (size_t i = 0; i < bytes; ++i) {
            h ^= (uint64_t)p[i];
            h *= 0x100000001B3ull;
        }
    } else {
        for (size_t i = 0; i < 4096u; ++i) {
            h ^= (uint64_t)p[i];
            h *= 0x100000001B3ull;
        }
        size_t step = bytes / 2048u;
        for (size_t i = 4096u; i + 4096u < bytes; i += step) {
            h ^= (uint64_t)p[i];
            h *= 0x100000001B3ull;
        }
        for (size_t i = bytes - 4096u; i < bytes; ++i) {
            h ^= (uint64_t)p[i];
            h *= 0x100000001B3ull;
        }
    }
    return h;
}
