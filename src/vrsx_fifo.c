/* SPDX-License-Identifier: MIT */
#include "vrsx_internal.h"
#include <string.h>

VrsxResult vrsx_map_io_memory(void *host_ptr, uint32_t io_offset, size_t size_bytes) {
    if (!host_ptr || size_bytes == 0u ||
        (io_offset & (VRSX_IO_PAGE_SIZE - 1u)) != 0u ||
        (size_bytes & (VRSX_IO_PAGE_SIZE - 1u)) != 0u) {
        return VRSX_ERR_INVALID_ARG;
    }
    uint32_t first_page = io_offset >> VRSX_IO_PAGE_SHIFT;
    uint32_t page_count = (uint32_t)(size_bytes >> VRSX_IO_PAGE_SHIFT);
    if (first_page + page_count > VRSX_MAX_IO_MAPPINGS) {
        return VRSX_ERR_INVALID_ARG;
    }
    uint8_t *base = (uint8_t *)host_ptr;
    for (uint32_t i = 0; i < page_count; ++i) {
        g_vrsx.io_pages[first_page + i] = base + ((size_t)i << VRSX_IO_PAGE_SHIFT);
    }
    g_vrsx.tex_mem_gen++;
    g_vrsx.vbo_mem_gen++;
    return VRSX_OK;
}

VrsxResult vrsx_unmap_io_memory(uint32_t io_offset, size_t size_bytes) {
    if (size_bytes == 0u ||
        (io_offset & (VRSX_IO_PAGE_SIZE - 1u)) != 0u ||
        (size_bytes & (VRSX_IO_PAGE_SIZE - 1u)) != 0u) {
        return VRSX_ERR_INVALID_ARG;
    }
    uint32_t first_page = io_offset >> VRSX_IO_PAGE_SHIFT;
    uint32_t page_count = (uint32_t)(size_bytes >> VRSX_IO_PAGE_SHIFT);
    if (first_page + page_count > VRSX_MAX_IO_MAPPINGS) {
        return VRSX_ERR_INVALID_ARG;
    }
    for (uint32_t i = 0; i < page_count; ++i) {
        g_vrsx.io_pages[first_page + i] = NULL;
    }
    g_vrsx.tex_mem_gen++;
    g_vrsx.vbo_mem_gen++;
    return VRSX_OK;
}

void *vrsx_addr_to_host(uint8_t location, uint32_t offset, size_t *out_avail_bytes) {
    if (out_avail_bytes) *out_avail_bytes = 0u;
    if (location == VRSX_LOC_LOCAL) {
        if (!g_vrsx.desc.local_vram_base || offset >= g_vrsx.desc.local_vram_size) {
            return NULL;
        }
        if (out_avail_bytes) {
            *out_avail_bytes = g_vrsx.desc.local_vram_size - offset;
        }
        return g_vrsx.desc.local_vram_base + offset;
    }
    uint32_t page = offset >> VRSX_IO_PAGE_SHIFT;
    uint32_t in_page = offset & (VRSX_IO_PAGE_SIZE - 1u);
    if (page >= VRSX_MAX_IO_MAPPINGS || !g_vrsx.io_pages[page]) {
        return NULL;
    }
    if (out_avail_bytes) {
        size_t avail = VRSX_IO_PAGE_SIZE - in_page;
        uint8_t *expected = g_vrsx.io_pages[page] + VRSX_IO_PAGE_SIZE;
        for (uint32_t p = page + 1u; p < VRSX_MAX_IO_MAPPINGS; ++p) {
            if (g_vrsx.io_pages[p] != expected) break;
            avail += VRSX_IO_PAGE_SIZE;
            expected += VRSX_IO_PAGE_SIZE;
        }
        *out_avail_bytes = avail;
    }
    return g_vrsx.io_pages[page] + in_page;
}

static void exec_method(uint32_t method, uint32_t val, bool non_inc,
                        VrsxState *st, VrsxStats *stats,
                        const VrsxFifoCallbacks *cbs, void *user) {
    if (stats) stats->methods_executed++;

    /* Vertex attribute offsets: 0x1680..0x16BC (16 slots) */
    if (method >= VRSX_NV4097_SET_VERTEX_DATA_ARRAY_OFFSET &&
        method < VRSX_NV4097_SET_VERTEX_DATA_ARRAY_OFFSET + VRSX_MAX_VERTEX_ATTRIBS * 4u) {
        uint32_t slot = (method - VRSX_NV4097_SET_VERTEX_DATA_ARRAY_OFFSET) >> 2;
        st->attribs[slot].location = (uint8_t)((val >> 31) & 1u);
        st->attribs[slot].offset   = val & 0x7FFFFFFFu;
        return;
    }

    /* Vertex attribute formats: 0x1740..0x177C (16 slots) */
    if (method >= VRSX_NV4097_SET_VERTEX_DATA_ARRAY_FORMAT &&
        method < VRSX_NV4097_SET_VERTEX_DATA_ARRAY_FORMAT + VRSX_MAX_VERTEX_ATTRIBS * 4u) {
        uint32_t slot = (method - VRSX_NV4097_SET_VERTEX_DATA_ARRAY_FORMAT) >> 2;
        st->attribs[slot].type      = (uint8_t)(val & 0x0Fu);
        st->attribs[slot].size      = (uint8_t)((val >> 4) & 0x0Fu);
        st->attribs[slot].stride    = (uint8_t)((val >> 8) & 0xFFu);
        st->attribs[slot].frequency = (uint16_t)((val >> 16) & 0xFFFFu);
        return;
    }

    /* Texture unit registers: 0x1A00..0x1BFC (16 units, 0x20 bytes each) */
    if (method >= VRSX_NV4097_SET_TEXTURE_OFFSET_BASE &&
        method < VRSX_NV4097_SET_TEXTURE_OFFSET_BASE + VRSX_MAX_FRAG_TEXTURES * 0x20u) {
        uint32_t rel  = method - VRSX_NV4097_SET_TEXTURE_OFFSET_BASE;
        uint32_t unit = rel >> 5;
        uint32_t reg  = rel & 0x1Cu;
        VrsxTextureState *t = &st->textures[unit];
        switch (reg) {
        case 0x00u: /* OFFSET */
            t->offset = val;
            break;
        case 0x04u: /* FORMAT */
            t->location  = (uint8_t)((val & 3u) == 2u ? VRSX_LOC_MAIN : VRSX_LOC_LOCAL);
            t->cubemap   = ((val >> 2) & 1u) != 0u;
            t->dimension = (uint8_t)((val >> 4) & 0x0Fu);
            t->format    = (uint8_t)((val >> 8) & 0xFFu);
            t->mipmaps   = (uint8_t)((val >> 16) & 0xFFFFu);
            break;
        case 0x08u: /* ADDRESS (wrap) */
            t->wrap_s = (uint8_t)(val & 0x0Fu);
            t->wrap_t = (uint8_t)((val >> 8) & 0x0Fu);
            t->wrap_r = (uint8_t)((val >> 16) & 0x0Fu);
            break;
        case 0x0Cu: /* CONTROL0 */
            t->enabled = ((val >> 31) & 1u) != 0u;
            break;
        case 0x10u: /* CONTROL1 (remap) */
            t->remap = val;
            break;
        case 0x14u: /* FILTER */
            t->min_filter = (uint8_t)((val >> 16) & 0x0Fu);
            t->mag_filter = (uint8_t)((val >> 24) & 0x0Fu);
            break;
        case 0x18u: /* IMAGE_RECT */
            t->height = (uint16_t)(val & 0xFFFFu);
            t->width  = (uint16_t)((val >> 16) & 0xFFFFu);
            break;
        default:
            break;
        }
        return;
    }

    /* Texture CONTROL3 (pitch + depth): 0x1840? Actually NV4097_SET_TEXTURE_CONTROL3 is 0x1840+?
     * No, NV4097_SET_TEXTURE_CONTROL3 is 0x1840 + 4*u on some docs or 0x1840 is CULL_FACE;
     * real NV4097_SET_TEXTURE_CONTROL3_0 is 0x1840? No: 0x0840..0x087C! */
    if (method >= 0x0840u && method < 0x0840u + VRSX_MAX_FRAG_TEXTURES * 4u) {
        uint32_t unit = (method - 0x0840u) >> 2;
        st->textures[unit].pitch = val & 0xFFFFFu;
        st->textures[unit].depth = (uint16_t)((val >> 20) & 0xFFFu);
        return;
    }

    /* Vertex Program microcode upload: 0x0B88..0x0C04 (32 words = 8 instructions per packet) */
    if (method >= VRSX_NV4097_SET_TRANSFORM_PROGRAM &&
        method < VRSX_NV4097_SET_TRANSFORM_PROGRAM + 32u * 4u) {
        uint32_t lane;
        if (non_inc) {
            lane = g_vrsx.vp_noninc_lane & 3u;
            g_vrsx.vp_noninc_lane = (uint8_t)((lane + 1u) & 3u);
        } else {
            uint32_t word_idx = (method - VRSX_NV4097_SET_TRANSFORM_PROGRAM) >> 2;
            lane = word_idx & 3u;
            g_vrsx.vp_noninc_lane = 0u;
        }
        uint32_t slot = st->vp_load_slot;
        if (slot < VRSX_MAX_VP_INSNS) {
            st->vp_ucode[slot][lane] = val;
            if (lane == 3u) {
                st->vp_load_slot = (slot + 1u) % VRSX_MAX_VP_INSNS;
                if (slot + 1u > st->vp_insn_count) {
                    st->vp_insn_count = slot + 1u;
                }
            }
            g_vrsx.vp_dirty = true;
        }
        return;
    }

    /* Vertex Program constants upload: 0x1F00..0x1F7C (32 words = 8 vec4s) */
    if (method >= VRSX_NV4097_SET_TRANSFORM_CONSTANT_BASE &&
        method < VRSX_NV4097_SET_TRANSFORM_CONSTANT_BASE + 32u * 4u) {
        uint32_t word_idx = (method - VRSX_NV4097_SET_TRANSFORM_CONSTANT_BASE) >> 2;
        uint32_t lane = word_idx & 3u;
        uint32_t slot = st->vp_const_load_slot + (word_idx >> 2);
        if (slot < VRSX_MAX_VP_CONSTANTS) {
            st->vp_constants[slot][lane] = vrsx_u32_to_f32(val);
            if (slot < g_vrsx.vp_const_dirty_min)      g_vrsx.vp_const_dirty_min = slot;
            if (slot + 1u > g_vrsx.vp_const_dirty_max) g_vrsx.vp_const_dirty_max = slot + 1u;
        }
        return;
    }

    switch (method) {
    case VRSX_NV4097_NO_OPERATION:
        break;
    case VRSX_NV4097_SET_REFERENCE:
        st->reference = val;
        if (cbs && cbs->on_reference) cbs->on_reference(val, user);
        break;
    case VRSX_NV4097_SET_SURFACE_CLIP_HORIZONTAL:
        st->surface.clip_x = (uint16_t)(val & 0xFFFFu);
        st->surface.clip_w = (uint16_t)((val >> 16) & 0xFFFFu);
        break;
    case VRSX_NV4097_SET_SURFACE_CLIP_VERTICAL:
        st->surface.clip_y = (uint16_t)(val & 0xFFFFu);
        st->surface.clip_h = (uint16_t)((val >> 16) & 0xFFFFu);
        break;
    case VRSX_NV4097_SET_SURFACE_FORMAT:
        st->surface.color_format = val & 0x1Fu;
        st->surface.depth_format = (val >> 5) & 0x07u;
        break;
    case VRSX_NV4097_SET_SURFACE_PITCH_A:
        st->surface.color_pitch[0] = val;
        break;
    case VRSX_NV4097_SET_SURFACE_COLOR_AOFFSET:
        st->surface.color_offset[0] = val;
        g_vrsx.tex_mem_gen++;
        break;
    case VRSX_NV4097_SET_SURFACE_ZETA_OFFSET:
        st->surface.zeta_offset = val;
        g_vrsx.tex_mem_gen++;
        break;
    case VRSX_NV4097_SET_SURFACE_COLOR_BOFFSET:
        st->surface.color_offset[1] = val;
        g_vrsx.tex_mem_gen++;
        break;
    case VRSX_NV4097_SET_SURFACE_PITCH_B:
        st->surface.color_pitch[1] = val;
        break;
    case VRSX_NV4097_SET_SURFACE_PITCH_Z:
        st->surface.zeta_pitch = val;
        break;
    case VRSX_NV4097_SET_COLOR_MASK:
        st->color_mask = val;
        break;
    case VRSX_NV4097_SET_ALPHA_TEST_ENABLE:
        st->alpha_test_enable = (val != 0u);
        break;
    case VRSX_NV4097_SET_ALPHA_FUNC:
        st->alpha_func = (uint16_t)(val & 0xFFFFu);
        break;
    case VRSX_NV4097_SET_ALPHA_REF:
        st->alpha_ref = (uint8_t)(val & 0xFFu);
        break;
    case VRSX_NV4097_SET_BLEND_ENABLE:
        st->blend_enable = (val != 0u);
        break;
    case VRSX_NV4097_SET_BLEND_FUNC_SFACTOR:
        st->blend_sfactor_rgb = (uint16_t)(val & 0xFFFFu);
        st->blend_sfactor_a   = (uint16_t)((val >> 16) & 0xFFFFu);
        break;
    case VRSX_NV4097_SET_BLEND_FUNC_DFACTOR:
        st->blend_dfactor_rgb = (uint16_t)(val & 0xFFFFu);
        st->blend_dfactor_a   = (uint16_t)((val >> 16) & 0xFFFFu);
        break;
    case VRSX_NV4097_SET_BLEND_COLOR:
        st->blend_color = val;
        break;
    case VRSX_NV4097_SET_BLEND_EQUATION:
        st->blend_op_rgb = (uint16_t)(val & 0xFFFFu);
        st->blend_op_a   = (uint16_t)((val >> 16) & 0xFFFFu);
        break;
    case VRSX_NV4097_SET_CLIP_MIN:
        st->clip_min = vrsx_u32_to_f32(val);
        break;
    case VRSX_NV4097_SET_CLIP_MAX:
        st->clip_max = vrsx_u32_to_f32(val);
        break;
    case VRSX_NV4097_SET_SCISSOR_HORIZONTAL:
        st->sc_x = (uint16_t)(val & 0xFFFFu);
        st->sc_w = (uint16_t)((val >> 16) & 0xFFFFu);
        break;
    case VRSX_NV4097_SET_SCISSOR_VERTICAL:
        st->sc_y = (uint16_t)(val & 0xFFFFu);
        st->sc_h = (uint16_t)((val >> 16) & 0xFFFFu);
        break;
    case VRSX_NV4097_SET_VIEWPORT_HORIZONTAL:
        st->vp_x = (uint16_t)(val & 0xFFFFu);
        st->vp_w = (uint16_t)((val >> 16) & 0xFFFFu);
        break;
    case VRSX_NV4097_SET_VIEWPORT_VERTICAL:
        st->vp_y = (uint16_t)(val & 0xFFFFu);
        st->vp_h = (uint16_t)((val >> 16) & 0xFFFFu);
        break;
    case VRSX_NV4097_SET_DEPTH_TEST_ENABLE:
        st->depth_test_enable = (val != 0u);
        break;
    case VRSX_NV4097_SET_DEPTH_MASK:
        st->depth_write_enable = (val != 0u);
        break;
    case VRSX_NV4097_SET_DEPTH_FUNC:
        st->depth_func = (uint16_t)(val & 0xFFFFu);
        break;
    case VRSX_NV4097_SET_CULL_FACE_ENABLE:
        st->cull_enable = (val != 0u);
        break;
    case VRSX_NV4097_SET_CULL_FACE:
        st->cull_face = (uint16_t)(val & 0xFFFFu);
        break;
    case VRSX_NV4097_SET_FRONT_FACE:
        st->front_face = (uint16_t)(val & 0xFFFFu);
        break;
    case VRSX_NV4097_SET_TRANSFORM_PROGRAM_LOAD:
        st->vp_load_slot = val % VRSX_MAX_VP_INSNS;
        g_vrsx.vp_noninc_lane = 0u;
        g_vrsx.vp_dirty = true;
        break;
    case VRSX_NV4097_SET_TRANSFORM_PROGRAM_START:
        st->vp_start_slot = val % VRSX_MAX_VP_INSNS;
        g_vrsx.vp_dirty = true;
        break;
    case VRSX_NV4097_SET_TRANSFORM_CONSTANT_LOAD:
        st->vp_const_load_slot = val;
        break;
    case VRSX_NV4097_SET_SHADER_PROGRAM:
        st->fp_location = (uint8_t)((val & 3u) == 2u ? VRSX_LOC_MAIN : VRSX_LOC_LOCAL);
        st->fp_offset   = val & 0xFFFFFFFCu;
        g_vrsx.fp_dirty = true;
        break;
    case VRSX_NV4097_SET_SHADER_CONTROL:
        st->fp_control = val;
        break;
    case VRSX_NV4097_SET_INDEX_ARRAY_ADDRESS:
        st->index_offset = val;
        break;
    case VRSX_NV4097_SET_INDEX_ARRAY_DMA:
        st->index_location = (uint8_t)(val & 0x0Fu);
        st->index_type     = (uint8_t)((val >> 4) & 0x0Fu);
        break;
    case VRSX_NV4097_SET_BEGIN_END:
        st->active_prim = (VrsxPrimitive)(val & 0x0Fu);
        break;
    case VRSX_NV4097_DRAW_ARRAYS: {
        uint32_t first = val & 0x00FFFFFFu;
        uint32_t count = ((val >> 24) & 0xFFu) + 1u;
        if (stats) stats->draw_calls++;
        if (cbs && cbs->on_draw_arrays && st->active_prim != VRSX_PRIM_NONE) {
            cbs->on_draw_arrays(st->active_prim, first, count, st, user);
        }
        break;
    }
    case VRSX_NV4097_DRAW_INDEX_ARRAY: {
        uint32_t first = val & 0x00FFFFFFu;
        uint32_t count = ((val >> 24) & 0xFFu) + 1u;
        if (stats) stats->draw_calls++;
        if (cbs && cbs->on_draw_indexed && st->active_prim != VRSX_PRIM_NONE) {
            cbs->on_draw_indexed(st->active_prim, first, count, st, user);
        }
        break;
    }
    case VRSX_NV4097_SET_ZSTENCIL_CLEAR_VALUE:
        st->clear_zstencil = val;
        break;
    case VRSX_NV4097_SET_COLOR_CLEAR_VALUE:
        st->clear_color = val;
        break;
    case VRSX_NV4097_CLEAR_SURFACE:
        if (stats) stats->clear_calls++;
        if (cbs && cbs->on_clear) cbs->on_clear(val, st, user);
        break;
    case VRSX_NV4097_SET_SEMAPHORE_OFFSET:
        st->semaphore_offset = val;
        break;
    case 0x1D60u: /* NV4097_INVALIDATE_L2 (texture / memory cache invalidation) */
    case 0x0300u: /* NV0039 DMA transfer buffer notify */
        g_vrsx.tex_mem_gen++;
        break;
    case 0x1710u: /* NV4097_INVALIDATE_VERTEX_CACHE_FILE */
    case 0x1714u: /* NV4097_INVALIDATE_VERTEX_FILE */
        g_vrsx.vbo_mem_gen++;
        break;
    case VRSX_NV4097_BACK_END_WRITE_SEMAPHORE:
        if (cbs && cbs->on_semaphore_release) {
            cbs->on_semaphore_release(st->semaphore_offset, val, user);
        }
        break;
    default:
        break;
    }
}

VrsxResult vrsx_fifo_exec_words(const uint32_t *be_words, size_t word_count,
                                VrsxState *state, VrsxStats *stats,
                                const VrsxFifoCallbacks *cbs, void *user) {
    if (!be_words || !state) return VRSX_ERR_INVALID_ARG;
    size_t i = 0u;
    while (i < word_count) {
        uint32_t hdr = vrsx_bswap32(be_words[i++]);
        if (hdr == 0u) continue;
        if (stats) stats->fifo_packets++;

        /* Control packets are only valid in IO execution mode */
        if ((hdr & 0xE0000003u) == 0x20000000u ||
            (hdr & 0x00000003u) == 0x00000002u ||
            hdr == 0x00020000u) {
            return VRSX_ERR_BAD_FIFO;
        }

        bool non_inc = (hdr & 0x40000000u) != 0u;
        uint32_t count = (hdr >> 18) & 0x7FFu;
        uint32_t method = hdr & 0x1FFCu;
        if (i + count > word_count) return VRSX_ERR_BAD_FIFO;

        for (uint32_t k = 0; k < count; ++k) {
            uint32_t val = vrsx_bswap32(be_words[i++]);
            exec_method(method, val, non_inc, state, stats, cbs, user);
            if (!non_inc) method += 4u;
        }
    }
    return VRSX_OK;
}

VrsxResult vrsx_fifo_exec_io(uint32_t io_get, uint32_t io_put,
                             VrsxState *state, VrsxStats *stats,
                             const VrsxFifoCallbacks *cbs, void *user) {
    if (!state) return VRSX_ERR_INVALID_ARG;
    uint32_t call_stack[VRSX_MAX_CALL_DEPTH];
    uint32_t call_sp = 0u;
    uint32_t cur = io_get;
    uint32_t safety_steps = 0u;
    const uint32_t max_steps = 1048576u;

    while ((cur != io_put || call_sp > 0u) && safety_steps < max_steps) {
        safety_steps++;
        size_t avail = 0u;
        const uint32_t *ptr = (const uint32_t *)vrsx_addr_to_host(VRSX_LOC_MAIN, cur, &avail);
        if (!ptr || avail < 4u) return VRSX_ERR_BAD_FIFO;

        uint32_t hdr = vrsx_bswap32(*ptr);
        cur += 4u;
        if (hdr == 0u) continue;
        if (stats) stats->fifo_packets++;

        /* JUMP */
        if ((hdr & 0xE0000003u) == 0x20000000u) {
            cur = hdr & 0x1FFFFFFCu;
            continue;
        }
        /* CALL */
        if ((hdr & 0x00000003u) == 0x00000002u) {
            if (call_sp >= VRSX_MAX_CALL_DEPTH) return VRSX_ERR_CALL_OVERFLOW;
            call_stack[call_sp++] = cur;
            cur = hdr & 0xFFFFFFFCu;
            continue;
        }
        /* RETURN */
        if (hdr == 0x00020000u) {
            if (call_sp == 0u) return VRSX_ERR_BAD_FIFO;
            cur = call_stack[--call_sp];
            continue;
        }

        bool non_inc = (hdr & 0x40000000u) != 0u;
        uint32_t count = (hdr >> 18) & 0x7FFu;
        uint32_t method = hdr & 0x1FFCu;
        for (uint32_t k = 0; k < count; ++k) {
            if (call_sp == 0u && cur == io_put) return VRSX_ERR_BAD_FIFO;
            size_t davail = 0u;
            const uint32_t *dptr = (const uint32_t *)vrsx_addr_to_host(VRSX_LOC_MAIN, cur, &davail);
            if (!dptr || davail < 4u) return VRSX_ERR_BAD_FIFO;
            uint32_t val = vrsx_bswap32(*dptr);
            cur += 4u;
            exec_method(method, val, non_inc, state, stats, cbs, user);
            if (!non_inc) method += 4u;
        }
    }
    return (safety_steps >= max_steps) ? VRSX_ERR_BAD_FIFO : VRSX_OK;
}
