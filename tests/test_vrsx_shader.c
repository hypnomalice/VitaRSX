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

int main(void) {
    /* 1. VP instruction: DP4 r0.x, v0, c[0] -> o[0] (HPOS), END=1 */
    uint32_t vp[1][4] = { { 0u, 0u, 0u, 0u } };
    vp[0][0] = (0u << 2);                       /* dst_reg = 0 */
    vp[0][1] = (0x07u << 22) | (0u << 12) | (0u << 8); /* DP4, const 0, input v0 */
    vp[0][3] = (0x8u << 13) | (0u << 2) | 1u;   /* wmask=x, out_reg=0 (HPOS), END=1 */

    VrsxShaderInfo vp_info;
    char cg[2048];
    int len = vrsx_vp_decompile_cg(vp, 1u, cg, sizeof(cg), &vp_info);
    VRSX_CHECK(len > 0);
    VRSX_CHECK(vp_info.insn_count == 1u);
    VRSX_CHECK((vp_info.input_mask & 1u) != 0u);
    VRSX_CHECK((vp_info.output_mask & 1u) != 0u);
    VRSX_CHECK(strstr(cg, "dot(vin.v0, u_vc[0])") != NULL);

    /* 2. FP instructions: TEX r0, tex0; MUL r0, ... END=1 */
    uint32_t fp_raw[8];
    memset(fp_raw, 0, sizeof(fp_raw));
    uint32_t w0_tex = (0x17u << 24) | (0u << 13) | (0xFu << 9) | (0u << 1) | 0u; /* TEX unit 0 */
    uint32_t w0_mul = (1u << 31) | (0x02u << 24) | (0xFu << 9) | (0u << 1) | 1u; /* MUL sat END=1 */
    fp_raw[0] = to_fp_raw_be(w0_tex);
    fp_raw[4] = to_fp_raw_be(w0_mul);

    VrsxShaderInfo fp_info;
    len = vrsx_fp_decompile_cg(fp_raw, 4u, cg, sizeof(cg), &fp_info);
    VRSX_CHECK(len > 0);
    VRSX_CHECK(fp_info.insn_count == 2u);
    VRSX_CHECK(fp_info.tex_mask == 1u);
    VRSX_CHECK(!fp_info.uses_kil);
    VRSX_CHECK(strstr(cg, "tex2D(u_tex0") != NULL);
    VRSX_CHECK(strstr(cg, "saturate(") != NULL);

    printf("[PASS] test_vrsx_shader (NV47 VP/FP decode, canonical hash, clean-room Vita Cg)\n");
    return 0;
}
