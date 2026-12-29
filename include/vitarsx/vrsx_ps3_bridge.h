/* SPDX-License-Identifier: MIT */
#ifndef VRSX_PS3_BRIDGE_H
#define VRSX_PS3_BRIDGE_H

/*
 * Clean-Room Unified PS3 3-Way System Bridge (VitaPPC + VitaCell + VitaRSX + VitaGXM)
 *
 * Connects a single shared big-endian XDR main memory arena across all three PS3 subsystems:
 *   1. PPU (`VitaPPC`): big-endian XDR RAM (`VppcMemMap`) + O(1) radix dispatch (`VppcDispatchTable`)
 *   2. SPU (`VitaCell`): 256 KiB SPU Local Store + MFC DMA (`vcell_mfc_get`/`vcell_mfc_put`) into XDR
 *                        + NEON SPU SIMD (`vcell_spu_fma`) vertex transform/deformation
 *   3. RSX (`VitaRSX`): 1 MiB-mapped RSX Main IO window reading big-endian NV4097 pushbuffer rings
 *                       and SPU-produced big-endian vertex buffers directly from XDR.
 *
 * Link-Decoupling Guarantee:
 *   Core functions implemented in `vrsx_ps3_bridge.c` have ZERO link-time dependencies on
 *   `libVitaPPC.a` or `libVitaCell.a`. Existing `VitaRSX` consumers do not need to link them.
 *   When `<vitappc/vitappc.h>` and/or `<vitacell/vitacell.h>` are included before this header,
 *   zero-overhead inline adapters are automatically enabled to wire `VppcMemMap`,
 *   `VppcDispatchTable`, `VcellSpurs`, and `VcellSpuCtx` directly into `VrsxPs3Bridge`.
 */

#include "vitarsx.h"
#include <string.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Decoupled PPU indirect-call hook (e.g. backed by `vppc_dispatch_lookup`). */
typedef void (*VrsxPs3PpuDispatchFn)(void *dispatch_ctx, uint32_t guest_pc, void *cpu_ctx);

/** Decoupled SPU worker submit / wait hooks (e.g. backed by `vcell_spurs_submit`/`wait_idle`). */
typedef int (*VrsxPs3SpuSubmitFn)(void *spurs_ctx, const void *job_desc);
typedef int (*VrsxPs3SpuWaitFn)(void *spurs_ctx);

typedef struct {
    uint8_t             *xdr_host;         /* Backing host RAM for PS3 XDR (must stay valid while initialized) */
    uint32_t             xdr_size;         /* XDR size in bytes (non-zero multiple of 1 MiB) */
    uint64_t             xdr_ea_base;      /* Guest Effective Address base (e.g. 0x10000000ull or 0x80000000ull) */
    uint32_t             rsx_io_base;      /* RSX Main IO base offset (1 MiB aligned, default 0x00000000u) */
    uint32_t             fifo_xdr_offset;  /* Byte offset inside XDR for the RSX pushbuffer ring (4B aligned) */
    uint32_t             fifo_size_bytes;  /* Byte capacity of RSX pushbuffer ring inside XDR (4B aligned) */
    void                *ppu_dispatch_ctx; /* Optional PPU dispatch table pointer */
    VrsxPs3PpuDispatchFn ppu_dispatch_fn;  /* Optional PPU dispatch callback */
    void                *spurs_ctx;        /* Optional SPU SPURS pool pointer */
    VrsxPs3SpuSubmitFn   spu_submit_fn;    /* Optional SPU job submit callback (returns 0 on success) */
    VrsxPs3SpuWaitFn     spu_wait_fn;      /* Optional SPU wait-idle callback (returns 0 on success) */
} VrsxPs3BridgeDesc;

typedef struct {
    uint64_t ppu_calls;
    uint64_t spu_jobs_submitted;
    uint64_t spu_syncs;
    uint64_t rsx_flushes;
    uint64_t fifo_words_written;
    uint64_t fifo_bytes_executed;
} VrsxPs3BridgeStats;

typedef struct {
    bool                 initialized;
    uint8_t             *xdr_host;
    uint32_t             xdr_size;
    uint64_t             xdr_ea_base;
    uint32_t             rsx_io_base;
    uint32_t             fifo_xdr_offset;
    uint32_t             fifo_size_bytes;
    uint32_t             fifo_get; /* Current RSX IO GET offset */
    uint32_t             fifo_put; /* Current RSX IO PUT offset */
    void                *ppu_dispatch_ctx;
    VrsxPs3PpuDispatchFn ppu_dispatch_fn;
    void                *spurs_ctx;
    VrsxPs3SpuSubmitFn   spu_submit_fn;
    VrsxPs3SpuWaitFn     spu_wait_fn;
    VrsxPs3BridgeStats   stats;
} VrsxPs3Bridge;

/** Populate `desc` with safe PS3 3-way defaults (EA 0x10000000, IO 0, 64 KiB FIFO at XDR+0x0). */
void vrsx_ps3_bridge_desc_defaults(VrsxPs3BridgeDesc *desc);

/**
 * Initialize `bridge` and map the shared XDR arena into RSX Main IO space via `vrsx_map_io_memory`.
 * `vrsx_init()` must be called before initializing the bridge.
 */
VrsxResult vrsx_ps3_bridge_init(VrsxPs3Bridge *bridge, const VrsxPs3BridgeDesc *desc);

/** Unmap RSX Main IO space and clear `bridge` state (does not free caller-owned XDR/SPURS/PPU). */
void vrsx_ps3_bridge_shutdown(VrsxPs3Bridge *bridge);

/* ---- Unified Address Translation (PPU EA <-> XDR <-> RSX Main IO <-> Host) ---- */

/** Translate a PS3 guest Effective Address inside XDR to an RSX Main IO offset. */
bool vrsx_ps3_ea_to_io(const VrsxPs3Bridge *bridge, uint64_t guest_ea, uint32_t *out_io_offset);

/** Translate a PS3 guest Effective Address inside XDR to a host pointer (bounds-checked for `size_bytes`). */
void *vrsx_ps3_ea_to_host(const VrsxPs3Bridge *bridge, uint64_t guest_ea, size_t size_bytes);

/** Translate an RSX Main IO offset back to its PS3 guest Effective Address (returns 0 on OOB). */
uint64_t vrsx_ps3_io_to_ea(const VrsxPs3Bridge *bridge, uint32_t io_offset);

/* ---- Big-Endian PPU XDR Memory Accessors ---- */

uint32_t   vrsx_ps3_xdr_read_be32(const VrsxPs3Bridge *bridge, uint64_t guest_ea);
void       vrsx_ps3_xdr_write_be32(VrsxPs3Bridge *bridge, uint64_t guest_ea, uint32_t val);
float      vrsx_ps3_xdr_read_bef32(const VrsxPs3Bridge *bridge, uint64_t guest_ea);
void       vrsx_ps3_xdr_write_bef32(VrsxPs3Bridge *bridge, uint64_t guest_ea, float val);
void       vrsx_ps3_xdr_write_be16(VrsxPs3Bridge *bridge, uint64_t guest_ea, uint16_t val);
VrsxResult vrsx_ps3_xdr_write_be32_array(VrsxPs3Bridge *bridge, uint64_t guest_ea,
                                         const uint32_t *host_words, size_t count);
VrsxResult vrsx_ps3_xdr_write_bef32_array(VrsxPs3Bridge *bridge, uint64_t guest_ea,
                                          const float *host_floats, size_t count);

/* ---- Big-Endian PPU -> RSX FIFO Pushbuffer Ring in XDR ---- */

/** Reset FIFO ring GET/PUT pointers to the start of the XDR pushbuffer window. */
void vrsx_ps3_fifo_reset(VrsxPs3Bridge *bridge);

/** Return number of unexecuted 32-bit words currently queued in `[fifo_get, fifo_put)`. */
uint32_t vrsx_ps3_fifo_pending_words(const VrsxPs3Bridge *bridge);

/** Append a single-word incrementing NV4097 method command into XDR FIFO (stored big-endian). */
VrsxResult vrsx_ps3_fifo_push_1(VrsxPs3Bridge *bridge, uint32_t method, uint32_t val);

/** Append an N-word incrementing NV4097 method packet into XDR FIFO (stored big-endian). */
VrsxResult vrsx_ps3_fifo_push_n(VrsxPs3Bridge *bridge, uint32_t method,
                                const uint32_t *host_vals, uint32_t count);

/** Append an N-float incrementing NV4097 method packet into XDR FIFO (stored big-endian IEEE-754). */
VrsxResult vrsx_ps3_fifo_push_floats(VrsxPs3Bridge *bridge, uint32_t method,
                                     const float *host_floats, uint32_t count);

/** Append a VP constant upload (LOAD + up to 8 vec4s per packet) into XDR FIFO. */
VrsxResult vrsx_ps3_fifo_push_vp_const(VrsxPs3Bridge *bridge, uint32_t start_slot,
                                       const float *vec4_floats, uint32_t vec4_count);

/** Append already-big-endian raw RSX FIFO words into the XDR pushbuffer ring. */
VrsxResult vrsx_ps3_fifo_push_raw_be(VrsxPs3Bridge *bridge, const uint32_t *be_words,
                                     size_t word_count);

/** Emit `NV4097_INVALIDATE_VERTEX_CACHE_FILE` so RSX re-fetches SPU-updated vertices in XDR. */
VrsxResult vrsx_ps3_fifo_invalidate_vbo(VrsxPs3Bridge *bridge);

/* ---- 3-Way PPU / SPU / RSX Execution & Sync ---- */

/** Invoke a guest PPU function registered in the attached PPU dispatch table. */
VrsxResult vrsx_ps3_ppu_call(VrsxPs3Bridge *bridge, uint32_t guest_pc, void *cpu_ctx);

/** Submit a work descriptor to the attached SPU SPURS pool. */
VrsxResult vrsx_ps3_spu_submit(VrsxPs3Bridge *bridge, const void *job_desc);

/** Wait until all submitted SPU worker jobs have completed and DMA'd results back to XDR. */
VrsxResult vrsx_ps3_spu_wait_idle(VrsxPs3Bridge *bridge);

/** Execute pending big-endian RSX FIFO commands `[fifo_get, fifo_put)` directly from XDR. */
VrsxResult vrsx_ps3_rsx_flush(VrsxPs3Bridge *bridge);

/** Execute pending RSX FIFO commands from XDR and rewind the ring pointers for the next frame. */
VrsxResult vrsx_ps3_rsx_flush_and_reset(VrsxPs3Bridge *bridge);

/* =========================================================================
 * Optional Zero-Overhead VitaPPC Adapters (active when vitappc headers included)
 * ========================================================================= */
#if defined(VITAPPC_MEM_H) && defined(VITAPPC_DISPATCH_H)

static inline void vrsx_ps3_vppc_dispatch_trampoline(void *dispatch_ctx,
                                                     uint32_t guest_pc,
                                                     void *cpu_ctx) {
    const VppcDispatchTable *tbl = (const VppcDispatchTable *)dispatch_ctx;
    if (!tbl) return;
    VppcGuestFn fn = vppc_dispatch_lookup(tbl, guest_pc);
    if (fn) fn(cpu_ctx);
}

/** Attach an initialized `VppcDispatchTable` to `bridge`. */
static inline void vrsx_ps3_bridge_attach_vppc(VrsxPs3Bridge *bridge,
                                               VppcDispatchTable *dispatch) {
    if (!bridge) return;
    bridge->ppu_dispatch_ctx = dispatch;
    bridge->ppu_dispatch_fn  = dispatch ? vrsx_ps3_vppc_dispatch_trampoline : NULL;
}

/** Initialize `bridge` directly from a `VppcMemMap` XDR arena + `VppcDispatchTable`. */
static inline VrsxResult vrsx_ps3_bridge_init_vppc(VrsxPs3Bridge *bridge,
                                                   VppcMemMap *mem,
                                                   VppcDispatchTable *dispatch,
                                                   uint64_t xdr_ea_base,
                                                   uint32_t rsx_io_base,
                                                   uint32_t fifo_xdr_offset,
                                                   uint32_t fifo_size_bytes) {
    if (!bridge || !mem || !mem->mem1) return VRSX_ERR_INVALID_ARG;
    VrsxPs3BridgeDesc desc;
    vrsx_ps3_bridge_desc_defaults(&desc);
    desc.xdr_host         = mem->mem1;
    desc.xdr_size         = mem->mem1_size;
    desc.xdr_ea_base      = xdr_ea_base;
    desc.rsx_io_base      = rsx_io_base;
    desc.fifo_xdr_offset  = fifo_xdr_offset;
    desc.fifo_size_bytes  = fifo_size_bytes;
    desc.ppu_dispatch_ctx = dispatch;
    desc.ppu_dispatch_fn  = dispatch ? vrsx_ps3_vppc_dispatch_trampoline : NULL;
    return vrsx_ps3_bridge_init(bridge, &desc);
}

#endif /* VITAPPC_MEM_H && VITAPPC_DISPATCH_H */

/* =========================================================================
 * Optional Zero-Overhead VitaCell Adapters (active when vitacell headers included)
 * ========================================================================= */
#if defined(VITACELL_SPURS_H) && defined(VITACELL_MFC_H)

static inline int vrsx_ps3_vcell_submit_trampoline(void *spurs_ctx, const void *job_desc) {
    if (!spurs_ctx || !job_desc) return -1;
    return (int)vcell_spurs_submit((VcellSpurs *)spurs_ctx, (const VcellSpursJob *)job_desc);
}

static inline int vrsx_ps3_vcell_wait_trampoline(void *spurs_ctx) {
    if (!spurs_ctx) return -1;
    return (int)vcell_spurs_wait_idle((VcellSpurs *)spurs_ctx);
}

/** Populate a `VcellAddrSpace` so SPU MFC DMA maps directly into `bridge`'s XDR arena. */
static inline void vrsx_ps3_bridge_fill_vcell_addr_space(const VrsxPs3Bridge *bridge,
                                                         VcellAddrSpace *out_space) {
    if (!bridge || !out_space) return;
    out_space->ea_base   = bridge->xdr_ea_base;
    out_space->host_base = bridge->xdr_host;
    out_space->host_size = bridge->xdr_size;
}

/** Attach an initialized `VcellSpurs` worker pool to `bridge`. */
static inline void vrsx_ps3_bridge_attach_vcell(VrsxPs3Bridge *bridge, VcellSpurs *spurs) {
    if (!bridge) return;
    bridge->spurs_ctx     = spurs;
    bridge->spu_submit_fn = spurs ? vrsx_ps3_vcell_submit_trampoline : NULL;
    bridge->spu_wait_fn   = spurs ? vrsx_ps3_vcell_wait_trampoline : NULL;
}

#if defined(VITACELL_SPU_H)

/**
 * Reusable SPU vertex transform/deformation job payload:
 * Reads `vertex_count` big-endian float4 vertices from `ea_in_be` in XDR via `vcell_mfc_get`,
 * applies `out = in * scale + bias` via NEON `vcell_spu_fma` inside the 256 KiB SPU Local Store
 * (with optional radial wave displacement), and DMAs big-endian float4 results back to
 * `ea_out_be` in XDR via `vcell_mfc_put`.
 */
typedef struct {
    uint64_t ea_in_be;      /* XDR EA of source big-endian float4 vertices */
    uint64_t ea_out_be;     /* XDR EA of destination big-endian float4 vertices (RSX VBO) */
    uint32_t vertex_count;  /* Number of float4 vertices (16 bytes each) */
    float    scale[4];      /* Per-lane scale multiplier */
    float    bias[4];       /* Per-lane additive bias */
    float    wave_amp;      /* Optional sinusoidal radial ripple amplitude (0 = pure affine FMA) */
    float    wave_phase;    /* Wave phase in radians */
    float    wave_freq;     /* Spatial wave frequency */
} VrsxPs3SpuDeformArgs;

static inline uint32_t vrsx_ps3_bswap32_inline(uint32_t v) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_bswap32(v);
#else
    return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
           ((v & 0x00FF0000u) >> 8)  | ((v & 0xFF000000u) >> 24);
#endif
}

/** Standard VitaCell SPURS job implementing big-endian XDR -> SPU LS -> NEON FMA -> XDR. */
static inline void vrsx_ps3_spu_deform_verts_be_job(VcellSpuCtx *spu,
                                                    void *job_data,
                                                    uint32_t job_size,
                                                    void *user) {
    (void)user;
    if (!spu || !job_data || job_size < sizeof(VrsxPs3SpuDeformArgs)) return;
    const VrsxPs3SpuDeformArgs *args = (const VrsxPs3SpuDeformArgs *)job_data;
    if (args->vertex_count == 0u) return;

    /* Chunk in up to 1024 vertices (16 KiB = max single MFC transfer) inside SPU Local Store */
    const uint32_t ls_in_base  = 0x00004000u;
    const uint32_t ls_out_base = 0x00008000u;
    const uint32_t max_chunk   = 1024u;

    VcellQword v_scale;
    VcellQword v_bias;
    memcpy(v_scale.f32, args->scale, 16u);
    memcpy(v_bias.f32,  args->bias,  16u);

    uint32_t done = 0u;
    while (done < args->vertex_count) {
        uint32_t chunk = args->vertex_count - done;
        if (chunk > max_chunk) chunk = max_chunk;
        uint32_t bytes = chunk * 16u;
        uint64_t byte_off = (uint64_t)done * 16ull;

        if (vcell_mfc_get(&spu->mfc, ls_in_base, args->ea_in_be + byte_off, bytes, 0u) != VCELL_OK) {
            return;
        }
        vcell_mfc_write_tag_mask(&spu->mfc, 1u);
        (void)vcell_mfc_read_tag_status_all(&spu->mfc);

        const uint32_t *in_be = (const uint32_t *)(spu->mfc.ls + ls_in_base);
        uint32_t *out_be      = (uint32_t *)(spu->mfc.ls + ls_out_base);

        for (uint32_t i = 0; i < chunk; ++i) {
            VcellQword p;
            for (uint32_t k = 0; k < 4u; ++k) {
                uint32_t host_bits = vrsx_ps3_bswap32_inline(in_be[i * 4u + k]);
                memcpy(&p.f32[k], &host_bits, 4u);
            }

            VcellQword s = v_scale;
            if (args->wave_amp != 0.0f) {
                float w = 1.0f + args->wave_amp * sinf(p.f32[1] * args->wave_freq + args->wave_phase);
                s.f32[0] *= w;
                s.f32[2] *= w;
            }

            VcellQword res = vcell_spu_fma(p, s, v_bias);
            res.f32[3] = 1.0f;

            for (uint32_t k = 0; k < 4u; ++k) {
                uint32_t host_bits;
                memcpy(&host_bits, &res.f32[k], 4u);
                out_be[i * 4u + k] = vrsx_ps3_bswap32_inline(host_bits);
            }
        }

        if (vcell_mfc_put(&spu->mfc, ls_out_base, args->ea_out_be + byte_off, bytes, 0u) != VCELL_OK) {
            return;
        }
        (void)vcell_mfc_read_tag_status_all(&spu->mfc);
        done += chunk;
    }
}

#endif /* VITACELL_SPU_H */
#endif /* VITACELL_SPURS_H && VITACELL_MFC_H */

#ifdef __cplusplus
}
#endif

#endif /* VRSX_PS3_BRIDGE_H */
