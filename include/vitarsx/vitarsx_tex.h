/* SPDX-License-Identifier: MIT */
#ifndef VITARSX_TEX_H
#define VITARSX_TEX_H

#include "vitarsx_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Return true if `raw_format` is a linear (unswizzled) RSX texture. */
static inline bool vrsx_tex_is_linear(uint8_t raw_format) {
    return (raw_format & VRSX_TEX_FMT_LN_BIT) != 0u;
}

/** Return the base VrsxTexFormat stripped of LN/UN layout flags. */
static inline uint8_t vrsx_tex_base_format(uint8_t raw_format) {
    return (uint8_t)(raw_format & VRSX_TEX_FMT_BASE_MASK);
}

/** Return true if `raw_format` is a block-compressed DXT1/DXT3/DXT5 texture (native on SGX543). */
bool vrsx_tex_is_dxt(uint8_t raw_format);

/** Return bytes per texel (for uncompressed) or bytes per 4x4 block (for DXT). */
uint32_t vrsx_tex_element_bytes(uint8_t raw_format);

/**
 * Unswizzle a 2D Morton-ordered (Z-curve) RSX texture into tightly packed linear rows.
 * `width` and `height` must be powers of two for swizzled RSX surfaces; `bpp` is 1, 2, 4, or 8.
 */
VrsxResult vrsx_tex_unswizzle_2d(const void *src, uint32_t width, uint32_t height,
                                 uint32_t bpp, void *dst);

/**
 * Decode any supported RSX texture format (A8R8G8B8, D8R8G8B8, R5G6B5, A1R5G5B5, A4R4G4B4,
 * R5G5B5A1, B8, G8B8, W16Z16Y16X16F) from big-endian linear or Morton-swizzled RSX memory
 * into little-endian VitaGXM RGBA8 (`width * height * 4` bytes, R,G,B,A byte order).
 */
VrsxResult vrsx_tex_decode_rgba8(const void *src, uint8_t raw_format,
                                 uint32_t width, uint32_t height, uint32_t pitch_bytes,
                                 uint8_t *out_rgba8);

/**
 * Copy/normalize an RSX DXT1/DXT3/DXT5 surface into tightly packed linear SGX543 DXT blocks.
 * Preserves 4x-8x CDRAM compression with zero CPU decompression.
 */
VrsxResult vrsx_tex_extract_dxt(const void *src, uint8_t raw_format,
                                uint32_t width, uint32_t height, uint32_t pitch_bytes,
                                uint8_t *out_dxt);

/**
 * 2x2 box-filter downsample an RGBA8 texture in-place or into `out_rgba8` (`(w/2) * (h/2) * 4`).
 * Used to fit PS3 1024x1024 / 2048x2048 assets cleanly into PS Vita's 128 MiB CDRAM budget.
 */
VrsxResult vrsx_tex_downsample_2x_rgba8(const uint8_t *src_rgba8, uint32_t width, uint32_t height,
                                        uint8_t *out_rgba8);

/** Fast 64-bit FNV-1a content hash for texture cache keys. */
uint64_t vrsx_tex_hash_bytes(const void *data, size_t bytes);

#ifdef __cplusplus
}
#endif

#endif /* VITARSX_TEX_H */
