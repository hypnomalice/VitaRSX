/* SPDX-License-Identifier: MIT
 *
 * 02_ps3_vertical_slice — Live PS3 3-Way Vertical Slice on PlayStation Vita
 *
 * Bridges all four clean-room runtime libraries in a single 60 FPS loop:
 *   1. VitaPPC  : 4 MiB big-endian XDR guest arena (`VppcMemMap`) + O(1) radix dispatch
 *                 (`VppcDispatchTable`) running a guest PPU frame-builder that computes a
 *                 3D perspective MVP matrix via NEON `vppc_mtx44_mul`, stores it big-endian
 *                 in XDR, and writes NV4097 RSX pushbuffer commands directly into XDR.
 *   2. VitaCell : 2-worker SPURS pool (ARM Core 1 + Core 2) sharing the exact same XDR RAM
 *                 via `VcellAddrSpace`. Each frame an SPU worker DMAs a 3D torus mesh into
 *                 its 256 KiB Local Store (`vcell_mfc_get`), deforms it with NEON SPU SIMD
 *                 (`vcell_spu_fma`), and DMAs big-endian vertices back to XDR (`vcell_mfc_put`).
 *   3. VitaRSX  : Executes the PPU's big-endian RSX FIFO directly from XDR (`vrsx_ps3_rsx_flush`),
 *                 replays a static orbital backdrop ring recorded once in `VrsxCmdList`
 *                 (1 `sceGxmExecuteCommandList` + `vgxm_flush_state_cache()`), passes through
 *                 native DXT1 textures, and decompiles NV47 VP + FP16 (`half4`) microcode.
 *   4. VitaGXM  : Compiles decompiled NV47 FP16 shaders live via `libshacccg` and renders
 *                 at 60 FPS on SGX543MP4+.
 *
 * Controls: Press START to exit cleanly.
 * Telemetry: ux0:data/vitaps3_vertical_slice.log (PPU us, SPU DMA+NEON us, RSX FIFO, FPS, CDRAM).
 */

#include <vitagxm/vitagxm.h>
#include <vitappc/vitappc.h>
#include <vitacell/vitacell.h>
#include <vitarsx/vitarsx.h>
#include <vitarsx/vrsx_ps3_bridge.h>

#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Unified 4 MiB PS3 XDR guest memory arena shared by VitaPPC, VitaCell, and VitaRSX */
#define VS_XDR_SIZE         (4u * 1024u * 1024u)
#define VS_EA_BASE          0x10000000ull
#define VS_IO_BASE          0x00000000u

/* XDR Memory Map (identical offsets for PPU EA-VS_EA_BASE, SPU MFC EA, and RSX Main IO) */
#define OFF_RSX_FIFO        0x00000000u /* 64 KiB PPU -> RSX pushbuffer ring */
#define VS_FIFO_BYTES       0x00010000u
#define OFF_FP16_UCODE      0x00010000u /* NV47 FP16 (half4) fragment shader microcode */
#define OFF_TEX_DXT1        0x00020000u /* 32x32 native DXT1 texture (512 bytes) */
#define OFF_TORUS_BASE_BE   0x00030000u /* Base big-endian float4 torus positions (SPU input) */
#define OFF_TORUS_DEFORM_BE 0x00040000u /* Deformed big-endian float4 torus positions (SPU -> RSX) */
#define OFF_TORUS_COL       0x00050000u /* Torus U8N RGBA colors */
#define OFF_TORUS_UV_BE     0x00060000u /* Torus big-endian float2 UVs */
#define OFF_TORUS_IDX_BE    0x00070000u /* Torus big-endian uint16_t indices */
#define OFF_RING_POS_BE     0x00080000u /* Static orbital ring positions (VrsxCmdList) */
#define OFF_RING_COL        0x00084000u /* Static orbital ring U8N colors */
#define OFF_RING_UV_BE      0x00088000u /* Static orbital ring UVs */
#define OFF_RING_IDX_BE     0x0008C000u /* Static orbital ring indices */
#define OFF_PPU_MVP_BE      0x00090000u /* Big-endian 4x4 MVP matrix written by PPU */

/* PPU guest virtual code address registered in VppcDispatchTable */
#define PPU_PC_FRAME_BUILD  0x80010000u

/* Torus geometry: 12 major rings x 10 tube segments = 120 verts, 240 tris, 720 indices */
#define TORUS_RINGS         12u
#define TORUS_SEGS          10u
#define TORUS_VERTS         (TORUS_RINGS * TORUS_SEGS)
#define TORUS_INDICES       (TORUS_RINGS * TORUS_SEGS * 6u)

/* Static backdrop ring geometry: 24 quads = 48 verts, 48 tris, 144 indices */
#define RING_SEGS           24u
#define RING_VERTS          (RING_SEGS * 2u)
#define RING_INDICES        (RING_SEGS * 6u)

#define VS_PI               3.14159265358979323846f

static uint32_t to_fp_raw_be(uint32_t host_w) {
    uint32_t swapped = (host_w << 16) | (host_w >> 16);
    return vppc_bswap32(swapped);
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

static uint32_t pack_fp_src(uint8_t reg_type, uint8_t reg_idx, bool half_prec,
                            uint8_t sx, uint8_t sy, uint8_t sz, uint8_t sw,
                            bool neg, bool abs_v, uint8_t scale) {
    return (uint32_t)(reg_type & 3u)
         | ((uint32_t)(reg_idx & 0x3Fu) << 2)
         | (half_prec ? (1u << 8) : 0u)
         | ((uint32_t)(sx & 3u) << 9)
         | ((uint32_t)(sy & 3u) << 11)
         | ((uint32_t)(sz & 3u) << 13)
         | ((uint32_t)(sw & 3u) << 15)
         | (neg ? (1u << 17) : 0u)
         | (abs_v ? (1u << 18) : 0u)
         | ((uint32_t)(scale & 3u) << 19);
}

/* 4-instruction NV47 Vertex Program: o[0] = mul(u_vc[0..3], vin.v0) */
static void build_nv47_vp(uint32_t vp[4][4]) {
    memset(vp, 0, 4u * 4u * sizeof(uint32_t));
    uint32_t s0 = pack_vp_src(2u, 0u, 0u, 1u, 2u, 3u, false);
    uint32_t s1 = pack_vp_src(3u, 0u, 0u, 1u, 2u, 3u, false);
    static const uint8_t kMask[4] = { 0x8u, 0x4u, 0x2u, 0x1u };
    for (uint32_t i = 0; i < 4u; ++i) {
        vp[i][0] = 0u;
        vp[i][1] = (0x07u << 22) | (i << 12) | (0u << 8) | ((s0 >> 9) & 0xFFu);
        vp[i][2] = ((s0 & 0x1FFu) << 23) | ((s1 & 0x1FFFFu) << 6);
        vp[i][3] = ((uint32_t)kMask[i] << 13) | (0u << 2) | ((i == 3u) ? 1u : 0u);
    }
}

/* 2-instruction NV47 FP16 (half4) Fragment Program:
 *   TEX     h0.xyzw, v_tex0 (FP32 UV), unit 0
 *   MUL_SAT h0.xyzw, h0, (half4)v_col0   END=1 */
static void build_nv47_fp16(uint32_t *dst_be_words) {
    memset(dst_be_words, 0, 8u * sizeof(uint32_t));
    uint32_t w0_tex = (0x17u << 24) | (2u << 19) | (1u << 17) | (0u << 13) | (0xFu << 9) | (0u << 1) | 0u;
    dst_be_words[0] = to_fp_raw_be(w0_tex);
    dst_be_words[1] = to_fp_raw_be(pack_fp_src(1u, 0u, false, 0u, 1u, 2u, 3u, false, false, 0u));

    uint32_t w0_mul = (1u << 31) | (0x02u << 24) | (1u << 19) | (1u << 17) | (0xFu << 9) | (0u << 1) | 1u;
    dst_be_words[4] = to_fp_raw_be(w0_mul);
    dst_be_words[5] = to_fp_raw_be(pack_fp_src(0u, 0u, true,  0u, 1u, 2u, 3u, false, false, 0u));
    dst_be_words[6] = to_fp_raw_be(pack_fp_src(1u, 0u, true,  0u, 1u, 2u, 3u, false, false, 0u));
}

/* Build a 32x32 native DXT1 tech-grid texture (8x8 blocks = 64 blocks * 8 bytes = 512 bytes) */
static void build_dxt1_grid(uint8_t *dst) {
    for (uint32_t by = 0; by < 8u; ++by) {
        for (uint32_t bx = 0; bx < 8u; ++bx) {
            bool border = (bx == 0u || by == 0u || bx == 7u || by == 7u);
            bool alt    = ((bx ^ by) & 1u) != 0u;
            uint16_t c0 = border ? 0xFFE0u : (alt ? 0x07FFu : 0xF81Fu);
            uint16_t c1 = border ? 0x07E0u : (alt ? 0x001Fu : 0x8010u);
            uint8_t *blk = dst + (by * 8u + bx) * 8u;
            blk[0] = (uint8_t)(c0 & 0xFFu);
            blk[1] = (uint8_t)(c0 >> 8);
            blk[2] = (uint8_t)(c1 & 0xFFu);
            blk[3] = (uint8_t)(c1 >> 8);
            blk[4] = 0x1Bu;
            blk[5] = 0x4Eu;
            blk[6] = 0xB1u;
            blk[7] = 0xE4u;
        }
    }
}

/* Runtime Cg -> GXP shader cache (backed by VitaGXM libshacccg) */
#define VS_SHADER_CACHE_CAP 16u

typedef struct {
    bool        used;
    bool        is_vert;
    uint64_t    hash;
    VgxmShader *shader;
} VsShaderEntry;

static VsShaderEntry s_shaders[VS_SHADER_CACHE_CAP];

static VgxmShader *vs_shader_lookup(bool is_vert, uint64_t hash, void *user) {
    (void)user;
    for (uint32_t i = 0; i < VS_SHADER_CACHE_CAP; ++i) {
        if (s_shaders[i].used && s_shaders[i].is_vert == is_vert &&
            s_shaders[i].hash == hash) {
            return s_shaders[i].shader;
        }
    }
    return NULL;
}

static void vs_shader_miss(bool is_vert, uint64_t hash, const char *cg_src,
                           size_t cg_len, void *user) {
    (void)user;
    if (!cg_src || cg_len == 0u) return;
    VgxmShaderStage stage = is_vert ? VGXM_STAGE_VERTEX : VGXM_STAGE_FRAGMENT;
    VgxmShader *sh = vgxm_shader_from_cg_cached("ux0:data/vitaps3_vs_cache", cg_src, cg_len, stage);
    if (!sh) {
        sh = vgxm_shader_from_cg(cg_src, cg_len, stage, NULL);
    }
    FILE *logf = fopen("ux0:data/vitaps3_vertical_slice.log", "a");
    if (logf) {
        fprintf(logf, "[shader] %s hash=0x%016llx compiled=%s runtime_cg=%d fp16=%d\n",
                is_vert ? "VP" : "FP", (unsigned long long)hash,
                sh ? "OK" : "FAIL", vgxm_runtime_cg_available() ? 1 : 0,
                (!is_vert && strstr(cg_src, "half4 main") != NULL) ? 1 : 0);
        fclose(logf);
    }
    if (!sh) return;
    for (uint32_t i = 0; i < VS_SHADER_CACHE_CAP; ++i) {
        if (!s_shaders[i].used) {
            s_shaders[i].used    = true;
            s_shaders[i].is_vert = is_vert;
            s_shaders[i].hash    = hash;
            s_shaders[i].shader  = sh;
            return;
        }
    }
    vgxm_shader_destroy(sh);
}

static void vs_shader_cache_shutdown(void) {
    for (uint32_t i = 0; i < VS_SHADER_CACHE_CAP; ++i) {
        if (s_shaders[i].used && s_shaders[i].shader) {
            vgxm_shader_destroy(s_shaders[i].shader);
        }
    }
    memset(s_shaders, 0, sizeof(s_shaders));
}

/* Build 3D torus mesh into big-endian XDR */
static void build_torus_in_xdr(VrsxPs3Bridge *bridge) {
    const float major_r = 0.72f;
    const float minor_r = 0.28f;
    float pos[TORUS_VERTS * 4u];
    float uvs[TORUS_VERTS * 2u];
    uint8_t *cols = (uint8_t *)vrsx_ps3_ea_to_host(bridge, VS_EA_BASE + OFF_TORUS_COL, TORUS_VERTS * 4u);

    for (uint32_t i = 0; i < TORUS_RINGS; ++i) {
        float u = (float)i / (float)TORUS_RINGS;
        float theta = u * 2.0f * VS_PI;
        float ct = cosf(theta), st = sinf(theta);
        for (uint32_t j = 0; j < TORUS_SEGS; ++j) {
            float v = (float)j / (float)TORUS_SEGS;
            float phi = v * 2.0f * VS_PI;
            float cp = cosf(phi), sp = sinf(phi);
            uint32_t idx = i * TORUS_SEGS + j;
            float rad = major_r + minor_r * cp;
            pos[idx * 4u + 0u] = rad * ct;
            pos[idx * 4u + 1u] = minor_r * sp;
            pos[idx * 4u + 2u] = rad * st;
            pos[idx * 4u + 3u] = 1.0f;

            uvs[idx * 2u + 0u] = u * 4.0f;
            uvs[idx * 2u + 1u] = v * 2.0f;

            /* Smooth directional shading baked into vertex color for crisp 3D depth */
            float shade = 0.55f + 0.45f * (0.6f * sp + 0.4f * cp);
            uint8_t r = (uint8_t)(shade * (140.0f + 110.0f * (0.5f + 0.5f * ct)));
            uint8_t g = (uint8_t)(shade * (140.0f + 110.0f * (0.5f + 0.5f * st)));
            uint8_t b = (uint8_t)(shade * (180.0f + 70.0f  * (0.5f + 0.5f * cp)));
            cols[idx * 4u + 0u] = r;
            cols[idx * 4u + 1u] = g;
            cols[idx * 4u + 2u] = b;
            cols[idx * 4u + 3u] = 255u;
        }
    }

    vrsx_ps3_xdr_write_bef32_array(bridge, VS_EA_BASE + OFF_TORUS_BASE_BE, pos, TORUS_VERTS * 4u);
    vrsx_ps3_xdr_write_bef32_array(bridge, VS_EA_BASE + OFF_TORUS_DEFORM_BE, pos, TORUS_VERTS * 4u);
    vrsx_ps3_xdr_write_bef32_array(bridge, VS_EA_BASE + OFF_TORUS_UV_BE, uvs, TORUS_VERTS * 2u);

    uint32_t out_i = 0u;
    for (uint32_t i = 0; i < TORUS_RINGS; ++i) {
        uint32_t ni = (i + 1u) % TORUS_RINGS;
        for (uint32_t j = 0; j < TORUS_SEGS; ++j) {
            uint32_t nj = (j + 1u) % TORUS_SEGS;
            uint16_t v00 = (uint16_t)(i  * TORUS_SEGS + j);
            uint16_t v10 = (uint16_t)(ni * TORUS_SEGS + j);
            uint16_t v11 = (uint16_t)(ni * TORUS_SEGS + nj);
            uint16_t v01 = (uint16_t)(i  * TORUS_SEGS + nj);
            uint16_t tri[6] = { v00, v10, v11, v00, v11, v01 };
            for (int k = 0; k < 6; ++k) {
                vrsx_ps3_xdr_write_be16(bridge, VS_EA_BASE + OFF_TORUS_IDX_BE + out_i * 2u, tri[k]);
                out_i++;
            }
        }
    }
}

/* Build static orbital backdrop ring in XDR (recorded once into VrsxCmdList!) */
static void build_static_ring_in_xdr(VrsxPs3Bridge *bridge) {
    const float r_in  = 1.18f;
    const float r_out = 1.32f;
    float pos[RING_VERTS * 4u];
    float uvs[RING_VERTS * 2u];
    uint8_t *cols = (uint8_t *)vrsx_ps3_ea_to_host(bridge, VS_EA_BASE + OFF_RING_COL, RING_VERTS * 4u);

    for (uint32_t i = 0; i < RING_SEGS; ++i) {
        float t = (float)i / (float)RING_SEGS;
        float a = t * 2.0f * VS_PI;
        float ca = cosf(a), sa = sinf(a);
        uint32_t vi = i * 2u;
        pos[(vi + 0u) * 4u + 0u] = r_in * ca;
        pos[(vi + 0u) * 4u + 1u] = r_in * sa;
        pos[(vi + 0u) * 4u + 2u] = 0.0f;
        pos[(vi + 0u) * 4u + 3u] = 1.0f;
        pos[(vi + 1u) * 4u + 0u] = r_out * ca;
        pos[(vi + 1u) * 4u + 1u] = r_out * sa;
        pos[(vi + 1u) * 4u + 2u] = 0.0f;
        pos[(vi + 1u) * 4u + 3u] = 1.0f;

        uvs[(vi + 0u) * 2u + 0u] = t * 6.0f;
        uvs[(vi + 0u) * 2u + 1u] = 0.0f;
        uvs[(vi + 1u) * 2u + 0u] = t * 6.0f;
        uvs[(vi + 1u) * 2u + 1u] = 1.0f;

        cols[(vi + 0u) * 4u + 0u] = 70u;
        cols[(vi + 0u) * 4u + 1u] = 180u;
        cols[(vi + 0u) * 4u + 2u] = 240u;
        cols[(vi + 0u) * 4u + 3u] = 255u;
        cols[(vi + 1u) * 4u + 0u] = 40u;
        cols[(vi + 1u) * 4u + 1u] = 90u;
        cols[(vi + 1u) * 4u + 2u] = 180u;
        cols[(vi + 1u) * 4u + 3u] = 255u;
    }

    vrsx_ps3_xdr_write_bef32_array(bridge, VS_EA_BASE + OFF_RING_POS_BE, pos, RING_VERTS * 4u);
    vrsx_ps3_xdr_write_bef32_array(bridge, VS_EA_BASE + OFF_RING_UV_BE,  uvs, RING_VERTS * 2u);

    uint32_t out_i = 0u;
    for (uint32_t i = 0; i < RING_SEGS; ++i) {
        uint32_t ni = (i + 1u) % RING_SEGS;
        uint16_t a0 = (uint16_t)(i  * 2u + 0u);
        uint16_t a1 = (uint16_t)(i  * 2u + 1u);
        uint16_t b0 = (uint16_t)(ni * 2u + 0u);
        uint16_t b1 = (uint16_t)(ni * 2u + 1u);
        uint16_t tri[6] = { a0, a1, b1, a0, b1, b0 };
        for (int k = 0; k < 6; ++k) {
            vrsx_ps3_xdr_write_be16(bridge, VS_EA_BASE + OFF_RING_IDX_BE + out_i * 2u, tri[k]);
            out_i++;
        }
    }
}

/* Guest PPU execution context dispatched through VppcDispatchTable */
typedef struct {
    VrsxPs3Bridge *bridge;
    VppcMemMap    *mem;
    float          angle;
} PpuVerticalSliceCtx;

static void ppu_build_frame_guest_fn(void *cpu_ctx) {
    PpuVerticalSliceCtx *ctx = (PpuVerticalSliceCtx *)cpu_ctx;
    VrsxPs3Bridge *b = ctx->bridge;

    /* 1. Compute 3D perspective * view * (RotY * RotX) MVP via VitaPPC NEON matrix math */
    float ay = ctx->angle;
    float ax = ctx->angle * 0.65f + 0.45f;
    float cy = cosf(ay), sy = sinf(ay);
    float cx = cosf(ax), sx = sinf(ax);

    VppcMtx44 rot_y = {{
        {  cy, 0.0f,  sy, 0.0f },
        { 0.0f, 1.0f, 0.0f, 0.0f },
        { -sy, 0.0f,  cy, 0.0f },
        { 0.0f, 0.0f, 0.0f, 1.0f }
    }};
    VppcMtx44 rot_x = {{
        { 1.0f, 0.0f, 0.0f, 0.0f },
        { 0.0f,  cx,  -sx,  0.0f },
        { 0.0f,  sx,   cx,  0.0f },
        { 0.0f, 0.0f, 0.0f, 1.0f }
    }};
    VppcMtx44 model;
    vppc_mtx44_mul(&model, &rot_y, &rot_x);

    /* Translate model to z = +2.65 in LH view space (z_ndc in [0, 1]) */
    VppcMtx44 view = {{
        { 1.0f, 0.0f, 0.0f, 0.0f  },
        { 0.0f, 1.0f, 0.0f, 0.0f  },
        { 0.0f, 0.0f, 1.0f, 2.65f },
        { 0.0f, 0.0f, 0.0f, 1.0f  }
    }};
    VppcMtx44 mv;
    vppc_mtx44_mul(&mv, &view, &model);

    const float aspect = 960.0f / 544.0f;
    const float f      = 1.7320508f; /* cot(60 deg / 2) */
    const float zn     = 0.2f;
    const float zf     = 20.0f;
    VppcMtx44 proj = {{
        { f / aspect, 0.0f, 0.0f,             0.0f },
        { 0.0f,       f,    0.0f,             0.0f },
        { 0.0f,       0.0f, zf / (zf - zn),   -(zf * zn) / (zf - zn) },
        { 0.0f,       0.0f, 1.0f,             0.0f }
    }};
    VppcMtx44 mvp;
    vppc_mtx44_mul(&mvp, &proj, &mv);

    /* 2. Store big-endian MVP matrix into shared VppcMemMap XDR RAM */
    uint8_t *mvp_be = vppc_mem_ptr(ctx->mem, (uint32_t)(VS_EA_BASE + OFF_PPU_MVP_BE), 1);
    if (mvp_be) {
        vppc_mtx44_store_be(mvp_be, &mvp);
    }

    /* 3. Emit big-endian NV4097 RSX pushbuffer into XDR for the SPU-deformed torus */
    vrsx_ps3_fifo_push_vp_const(b, 0u, &mvp.m[0][0], 4u);

    vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_DEPTH_TEST_ENABLE, 1u);
    vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_DEPTH_MASK, 1u);
    vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_DEPTH_FUNC, VRSX_CMP_LEQUAL);
    vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_CULL_FACE_ENABLE, 0u);

    vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_OFFSET + 0u * 4u, (1u << 31) | OFF_TORUS_DEFORM_BE);
    vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + 0u * 4u, (16u << 8) | (4u << 4) | VRSX_VTX_F32);
    vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_OFFSET + 3u * 4u, (1u << 31) | OFF_TORUS_COL);
    vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + 3u * 4u, (4u << 8) | (4u << 4) | VRSX_VTX_U8N);
    vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_OFFSET + 8u * 4u, (1u << 31) | OFF_TORUS_UV_BE);
    vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + 8u * 4u, (8u << 8) | (2u << 4) | VRSX_VTX_F32);

    vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_INDEX_ARRAY_ADDRESS, OFF_TORUS_IDX_BE);
    vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_INDEX_ARRAY_DMA, (VRSX_INDEX_U16 << 4) | VRSX_LOC_MAIN);
    /* Invalidate RSX vertex cache so freshly SPU-DMA'd big-endian vertices are unpacked */
    vrsx_ps3_fifo_invalidate_vbo(b);

    vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_BEGIN_END, VRSX_PRIM_TRIANGLES);
    /* NV4097_DRAW_INDEX_ARRAY encodes up to 256 indices per packet; submit in 240-index chunks */
    for (uint32_t first = 0u; first < TORUS_INDICES; first += 240u) {
        uint32_t cnt = TORUS_INDICES - first;
        if (cnt > 240u) cnt = 240u;
        vrsx_ps3_fifo_push_1(b, VRSX_NV4097_DRAW_INDEX_ARRAY, ((cnt - 1u) << 24) | first);
    }
    vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_BEGIN_END, VRSX_PRIM_NONE);
}

int main(void) {
    vppc_power_boost_clocks();
    vppc_thread_pin_current(VPPC_CORE_RENDER);

    /* 1. Initialize VitaGXM (with runtime libshacccg enabled) + VitaRSX */
    VgxmDesc gxm_desc;
    vgxm_desc_defaults(&gxm_desc);
    gxm_desc.enable_runtime_cg = true;
    if (vgxm_init(&gxm_desc) != VGXM_OK) {
        sceKernelExitProcess(1);
        return 1;
    }

    VrsxDesc rsx_desc;
    vrsx_desc_defaults(&rsx_desc);
    if (vrsx_init(&rsx_desc) != VRSX_OK) {
        vgxm_shutdown();
        sceKernelExitProcess(2);
        return 2;
    }

    vrsx_shader_set_lookup_callback(vs_shader_lookup, NULL);
    vrsx_shader_set_miss_callback(vs_shader_miss, NULL);

    /* 2. Initialize VitaPPC unified 4 MiB XDR guest RAM + O(1) PPU dispatch table */
    VppcMemConfig mcfg;
    memset(&mcfg, 0, sizeof(mcfg));
    mcfg.mem1_size = VS_XDR_SIZE;
    mcfg.mem1_mask = VS_XDR_SIZE - 1u;
    VppcMemMap vppc_mem;
    if (vppc_mem_init(&vppc_mem, &mcfg) != VPPC_OK) {
        vrsx_shutdown();
        vgxm_shutdown();
        sceKernelExitProcess(3);
        return 3;
    }

    VppcDispatchTable vppc_disp;
    vppc_dispatch_init(&vppc_disp, 0x80000000u, 0x00100000u);
    vppc_dispatch_set(&vppc_disp, PPU_PC_FRAME_BUILD, ppu_build_frame_guest_fn);

    /* 3. Initialize VitaRSX PS3 3-Way Bridge over VppcMemMap */
    VrsxPs3Bridge bridge;
    if (vrsx_ps3_bridge_init_vppc(&bridge, &vppc_mem, &vppc_disp,
                                  VS_EA_BASE, VS_IO_BASE,
                                  OFF_RSX_FIFO, VS_FIFO_BYTES) != VRSX_OK) {
        vppc_dispatch_shutdown(&vppc_disp);
        vppc_mem_shutdown(&vppc_mem);
        vrsx_shutdown();
        vgxm_shutdown();
        sceKernelExitProcess(4);
        return 4;
    }

    /* 4. Initialize VitaCell SPURS worker pool (Core 1 + Core 2) sharing VppcMemMap XDR */
    VcellSpursDesc spurs_desc;
    vcell_spurs_desc_defaults(&spurs_desc);
    vrsx_ps3_bridge_fill_vcell_addr_space(&bridge, &spurs_desc.addr_space);
    VcellSpurs *spurs = vcell_spurs_create(&spurs_desc);
    vrsx_ps3_bridge_attach_vcell(&bridge, spurs);

    /* 5. Populate shared XDR assets: NV47 FP16 ucode, DXT1 grid texture, 3D torus, static ring */
    build_nv47_fp16((uint32_t *)vrsx_ps3_ea_to_host(&bridge, VS_EA_BASE + OFF_FP16_UCODE, 32u));
    build_dxt1_grid((uint8_t *)vrsx_ps3_ea_to_host(&bridge, VS_EA_BASE + OFF_TEX_DXT1, 512u));
    build_torus_in_xdr(&bridge);
    build_static_ring_in_xdr(&bridge);

    /* 6. Upload static NV47 VP + FP16 binding + DXT1 texture + viewport via XDR RSX FIFO */
    uint32_t vp_ucode[4][4];
    build_nv47_vp(vp_ucode);

    vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_SURFACE_CLIP_HORIZONTAL, (960u << 16));
    vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_SURFACE_CLIP_VERTICAL,   (544u << 16));
    vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_VIEWPORT_HORIZONTAL,     (960u << 16));
    vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_VIEWPORT_VERTICAL,       (544u << 16));
    vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_SCISSOR_HORIZONTAL,      (960u << 16));
    vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_SCISSOR_VERTICAL,        (544u << 16));
    vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_COLOR_MASK,              0x01010101u);

    vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_TRANSFORM_PROGRAM_LOAD,  0u);
    vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_TRANSFORM_PROGRAM_START, 0u);
    vrsx_ps3_fifo_push_n(&bridge, VRSX_NV4097_SET_TRANSFORM_PROGRAM, &vp_ucode[0][0], 16u);
    vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_SHADER_PROGRAM, OFF_FP16_UCODE | 2u);

    uint32_t t0 = VRSX_NV4097_SET_TEXTURE_OFFSET_BASE;
    vrsx_ps3_fifo_push_1(&bridge, t0 + 0x00u, OFF_TEX_DXT1);
    vrsx_ps3_fifo_push_1(&bridge, t0 + 0x04u,
                         2u | (2u << 4) | ((VRSX_TEX_FMT_COMPRESSED_DXT1 | VRSX_TEX_FMT_LN_BIT) << 8) | (1u << 16));
    vrsx_ps3_fifo_push_1(&bridge, t0 + 0x08u, 1u | (1u << 8));
    vrsx_ps3_fifo_push_1(&bridge, t0 + 0x0Cu, 1u << 31);
    vrsx_ps3_fifo_push_1(&bridge, t0 + 0x14u, (2u << 16) | (2u << 24));
    vrsx_ps3_fifo_push_1(&bridge, t0 + 0x18u, (32u << 16) | 32u);
    vrsx_ps3_rsx_flush_and_reset(&bridge);

    FILE *init_log = fopen("ux0:data/vitaps3_vertical_slice.log", "w");
    if (init_log) {
        fprintf(init_log, "=== VitaPS3 Vertical Slice (VPS300001) ===\n");
        fclose(init_log);
    }

    /* 7. Record static orbital backdrop ring ONCE into a hardware VrsxCmdList */
    VrsxCmdList *static_ring_cl = vrsx_cmdlist_create(NULL);
    if (static_ring_cl && vrsx_cmdlist_begin_record(static_ring_cl) == VRSX_OK) {
        const float aspect = 544.0f / 960.0f;
        const float ring_mvp[16] = {
            0.70f * aspect, 0.0f,  0.0f, 0.0f,
            0.0f,           0.70f, 0.0f, 0.0f,
            0.0f,           0.0f,  0.1f, 0.85f,
            0.0f,           0.0f,  0.0f, 1.0f
        };
        vrsx_ps3_fifo_push_vp_const(&bridge, 0u, ring_mvp, 4u);
        vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_DEPTH_TEST_ENABLE, 1u);
        vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_DEPTH_MASK, 1u);
        vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_DEPTH_FUNC, VRSX_CMP_LEQUAL);
        vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_CULL_FACE_ENABLE, 0u);
        vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_OFFSET + 0u * 4u, (1u << 31) | OFF_RING_POS_BE);
        vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + 0u * 4u, (16u << 8) | (4u << 4) | VRSX_VTX_F32);
        vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_OFFSET + 3u * 4u, (1u << 31) | OFF_RING_COL);
        vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + 3u * 4u, (4u << 8) | (4u << 4) | VRSX_VTX_U8N);
        vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_OFFSET + 8u * 4u, (1u << 31) | OFF_RING_UV_BE);
        vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + 8u * 4u, (8u << 8) | (2u << 4) | VRSX_VTX_F32);
        vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_INDEX_ARRAY_ADDRESS, OFF_RING_IDX_BE);
        vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_INDEX_ARRAY_DMA, (VRSX_INDEX_U16 << 4) | VRSX_LOC_MAIN);
        vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_BEGIN_END, VRSX_PRIM_TRIANGLES);
        vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_DRAW_INDEX_ARRAY, ((RING_INDICES - 1u) << 24) | 0u);
        vrsx_ps3_fifo_push_1(&bridge, VRSX_NV4097_SET_BEGIN_END, VRSX_PRIM_NONE);
        vrsx_ps3_rsx_flush_and_reset(&bridge);
        vrsx_cmdlist_end_record(static_ring_cl);
    }

    init_log = fopen("ux0:data/vitaps3_vertical_slice.log", "a");
    if (init_log) {
        fprintf(init_log, "runtime_cg=%d static_cmdlist_valid=%d static_cmdlist_draws=%u\n",
                vgxm_runtime_cg_available() ? 1 : 0,
                vrsx_cmdlist_is_valid(static_ring_cl) ? 1 : 0,
                vrsx_cmdlist_draw_count(static_ring_cl));
        fclose(init_log);
    }

    /* 8. Main 60 FPS 3-Way PPU + SPU + RSX Render Loop */
    VppcFrameProf prof;
    vppc_prof_init(&prof);
    SceCtrlData pad;
    float angle = 0.0f;
    uint32_t frame = 0u;
    uint64_t acc_ppu_us = 0u, acc_spu_us = 0u, acc_rsx_us = 0u;
    uint32_t win_frames = 0u;

    for (;;) {
        uint64_t t_frame0 = vppc_time_us();
        sceCtrlPeekBufferPositive(0, &pad, 1);
        if (pad.buttons & SCE_CTRL_START) break;

        angle += 0.025f;

        /* Stage A: Launch SPU DMA + NEON FMA torus wave deformation on Core 1/2 */
        uint64_t t_spu0 = vppc_time_us();
        VrsxPs3SpuDeformArgs spu_args;
        memset(&spu_args, 0, sizeof(spu_args));
        spu_args.ea_in_be     = VS_EA_BASE + OFF_TORUS_BASE_BE;
        spu_args.ea_out_be    = VS_EA_BASE + OFF_TORUS_DEFORM_BE;
        spu_args.vertex_count = TORUS_VERTS;
        spu_args.scale[0]     = 1.0f + 0.12f * sinf(angle * 2.0f);
        spu_args.scale[1]     = 1.0f + 0.12f * cosf(angle * 1.7f);
        spu_args.scale[2]     = 1.0f + 0.12f * sinf(angle * 2.0f);
        spu_args.scale[3]     = 1.0f;
        spu_args.wave_amp     = 0.18f;
        spu_args.wave_phase   = angle * 3.5f;
        spu_args.wave_freq    = 7.0f;

        if (spurs) {
            VcellSpursJob job = {
                vrsx_ps3_spu_deform_verts_be_job, &spu_args, sizeof(spu_args), NULL, 0u
            };
            vrsx_ps3_spu_submit(&bridge, &job);
        }

        /* Stage B: Execute PPU guest function via VppcDispatchTable in parallel with SPU */
        uint64_t t_ppu0 = vppc_time_us();
        PpuVerticalSliceCtx pctx = { &bridge, &vppc_mem, angle };
        vrsx_ps3_ppu_call(&bridge, PPU_PC_FRAME_BUILD, &pctx);
        uint64_t t_ppu1 = vppc_time_us();

        /* Wait for SPU MFC PUT into XDR before RSX consumes the deformed vertices */
        if (spurs) {
            vrsx_ps3_spu_wait_idle(&bridge);
        }
        uint64_t t_spu1 = vppc_time_us();

        /* Stage C: VitaGXM frame + Clear + Hardware VrsxCmdList replay + XDR RSX FIFO flush */
        if (vgxm_begin_frame() != VGXM_OK) {
            vrsx_ps3_fifo_reset(&bridge);
            continue;
        }
        uint64_t t_rsx0 = vppc_time_us();

        /* Clear color & depth (starts VitaGXM scene pass cleanly) */
        const uint32_t clear_words[6] = {
            vppc_bswap32((1u << 18) | VRSX_NV4097_SET_COLOR_CLEAR_VALUE),
            vppc_bswap32(0xFF0E1424u),
            vppc_bswap32((1u << 18) | VRSX_NV4097_SET_ZSTENCIL_CLEAR_VALUE),
            vppc_bswap32(0xFFFFFF00u),
            vppc_bswap32((1u << 18) | VRSX_NV4097_CLEAR_SURFACE),
            vppc_bswap32(0xF3u)
        };
        vrsx_submit_fifo_words(clear_words, 6u);

        /* Replay static backdrop ring in 1 hardware sceGxmExecuteCommandList call */
        if (frame == 0u) {
            FILE *lf = fopen("ux0:data/vitaps3_vertical_slice.log", "a");
            if (lf) { fprintf(lf, "[f0] before_cmdlist_execute\n"); fclose(lf); }
        }
        if (vrsx_cmdlist_is_valid(static_ring_cl)) {
            vrsx_cmdlist_execute(static_ring_cl);
        }
        if (frame == 0u) {
            FILE *lf = fopen("ux0:data/vitaps3_vertical_slice.log", "a");
            if (lf) { fprintf(lf, "[f0] after_cmdlist_execute before_rsx_flush\n"); fclose(lf); }
        }

        /* Execute PPU's big-endian NV4097 pushbuffer directly from XDR */
        vrsx_ps3_rsx_flush_and_reset(&bridge);
        uint64_t t_rsx1 = vppc_time_us();

        if (frame == 0u) {
            FILE *lf = fopen("ux0:data/vitaps3_vertical_slice.log", "a");
            if (lf) { fprintf(lf, "[f0] after_rsx_flush before_flip\n"); fclose(lf); }
        }
        vrsx_flip();
        vgxm_end_frame();
        if (frame == 0u) {
            FILE *lf = fopen("ux0:data/vitaps3_vertical_slice.log", "a");
            if (lf) { fprintf(lf, "[f0] after_end_frame OK\n"); fclose(lf); }
        }
        uint64_t t_swap1 = vppc_time_us();

        acc_ppu_us += (t_ppu1 - t_ppu0);
        acc_spu_us += (t_spu1 - t_spu0);
        acc_rsx_us += (t_rsx1 - t_rsx0);
        win_frames++;
        frame++;
        vppc_prof_record(&prof, (t_spu1 - t_frame0), (t_rsx1 - t_rsx0), (t_swap1 - t_rsx1));

        if (vppc_prof_tick(&prof, 60u)) {
            uint64_t avg_ppu = acc_ppu_us / (win_frames ? win_frames : 1u);
            uint64_t avg_spu = acc_spu_us / (win_frames ? win_frames : 1u);
            uint64_t avg_rsx = acc_rsx_us / (win_frames ? win_frames : 1u);
            acc_ppu_us = acc_spu_us = acc_rsx_us = 0u;
            win_frames = 0u;

            VgxmStats gs;
            vgxm_get_stats(&gs);
            const VrsxStats *rs = vrsx_get_stats();
            VcellSpursStats ss = { 0 };
            if (spurs) vcell_spurs_get_stats(spurs, &ss);

            FILE *logf = fopen("ux0:data/vitaps3_vertical_slice.log", "a");
            if (logf) {
                fprintf(logf,
                        "frame=%u fps=%.1f ppu=%lluus spu_dma_neon=%lluus rsx=%lluus "
                        "fifo_pkts=%llu fifo_methods=%llu draws=%llu tris=%llu "
                        "cmdlist_exec=%llu spurs_done=%llu cdram=%.2f/%.2fMiB\n",
                        frame, prof.avg_fps,
                        (unsigned long long)avg_ppu,
                        (unsigned long long)avg_spu,
                        (unsigned long long)avg_rsx,
                        (unsigned long long)rs->fifo_packets,
                        (unsigned long long)rs->methods_executed,
                        (unsigned long long)rs->draw_calls,
                        (unsigned long long)rs->triangles_submitted,
                        (unsigned long long)rs->cmdlist_executes,
                        (unsigned long long)ss.jobs_completed,
                        (double)gs.cdram_used_bytes / (1024.0 * 1024.0),
                        (double)gs.cdram_total_bytes / (1024.0 * 1024.0));
                fclose(logf);
            }
        }
    }

    if (static_ring_cl) vrsx_cmdlist_destroy(static_ring_cl);
    vrsx_ps3_bridge_shutdown(&bridge);
    if (spurs) vcell_spurs_destroy(spurs);
    vppc_dispatch_shutdown(&vppc_disp);
    vppc_mem_shutdown(&vppc_mem);
    vrsx_shutdown();
    vs_shader_cache_shutdown();
    vgxm_shutdown();
    sceKernelExitProcess(0);
    return 0;
}
