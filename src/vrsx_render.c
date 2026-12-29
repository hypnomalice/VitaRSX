/* SPDX-License-Identifier: MIT */
#include "vrsx_internal.h"
#include <stdlib.h>
#include <string.h>

VrsxGlobal g_vrsx;

void vrsx_desc_defaults(VrsxDesc *desc) {
    if (!desc) return;
    memset(desc, 0, sizeof(*desc));
    desc->max_tex_dim        = 512u; /* Automatic 2x downsample cap for Vita 128 MiB CDRAM */
    desc->max_tex_cache      = 128u;
    desc->use_lpddr_fallback = true;
    desc->flip_vertical      = false;
}

void vrsx_reset_state(void) {
    memset(&g_vrsx.state, 0, sizeof(g_vrsx.state));
    g_vrsx.state.vp_w = 960u;
    g_vrsx.state.vp_h = 544u;
    g_vrsx.state.sc_w = 960u;
    g_vrsx.state.sc_h = 544u;
    g_vrsx.state.clip_min = 0.0f;
    g_vrsx.state.clip_max = 1.0f;
    g_vrsx.state.color_mask = 0x01010101u;
    g_vrsx.state.depth_func = VRSX_CMP_LESS;
    g_vrsx.state.depth_write_enable = true;
    g_vrsx.state.blend_sfactor_rgb = VRSX_BLEND_ONE;
    g_vrsx.state.blend_sfactor_a   = VRSX_BLEND_ONE;
    g_vrsx.state.blend_dfactor_rgb = VRSX_BLEND_ZERO;
    g_vrsx.state.blend_dfactor_a   = VRSX_BLEND_ZERO;
    g_vrsx.state.blend_op_rgb      = VRSX_BLEND_OP_ADD;
    g_vrsx.state.blend_op_a        = VRSX_BLEND_OP_ADD;
}

VrsxResult vrsx_init(const VrsxDesc *desc) {
    if (g_vrsx.initialized) return VRSX_OK;
    memset(&g_vrsx, 0, sizeof(g_vrsx));
    if (desc) {
        g_vrsx.desc = *desc;
    } else {
        vrsx_desc_defaults(&g_vrsx.desc);
    }
    if (g_vrsx.desc.max_tex_cache == 0u) g_vrsx.desc.max_tex_cache = 128u;
    vrsx_reset_state();
    VrsxResult br = vrsx_backend_init();
    if (br != VRSX_OK) return br;
    g_vrsx.initialized = true;
    return VRSX_OK;
}

void vrsx_shutdown(void) {
    if (!g_vrsx.initialized) return;
    vrsx_backend_shutdown();
    memset(&g_vrsx, 0, sizeof(g_vrsx));
}

static const VrsxFifoCallbacks kBackendCbs = {
    vrsx_backend_on_clear,
    vrsx_backend_on_draw_arrays,
    vrsx_backend_on_draw_indexed,
    NULL,
    NULL
};

VrsxResult vrsx_submit_fifo_words(const uint32_t *be_words, size_t word_count) {
    if (!g_vrsx.initialized) return VRSX_ERR_NOT_INIT;
    return vrsx_fifo_exec_words(be_words, word_count, &g_vrsx.state, &g_vrsx.stats,
                                &kBackendCbs, NULL);
}

VrsxResult vrsx_submit_fifo_io(uint32_t io_get, uint32_t io_put) {
    if (!g_vrsx.initialized) return VRSX_ERR_NOT_INIT;
    return vrsx_fifo_exec_io(io_get, io_put, &g_vrsx.state, &g_vrsx.stats,
                             &kBackendCbs, NULL);
}

VrsxResult vrsx_flip(void) {
    if (!g_vrsx.initialized) return VRSX_ERR_NOT_INIT;
    return vrsx_backend_flip();
}

const VrsxState *vrsx_get_state(void) { return &g_vrsx.state; }
const VrsxStats *vrsx_get_stats(void) { return &g_vrsx.stats; }
void vrsx_reset_stats(void) { memset(&g_vrsx.stats, 0, sizeof(g_vrsx.stats)); }

static uint32_t prim_to_triangles(VrsxPrimitive prim, uint32_t count) {
    switch (prim) {
    case VRSX_PRIM_TRIANGLES:      return count / 3u;
    case VRSX_PRIM_TRIANGLE_STRIP:
    case VRSX_PRIM_TRIANGLE_FAN:
    case VRSX_PRIM_POLYGON:        return (count >= 3u) ? (count - 2u) : 0u;
    case VRSX_PRIM_QUADS:          return (count / 4u) * 2u;
    case VRSX_PRIM_QUAD_STRIP:     return (count >= 4u) ? ((count - 2u) / 2u) * 2u : 0u;
    default:                       return 0u;
    }
}

#ifdef VITARSX_HOST_ONLY

VrsxResult vrsx_backend_init(void) { return VRSX_OK; }
void vrsx_backend_shutdown(void) {}
VrsxResult vrsx_backend_flip(void) { return VRSX_OK; }

void vrsx_backend_on_clear(uint32_t mask, const VrsxState *state, void *user) {
    (void)mask; (void)state; (void)user;
}

void vrsx_backend_on_draw_arrays(VrsxPrimitive prim, uint32_t first, uint32_t count,
                                 const VrsxState *state, void *user) {
    (void)user;
    g_vrsx.stats.triangles_submitted += prim_to_triangles(prim, count);
    if (g_vrsx.host_draw_cb) {
        g_vrsx.host_draw_cb(prim, first, count, false, state, g_vrsx.host_draw_user);
    }
}

void vrsx_backend_on_draw_indexed(VrsxPrimitive prim, uint32_t first, uint32_t count,
                                  const VrsxState *state, void *user) {
    (void)user;
    g_vrsx.stats.triangles_submitted += prim_to_triangles(prim, count);
    if (g_vrsx.host_draw_cb) {
        g_vrsx.host_draw_cb(prim, first, count, true, state, g_vrsx.host_draw_user);
    }
}

void vrsx_host_set_draw_callback(VrsxHostDrawFn fn, void *user) {
    g_vrsx.host_draw_cb   = fn;
    g_vrsx.host_draw_user = user;
}

#else /* PlayStation Vita Hardware Backend (VitaGXM) */

#include <vitagxm/vitagxm.h>

typedef struct {
    bool         in_use;
    uint32_t     offset;
    uint8_t      location;
    uint8_t      format;
    uint16_t     width, height;
    uint64_t     content_hash;
    uint64_t     last_frame;
    VgxmTexture *tex;
} VrsxTexCacheSlot;

static struct {
    VrsxTexCacheSlot *tex_cache;
    uint32_t          tex_cap;
    uint64_t          frame_id;
    bool              pass_active;
} s_hw;

static VgxmDepthFunc map_depth_func(uint16_t f) {
    switch (f) {
    case VRSX_CMP_NEVER:    return VGXM_DEPTH_NEVER;
    case VRSX_CMP_LESS:     return VGXM_DEPTH_LESS;
    case VRSX_CMP_EQUAL:    return VGXM_DEPTH_EQUAL;
    case VRSX_CMP_LEQUAL:   return VGXM_DEPTH_LEQUAL;
    case VRSX_CMP_GREATER:  return VGXM_DEPTH_GREATER;
    case VRSX_CMP_NOTEQUAL: return VGXM_DEPTH_NOTEQUAL;
    case VRSX_CMP_GEQUAL:   return VGXM_DEPTH_GEQUAL;
    default:                return VGXM_DEPTH_ALWAYS;
    }
}

static VgxmWrap map_wrap(uint8_t w) {
    switch (w) {
    case 1u: return VGXM_WRAP_REPEAT;
    case 2u: return VGXM_WRAP_MIRROR;
    default: return VGXM_WRAP_CLAMP;
    }
}

static VgxmFilter map_filter(uint8_t f) {
    return (f == 1u || f == 3u || f == 5u) ? VGXM_FILTER_NEAREST : VGXM_FILTER_LINEAR;
}

VrsxResult vrsx_backend_init(void) {
    memset(&s_hw, 0, sizeof(s_hw));
    s_hw.tex_cap = g_vrsx.desc.max_tex_cache;
    s_hw.tex_cache = (VrsxTexCacheSlot *)calloc(s_hw.tex_cap, sizeof(VrsxTexCacheSlot));
    if (!s_hw.tex_cache) return VRSX_ERR_OUT_OF_MEMORY;
    return VRSX_OK;
}

void vrsx_backend_shutdown(void) {
    if (s_hw.pass_active) {
        vgxm_end_pass();
        s_hw.pass_active = false;
    }
    if (s_hw.tex_cache) {
        for (uint32_t i = 0; i < s_hw.tex_cap; ++i) {
            if (s_hw.tex_cache[i].in_use && s_hw.tex_cache[i].tex) {
                vgxm_texture_destroy(s_hw.tex_cache[i].tex);
            }
        }
        free(s_hw.tex_cache);
    }
    memset(&s_hw, 0, sizeof(s_hw));
}

static VgxmTexture *resolve_rsx_texture(const VrsxTextureState *ts) {
    if (!ts || !ts->enabled || ts->width == 0u || ts->height == 0u) return NULL;
    size_t avail = 0u;
    const void *src = vrsx_addr_to_host(ts->location, ts->offset, &avail);
    if (!src || avail == 0u) return NULL;

    uint32_t elem = vrsx_tex_element_bytes(ts->format);
    if (elem == 0u) return NULL;
    size_t raw_bytes = vrsx_tex_is_dxt(ts->format)
        ? ((size_t)((ts->width + 3u) / 4u) * ((ts->height + 3u) / 4u) * elem)
        : ((size_t)ts->width * ts->height * elem);
    if (raw_bytes > avail) raw_bytes = avail;
    uint64_t chash = vrsx_tex_hash_bytes(src, raw_bytes);

    uint32_t evict = 0u;
    uint64_t oldest = UINT64_MAX;
    for (uint32_t i = 0; i < s_hw.tex_cap; ++i) {
        VrsxTexCacheSlot *e = &s_hw.tex_cache[i];
        if (e->in_use && e->offset == ts->offset && e->location == ts->location &&
            e->format == ts->format && e->width == ts->width && e->height == ts->height &&
            e->content_hash == chash) {
            e->last_frame = s_hw.frame_id;
            vgxm_texture_set_sampler(e->tex, map_filter(ts->min_filter), map_filter(ts->mag_filter),
                                     map_wrap(ts->wrap_s), map_wrap(ts->wrap_t));
            g_vrsx.stats.tex_cache_hits++;
            return e->tex;
        }
        if (!e->in_use) {
            evict = i;
            oldest = 0u;
        } else if (e->last_frame < oldest) {
            oldest = e->last_frame;
            evict = i;
        }
    }

    g_vrsx.stats.tex_cache_misses++;
    VgxmTextureDesc td;
    memset(&td, 0, sizeof(td));
    td.width      = ts->width;
    td.height     = ts->height;
    td.mip_levels = 1u;
    td.domain     = VGXM_MEM_CDRAM;
    td.min_filter = map_filter(ts->min_filter);
    td.mag_filter = map_filter(ts->mag_filter);
    td.wrap_u     = map_wrap(ts->wrap_s);
    td.wrap_v     = map_wrap(ts->wrap_t);

    VgxmTexture *gpu = NULL;
    if (vrsx_tex_is_dxt(ts->format)) {
        uint8_t base = vrsx_tex_base_format(ts->format);
        size_t dxt_sz = ((size_t)((ts->width + 3u) / 4u) * ((ts->height + 3u) / 4u) * elem);
        uint8_t *buf = (uint8_t *)malloc(dxt_sz);
        if (buf) {
            if (vrsx_tex_extract_dxt(src, ts->format, ts->width, ts->height, ts->pitch, buf) == VRSX_OK) {
                td.format = (base == VRSX_TEX_FMT_COMPRESSED_DXT1) ? VGXM_TEX_DXT1
                          : (base == VRSX_TEX_FMT_COMPRESSED_DXT23) ? VGXM_TEX_DXT3 : VGXM_TEX_DXT5;
                td.swizzled = true;
                td.initial_data = buf;
                td.initial_bytes = dxt_sz;
                gpu = vgxm_texture_create(&td);
                if (!gpu && g_vrsx.desc.use_lpddr_fallback) {
                    td.domain = VGXM_MEM_LPDDR;
                    gpu = vgxm_texture_create(&td);
                }
            }
            free(buf);
        }
    } else {
        uint32_t w = ts->width, h = ts->height;
        size_t rgba_sz = (size_t)w * h * 4u;
        uint8_t *buf = (uint8_t *)malloc(rgba_sz);
        if (buf) {
            if (vrsx_tex_decode_rgba8(src, ts->format, w, h, ts->pitch, buf) == VRSX_OK) {
                while (g_vrsx.desc.max_tex_dim > 0u &&
                       (w > g_vrsx.desc.max_tex_dim || h > g_vrsx.desc.max_tex_dim) &&
                       w >= 4u && h >= 4u) {
                    uint8_t *half = (uint8_t *)malloc((size_t)(w >> 1) * (h >> 1) * 4u);
                    if (!half) break;
                    vrsx_tex_downsample_2x_rgba8(buf, w, h, half);
                    free(buf);
                    buf = half;
                    w >>= 1;
                    h >>= 1;
                    g_vrsx.stats.tex_downsamples++;
                }
                td.width         = w;
                td.height        = h;
                td.format        = VGXM_TEX_RGBA8;
                td.swizzled      = (w >= 8u && h >= 8u && (w & (w - 1u)) == 0u && (h & (h - 1u)) == 0u);
                td.initial_data  = buf;
                td.initial_bytes = (size_t)w * h * 4u;
                gpu = vgxm_texture_create(&td);
                if (!gpu && g_vrsx.desc.use_lpddr_fallback) {
                    td.domain = VGXM_MEM_LPDDR;
                    gpu = vgxm_texture_create(&td);
                }
            }
            free(buf);
        }
    }

    if (!gpu) return NULL;
    VrsxTexCacheSlot *slot = &s_hw.tex_cache[evict];
    if (slot->in_use && slot->tex) vgxm_texture_destroy(slot->tex);
    slot->in_use       = true;
    slot->offset       = ts->offset;
    slot->location     = ts->location;
    slot->format       = ts->format;
    slot->width        = ts->width;
    slot->height       = ts->height;
    slot->content_hash = chash;
    slot->last_frame   = s_hw.frame_id;
    slot->tex          = gpu;
    return gpu;
}

void vrsx_backend_on_clear(uint32_t mask, const VrsxState *state, void *user) {
    (void)user;
    if (s_hw.pass_active) {
        vgxm_end_pass();
        s_hw.pass_active = false;
    }
    VgxmClear cl;
    memset(&cl, 0, sizeof(cl));
    cl.clear_color = (mask & 0xF0u) != 0u;
    cl.a = (float)((state->clear_color >> 24) & 0xFFu) / 255.0f;
    cl.r = (float)((state->clear_color >> 16) & 0xFFu) / 255.0f;
    cl.g = (float)((state->clear_color >>  8) & 0xFFu) / 255.0f;
    cl.b = (float)((state->clear_color >>  0) & 0xFFu) / 255.0f;
    cl.clear_depth = (mask & 0x01u) != 0u;
    cl.depth = (float)(state->clear_zstencil >> 8) / 16777215.0f;
    if (vgxm_begin_pass(NULL, &cl) == VGXM_OK) {
        s_hw.pass_active = true;
    }
}

static void sync_render_state(const VrsxState *st) {
    if (!s_hw.pass_active) {
        VgxmClear cl;
        memset(&cl, 0, sizeof(cl));
        if (vgxm_begin_pass(NULL, &cl) == VGXM_OK) s_hw.pass_active = true;
    }
    if (!s_hw.pass_active) return;

    vgxm_set_depth_state(st->depth_test_enable, st->depth_write_enable,
                         map_depth_func(st->depth_func));
    uint32_t rw = 960u, rh = 544u;
    vgxm_get_render_resolution(&rw, &rh);
    vgxm_set_viewport(0.0f, 0.0f, (float)rw, (float)rh, st->clip_min, st->clip_max);
    vgxm_set_scissor(0u, 0u, rw, rh);

    for (uint32_t u = 0; u < 4u; ++u) {
        if (st->textures[u].enabled) {
            VgxmTexture *t = resolve_rsx_texture(&st->textures[u]);
            if (t) vgxm_bind_texture(u, t);
        }
    }

    /* Resolve active VP/FP via external VitaBakeRT shader bank or record miss for VitaBake */
    if (st->vp_insn_count > 0u) {
        VrsxShaderInfo vp_info;
        if (vrsx_vp_analyze(st->vp_ucode, st->vp_insn_count, &vp_info) == VRSX_OK) {
            VgxmShader *vs = g_vrsx.shader_lookup_cb
                ? g_vrsx.shader_lookup_cb(true, vp_info.hash, g_vrsx.shader_lookup_user) : NULL;
            if (vs) {
                g_vrsx.stats.shader_hits++;
            } else {
                g_vrsx.stats.shader_misses++;
                if (g_vrsx.shader_miss_cb) {
                    char cg[4096];
                    int len = vrsx_vp_decompile_cg(st->vp_ucode, st->vp_insn_count, cg, sizeof(cg), NULL);
                    if (len > 0) g_vrsx.shader_miss_cb(true, vp_info.hash, cg, (size_t)len, g_vrsx.shader_miss_user);
                }
            }
        }
    }
}

void vrsx_backend_on_draw_arrays(VrsxPrimitive prim, uint32_t first, uint32_t count,
                                 const VrsxState *state, void *user) {
    (void)first; (void)user;
    g_vrsx.stats.triangles_submitted += prim_to_triangles(prim, count);
    sync_render_state(state);
}

void vrsx_backend_on_draw_indexed(VrsxPrimitive prim, uint32_t first, uint32_t count,
                                  const VrsxState *state, void *user) {
    (void)first; (void)user;
    g_vrsx.stats.triangles_submitted += prim_to_triangles(prim, count);
    sync_render_state(state);
}

VrsxResult vrsx_backend_flip(void) {
    if (s_hw.pass_active) {
        vgxm_end_pass();
        s_hw.pass_active = false;
    }
    s_hw.frame_id++;
    return VRSX_OK;
}

#endif /* VITARSX_HOST_ONLY */
