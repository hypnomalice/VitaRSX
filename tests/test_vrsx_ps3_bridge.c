/* SPDX-License-Identifier: MIT */
#ifdef VRSX_TEST_HAS_VITAPPC_VITACELL
#include <vitappc/vitappc.h>
#include <vitacell/vitacell.h>
#endif

#include "vitarsx/vitarsx.h"
#include "vitarsx/vrsx_ps3_bridge.h"
#include "vrsx_test.h"

#include <math.h>
#include <string.h>

#define TEST_XDR_SIZE   (2u * 1024u * 1024u)
#define TEST_EA_BASE    0x10000000ull
#define TEST_IO_BASE    0x00000000u

#define OFF_FIFO        0x00000000u
#define FIFO_BYTES      0x00010000u
#define OFF_MVP_BE      0x00020000u
#define OFF_VTX_IN_BE   0x00030000u
#define OFF_VTX_OUT_BE  0x00031000u
#define OFF_VTX_COL     0x00032000u
#define OFF_IDX_BE      0x00033000u

#define PPU_PC_BUILD    0x80010000u

static int feq(float a, float b) {
    return fabsf(a - b) < 1e-4f;
}

typedef struct {
    VrsxPs3Bridge *bridge;
#ifdef VRSX_TEST_HAS_VITAPPC_VITACELL
    VppcMemMap    *vppc_mem;
    VppcMtx44      expected_mvp;
#else
    float          expected_mvp[16];
#endif
    uint32_t       index_count;
} PpuFrameCtx;

/* Simulated statically-recompiled big-endian PPU guest function:
 * computes a 4x4 MVP matrix, writes it big-endian to XDR, and builds an NV4097 RSX FIFO
 * pushbuffer directly inside XDR guest memory. */
static void ppu_guest_build_frame(void *cpu_ctx) {
    PpuFrameCtx *ctx = (PpuFrameCtx *)cpu_ctx;
    VrsxPs3Bridge *b = ctx->bridge;

#ifdef VRSX_TEST_HAS_VITAPPC_VITACELL
    VppcMtx44 scale_m = {{
        { 2.0f, 0.0f, 0.0f, 0.0f },
        { 0.0f, 3.0f, 0.0f, 0.0f },
        { 0.0f, 0.0f, 0.5f, 0.0f },
        { 0.0f, 0.0f, 0.0f, 1.0f }
    }};
    VppcMtx44 trans_m = {{
        { 1.0f, 0.0f, 0.0f, 0.25f },
        { 0.0f, 1.0f, 0.0f, -0.5f },
        { 0.0f, 0.0f, 1.0f, 0.75f },
        { 0.0f, 0.0f, 0.0f, 1.0f  }
    }};
    vppc_mtx44_mul(&ctx->expected_mvp, &scale_m, &trans_m);

    /* Store MVP into big-endian XDR through VppcMemMap pointer */
    uint8_t *mvp_host = vppc_mem_ptr(ctx->vppc_mem, (uint32_t)(TEST_EA_BASE + OFF_MVP_BE), 1);
    VRSX_CHECK(mvp_host != NULL);
    vppc_mtx44_store_be(mvp_host, &ctx->expected_mvp);

    /* Read back from big-endian XDR to confirm PPU<->Bridge unified XDR coherence */
    VppcMtx44 mvp_readback;
    vppc_mtx44_load_be(&mvp_readback, vrsx_ps3_ea_to_host(b, TEST_EA_BASE + OFF_MVP_BE, 64u));
    float mvp_flat[16];
    memcpy(mvp_flat, &mvp_readback.m[0][0], sizeof(mvp_flat));
#else
    const float init_mvp[16] = {
        2.0f, 0.0f, 0.0f,  0.5f,
        0.0f, 3.0f, 0.0f, -1.5f,
        0.0f, 0.0f, 0.5f,  0.375f,
        0.0f, 0.0f, 0.0f,  1.0f
    };
    memcpy(ctx->expected_mvp, init_mvp, sizeof(init_mvp));
    VRSX_CHECK(vrsx_ps3_xdr_write_bef32_array(b, TEST_EA_BASE + OFF_MVP_BE, init_mvp, 16u) == VRSX_OK);
    float mvp_flat[16];
    for (uint32_t i = 0; i < 16u; ++i) {
        mvp_flat[i] = vrsx_ps3_xdr_read_bef32(b, TEST_EA_BASE + OFF_MVP_BE + i * 4u);
    }
#endif

    uint32_t io_vtx_out = 0u, io_vtx_col = 0u, io_idx = 0u;
    VRSX_CHECK(vrsx_ps3_ea_to_io(b, TEST_EA_BASE + OFF_VTX_OUT_BE, &io_vtx_out));
    VRSX_CHECK(vrsx_ps3_ea_to_io(b, TEST_EA_BASE + OFF_VTX_COL,    &io_vtx_col));
    VRSX_CHECK(vrsx_ps3_ea_to_io(b, TEST_EA_BASE + OFF_IDX_BE,     &io_idx));

    /* Write NV4097 RSX pushbuffer directly into XDR */
    VRSX_CHECK(vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_DEPTH_TEST_ENABLE, 1u) == VRSX_OK);
    VRSX_CHECK(vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_DEPTH_FUNC, VRSX_CMP_LEQUAL) == VRSX_OK);
    VRSX_CHECK(vrsx_ps3_fifo_push_vp_const(b, 0u, mvp_flat, 4u) == VRSX_OK);

    /* Vertex attributes: slot 0 = SPU-transformed BE float4 positions, slot 3 = RGBA U8N */
    VRSX_CHECK(vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_OFFSET + 0u * 4u,
                                    (1u << 31) | io_vtx_out) == VRSX_OK);
    VRSX_CHECK(vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + 0u * 4u,
                                    (16u << 8) | (4u << 4) | VRSX_VTX_F32) == VRSX_OK);
    VRSX_CHECK(vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_OFFSET + 3u * 4u,
                                    (1u << 31) | io_vtx_col) == VRSX_OK);
    VRSX_CHECK(vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + 3u * 4u,
                                    (4u << 8) | (4u << 4) | VRSX_VTX_U8N) == VRSX_OK);

    VRSX_CHECK(vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_INDEX_ARRAY_ADDRESS, io_idx) == VRSX_OK);
    VRSX_CHECK(vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_INDEX_ARRAY_DMA,
                                    (VRSX_INDEX_U16 << 4) | VRSX_LOC_MAIN) == VRSX_OK);
    VRSX_CHECK(vrsx_ps3_fifo_invalidate_vbo(b) == VRSX_OK);

    VRSX_CHECK(vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_BEGIN_END, VRSX_PRIM_TRIANGLES) == VRSX_OK);
    VRSX_CHECK(vrsx_ps3_fifo_push_1(b, VRSX_NV4097_DRAW_INDEX_ARRAY,
                                    ((ctx->index_count - 1u) << 24) | 0u) == VRSX_OK);
    VRSX_CHECK(vrsx_ps3_fifo_push_1(b, VRSX_NV4097_SET_BEGIN_END, VRSX_PRIM_NONE) == VRSX_OK);
}

typedef struct {
    uint32_t      draws_seen;
    VrsxStdVertex unpacked[4];
    float         vp_c[4][4];
} RsxVerifyState;

static void on_rsx_verify_draw(VrsxPrimitive prim, uint32_t first, uint32_t count,
                               bool indexed, const VrsxState *st, void *user) {
    RsxVerifyState *vs = (RsxVerifyState *)user;
    VRSX_CHECK(prim == VRSX_PRIM_TRIANGLES);
    VRSX_CHECK(first == 0u);
    VRSX_CHECK(count == 6u);
    VRSX_CHECK(indexed);
    VRSX_CHECK(st->depth_test_enable);
    VRSX_CHECK(st->depth_func == VRSX_CMP_LEQUAL);

    memcpy(vs->vp_c, st->vp_constants, sizeof(vs->vp_c));
    VRSX_CHECK(vrsx_vtx_unpack_std(st, 0u, 4u, vs->unpacked) == VRSX_OK);
    vs->draws_seen++;
}

int main(void) {
    VrsxDesc rdesc;
    vrsx_desc_defaults(&rdesc);
    VRSX_CHECK(vrsx_init(&rdesc) == VRSX_OK);

    RsxVerifyState verify;
    memset(&verify, 0, sizeof(verify));
    vrsx_host_set_draw_callback(on_rsx_verify_draw, &verify);

    VrsxPs3Bridge bridge;

#ifdef VRSX_TEST_HAS_VITAPPC_VITACELL
    /* 1. Initialize real VitaPPC big-endian XDR guest RAM + O(1) radix dispatch table */
    VppcMemConfig mcfg;
    memset(&mcfg, 0, sizeof(mcfg));
    mcfg.mem1_size = TEST_XDR_SIZE;
    mcfg.mem1_mask = TEST_XDR_SIZE - 1u;
    VppcMemMap vppc_mem;
    VRSX_CHECK(vppc_mem_init(&vppc_mem, &mcfg) == VPPC_OK);

    VppcDispatchTable vppc_disp;
    VRSX_CHECK(vppc_dispatch_init(&vppc_disp, 0x80000000u, 0x00100000u) == VPPC_OK);
    VRSX_CHECK(vppc_dispatch_set(&vppc_disp, PPU_PC_BUILD, ppu_guest_build_frame) == VPPC_OK);

    VRSX_CHECK(vrsx_ps3_bridge_init_vppc(&bridge, &vppc_mem, &vppc_disp,
                                         TEST_EA_BASE, TEST_IO_BASE,
                                         OFF_FIFO, FIFO_BYTES) == VRSX_OK);

    /* 2. Initialize real VitaCell SPURS worker pool sharing the exact same VppcMemMap XDR! */
    VcellSpursDesc sdesc;
    vcell_spurs_desc_defaults(&sdesc);
    sdesc.worker_count = 1u;
    vrsx_ps3_bridge_fill_vcell_addr_space(&bridge, &sdesc.addr_space);
    VcellSpurs *spurs = vcell_spurs_create(&sdesc);
    VRSX_CHECK(spurs != NULL);
    vrsx_ps3_bridge_attach_vcell(&bridge, spurs);
#else
    static uint8_t s_standalone_xdr[TEST_XDR_SIZE];
    VrsxPs3BridgeDesc bdesc;
    vrsx_ps3_bridge_desc_defaults(&bdesc);
    bdesc.xdr_host        = s_standalone_xdr;
    bdesc.xdr_size        = TEST_XDR_SIZE;
    bdesc.xdr_ea_base     = TEST_EA_BASE;
    bdesc.rsx_io_base     = TEST_IO_BASE;
    bdesc.fifo_xdr_offset = OFF_FIFO;
    bdesc.fifo_size_bytes = FIFO_BYTES;
    VRSX_CHECK(vrsx_ps3_bridge_init(&bridge, &bdesc) == VRSX_OK);
#endif

    /* Verify unified EA <-> IO <-> Host translation */
    uint32_t io_chk = 0u;
    VRSX_CHECK(vrsx_ps3_ea_to_io(&bridge, TEST_EA_BASE + OFF_VTX_OUT_BE, &io_chk));
    VRSX_CHECK(io_chk == TEST_IO_BASE + OFF_VTX_OUT_BE);
    VRSX_CHECK(vrsx_ps3_io_to_ea(&bridge, io_chk) == TEST_EA_BASE + OFF_VTX_OUT_BE);

    /* Populate base big-endian quad vertices, U8N colors, and big-endian U16 indices in XDR */
    const float base_pos[16] = {
        -1.0f, -1.0f,  0.5f, 1.0f,
         1.0f, -1.0f,  0.5f, 1.0f,
         1.0f,  1.0f, -0.5f, 1.0f,
        -1.0f,  1.0f, -0.5f, 1.0f
    };
    VRSX_CHECK(vrsx_ps3_xdr_write_bef32_array(&bridge, TEST_EA_BASE + OFF_VTX_IN_BE, base_pos, 16u) == VRSX_OK);

    const uint8_t vtx_col[16] = {
        255,   0,   0, 255,
          0, 255,   0, 255,
          0,   0, 255, 255,
        255, 255,   0, 255
    };
    void *col_host = vrsx_ps3_ea_to_host(&bridge, TEST_EA_BASE + OFF_VTX_COL, sizeof(vtx_col));
    VRSX_CHECK(col_host != NULL);
    memcpy(col_host, vtx_col, sizeof(vtx_col));

    const uint16_t idx[6] = { 0, 1, 2, 0, 2, 3 };
    for (uint32_t i = 0; i < 6u; ++i) {
        vrsx_ps3_xdr_write_be16(&bridge, TEST_EA_BASE + OFF_IDX_BE + i * 2u, idx[i]);
    }

    /* 3. Execute PPU guest function via VppcDispatchTable -> writes MVP + RSX FIFO into XDR */
    PpuFrameCtx pctx;
    memset(&pctx, 0, sizeof(pctx));
    pctx.bridge      = &bridge;
    pctx.index_count = 6u;
#ifdef VRSX_TEST_HAS_VITAPPC_VITACELL
    pctx.vppc_mem = &vppc_mem;
    VRSX_CHECK(vrsx_ps3_ppu_call(&bridge, PPU_PC_BUILD, &pctx) == VRSX_OK);
    VRSX_CHECK(bridge.stats.ppu_calls == 1u);
#else
    ppu_guest_build_frame(&pctx);
#endif
    VRSX_CHECK(vrsx_ps3_fifo_pending_words(&bridge) > 20u);

    /* 4. Execute SPU worker via VcellSpurs: MFC GET from XDR -> SPU FMA -> MFC PUT to XDR */
    const float spu_scale[4] = { 2.0f, 0.5f, 4.0f, 1.0f };
    const float spu_bias[4]  = { 0.25f, -0.75f, 1.0f, 0.0f };
#ifdef VRSX_TEST_HAS_VITAPPC_VITACELL
    VrsxPs3SpuDeformArgs dargs;
    memset(&dargs, 0, sizeof(dargs));
    dargs.ea_in_be     = TEST_EA_BASE + OFF_VTX_IN_BE;
    dargs.ea_out_be    = TEST_EA_BASE + OFF_VTX_OUT_BE;
    dargs.vertex_count = 4u;
    memcpy(dargs.scale, spu_scale, sizeof(spu_scale));
    memcpy(dargs.bias,  spu_bias,  sizeof(spu_bias));

    VcellSpursJob sjob = {
        vrsx_ps3_spu_deform_verts_be_job, &dargs, sizeof(dargs), NULL, 0u
    };
    VRSX_CHECK(vrsx_ps3_spu_submit(&bridge, &sjob) == VRSX_OK);
    VRSX_CHECK(vrsx_ps3_spu_wait_idle(&bridge) == VRSX_OK);
    VRSX_CHECK(bridge.stats.spu_jobs_submitted == 1u);
    VRSX_CHECK(bridge.stats.spu_syncs == 1u);

    VcellSpursStats sstats;
    vcell_spurs_get_stats(spurs, &sstats);
    VRSX_CHECK(sstats.jobs_completed == 1u);
#else
    float out_pos[16];
    for (uint32_t v = 0; v < 4u; ++v) {
        for (uint32_t k = 0; k < 3u; ++k) {
            out_pos[v * 4u + k] = base_pos[v * 4u + k] * spu_scale[k] + spu_bias[k];
        }
        out_pos[v * 4u + 3u] = 1.0f;
    }
    VRSX_CHECK(vrsx_ps3_xdr_write_bef32_array(&bridge, TEST_EA_BASE + OFF_VTX_OUT_BE, out_pos, 16u) == VRSX_OK);
#endif

    /* 5. Flush big-endian RSX FIFO directly from XDR via vrsx_submit_fifo_io */
    VRSX_CHECK(vrsx_ps3_rsx_flush_and_reset(&bridge) == VRSX_OK);
    VRSX_CHECK(vrsx_ps3_fifo_pending_words(&bridge) == 0u);
    VRSX_CHECK(bridge.stats.rsx_flushes == 1u);
    VRSX_CHECK(bridge.stats.fifo_bytes_executed > 80u);
    VRSX_CHECK(verify.draws_seen == 1u);
    VRSX_CHECK(vrsx_get_stats()->triangles_submitted == 2u);

    /* Verify PPU MVP matrix arrived intact in RSX VP constants c[0..3] */
    for (int r = 0; r < 4; ++r) {
        for (int c = 0; c < 4; ++c) {
#ifdef VRSX_TEST_HAS_VITAPPC_VITACELL
            float exp_v = pctx.expected_mvp.m[r][c];
#else
            float exp_v = pctx.expected_mvp[r * 4 + c];
#endif
            VRSX_CHECK(feq(verify.vp_c[r][c], exp_v));
        }
    }

    /* Verify SPU MFC-DMA + FMA big-endian vertices unpacked accurately by RSX */
    for (uint32_t v = 0; v < 4u; ++v) {
        for (uint32_t k = 0; k < 3u; ++k) {
            float exp_p = base_pos[v * 4u + k] * spu_scale[k] + spu_bias[k];
            VRSX_CHECK(feq(verify.unpacked[v].v0[k], exp_p));
        }
        VRSX_CHECK(feq(verify.unpacked[v].v0[3], 1.0f));
    }
    /* Verify vertex 0 color (red) unpacked into v2 */
    VRSX_CHECK(feq(verify.unpacked[0].v2[0], 1.0f));
    VRSX_CHECK(feq(verify.unpacked[0].v2[1], 0.0f));
    VRSX_CHECK(feq(verify.unpacked[0].v2[3], 1.0f));

    /* 6. Also verify recording a PPU XDR pushbuffer into VrsxCmdList and replaying it */
    VrsxCmdList *cl = vrsx_cmdlist_create(NULL);
    VRSX_CHECK(cl != NULL);
    VRSX_CHECK(vrsx_cmdlist_begin_record(cl) == VRSX_OK);
#ifdef VRSX_TEST_HAS_VITAPPC_VITACELL
    VRSX_CHECK(vrsx_ps3_ppu_call(&bridge, PPU_PC_BUILD, &pctx) == VRSX_OK);
#else
    ppu_guest_build_frame(&pctx);
#endif
    VRSX_CHECK(vrsx_ps3_rsx_flush_and_reset(&bridge) == VRSX_OK);
    VRSX_CHECK(vrsx_cmdlist_end_record(cl) == VRSX_OK);
    VRSX_CHECK(vrsx_cmdlist_is_valid(cl));
    VRSX_CHECK(vrsx_cmdlist_draw_count(cl) == 1u);
    VRSX_CHECK(verify.draws_seen == 1u); /* Not executed yet during recording */
    VRSX_CHECK(vrsx_cmdlist_execute(cl) == VRSX_OK);
    VRSX_CHECK(verify.draws_seen == 2u);
    VRSX_CHECK(vrsx_get_stats()->cmdlist_executes == 1u);
    vrsx_cmdlist_destroy(cl);

    vrsx_ps3_bridge_shutdown(&bridge);
#ifdef VRSX_TEST_HAS_VITAPPC_VITACELL
    vcell_spurs_destroy(spurs);
    vppc_dispatch_shutdown(&vppc_disp);
    vppc_mem_shutdown(&vppc_mem);
    printf("[PASS] test_vrsx_ps3_bridge (FULL 3-way VitaPPC + VitaCell SPURS/MFC/FMA + VitaRSX + VrsxCmdList)\n");
#else
    printf("[PASS] test_vrsx_ps3_bridge (standalone bridge XDR + RSX FIFO + VrsxCmdList)\n");
#endif
    vrsx_shutdown();
    return 0;
}
