/* SPDX-License-Identifier: MIT */
#include "vitarsx/vitarsx.h"
#include "vrsx_test.h"
#include <string.h>

static uint32_t to_be32(uint32_t v) {
    return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
           ((v & 0x00FF0000u) >> 8)  | ((v & 0xFF000000u) >> 24);
}

static uint32_t to_fp_raw_be(uint32_t host_w) {
    uint32_t swapped = (host_w << 16) | (host_w >> 16);
    return to_be32(swapped);
}

static uint32_t f32_bits(float f) {
    union { float f; uint32_t u; } c;
    c.f = f;
    return c.u;
}

static uint32_t pack_vp_src(uint8_t reg_type, uint8_t reg_idx,
                            uint8_t sx, uint8_t sy, uint8_t sz, uint8_t sw,
                            bool neg) {
    return (uint32_t)(reg_type & 3u)
         | ((uint32_t)(reg_idx & 0x3Fu) << 2)
         | ((uint32_t)(sw & 3u) << 8)
         | ((uint32_t)(sz & 3u) << 10)
         | ((uint32_t)(sy & 3u) << 12)
         | ((uint32_t)(sx & 3u) << 14)
         | (neg ? (1u << 16) : 0u);
}

static uint32_t pack_fp_src(uint8_t reg_type, uint8_t reg_idx,
                            uint8_t sx, uint8_t sy, uint8_t sz, uint8_t sw,
                            bool neg, bool abs_v, uint8_t scale) {
    return (uint32_t)(reg_type & 3u)
         | ((uint32_t)(reg_idx & 0x3Fu) << 2)
         | ((uint32_t)(sx & 3u) << 9)
         | ((uint32_t)(sy & 3u) << 11)
         | ((uint32_t)(sz & 3u) << 13)
         | ((uint32_t)(sw & 3u) << 15)
         | (neg ? (1u << 17) : 0u)
         | (abs_v ? (1u << 18) : 0u)
         | ((uint32_t)(scale & 3u) << 19);
}

int main(void) {
    /* 1. VP instruction: DP4 r0.x, -vin.v0.zyxw, u_vc[2] -> o[0] (HPOS), plus scalar RSQ r1.w, r0.xxxx */
    uint32_t s0 = pack_vp_src(2u, 0u, 2u, 1u, 0u, 3u, true);  /* INPUT -zyxw */
    uint32_t s1 = pack_vp_src(3u, 0u, 0u, 1u, 2u, 3u, false); /* CONST xyzw */
    uint32_t s2 = pack_vp_src(1u, 0u, 0u, 0u, 0u, 0u, false); /* TEMP r0.xxxx */

    uint32_t vp[1][4] = { { 0u, 0u, 0u, 0u } };
    vp[0][0] = (0u << 2);
    vp[0][1] = (0x04u << 27) /* RSQ */ | (0x07u << 22) /* DP4 */
             | (2u << 12) /* const 2 */ | (0u << 8) /* input v0 */
             | ((s0 >> 9) & 0xFFu);
    vp[0][2] = ((s0 & 0x1FFu) << 23) | ((s1 & 0x1FFFFu) << 6) | ((s2 >> 11) & 0x3Fu);
    vp[0][3] = ((s2 & 0x7FFu) << 21) | (0x8u << 13) /* vec wmask=x */
             | (0x1u << 9) /* sca wmask=w */ | (1u << 7) /* sca dst r1 */
             | (0u << 2) /* out_reg=0 (HPOS) */ | 1u /* END */;

    VrsxShaderInfo vp_info;
    char cg[4096];
    int len = vrsx_vp_decompile_cg(vp, 1u, cg, sizeof(cg), &vp_info);
    VRSX_CHECK(len > 0);
    VRSX_CHECK(vp_info.insn_count == 1u);
    VRSX_CHECK((vp_info.input_mask & 1u) != 0u);
    VRSX_CHECK((vp_info.output_mask & 1u) != 0u);
    VRSX_CHECK(vp_info.max_const == 3u);
    VRSX_CHECK(strstr(cg, "(-vin.v0.zyxw)") != NULL);
    VRSX_CHECK(strstr(cg, "u_vc[2]") != NULL);
    VRSX_CHECK(strstr(cg, "rsqrt(") != NULL);

    /* 2. FP instructions:
     * slot 0: TEX r0.xyzw, v_tex0 (INPUT attr=2), unit 0
     * slot 1: MUL_SAT r0.xyzw, r0, CONST(0.5, 0.25, 1.0, 1.0) END=1
     * slot 2: inline float4 constant payload */
    uint32_t fp_raw[12];
    memset(fp_raw, 0, sizeof(fp_raw));
    uint32_t w0_tex = (0x17u << 24) | (2u << 19) | (0u << 13) | (0xFu << 9) | (0u << 1) | 0u;
    fp_raw[0] = to_fp_raw_be(w0_tex);
    fp_raw[1] = to_fp_raw_be(pack_fp_src(1u, 0u, 0u, 1u, 2u, 3u, false, false, 0u));

    uint32_t w0_mul = (1u << 31) | (0x02u << 24) | (0xFu << 9) | (0u << 1) | 1u;
    fp_raw[4] = to_fp_raw_be(w0_mul);
    fp_raw[5] = to_fp_raw_be(pack_fp_src(0u, 0u, 0u, 1u, 2u, 3u, false, false, 0u)); /* r[0] */
    fp_raw[6] = to_fp_raw_be(pack_fp_src(2u, 0u, 0u, 1u, 2u, 3u, false, false, 0u)); /* CONST */
    /* Inline constant at slot 2 */
    fp_raw[8]  = to_fp_raw_be(f32_bits(0.5f));
    fp_raw[9]  = to_fp_raw_be(f32_bits(0.25f));
    fp_raw[10] = to_fp_raw_be(f32_bits(1.0f));
    fp_raw[11] = to_fp_raw_be(f32_bits(1.0f));

    VrsxShaderInfo fp_info;
    len = vrsx_fp_decompile_cg(fp_raw, 8u, cg, sizeof(cg), &fp_info);
    VRSX_CHECK(len > 0);
    VRSX_CHECK(fp_info.insn_count == 2u);
    VRSX_CHECK(fp_info.tex_mask == 1u);
    VRSX_CHECK(!fp_info.uses_kil);
    VRSX_CHECK(strstr(cg, "tex2D(u_tex0, (v_tex0).xy)") != NULL);
    VRSX_CHECK(strstr(cg, "saturate(") != NULL);
    VRSX_CHECK(strstr(cg, "float4(0.500000f, 0.250000f, 1.000000f, 1.000000f)") != NULL);

    printf("[PASS] test_vrsx_shader (NV47 VP/FP operands, swizzle/neg/scalar, inline consts, Vita Cg)\n");
    return 0;
}
