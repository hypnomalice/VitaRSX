/* SPDX-License-Identifier: MIT */
#include "vitarsx/vitarsx.h"
#include "vrsx_test.h"
#include <string.h>

int main(void) {
    /* 1. Big-endian linear A8R8G8B8 -> RGBA8 */
    uint8_t argb[16 * 4];
    for (uint32_t i = 0; i < 16u; ++i) {
        argb[i * 4u + 0u] = 0xAAu; /* A */
        argb[i * 4u + 1u] = (uint8_t)(i * 10u); /* R */
        argb[i * 4u + 2u] = 0x55u; /* G */
        argb[i * 4u + 3u] = 0xFFu; /* B */
    }
    uint8_t rgba[16 * 4];
    VRSX_CHECK(vrsx_tex_decode_rgba8(argb, (uint8_t)(VRSX_TEX_FMT_A8R8G8B8 | VRSX_TEX_FMT_LN_BIT),
                                     4u, 4u, 16u, rgba) == VRSX_OK);
    VRSX_CHECK(rgba[0] == 0u && rgba[1] == 0x55u && rgba[2] == 0xFFu && rgba[3] == 0xAAu);
    VRSX_CHECK(rgba[4] == 10u && rgba[7] == 0xAAu);

    /* 2. Morton 2D swizzle round-trip check (4x4 = 16 pixels) */
    uint32_t swizzled[16];
    /* NV47 Morton order for 4x4: idx = spread(x) | (spread(y) << 1) */
    for (uint32_t y = 0; y < 4u; ++y) {
        for (uint32_t x = 0; x < 4u; ++x) {
            uint32_t sx = (x & 1u) | ((x & 2u) << 1);
            uint32_t sy = ((y & 1u) | ((y & 2u) << 1)) << 1;
            swizzled[sx | sy] = (y << 8) | x;
        }
    }
    uint32_t linear[16];
    VRSX_CHECK(vrsx_tex_unswizzle_2d(swizzled, 4u, 4u, 4u, linear) == VRSX_OK);
    for (uint32_t y = 0; y < 4u; ++y) {
        for (uint32_t x = 0; x < 4u; ++x) {
            VRSX_CHECK(linear[y * 4u + x] == ((y << 8) | x));
        }
    }

    /* 3. DXT1 direct pass-through (zero decompression) */
    VRSX_CHECK(vrsx_tex_is_dxt(VRSX_TEX_FMT_COMPRESSED_DXT1));
    uint8_t dxt_in[32];
    for (uint32_t i = 0; i < 32u; ++i) dxt_in[i] = (uint8_t)(0xA0u + i);
    uint8_t dxt_out[16];
    /* 8x4 = 2x1 DXT1 blocks (16 bytes), pitch=32 */
    VRSX_CHECK(vrsx_tex_extract_dxt(dxt_in, (uint8_t)(VRSX_TEX_FMT_COMPRESSED_DXT1 | VRSX_TEX_FMT_LN_BIT),
                                    8u, 4u, 32u, dxt_out) == VRSX_OK);
    VRSX_CHECK(memcmp(dxt_in, dxt_out, 16u) == 0);

    /* 4. 2x2 box downsample for 128 MiB CDRAM budget fitting */
    uint8_t down[4 * 4];
    VRSX_CHECK(vrsx_tex_downsample_2x_rgba8(rgba, 4u, 4u, down) == VRSX_OK);
    VRSX_CHECK(down[1] == 0x55u && down[2] == 0xFFu && down[3] == 0xAAu);

    /* 5. Non-POT swizzled guard regression */
    VRSX_CHECK(vrsx_tex_unswizzle_2d(swizzled, 3u, 4u, 4u, linear) == VRSX_ERR_INVALID_ARG);
    VRSX_CHECK(vrsx_tex_unswizzle_2d(swizzled, 4u, 6u, 4u, linear) == VRSX_ERR_INVALID_ARG);

    /* 6. G8B8 decode regression (R=0, G=byte0, B=byte1, A=255) */
    uint8_t g8b8[4] = { 0x34u, 0x78u, 0xABu, 0xCDu };
    uint8_t g8b8_out[8];
    VRSX_CHECK(vrsx_tex_decode_rgba8(g8b8, (uint8_t)(VRSX_TEX_FMT_G8B8 | VRSX_TEX_FMT_LN_BIT),
                                     2u, 1u, 4u, g8b8_out) == VRSX_OK);
    VRSX_CHECK(g8b8_out[0] == 0u && g8b8_out[1] == 0x34u && g8b8_out[2] == 0x78u && g8b8_out[3] == 255u);
    VRSX_CHECK(g8b8_out[4] == 0u && g8b8_out[5] == 0xABu && g8b8_out[6] == 0xCDu && g8b8_out[7] == 255u);

    printf("[PASS] test_vrsx_tex (A8R8G8B8, G8B8, Morton POT guard, native DXT, 2x downsample)\n");
    return 0;
}
