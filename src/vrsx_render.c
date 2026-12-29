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
    g_vrsx.state.cull_face         = 0x0405u; /* GL_BACK */
    g_vrsx.state.front_face        = 0x0901u; /* GL_CCW */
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

#define VRSX_PIPE_CACHE_CAP 64u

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

typedef struct {
    uint64_t vp_hash;
    uint64_t fp_hash;
    uint32_t blend_key;
    uint8_t  color_mask;
    bool     use_u32_idx;
} VrsxPipeKey;

typedef struct {
    bool          in_use;
    VrsxPipeKey   key;
    uint64_t      last_frame;
    VgxmPipeline *pipe;
    VgxmUniform   u_vc;
} VrsxPipeSlot;

static struct {
    VrsxTexCacheSlot *tex_cache;
    uint32_t          tex_cap;
    VrsxPipeSlot      pipe_cache[VRSX_PIPE_CACHE_CAP];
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

static VgxmCullMode map_cull_mode(const VrsxState *st) {
    if (!st->cull_enable) return VGXM_CULL_NONE;
    /* GL_FRONT=0x0404, GL_BACK=0x0405; GL_CW=0x0900, GL_CCW=0x0901 */
    bool front_ccw = (st->front_face != 0x0900u);
    bool cull_front = (st->cull_face == 0x0404u);
    if (cull_front) return front_ccw ? VGXM_CULL_CCW : VGXM_CULL_CW;
    return front_ccw ? VGXM_CULL_CW : VGXM_CULL_CCW;
}

static SceGxmBlendFunc map_blend_op(uint16_t op) {
    switch (op) {
    case VRSX_BLEND_OP_MIN:              return SCE_GXM_BLEND_FUNC_MIN;
    case VRSX_BLEND_OP_MAX:              return SCE_GXM_BLEND_FUNC_MAX;
    case VRSX_BLEND_OP_SUBTRACT:         return SCE_GXM_BLEND_FUNC_SUBTRACT;
    case VRSX_BLEND_OP_REVERSE_SUBTRACT: return SCE_GXM_BLEND_FUNC_REVERSE_SUBTRACT;
    default:                             return SCE_GXM_BLEND_FUNC_ADD;
    }
}

static SceGxmBlendFactor map_blend_factor(uint16_t f) {
    switch (f) {
    case VRSX_BLEND_ZERO:                return SCE_GXM_BLEND_FACTOR_ZERO;
    case VRSX_BLEND_ONE:                 return SCE_GXM_BLEND_FACTOR_ONE;
    case VRSX_BLEND_SRC_COLOR:           return SCE_GXM_BLEND_FACTOR_SRC_COLOR;
    case VRSX_BLEND_ONE_MINUS_SRC_COLOR: return SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case VRSX_BLEND_SRC_ALPHA:           return SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
    case VRSX_BLEND_ONE_MINUS_SRC_ALPHA: return SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case VRSX_BLEND_DST_ALPHA:           return SCE_GXM_BLEND_FACTOR_DST_ALPHA;
    case VRSX_BLEND_ONE_MINUS_DST_ALPHA: return SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case VRSX_BLEND_DST_COLOR:           return SCE_GXM_BLEND_FACTOR_DST_COLOR;
    case VRSX_BLEND_ONE_MINUS_DST_COLOR: return SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    default:                             return SCE_GXM_BLEND_FACTOR_ONE;
    }
}

static uint8_t map_color_mask(uint32_t rsx_mask) {
    uint8_t m = 0u;
    if (rsx_mask & 0x00FF0000u) m |= VGXM_COLOR_MASK_R;
    if (rsx_mask & 0x0000FF00u) m |= VGXM_COLOR_MASK_G;
    if (rsx_mask & 0x000000FFu) m |= VGXM_COLOR_MASK_B;
    if (rsx_mask & 0xFF000000u) m |= VGXM_COLOR_MASK_A;
    return m;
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
    for (uint32_t i = 0; i < VRSX_PIPE_CACHE_CAP; ++i) {
        if (s_hw.pipe_cache[i].in_use && s_hw.pipe_cache[i].pipe) {
            vgxm_pipeline_destroy(s_hw.pipe_cache[i].pipe);
        }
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

static VrsxPipeSlot *resolve_pipeline(const VrsxState *st, bool use_u32_idx,
                                      uint32_t *out_max_const) {
    *out_max_const = 0u;
    if (st->vp_insn_count == 0u) return NULL;

    VrsxShaderInfo vp_info;
    if (vrsx_vp_analyze(st->vp_ucode, st->vp_insn_count, &vp_info) != VRSX_OK) return NULL;
    *out_max_const = vp_info.max_const ? vp_info.max_const : 4u;

    VgxmShader *vs = g_vrsx.shader_lookup_cb
        ? g_vrsx.shader_lookup_cb(true, vp_info.hash, g_vrsx.shader_lookup_user) : NULL;
    if (vs) {
        g_vrsx.stats.shader_hits++;
    } else {
        g_vrsx.stats.shader_misses++;
        if (g_vrsx.shader_miss_cb) {
            char cg[8192];
            int len = vrsx_vp_decompile_cg(st->vp_ucode, st->vp_insn_count, cg, sizeof(cg), NULL);
            if (len > 0) g_vrsx.shader_miss_cb(true, vp_info.hash, cg, (size_t)len, g_vrsx.shader_miss_user);
        }
    }

    VgxmShader *fs = NULL;
    uint64_t fp_hash = 0u;
    size_t fp_avail = 0u;
    const uint32_t *fp_words = (const uint32_t *)vrsx_addr_to_host(st->fp_location, st->fp_offset, &fp_avail);
    if (fp_words && fp_avail >= 16u) {
        VrsxShaderInfo fp_info;
        uint32_t max_fp_insns = (uint32_t)(fp_avail / 16u);
        if (vrsx_fp_analyze(fp_words, max_fp_insns, &fp_info) == VRSX_OK) {
            fp_hash = fp_info.hash;
            fs = g_vrsx.shader_lookup_cb
                ? g_vrsx.shader_lookup_cb(false, fp_info.hash, g_vrsx.shader_lookup_user) : NULL;
            if (fs) {
                g_vrsx.stats.shader_hits++;
            } else {
                g_vrsx.stats.shader_misses++;
                if (g_vrsx.shader_miss_cb) {
                    char cg[8192];
                    int len = vrsx_fp_decompile_cg(fp_words, max_fp_insns, cg, sizeof(cg), NULL);
                    if (len > 0) g_vrsx.shader_miss_cb(false, fp_info.hash, cg, (size_t)len, g_vrsx.shader_miss_user);
                }
            }
        }
    }

    if (!vs || !fs) return NULL;

    uint32_t bkey = st->blend_enable
        ? (1u | ((uint32_t)(st->blend_sfactor_rgb & 0xFu) << 1)
              | ((uint32_t)(st->blend_dfactor_rgb & 0xFu) << 5)
              | ((uint32_t)(st->blend_sfactor_a   & 0xFu) << 9)
              | ((uint32_t)(st->blend_dfactor_a   & 0xFu) << 13)
              | ((uint32_t)(st->blend_op_rgb      & 0xFu) << 17)
              | ((uint32_t)(st->blend_op_a        & 0xFu) << 21))
        : 0u;

    VrsxPipeKey key;
    key.vp_hash     = vp_info.hash;
    key.fp_hash     = fp_hash;
    key.blend_key   = bkey;
    key.color_mask  = map_color_mask(st->color_mask);
    key.use_u32_idx = use_u32_idx;

    uint32_t evict = 0u;
    uint64_t oldest = UINT64_MAX;
    for (uint32_t i = 0; i < VRSX_PIPE_CACHE_CAP; ++i) {
        VrsxPipeSlot *p = &s_hw.pipe_cache[i];
        if (p->in_use && memcmp(&p->key, &key, sizeof(key)) == 0) {
            p->last_frame = s_hw.frame_id;
            return p;
        }
        if (!p->in_use) {
            evict = i;
            oldest = 0u;
        } else if (p->last_frame < oldest) {
            oldest = p->last_frame;
            evict = i;
        }
    }

    VgxmPipelineDesc pd;
    vgxm_pipeline_desc_defaults(&pd);
    pd.vertex_shader   = vs;
    pd.fragment_shader = fs;
    pd.stream_count    = 1u;
    pd.streams[0].stride       = (uint16_t)sizeof(VrsxStdVertex);
    pd.streams[0].index_source = use_u32_idx
        ? SCE_GXM_INDEX_SOURCE_INDEX_32BIT
        : SCE_GXM_INDEX_SOURCE_INDEX_16BIT;

    static const char *const kSem[4] = { "v0", "v1", "v2", "v3" };
    pd.attrib_count = 0u;
    for (uint32_t a = 0; a < 4u; ++a) {
        if (vgxm_shader_param(vs, kSem[a]) != NULL) {
            VgxmVertexAttrib *va = &pd.attribs[pd.attrib_count++];
            va->semantic        = kSem[a];
            va->stream_index    = 0u;
            va->offset          = (uint16_t)(a * 16u);
            va->format          = SCE_GXM_ATTRIBUTE_FORMAT_F32;
            va->component_count = 4u;
        }
    }
    if (pd.attrib_count == 0u) return NULL;

    pd.color_mask = key.color_mask;
    pd.color_write_disable = (key.color_mask == 0u);
    if (st->blend_enable) {
        pd.blend = VGXM_BLEND_CUSTOM;
        pd.custom_blend = vgxm_make_blend_info(
            map_blend_op(st->blend_op_rgb),
            map_blend_factor(st->blend_sfactor_rgb),
            map_blend_factor(st->blend_dfactor_rgb),
            map_blend_op(st->blend_op_a),
            map_blend_factor(st->blend_sfactor_a),
            map_blend_factor(st->blend_dfactor_a),
            key.color_mask);
    } else {
        pd.blend = VGXM_BLEND_NONE;
    }

    VgxmPipeline *pipe = vgxm_pipeline_create(&pd);
    if (!pipe) return NULL;

    VrsxPipeSlot *slot = &s_hw.pipe_cache[evict];
    if (slot->in_use && slot->pipe) vgxm_pipeline_destroy(slot->pipe);
    slot->in_use     = true;
    slot->key        = key;
    slot->last_frame = s_hw.frame_id;
    slot->pipe       = pipe;
    slot->u_vc       = vgxm_shader_uniform(vs, "u_vc");
    return slot;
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

static void submit_draw_common(VrsxPrimitive prim, uint32_t first, uint32_t count,
                               bool indexed, const VrsxState *st) {
    if (!s_hw.pass_active) {
        VgxmClear cl;
        memset(&cl, 0, sizeof(cl));
        if (vgxm_begin_pass(NULL, &cl) == VGXM_OK) s_hw.pass_active = true;
    }
    if (!s_hw.pass_active) return;

    vgxm_set_depth_state(st->depth_test_enable, st->depth_write_enable,
                         map_depth_func(st->depth_func));
    vgxm_set_cull(map_cull_mode(st));
    uint32_t rw = 960u, rh = 544u;
    vgxm_get_render_resolution(&rw, &rh);
    vgxm_set_viewport(0.0f, 0.0f, (float)rw, (float)rh, st->clip_min, st->clip_max);
    vgxm_set_scissor(0u, 0u, rw, rh);

    for (uint32_t u = 0; u < VRSX_MAX_FRAG_TEXTURES; ++u) {
        if (st->textures[u].enabled) {
            VgxmTexture *t = resolve_rsx_texture(&st->textures[u]);
            if (t) vgxm_bind_texture(u, t);
        }
    }

    uint32_t max_idx = vrsx_idx_max_expanded(prim, count);
    if (max_idx == 0u) return;

    /* Expand indices into temporary scratch first so we know exact u16 vs u32 and vertex range */
    uint32_t *idx32 = (uint32_t *)malloc((size_t)max_idx * sizeof(uint32_t));
    if (!idx32) return;

    VrsxIndexExpandInfo einfo;
    if (vrsx_idx_expand_triangles(st, prim, indexed, first, count,
                                  NULL, idx32, max_idx, &einfo) != VRSX_OK ||
        einfo.tri_index_count == 0u) {
        free(idx32);
        return;
    }

    uint32_t max_const = 0u;
    VrsxPipeSlot *pslot = resolve_pipeline(st, einfo.use_u32, &max_const);
    if (!pslot) {
        free(idx32);
        return;
    }

    uint32_t vtx_count = (einfo.max_vertex - einfo.min_vertex) + 1u;
    VrsxStdVertex *vbo = (VrsxStdVertex *)vgxm_alloc_transient((size_t)vtx_count * sizeof(VrsxStdVertex), 16u);
    void *ibo = vgxm_alloc_transient((size_t)einfo.tri_index_count * (einfo.use_u32 ? 4u : 2u), 4u);
    if (!vbo || !ibo) {
        free(idx32);
        return;
    }

    if (vrsx_vtx_unpack_std(st, einfo.min_vertex, vtx_count, vbo) != VRSX_OK) {
        free(idx32);
        return;
    }

    if (einfo.use_u32) {
        memcpy(ibo, idx32, (size_t)einfo.tri_index_count * 4u);
    } else {
        uint16_t *ibo16 = (uint16_t *)ibo;
        for (uint32_t i = 0; i < einfo.tri_index_count; ++i) {
            ibo16[i] = (uint16_t)idx32[i];
        }
    }
    free(idx32);

    vgxm_bind_pipeline(pslot->pipe);
    vgxm_bind_vertex_stream(0u, vbo);

    if (max_const > 0u && pslot->u_vc.param != NULL) {
        if (max_const > VRSX_MAX_VP_CONSTANTS) max_const = VRSX_MAX_VP_CONSTANTS;
        void *ub = vgxm_reserve_vertex_uniforms();
        if (ub) {
            vgxm_uniform_write_fast(ub, pslot->u_vc, &st->vp_constants[0][0], max_const * 4u);
        }
    }

    vgxm_draw_indexed(VGXM_PRIM_TRIANGLES,
                      einfo.use_u32 ? VGXM_INDEX_U32 : VGXM_INDEX_U16,
                      ibo, einfo.tri_index_count);
}

void vrsx_backend_on_draw_arrays(VrsxPrimitive prim, uint32_t first, uint32_t count,
                                 const VrsxState *state, void *user) {
    (void)user;
    g_vrsx.stats.triangles_submitted += prim_to_triangles(prim, count);
    submit_draw_common(prim, first, count, false, state);
}

void vrsx_backend_on_draw_indexed(VrsxPrimitive prim, uint32_t first, uint32_t count,
                                  const VrsxState *state, void *user) {
    (void)user;
    g_vrsx.stats.triangles_submitted += prim_to_triangles(prim, count);
    submit_draw_common(prim, first, count, true, state);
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
