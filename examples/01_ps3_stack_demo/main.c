/* SPDX-License-Identifier: MIT
 *
 * 01_ps3_stack_demo — Clean-room End-to-End PS3-on-Vita Stack Harness
 *
 * Exercises all three PS3 runtime libraries together on real PS Vita hardware:
 *   1. VitaPPC  : 444 MHz clock boost, VMX128/NEON 4x4 matrix math, big-endian helpers
 *   2. VitaCell : 2-worker SPURS job pool (Core 1 + Core 2), 256 KiB SPU Local Store
 *                 MFC GET/PUT DMA + ARMv7 NEON SPU SIMD (vcell_spu_fma) vertex animation
 *   3. VitaRSX  : 1 MiB-mapped RSX Main IO memory, big-endian NV47 DMA FIFO submission,
 *                 real NV47 VP + FP microcode -> Vita Cg -> VitaGXM pipeline cache,
 *                 native DXT1 texture pass-through, and indexed big-endian draw calls.
 *
 * Controls: Press START to exit cleanly. Writes live stats to ux0:data/vitarsx_ps3_demo.log.
 */

#include <vitagxm/vitagxm.h>
#include <vitarsx/vitarsx.h>
#include <vitacell/vitacell.h>
#include <vitappc/vitappc.h>

#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 2 MiB simulated PS3 Main/XDR IO buffer (1 MiB aligned) */
#define DEMO_IO_SIZE (2u * 1024u * 1024u)
static uint8_t s_rsx_io_mem[DEMO_IO_SIZE] __attribute__((aligned(4096)));

/* Layout inside RSX Main IO memory (location = VRSX_LOC_MAIN, offset = 0x00000000..): */
#define OFF_FP_UCODE  0x00000000u
#define OFF_VTX_POS   0x00010000u  /* 4 vertices * 16 bytes (be float4) */
#define OFF_VTX_COL   0x00011000u  /* 4 vertices * 4 bytes (u8n rgba) */
#define OFF_VTX_UV    0x00012000u  /* 4 vertices * 8 bytes (be float2) */
#define OFF_IDX_U16   0x00013000u  /* 6 big-endian uint16_t indices */
#define OFF_TEX_DXT1  0x00020000u  /* 16x16 DXT1 texture (128 bytes) */
#define OFF_SPU_IN    0x00030000u  /* Base quad positions for SPU animation job */

static uint32_t to_be32(uint32_t v) {
    return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
           ((v & 0x00FF0000u) >> 8)  | ((v & 0xFF000000u) >> 24);
}

static uint16_t to_be16(uint16_t v) {
    return (uint16_t)((v >> 8) | (v << 8));
}

static uint32_t f32_bits(float f) {
    union { float f; uint32_t u; } u;
    u.f = f;
    return u.u;
}

static uint32_t to_fp_raw_be(uint32_t host_w) {
    uint32_t swapped = (host_w << 16) | (host_w >> 16);
    return to_be32(swapped);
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

typedef struct {
    uint64_t ea_in;
    uint64_t ea_out;
    float    scale;
    float    bias_y;
} SpuAnimJobArgs;

/* Runs on Vita Core 1 / Core 2 inside VitaCell SPURS worker thread!
 * DMA-reads 4 float4 positions into SPU 256 KiB Local Store, runs ARMv7 NEON
 * vcell_spu_fma breathing animation, swaps to big-endian, and DMA-puts to RSX VBO. */
static void spu_animate_quad_job(VcellSpuCtx *spu, void *job_data, uint32_t job_size, void *user) {
    (void)job_size;
    (void)user;
    const SpuAnimJobArgs *args = (const SpuAnimJobArgs *)job_data;
    const uint32_t ls_in  = 0x1000u;
    const uint32_t ls_out = 0x2000u;

    vcell_mfc_get(&spu->mfc, ls_in, args->ea_in, 64u, 0u);
    vcell_mfc_write_tag_mask(&spu->mfc, 1u);
    (void)vcell_mfc_read_tag_status_all(&spu->mfc);

    VcellQword scale_v = { .f32 = { args->scale, args->scale, 1.0f, 1.0f } };
    VcellQword bias_v  = { .f32 = { 0.0f, args->bias_y, 0.0f, 0.0f } };

    const float *in_f = (const float *)(spu->mfc.ls + ls_in);
    uint32_t *out_be = (uint32_t *)(spu->mfc.ls + ls_out);

    for (uint32_t i = 0; i < 4u; ++i) {
        VcellQword p;
        memcpy(p.f32, in_f + i * 4u, 16u);
        VcellQword res = vcell_spu_fma(p, scale_v, bias_v);
        res.f32[3] = 1.0f;
        for (int k = 0; k < 4; ++k) {
            out_be[i * 4u + (uint32_t)k] = to_be32(f32_bits(res.f32[k]));
        }
    }

    vcell_mfc_put(&spu->mfc, ls_out, args->ea_out, 64u, 0u);
    (void)vcell_mfc_read_tag_status_all(&spu->mfc);
}

/* Build a 16x16 DXT1 checkerboard texture (4x4 blocks = 16 blocks * 8 bytes = 128 bytes) */
static void build_dxt1_checkerboard(uint8_t *dst) {
    /* Pure DXT1 blocks: alternating cyan (RGB565 0x07FF) & magenta (0xF81F) */
    for (uint32_t by = 0; by < 4u; ++by) {
        for (uint32_t bx = 0; bx < 4u; ++bx) {
            bool alt = ((bx ^ by) & 1u) != 0u;
            uint16_t c0 = alt ? 0xF81Fu : 0x07FFu;
            uint16_t c1 = alt ? 0xFFE0u : 0x001Fu;
            uint8_t *blk = dst + (by * 4u + bx) * 8u;
            blk[0] = (uint8_t)(c0 & 0xFFu);
            blk[1] = (uint8_t)(c0 >> 8);
            blk[2] = (uint8_t)(c1 & 0xFFu);
            blk[3] = (uint8_t)(c1 >> 8);
            /* 2-bit selector pattern: subtle diagonal gradient within each 4x4 block */
            blk[4] = 0x05u;
            blk[5] = 0x5Au;
            blk[6] = 0xAFu;
            blk[7] = 0xF5u;
        }
    }
}

/* Encode 4-instruction NV47 Vertex Program:
 *   DP4 o[0].x, v[0], c[0]
 *   DP4 o[0].y, v[0], c[1]
 *   DP4 o[0].z, v[0], c[2]
 *   DP4 o[0].w, v[0], c[3] (END)
 * (VitaRSX initializes o[1] = vin.v2 (COLOR0) and o[7] = vin.v3 (TEX0)) */
static void build_nv47_vp(uint32_t vp[4][4]) {
    memset(vp, 0, 4u * 4u * sizeof(uint32_t));
    uint32_t s0 = pack_vp_src(2u, 0u, 0u, 1u, 2u, 3u, false); /* INPUT v0.xyzw */
    uint32_t s1 = pack_vp_src(3u, 0u, 0u, 1u, 2u, 3u, false); /* CONST c[i].xyzw */
    static const uint8_t kMask[4] = { 0x8u, 0x4u, 0x2u, 0x1u };
    for (uint32_t i = 0; i < 4u; ++i) {
        vp[i][0] = 0u;
        vp[i][1] = (0x07u << 22) /* DP4 */ | (i << 12) /* const i */ | (0u << 8) /* v0 */
                 | ((s0 >> 9) & 0xFFu);
        vp[i][2] = ((s0 & 0x1FFu) << 23) | ((s1 & 0x1FFFFu) << 6);
        vp[i][3] = ((uint32_t)kMask[i] << 13) | (0u << 2) /* out_reg=0 (HPOS) */
                 | ((i == 3u) ? 1u : 0u);
    }
}

/* Encode 2-instruction NV47 Fragment Program:
 *   TEX r0.xyzw, v_tex0 (INPUT attr=2), unit 0
 *   MUL_SAT r0.xyzw, r0, v_col0 (INPUT attr=1) END=1 */
static void build_nv47_fp(uint32_t *dst_be_words) {
    memset(dst_be_words, 0, 8u * sizeof(uint32_t));
    uint32_t w0_tex = (0x17u << 24) | (2u << 19) | (0u << 13) | (0xFu << 9) | (0u << 1) | 0u;
    dst_be_words[0] = to_fp_raw_be(w0_tex);
    dst_be_words[1] = to_fp_raw_be(pack_fp_src(1u, 0u, 0u, 1u, 2u, 3u, false, false, 0u));

    uint32_t w0_mul = (1u << 31) | (0x02u << 24) | (1u << 19) | (0xFu << 9) | (0u << 1) | 1u;
    dst_be_words[4] = to_fp_raw_be(w0_mul);
    dst_be_words[5] = to_fp_raw_be(pack_fp_src(0u, 0u, 0u, 1u, 2u, 3u, false, false, 0u)); /* r[0] */
    dst_be_words[6] = to_fp_raw_be(pack_fp_src(1u, 0u, 0u, 1u, 2u, 3u, false, false, 0u)); /* v_col0 */
}

/* FIFO command builder helper (writes big-endian NV47 DMA words) */
typedef struct {
    uint32_t words[256];
    size_t   count;
} FifoBuf;

static void fifo_push_1(FifoBuf *f, uint32_t method, uint32_t val) {
    uint32_t hdr = (1u << 18) | (method & 0x3FFFCu);
    f->words[f->count++] = to_be32(hdr);
    f->words[f->count++] = to_be32(val);
}

static void fifo_push_n(FifoBuf *f, uint32_t method, const uint32_t *vals, uint32_t n) {
    uint32_t hdr = (n << 18) | (method & 0x3FFFCu);
    f->words[f->count++] = to_be32(hdr);
    for (uint32_t i = 0; i < n; ++i) {
        f->words[f->count++] = to_be32(vals[i]);
    }
}

/* Runtime Cg -> GXP shader cache (populated on first draw via VitaGXM libshacccg) */
#define DEMO_SHADER_CACHE_CAP 32u

typedef struct {
    bool        used;
    bool        is_vert;
    uint64_t    hash;
    VgxmShader *shader;
} DemoShaderEntry;

static DemoShaderEntry s_demo_shaders[DEMO_SHADER_CACHE_CAP];

static VgxmShader *demo_shader_lookup(bool is_vert, uint64_t hash, void *user) {
    (void)user;
    for (uint32_t i = 0; i < DEMO_SHADER_CACHE_CAP; ++i) {
        if (s_demo_shaders[i].used && s_demo_shaders[i].is_vert == is_vert &&
            s_demo_shaders[i].hash == hash) {
            return s_demo_shaders[i].shader;
        }
    }
    return NULL;
}

static void demo_shader_miss(bool is_vert, uint64_t hash, const char *cg_src,
                             size_t cg_len, void *user) {
    (void)user;
    if (!cg_src || cg_len == 0u) return;
    VgxmShaderStage stage = is_vert ? VGXM_STAGE_VERTEX : VGXM_STAGE_FRAGMENT;
    VgxmShader *sh = vgxm_shader_from_cg_cached("ux0:data/vitarsx_cache", cg_src, cg_len, stage);
    if (!sh) {
        sh = vgxm_shader_from_cg(cg_src, cg_len, stage, NULL);
    }
    FILE *logf = fopen("ux0:data/vitarsx_ps3_demo.log", "a");
    if (logf) {
        fprintf(logf, "[shader] %s hash=0x%016llx compiled=%s runtime_cg=%d\n",
                is_vert ? "VP" : "FP", (unsigned long long)hash,
                sh ? "OK" : "FAIL", vgxm_runtime_cg_available() ? 1 : 0);
        fclose(logf);
    }
    if (!sh) return;
    for (uint32_t i = 0; i < DEMO_SHADER_CACHE_CAP; ++i) {
        if (!s_demo_shaders[i].used) {
            s_demo_shaders[i].used    = true;
            s_demo_shaders[i].is_vert = is_vert;
            s_demo_shaders[i].hash    = hash;
            s_demo_shaders[i].shader  = sh;
            return;
        }
    }
    vgxm_shader_destroy(sh);
}

static void demo_shader_cache_shutdown(void) {
    for (uint32_t i = 0; i < DEMO_SHADER_CACHE_CAP; ++i) {
        if (s_demo_shaders[i].used && s_demo_shaders[i].shader) {
            vgxm_shader_destroy(s_demo_shaders[i].shader);
        }
    }
    memset(s_demo_shaders, 0, sizeof(s_demo_shaders));
}

int main(void) {
    vppc_power_boost_clocks();
    vppc_thread_pin_current(VPPC_CORE_RENDER);

    /* 1. Initialize VitaGXM (with runtime Cg compiler) + VitaRSX */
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

    vrsx_shader_set_lookup_callback(demo_shader_lookup, NULL);
    vrsx_shader_set_miss_callback(demo_shader_miss, NULL);

    memset(s_rsx_io_mem, 0, sizeof(s_rsx_io_mem));
    vrsx_map_io_memory(s_rsx_io_mem, 0x00000000u, sizeof(s_rsx_io_mem));

    /* 2. Populate static RSX IO assets: FP ucode, colors, UVs, BE indices, DXT1 texture, base quad */
    build_nv47_fp((uint32_t *)(s_rsx_io_mem + OFF_FP_UCODE));
    build_dxt1_checkerboard(s_rsx_io_mem + OFF_TEX_DXT1);

    const float base_quad[16] = {
        -0.55f, -0.55f, 0.0f, 1.0f,
         0.55f, -0.55f, 0.0f, 1.0f,
         0.55f,  0.55f, 0.0f, 1.0f,
        -0.55f,  0.55f, 0.0f, 1.0f,
    };
    memcpy(s_rsx_io_mem + OFF_SPU_IN, base_quad, sizeof(base_quad));

    const uint8_t quad_colors[16] = {
        255, 220, 220, 255,
        220, 255, 220, 255,
        220, 220, 255, 255,
        255, 255, 220, 255,
    };
    memcpy(s_rsx_io_mem + OFF_VTX_COL, quad_colors, sizeof(quad_colors));

    const float quad_uvs[8] = {
        0.0f, 0.0f,  1.0f, 0.0f,  1.0f, 1.0f,  0.0f, 1.0f
    };
    uint32_t *uv_be = (uint32_t *)(s_rsx_io_mem + OFF_VTX_UV);
    for (int i = 0; i < 8; ++i) uv_be[i] = to_be32(f32_bits(quad_uvs[i]));

    const uint16_t quad_idx[6] = { 0, 1, 2, 0, 2, 3 };
    uint16_t *idx_be = (uint16_t *)(s_rsx_io_mem + OFF_IDX_U16);
    for (int i = 0; i < 6; ++i) idx_be[i] = to_be16(quad_idx[i]);

    /* 3. Initialize VitaCell SPURS worker pool (2 SPU workers on Core 1 & Core 2) */
    VcellSpursDesc spurs_desc;
    vcell_spurs_desc_defaults(&spurs_desc);
    spurs_desc.addr_space.host_base = s_rsx_io_mem;
    spurs_desc.addr_space.ea_base   = 0x10000000ull;
    spurs_desc.addr_space.host_size = sizeof(s_rsx_io_mem);
    VcellSpurs *spurs = vcell_spurs_create(&spurs_desc);

    /* 4. Upload static NV47 Vertex Program + texture + vertex stream descriptors once */
    uint32_t vp_ucode[4][4];
    build_nv47_vp(vp_ucode);

    FifoBuf setup;
    setup.count = 0u;
    fifo_push_1(&setup, VRSX_NV4097_SET_SURFACE_CLIP_HORIZONTAL, (960u << 16));
    fifo_push_1(&setup, VRSX_NV4097_SET_SURFACE_CLIP_VERTICAL,   (544u << 16));
    fifo_push_1(&setup, VRSX_NV4097_SET_VIEWPORT_HORIZONTAL,     (960u << 16));
    fifo_push_1(&setup, VRSX_NV4097_SET_VIEWPORT_VERTICAL,       (544u << 16));
    fifo_push_1(&setup, VRSX_NV4097_SET_SCISSOR_HORIZONTAL,      (960u << 16));
    fifo_push_1(&setup, VRSX_NV4097_SET_SCISSOR_VERTICAL,        (544u << 16));
    fifo_push_1(&setup, VRSX_NV4097_SET_COLOR_MASK,              0x01010101u);
    fifo_push_1(&setup, VRSX_NV4097_SET_CULL_FACE_ENABLE,        0u);
    fifo_push_1(&setup, VRSX_NV4097_SET_DEPTH_TEST_ENABLE,       0u);

    /* Upload 4-instruction VP */
    fifo_push_1(&setup, VRSX_NV4097_SET_TRANSFORM_PROGRAM_LOAD,  0u);
    fifo_push_1(&setup, VRSX_NV4097_SET_TRANSFORM_PROGRAM_START, 0u);
    fifo_push_n(&setup, VRSX_NV4097_SET_TRANSFORM_PROGRAM, &vp_ucode[0][0], 16u);

    /* Bind FP in RSX Main IO (low 2 bits: 2 = MAIN) */
    fifo_push_1(&setup, VRSX_NV4097_SET_SHADER_PROGRAM, OFF_FP_UCODE | 2u);

    /* Bind Texture Unit 0: 16x16 linear DXT1 in MAIN IO */
    uint32_t tex0_base = VRSX_NV4097_SET_TEXTURE_OFFSET_BASE;
    fifo_push_1(&setup, tex0_base + 0x00u, OFF_TEX_DXT1);
    fifo_push_1(&setup, tex0_base + 0x04u,
                2u /* MAIN */ | (2u << 4) /* 2D */ | ((VRSX_TEX_FMT_COMPRESSED_DXT1 | VRSX_TEX_FMT_LN_BIT) << 8) | (1u << 16));
    fifo_push_1(&setup, tex0_base + 0x08u, 1u | (1u << 8)); /* REPEAT */
    fifo_push_1(&setup, tex0_base + 0x0Cu, 1u << 31);       /* ENABLE */
    fifo_push_1(&setup, tex0_base + 0x14u, (1u << 16) | (1u << 24)); /* NEAREST/LINEAR */
    fifo_push_1(&setup, tex0_base + 0x18u, (16u << 16) | 16u);

    /* Vertex attributes: slot 0=POS (4xF32, stride 16), slot 3=COL0 (4xU8N, stride 4), slot 8=TEX0 (2xF32, stride 8) */
    fifo_push_1(&setup, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_OFFSET + 0u * 4u, (1u << 31) | OFF_VTX_POS);
    fifo_push_1(&setup, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + 0u * 4u, (16u << 8) | (4u << 4) | VRSX_VTX_F32);
    fifo_push_1(&setup, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_OFFSET + 3u * 4u, (1u << 31) | OFF_VTX_COL);
    fifo_push_1(&setup, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + 3u * 4u, (4u << 8) | (4u << 4) | VRSX_VTX_U8N);
    fifo_push_1(&setup, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_OFFSET + 8u * 4u, (1u << 31) | OFF_VTX_UV);
    fifo_push_1(&setup, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + 8u * 4u, (8u << 8) | (2u << 4) | VRSX_VTX_F32);

    /* Big-endian U16 index buffer in MAIN IO */
    fifo_push_1(&setup, VRSX_NV4097_SET_INDEX_ARRAY_ADDRESS, OFF_IDX_U16);
    fifo_push_1(&setup, VRSX_NV4097_SET_INDEX_ARRAY_DMA, (VRSX_INDEX_U16 << 4) | VRSX_LOC_MAIN);
    vrsx_submit_fifo_words(setup.words, setup.count);

    /* 5. Main Render Loop */
    VppcFrameProf prof;
    vppc_prof_init(&prof);
    SceCtrlData pad;
    float angle = 0.0f;
    uint32_t frame = 0u;

    for (;;) {
        uint64_t t0 = vppc_time_us();
        sceCtrlPeekBufferPositive(0, &pad, 1);
        if (pad.buttons & SCE_CTRL_START) break;

        angle += 0.03f;

        /* Dispatch SPU vertex animation job on Core 1/2 via VitaCell SPURS */
        SpuAnimJobArgs job_args = {
            .ea_in  = 0x10000000ull + OFF_SPU_IN,
            .ea_out = 0x10000000ull + OFF_VTX_POS,
            .scale  = 0.85f + 0.15f * sinf(angle * 2.0f),
            .bias_y = 0.08f * cosf(angle * 1.5f),
        };
        if (spurs) {
            VcellSpursJob job = { spu_animate_quad_job, &job_args, sizeof(job_args), NULL, 0u };
            vcell_spurs_submit(spurs, &job);
        }

        /* Compute rotation + aspect-corrected matrix via VitaPPC VMX128/NEON */
        float c = cosf(angle);
        float s = sinf(angle);
        const float aspect = 544.0f / 960.0f;
        VppcMtx44 rot = {{
            {  c * aspect, -s * aspect, 0.0f, 0.0f },
            {  s,           c,          0.0f, 0.0f },
            {  0.0f,        0.0f,       1.0f, 0.0f },
            {  0.0f,        0.0f,       0.0f, 1.0f },
        }};
        VppcMtx44 ident = {{
            { 1,0,0,0 }, { 0,1,0,0 }, { 0,0,1,0 }, { 0,0,0,1 }
        }};
        VppcMtx44 mvp;
        vppc_mtx44_mul(&mvp, &rot, &ident);

        if (spurs) {
            vcell_spurs_wait_idle(spurs);
        }
        uint64_t t_cpu = vppc_time_us();

        /* Build per-frame big-endian RSX FIFO: clear + upload VP matrix + indexed draw */
        if (vgxm_begin_frame() != VGXM_OK) continue;

        FifoBuf fb;
        fb.count = 0u;
        fifo_push_1(&fb, VRSX_NV4097_SET_COLOR_CLEAR_VALUE, 0xFF141828u);
        fifo_push_1(&fb, VRSX_NV4097_CLEAR_SURFACE, 0xF3u);

        uint32_t c_words[16];
        for (int row = 0; row < 4; ++row) {
            for (int col = 0; col < 4; ++col) {
                c_words[row * 4 + col] = f32_bits(mvp.m[row][col]);
            }
        }
        fifo_push_1(&fb, VRSX_NV4097_SET_TRANSFORM_CONSTANT_LOAD, 0u);
        fifo_push_n(&fb, VRSX_NV4097_SET_TRANSFORM_CONSTANT_BASE, c_words, 16u);

        fifo_push_1(&fb, VRSX_NV4097_SET_BEGIN_END, VRSX_PRIM_TRIANGLES);
        fifo_push_1(&fb, VRSX_NV4097_DRAW_INDEX_ARRAY, ((6u - 1u) << 24) | 0u);
        fifo_push_1(&fb, VRSX_NV4097_SET_BEGIN_END, VRSX_PRIM_NONE);

        vrsx_submit_fifo_words(fb.words, fb.count);
        uint64_t t_gpu = vppc_time_us();
        vrsx_flip();
        vgxm_end_frame();
        uint64_t t_swap = vppc_time_us();

        vppc_prof_record(&prof, t_cpu - t0, t_gpu - t_cpu, t_swap - t_gpu);
        frame++;

        if (vppc_prof_tick(&prof, 120u)) {
            FILE *logf = fopen("ux0:data/vitarsx_ps3_demo.log", "a");
            if (logf) {
                const VrsxStats *rs = vrsx_get_stats();
                VcellSpursStats ss = {0};
                if (spurs) vcell_spurs_get_stats(spurs, &ss);
                fprintf(logf, "frame=%u fps=%.1f cpu=%.2fms gpu=%.2fms swap=%.2fms "
                              "draws=%llu tris=%llu tex_miss=%llu spurs_done=%llu tb=%llu\n",
                        frame, prof.avg_fps, prof.avg_cpu_ms, prof.avg_gpu_ms, prof.avg_swap_ms,
                        (unsigned long long)rs->draw_calls,
                        (unsigned long long)rs->triangles_submitted,
                        (unsigned long long)rs->tex_cache_misses,
                        (unsigned long long)ss.jobs_completed,
                        (unsigned long long)vcell_get_timebase());
                fclose(logf);
            }
        }
    }

    if (spurs) vcell_spurs_destroy(spurs);
    vrsx_shutdown();
    demo_shader_cache_shutdown();
    vgxm_shutdown();
    sceKernelExitProcess(0);
    return 0;
}
