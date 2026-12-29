/* SPDX-License-Identifier: MIT */
#include "vitarsx/vrsx_ps3_bridge.h"
#include "vrsx_internal.h"
#include <string.h>

static uint32_t f32_to_u32(float f) {
    uint32_t u;
    memcpy(&u, &f, sizeof(u));
    return u;
}

static float u32_to_f32(uint32_t u) {
    float f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

void vrsx_ps3_bridge_desc_defaults(VrsxPs3BridgeDesc *desc) {
    if (!desc) return;
    memset(desc, 0, sizeof(*desc));
    desc->xdr_ea_base     = 0x10000000ull;
    desc->rsx_io_base     = 0x00000000u;
    desc->fifo_xdr_offset = 0x00000000u;
    desc->fifo_size_bytes = 65536u;
}

VrsxResult vrsx_ps3_bridge_init(VrsxPs3Bridge *bridge, const VrsxPs3BridgeDesc *desc) {
    if (!bridge || !desc || !desc->xdr_host || desc->xdr_size == 0u) {
        return VRSX_ERR_INVALID_ARG;
    }
    if (!g_vrsx.initialized) {
        return VRSX_ERR_NOT_INIT;
    }
    if ((desc->xdr_size & (VRSX_IO_PAGE_SIZE - 1u)) != 0u ||
        (desc->rsx_io_base & (VRSX_IO_PAGE_SIZE - 1u)) != 0u) {
        return VRSX_ERR_INVALID_ARG;
    }
    if ((desc->fifo_xdr_offset & 3u) != 0u || (desc->fifo_size_bytes & 3u) != 0u ||
        desc->fifo_size_bytes < 16u ||
        (uint64_t)desc->fifo_xdr_offset + (uint64_t)desc->fifo_size_bytes > (uint64_t)desc->xdr_size) {
        return VRSX_ERR_INVALID_ARG;
    }

    VrsxResult mr = vrsx_map_io_memory(desc->xdr_host, desc->rsx_io_base, desc->xdr_size);
    if (mr != VRSX_OK) return mr;

    memset(bridge, 0, sizeof(*bridge));
    bridge->initialized      = true;
    bridge->xdr_host         = desc->xdr_host;
    bridge->xdr_size         = desc->xdr_size;
    bridge->xdr_ea_base      = desc->xdr_ea_base;
    bridge->rsx_io_base      = desc->rsx_io_base;
    bridge->fifo_xdr_offset  = desc->fifo_xdr_offset;
    bridge->fifo_size_bytes  = desc->fifo_size_bytes;
    bridge->fifo_get         = desc->rsx_io_base + desc->fifo_xdr_offset;
    bridge->fifo_put         = bridge->fifo_get;
    bridge->ppu_dispatch_ctx = desc->ppu_dispatch_ctx;
    bridge->ppu_dispatch_fn  = desc->ppu_dispatch_fn;
    bridge->spurs_ctx        = desc->spurs_ctx;
    bridge->spu_submit_fn    = desc->spu_submit_fn;
    bridge->spu_wait_fn      = desc->spu_wait_fn;
    return VRSX_OK;
}

void vrsx_ps3_bridge_shutdown(VrsxPs3Bridge *bridge) {
    if (!bridge || !bridge->initialized) return;
    (void)vrsx_unmap_io_memory(bridge->rsx_io_base, bridge->xdr_size);
    memset(bridge, 0, sizeof(*bridge));
}

bool vrsx_ps3_ea_to_io(const VrsxPs3Bridge *bridge, uint64_t guest_ea, uint32_t *out_io_offset) {
    if (!bridge || !bridge->initialized) return false;
    if (guest_ea < bridge->xdr_ea_base) return false;
    uint64_t rel = guest_ea - bridge->xdr_ea_base;
    if (rel >= (uint64_t)bridge->xdr_size) return false;
    if (out_io_offset) *out_io_offset = bridge->rsx_io_base + (uint32_t)rel;
    return true;
}

void *vrsx_ps3_ea_to_host(const VrsxPs3Bridge *bridge, uint64_t guest_ea, size_t size_bytes) {
    if (!bridge || !bridge->initialized || !bridge->xdr_host) return NULL;
    if (guest_ea < bridge->xdr_ea_base) return NULL;
    uint64_t rel = guest_ea - bridge->xdr_ea_base;
    if (rel > (uint64_t)bridge->xdr_size || (uint64_t)size_bytes > (uint64_t)bridge->xdr_size - rel) {
        return NULL;
    }
    return bridge->xdr_host + (size_t)rel;
}

uint64_t vrsx_ps3_io_to_ea(const VrsxPs3Bridge *bridge, uint32_t io_offset) {
    if (!bridge || !bridge->initialized) return 0ull;
    if (io_offset < bridge->rsx_io_base) return 0ull;
    uint32_t rel = io_offset - bridge->rsx_io_base;
    if (rel >= bridge->xdr_size) return 0ull;
    return bridge->xdr_ea_base + (uint64_t)rel;
}

uint32_t vrsx_ps3_xdr_read_be32(const VrsxPs3Bridge *bridge, uint64_t guest_ea) {
    const void *p = vrsx_ps3_ea_to_host(bridge, guest_ea, 4u);
    if (!p) return 0u;
    uint32_t raw;
    memcpy(&raw, p, 4u);
    return vrsx_bswap32(raw);
}

void vrsx_ps3_xdr_write_be32(VrsxPs3Bridge *bridge, uint64_t guest_ea, uint32_t val) {
    void *p = vrsx_ps3_ea_to_host(bridge, guest_ea, 4u);
    if (!p) return;
    uint32_t be = vrsx_bswap32(val);
    memcpy(p, &be, 4u);
}

float vrsx_ps3_xdr_read_bef32(const VrsxPs3Bridge *bridge, uint64_t guest_ea) {
    return u32_to_f32(vrsx_ps3_xdr_read_be32(bridge, guest_ea));
}

void vrsx_ps3_xdr_write_bef32(VrsxPs3Bridge *bridge, uint64_t guest_ea, float val) {
    vrsx_ps3_xdr_write_be32(bridge, guest_ea, f32_to_u32(val));
}

void vrsx_ps3_xdr_write_be16(VrsxPs3Bridge *bridge, uint64_t guest_ea, uint16_t val) {
    void *p = vrsx_ps3_ea_to_host(bridge, guest_ea, 2u);
    if (!p) return;
    uint16_t be = vrsx_bswap16(val);
    memcpy(p, &be, 2u);
}

VrsxResult vrsx_ps3_xdr_write_be32_array(VrsxPs3Bridge *bridge, uint64_t guest_ea,
                                         const uint32_t *host_words, size_t count) {
    if (!bridge || !bridge->initialized || (!host_words && count > 0u)) {
        return VRSX_ERR_INVALID_ARG;
    }
    if (count == 0u) return VRSX_OK;
    if (count > SIZE_MAX / 4u) return VRSX_ERR_INVALID_ARG;
    uint8_t *dst = (uint8_t *)vrsx_ps3_ea_to_host(bridge, guest_ea, count * 4u);
    if (!dst) return VRSX_ERR_INVALID_ARG;
    for (size_t i = 0; i < count; ++i) {
        uint32_t be = vrsx_bswap32(host_words[i]);
        memcpy(dst + i * 4u, &be, 4u);
    }
    return VRSX_OK;
}

VrsxResult vrsx_ps3_xdr_write_bef32_array(VrsxPs3Bridge *bridge, uint64_t guest_ea,
                                          const float *host_floats, size_t count) {
    if (!bridge || !bridge->initialized || (!host_floats && count > 0u)) {
        return VRSX_ERR_INVALID_ARG;
    }
    if (count == 0u) return VRSX_OK;
    if (count > SIZE_MAX / 4u) return VRSX_ERR_INVALID_ARG;
    uint8_t *dst = (uint8_t *)vrsx_ps3_ea_to_host(bridge, guest_ea, count * 4u);
    if (!dst) return VRSX_ERR_INVALID_ARG;
    for (size_t i = 0; i < count; ++i) {
        uint32_t be = vrsx_bswap32(f32_to_u32(host_floats[i]));
        memcpy(dst + i * 4u, &be, 4u);
    }
    return VRSX_OK;
}

void vrsx_ps3_fifo_reset(VrsxPs3Bridge *bridge) {
    if (!bridge || !bridge->initialized) return;
    bridge->fifo_get = bridge->rsx_io_base + bridge->fifo_xdr_offset;
    bridge->fifo_put = bridge->fifo_get;
}

uint32_t vrsx_ps3_fifo_pending_words(const VrsxPs3Bridge *bridge) {
    if (!bridge || !bridge->initialized || bridge->fifo_put < bridge->fifo_get) return 0u;
    return (bridge->fifo_put - bridge->fifo_get) >> 2;
}

static VrsxResult fifo_reserve_words(VrsxPs3Bridge *bridge, size_t word_count, uint8_t **out_ptr) {
    if (!bridge || !bridge->initialized || !out_ptr) return VRSX_ERR_INVALID_ARG;
    if (word_count > (size_t)(bridge->fifo_size_bytes >> 2)) return VRSX_ERR_OUT_OF_MEMORY;
    uint32_t bytes     = (uint32_t)(word_count * 4u);
    uint32_t ring_end  = bridge->rsx_io_base + bridge->fifo_xdr_offset + bridge->fifo_size_bytes;
    if (bridge->fifo_put > ring_end || bytes > ring_end - bridge->fifo_put) {
        return VRSX_ERR_OUT_OF_MEMORY;
    }
    uint32_t xdr_off = bridge->fifo_put - bridge->rsx_io_base;
    *out_ptr = bridge->xdr_host + xdr_off;
    bridge->fifo_put += bytes;
    bridge->stats.fifo_words_written += (uint64_t)word_count;
    return VRSX_OK;
}

VrsxResult vrsx_ps3_fifo_push_1(VrsxPs3Bridge *bridge, uint32_t method, uint32_t val) {
    uint8_t *dst = NULL;
    VrsxResult r = fifo_reserve_words(bridge, 2u, &dst);
    if (r != VRSX_OK) return r;
    uint32_t hdr = vrsx_bswap32((1u << 18) | (method & 0x1FFCu));
    uint32_t vbe = vrsx_bswap32(val);
    memcpy(dst + 0u, &hdr, 4u);
    memcpy(dst + 4u, &vbe, 4u);
    return VRSX_OK;
}

VrsxResult vrsx_ps3_fifo_push_n(VrsxPs3Bridge *bridge, uint32_t method,
                                const uint32_t *host_vals, uint32_t count) {
    if (!host_vals || count == 0u || count > 2047u) return VRSX_ERR_INVALID_ARG;
    uint8_t *dst = NULL;
    VrsxResult r = fifo_reserve_words(bridge, (size_t)count + 1u, &dst);
    if (r != VRSX_OK) return r;
    uint32_t hdr = vrsx_bswap32((count << 18) | (method & 0x1FFCu));
    memcpy(dst, &hdr, 4u);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t vbe = vrsx_bswap32(host_vals[i]);
        memcpy(dst + (size_t)(i + 1u) * 4u, &vbe, 4u);
    }
    return VRSX_OK;
}

VrsxResult vrsx_ps3_fifo_push_floats(VrsxPs3Bridge *bridge, uint32_t method,
                                     const float *host_floats, uint32_t count) {
    if (!host_floats || count == 0u || count > 2047u) return VRSX_ERR_INVALID_ARG;
    uint8_t *dst = NULL;
    VrsxResult r = fifo_reserve_words(bridge, (size_t)count + 1u, &dst);
    if (r != VRSX_OK) return r;
    uint32_t hdr = vrsx_bswap32((count << 18) | (method & 0x1FFCu));
    memcpy(dst, &hdr, 4u);
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t vbe = vrsx_bswap32(f32_to_u32(host_floats[i]));
        memcpy(dst + (size_t)(i + 1u) * 4u, &vbe, 4u);
    }
    return VRSX_OK;
}

VrsxResult vrsx_ps3_fifo_push_vp_const(VrsxPs3Bridge *bridge, uint32_t start_slot,
                                       const float *vec4_floats, uint32_t vec4_count) {
    if (!bridge || !vec4_floats || vec4_count == 0u ||
        start_slot >= VRSX_MAX_VP_CONSTANTS ||
        start_slot + vec4_count > VRSX_MAX_VP_CONSTANTS) {
        return VRSX_ERR_INVALID_ARG;
    }
    uint32_t done = 0u;
    while (done < vec4_count) {
        uint32_t chunk = vec4_count - done;
        if (chunk > 8u) chunk = 8u; /* NV4097_SET_TRANSFORM_CONSTANT_BASE holds 8 vec4s (32 words) */
        VrsxResult r = vrsx_ps3_fifo_push_1(bridge, VRSX_NV4097_SET_TRANSFORM_CONSTANT_LOAD,
                                            start_slot + done);
        if (r != VRSX_OK) return r;
        r = vrsx_ps3_fifo_push_floats(bridge, VRSX_NV4097_SET_TRANSFORM_CONSTANT_BASE,
                                      vec4_floats + (size_t)done * 4u, chunk * 4u);
        if (r != VRSX_OK) return r;
        done += chunk;
    }
    return VRSX_OK;
}

VrsxResult vrsx_ps3_fifo_push_raw_be(VrsxPs3Bridge *bridge, const uint32_t *be_words,
                                     size_t word_count) {
    if (!be_words && word_count > 0u) return VRSX_ERR_INVALID_ARG;
    if (word_count == 0u) return VRSX_OK;
    uint8_t *dst = NULL;
    VrsxResult r = fifo_reserve_words(bridge, word_count, &dst);
    if (r != VRSX_OK) return r;
    memcpy(dst, be_words, word_count * 4u);
    return VRSX_OK;
}

VrsxResult vrsx_ps3_fifo_invalidate_vbo(VrsxPs3Bridge *bridge) {
    return vrsx_ps3_fifo_push_1(bridge, VRSX_NV4097_INVALIDATE_VERTEX_CACHE_FILE, 1u);
}

VrsxResult vrsx_ps3_ppu_call(VrsxPs3Bridge *bridge, uint32_t guest_pc, void *cpu_ctx) {
    if (!bridge || !bridge->initialized) return VRSX_ERR_NOT_INIT;
    if (!bridge->ppu_dispatch_fn) return VRSX_ERR_UNSUPPORTED;
    bridge->ppu_dispatch_fn(bridge->ppu_dispatch_ctx, guest_pc, cpu_ctx);
    bridge->stats.ppu_calls++;
    return VRSX_OK;
}

VrsxResult vrsx_ps3_spu_submit(VrsxPs3Bridge *bridge, const void *job_desc) {
    if (!bridge || !bridge->initialized) return VRSX_ERR_NOT_INIT;
    if (!bridge->spu_submit_fn || !job_desc) return VRSX_ERR_INVALID_ARG;
    if (bridge->spu_submit_fn(bridge->spurs_ctx, job_desc) != 0) {
        return VRSX_ERR_UNSUPPORTED;
    }
    bridge->stats.spu_jobs_submitted++;
    return VRSX_OK;
}

VrsxResult vrsx_ps3_spu_wait_idle(VrsxPs3Bridge *bridge) {
    if (!bridge || !bridge->initialized) return VRSX_ERR_NOT_INIT;
    if (!bridge->spu_wait_fn) return VRSX_OK;
    if (bridge->spu_wait_fn(bridge->spurs_ctx) != 0) {
        return VRSX_ERR_UNSUPPORTED;
    }
    bridge->stats.spu_syncs++;
    return VRSX_OK;
}

VrsxResult vrsx_ps3_rsx_flush(VrsxPs3Bridge *bridge) {
    if (!bridge || !bridge->initialized) return VRSX_ERR_NOT_INIT;
    if (bridge->fifo_put == bridge->fifo_get) return VRSX_OK;
    if (bridge->fifo_put < bridge->fifo_get) return VRSX_ERR_BAD_FIFO;
    uint32_t bytes = bridge->fifo_put - bridge->fifo_get;
    VrsxResult r = vrsx_submit_fifo_io(bridge->fifo_get, bridge->fifo_put);
    if (r != VRSX_OK) return r;
    bridge->fifo_get = bridge->fifo_put;
    bridge->stats.rsx_flushes++;
    bridge->stats.fifo_bytes_executed += (uint64_t)bytes;
    return VRSX_OK;
}

VrsxResult vrsx_ps3_rsx_flush_and_reset(VrsxPs3Bridge *bridge) {
    VrsxResult r = vrsx_ps3_rsx_flush(bridge);
    if (r != VRSX_OK) return r;
    vrsx_ps3_fifo_reset(bridge);
    return VRSX_OK;
}
