/* SPDX-License-Identifier: MIT */
#include "vitarsx/vitarsx.h"
#include "vrsx_test.h"
#include <math.h>
#include <string.h>

static void put_be16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFu);
}

static void put_be32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFu);
    p[2] = (uint8_t)((v >> 8) & 0xFFu);
    p[3] = (uint8_t)(v & 0xFFu);
}

static uint32_t f32_bits(float f) {
    union { float f; uint32_t u; } c;
    c.f = f;
    return c.u;
}

static int near_f(float a, float b, float eps) {
    return fabsf(a - b) <= eps;
}

int main(void) {
    /* 1. IEEE-754 F16 -> F32 conversion */
    VRSX_CHECK(near_f(vrsx_f16_to_f32(0x3C00u),  1.0f, 1e-6f));
    VRSX_CHECK(near_f(vrsx_f16_to_f32(0xC000u), -2.0f, 1e-6f));
    VRSX_CHECK(near_f(vrsx_f16_to_f32(0x3800u),  0.5f, 1e-6f));
    VRSX_CHECK(near_f(vrsx_f16_to_f32(0x0000u),  0.0f, 1e-6f));

    /* 2. CMP 11-11-10 signed normal */
    /* X = +1023 (0x3FF), Y = -1023 (0x401), Z = +511 (0x1FF) */
    uint32_t cmp_w = (0x3FFu) | (0x401u << 11) | (0x1FFu << 22);
    float nxyz[3];
    vrsx_cmp11_11_10_to_f32(cmp_w, nxyz);
    VRSX_CHECK(near_f(nxyz[0],  1.0f, 1e-3f));
    VRSX_CHECK(near_f(nxyz[1], -1.0f, 1e-3f));
    VRSX_CHECK(near_f(nxyz[2],  1.0f, 1e-3f));

    /* 3. Big-endian vertex unpacking via local VRAM window */
    static uint8_t vram[4096];
    memset(vram, 0, sizeof(vram));

    VrsxDesc d;
    vrsx_desc_defaults(&d);
    d.local_vram_base = vram;
    d.local_vram_size = sizeof(vram);
    VRSX_CHECK(vrsx_init(&d) == VRSX_OK);

    /* Lay out 4 interleaved vertices at offset 0 (stride 28 bytes):
     * +0:  POS (F32 x 3)
     * +12: NORMAL (CMP 11-11-10)
     * +16: COLOR0 (U8N x 4)
     * +20: TEX0 (F16 x 2)
     * +24: S1 (SNORM16 x 2) */
    for (uint32_t i = 0; i < 4u; ++i) {
        uint8_t *vp = vram + i * 28u;
        put_be32(vp + 0,  f32_bits((float)i * 1.5f));
        put_be32(vp + 4,  f32_bits((float)i * -2.0f));
        put_be32(vp + 8,  f32_bits(3.0f));
        put_be32(vp + 12, cmp_w);
        vp[16] = 255u; vp[17] = 0u; vp[18] = 128u; vp[19] = 255u;
        put_be16(vp + 20, 0x3C00u); /* 1.0f */
        put_be16(vp + 22, 0x3800u); /* 0.5f */
        put_be16(vp + 24, 0x7FFFu); /* +1.0f */
        put_be16(vp + 26, (uint16_t)-32767); /* -1.0f */
    }

    VrsxState st;
    memset(&st, 0, sizeof(st));
    st.attribs[0] = (VrsxVertexAttrib){ 0u,  VRSX_LOC_LOCAL, 28u, 3u, VRSX_VTX_F32, 0u };
    st.attribs[2] = (VrsxVertexAttrib){ 12u, VRSX_LOC_LOCAL, 28u, 1u, VRSX_VTX_CMP, 0u };
    st.attribs[3] = (VrsxVertexAttrib){ 16u, VRSX_LOC_LOCAL, 28u, 4u, VRSX_VTX_U8N, 0u };
    st.attribs[8] = (VrsxVertexAttrib){ 20u, VRSX_LOC_LOCAL, 28u, 2u, VRSX_VTX_F16, 0u };

    VrsxStdVertex verts[4];
    VRSX_CHECK(vrsx_vtx_unpack_std(&st, 0u, 4u, verts) == VRSX_OK);
    VRSX_CHECK(near_f(verts[2].v0[0], 3.0f, 1e-6f));
    VRSX_CHECK(near_f(verts[2].v0[1], -4.0f, 1e-6f));
    VRSX_CHECK(near_f(verts[2].v0[2], 3.0f, 1e-6f));
    VRSX_CHECK(near_f(verts[2].v0[3], 1.0f, 1e-6f));
    VRSX_CHECK(near_f(verts[2].v1[0], 1.0f, 1e-3f));
    VRSX_CHECK(near_f(verts[2].v1[1], -1.0f, 1e-3f));
    VRSX_CHECK(near_f(verts[2].v2[0], 1.0f, 1e-4f));
    VRSX_CHECK(near_f(verts[2].v2[2], 128.0f / 255.0f, 1e-3f));
    VRSX_CHECK(near_f(verts[2].v3[0], 1.0f, 1e-4f));
    VRSX_CHECK(near_f(verts[2].v3[1], 0.5f, 1e-4f));

    /* SNORM16 standalone check */
    VrsxVertexAttrib s1_attr = { 24u, VRSX_LOC_LOCAL, 28u, 2u, VRSX_VTX_S1, 0u };
    float s1_out[4][4];
    VRSX_CHECK(vrsx_vtx_unpack_attrib(&s1_attr, 0u, 4u, s1_out) == VRSX_OK);
    VRSX_CHECK(near_f(s1_out[1][0],  1.0f, 1e-4f));
    VRSX_CHECK(near_f(s1_out[1][1], -1.0f, 1e-4f));

    /* 4. Big-endian U16 indexed QUAD expansion + min_vertex rebasing */
    uint32_t idx_off = 512u;
    uint16_t quad_idx[4] = { 10u, 11u, 12u, 13u };
    for (int i = 0; i < 4; ++i) put_be16(vram + idx_off + i * 2, quad_idx[i]);
    st.index_offset   = idx_off;
    st.index_location = VRSX_LOC_LOCAL;
    st.index_type     = VRSX_INDEX_U16;

    uint16_t tri_u16[16];
    VrsxIndexExpandInfo einfo;
    VRSX_CHECK(vrsx_idx_expand_triangles(&st, VRSX_PRIM_QUADS, true, 0u, 4u,
                                         tri_u16, NULL, 16u, &einfo) == VRSX_OK);
    VRSX_CHECK(einfo.tri_index_count == 6u);
    VRSX_CHECK(einfo.min_vertex == 10u && einfo.max_vertex == 13u);
    VRSX_CHECK(!einfo.use_u32);
    VRSX_CHECK(tri_u16[0] == 0u && tri_u16[1] == 1u && tri_u16[2] == 2u);
    VRSX_CHECK(tri_u16[3] == 0u && tri_u16[4] == 2u && tri_u16[5] == 3u);

    /* 5. TRIANGLE_STRIP with primitive restart sentinel 0xFFFF */
    uint32_t strip_off = 600u;
    uint16_t strip_idx[7] = { 2u, 3u, 4u, 0xFFFFu, 5u, 6u, 7u };
    for (int i = 0; i < 7; ++i) put_be16(vram + strip_off + i * 2, strip_idx[i]);
    st.index_offset = strip_off;
    VRSX_CHECK(vrsx_idx_expand_triangles(&st, VRSX_PRIM_TRIANGLE_STRIP, true, 0u, 7u,
                                         tri_u16, NULL, 16u, &einfo) == VRSX_OK);
    VRSX_CHECK(einfo.tri_index_count == 6u); /* 2 independent triangles */
    VRSX_CHECK(einfo.min_vertex == 2u && einfo.max_vertex == 7u);
    VRSX_CHECK(tri_u16[0] == 0u && tri_u16[1] == 1u && tri_u16[2] == 2u);
    VRSX_CHECK(tri_u16[3] == 3u && tri_u16[4] == 4u && tri_u16[5] == 5u);

    /* 6. Span > 65535 without out_u32 must return error (not VRSX_OK) */
    uint32_t u32_off = 700u;
    uint32_t wide_idx[3] = { 0u, 1u, 70000u };
    for (int i = 0; i < 3; ++i) put_be32(vram + u32_off + i * 4, wide_idx[i]);
    st.index_offset = u32_off;
    st.index_type   = VRSX_INDEX_U32;
    VRSX_CHECK(vrsx_idx_expand_triangles(&st, VRSX_PRIM_TRIANGLES, true, 0u, 3u,
                                         tri_u16, NULL, 16u, &einfo) == VRSX_ERR_INVALID_ARG);
    uint32_t tri_u32[16];
    VRSX_CHECK(vrsx_idx_expand_triangles(&st, VRSX_PRIM_TRIANGLES, true, 0u, 3u,
                                         NULL, tri_u32, 16u, &einfo) == VRSX_OK);
    VRSX_CHECK(einfo.use_u32 && tri_u32[2] == 70000u);

    vrsx_shutdown();
    printf("[PASS] test_vrsx_vtx (F32/F16/S1/U8N/CMP unpack, quad/strip+restart index rebase)\n");
    return 0;
}
