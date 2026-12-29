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
    g_vrsx.tex_mem_gen++;
    g_vrsx.vbo_mem_gen++;
    g_vrsx.vp_const_dirty_min      = 0u;
    g_vrsx.vp_const_dirty_max      = VRSX_MAX_VP_CONSTANTS;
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

void vrsx_cmdlist_desc_defaults(VrsxCmdListDesc *desc) {
    if (!desc) return;
    desc->vdm_bytes       = 64u * 1024u;
    desc->vertex_bytes    = 512u * 1024u;
    desc->fragment_bytes  = 256u * 1024u;
    desc->transient_bytes = 1024u * 1024u;
}

#ifdef VITARSX_HOST_ONLY

typedef struct {
    VrsxPrimitive prim;
    uint32_t      first;
    uint32_t      count;
    bool          indexed;
    uint32_t      tris;
} VrsxHostCmdDraw;

struct VrsxCmdList {
    bool             recording;
    bool             valid;
    uint32_t         draw_count;
    uint32_t         draw_cap;
    uint32_t         tri_count;
    VrsxHostCmdDraw *draws;
};

static VrsxCmdList *s_host_active_rec = NULL;

VrsxResult vrsx_backend_init(void) {
    s_host_active_rec = NULL;
    return VRSX_OK;
}

void vrsx_backend_shutdown(void) {
    s_host_active_rec = NULL;
}

VrsxResult vrsx_backend_flip(void) { return VRSX_OK; }

void vrsx_backend_on_clear(uint32_t mask, const VrsxState *state, void *user) {
    (void)mask; (void)state; (void)user;
}

static void host_record_or_draw(VrsxPrimitive prim, uint32_t first, uint32_t count,
                                bool indexed, const VrsxState *state) {
    uint32_t tris = prim_to_triangles(prim, count);
    if (s_host_active_rec) {
        VrsxCmdList *rec = s_host_active_rec;
        if (rec->draw_count >= rec->draw_cap) {
            uint32_t new_cap = rec->draw_cap ? (rec->draw_cap * 2u) : 16u;
            VrsxHostCmdDraw *nd = (VrsxHostCmdDraw *)realloc(
                rec->draws, (size_t)new_cap * sizeof(VrsxHostCmdDraw));
            if (!nd) return;
            rec->draws    = nd;
            rec->draw_cap = new_cap;
        }
        VrsxHostCmdDraw *d = &rec->draws[rec->draw_count++];
        d->prim    = prim;
        d->first   = first;
        d->count   = count;
        d->indexed = indexed;
        d->tris    = tris;
        rec->tri_count += tris;
        return;
    }
    g_vrsx.stats.triangles_submitted += tris;
    if (g_vrsx.host_draw_cb) {
        g_vrsx.host_draw_cb(prim, first, count, indexed, state, g_vrsx.host_draw_user);
    }
}

void vrsx_backend_on_draw_arrays(VrsxPrimitive prim, uint32_t first, uint32_t count,
                                 const VrsxState *state, void *user) {
    (void)user;
    host_record_or_draw(prim, first, count, false, state);
}

void vrsx_backend_on_draw_indexed(VrsxPrimitive prim, uint32_t first, uint32_t count,
                                  const VrsxState *state, void *user) {
    (void)user;
    host_record_or_draw(prim, first, count, true, state);
}

void vrsx_host_set_draw_callback(VrsxHostDrawFn fn, void *user) {
    g_vrsx.host_draw_cb   = fn;
    g_vrsx.host_draw_user = user;
}

VrsxCmdList *vrsx_cmdlist_create(const VrsxCmdListDesc *desc) {
    (void)desc;
    if (!g_vrsx.initialized) return NULL;
    return (VrsxCmdList *)calloc(1u, sizeof(VrsxCmdList));
}

void vrsx_cmdlist_destroy(VrsxCmdList *list) {
    if (!list) return;
    if (s_host_active_rec == list) s_host_active_rec = NULL;
    free(list->draws);
    free(list);
}

VrsxResult vrsx_cmdlist_begin_record(VrsxCmdList *list) {
    if (!g_vrsx.initialized) return VRSX_ERR_NOT_INIT;
    if (!list || list->recording || s_host_active_rec != NULL) {
        return VRSX_ERR_INVALID_ARG;
    }
    list->recording  = true;
    list->valid      = false;
    list->draw_count = 0u;
    list->tri_count  = 0u;
    s_host_active_rec = list;
    return VRSX_OK;
}

VrsxResult vrsx_cmdlist_end_record(VrsxCmdList *list) {
    if (!g_vrsx.initialized) return VRSX_ERR_NOT_INIT;
    if (!list || !list->recording || s_host_active_rec != list) {
        return VRSX_ERR_INVALID_ARG;
    }
    s_host_active_rec = NULL;
    list->recording   = false;
    list->valid       = true;
    return VRSX_OK;
}

VrsxResult vrsx_cmdlist_execute(const VrsxCmdList *list) {
    if (!g_vrsx.initialized) return VRSX_ERR_NOT_INIT;
    if (!list || !list->valid || list->recording || s_host_active_rec != NULL) {
        return VRSX_ERR_INVALID_ARG;
    }
    g_vrsx.stats.cmdlist_executes++;
    g_vrsx.stats.draw_calls          += list->draw_count;
    g_vrsx.stats.triangles_submitted += list->tri_count;
    if (g_vrsx.host_draw_cb) {
        for (uint32_t i = 0; i < list->draw_count; ++i) {
            const VrsxHostCmdDraw *d = &list->draws[i];
            g_vrsx.host_draw_cb(d->prim, d->first, d->count, d->indexed,
                                &g_vrsx.state, g_vrsx.host_draw_user);
        }
    }
    return VRSX_OK;
}

bool vrsx_cmdlist_is_valid(const VrsxCmdList *list) {
    return list != NULL && list->valid && !list->recording;
}

uint32_t vrsx_cmdlist_draw_count(const VrsxCmdList *list) {
    return list ? list->draw_count : 0u;
}

#else /* PlayStation Vita Hardware Backend (VitaGXM) */

#include <vitagxm/vitagxm.h>

struct VrsxCmdList {
    VgxmDeferredCtx *dctx;
    VgxmCmdList      gxm_list;
    bool             recording;
    bool             valid;
    uint32_t         draw_count;
    uint32_t         tri_count;
    VgxmPipeline    *rec_last_pipe;
};

#define VRSX_PIPE_CACHE_CAP 64u

#define VRSX_PIPE_HT_SIZE 256u
#define VRSX_VBO_CACHE_CAP 64u
#define VRSX_VBO_HT_SIZE  256u

typedef struct {
    bool         in_use;
    uint32_t     offset;
    uint8_t      location;
    uint8_t      format;
    uint16_t     width, height;
    uint32_t     pitch;
    uint32_t     mem_gen;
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

typedef struct {
    uint32_t offsets[4];
    uint32_t fmt_sig[4]; /* (location<<24) | (stride<<16) | (size<<8) | type */
    uint32_t min_vtx;
    uint32_t vtx_count;
} VrsxVboKey;

typedef struct {
    bool        in_use;
    VrsxVboKey  key;
    uint32_t    mem_gen;
    uint64_t    last_frame;
    VgxmBuffer *buf;
} VrsxVboSlot;

static struct {
    VrsxTexCacheSlot *tex_cache;
    uint32_t          tex_cap;
    int32_t          *tex_ht;
    uint32_t          tex_ht_mask;

    VrsxPipeSlot      pipe_cache[VRSX_PIPE_CACHE_CAP];
    int16_t           pipe_ht[VRSX_PIPE_HT_SIZE];

    VrsxVboSlot       vbo_cache[VRSX_VBO_CACHE_CAP];
    int16_t           vbo_ht[VRSX_VBO_HT_SIZE];

    uint64_t          frame_id;
    bool              pass_active;
    VrsxCmdList      *active_record;

    /* Fast last-bound pipeline & VP constant uniform shadow cache */
    VrsxPipeSlot     *last_pslot;
    uint32_t          last_max_const;
    VgxmPipeline     *last_bound_pipe;

    /* Persistent scratch buffers (avoids Vita thread stack overflow & per-draw heap thrash) */
    char              cg_scratch[8192];
    uint32_t         *idx_scratch;
    uint32_t          idx_scratch_cap;
    VrsxStdVertex    *vbo_unpack_scratch;
    uint32_t          vbo_unpack_cap;

    /* Cached VP/FP analysis (recomputed only when microcode/program binding changes) */
    bool              vp_info_valid;
    VrsxShaderInfo    vp_info_cache;
    bool              fp_info_valid;
    uint8_t           fp_cached_loc;
    uint32_t          fp_cached_off;
    VrsxShaderInfo    fp_info_cache;
} s_hw;

static uint32_t hash_tex_slot_key(uint8_t loc, uint32_t off, uint8_t fmt,
                                  uint16_t w, uint16_t h, uint32_t pitch) {
    uint64_t k = ((uint64_t)off | ((uint64_t)loc << 32)) * 0x9E3779B97F4A7C15ULL;
    k ^= (((uint64_t)w) | ((uint64_t)h << 16) | ((uint64_t)fmt << 32) | ((uint64_t)pitch << 40)) * 0xBF58476D1CE4E5B9ULL;
    k ^= k >> 31;
    return (uint32_t)k;
}

static void tex_ht_rebuild(void) {
    if (!s_hw.tex_ht) return;
    uint32_t mask = s_hw.tex_ht_mask;
    memset(s_hw.tex_ht, -1, (size_t)(mask + 1u) * sizeof(int32_t));
    for (uint32_t i = 0; i < s_hw.tex_cap; ++i) {
        const VrsxTexCacheSlot *e = &s_hw.tex_cache[i];
        if (!e->in_use) continue;
        uint32_t h = hash_tex_slot_key(e->location, e->offset, e->format, e->width, e->height, e->pitch) & mask;
        for (uint32_t p = 0; p <= mask; ++p) {
            if (s_hw.tex_ht[h] < 0) { s_hw.tex_ht[h] = (int32_t)i; break; }
            h = (h + 1u) & mask;
        }
    }
}

static uint32_t hash_pipe_key(const VrsxPipeKey *k) {
    uint64_t h = k->vp_hash ^ (k->fp_hash * 0x9E3779B97F4A7C15ULL);
    h ^= ((uint64_t)k->blend_key | ((uint64_t)k->color_mask << 32) | ((uint64_t)k->use_u32_idx << 40)) * 0xBF58476D1CE4E5B9ULL;
    h ^= h >> 32;
    return (uint32_t)h;
}

static void pipe_ht_rebuild(void) {
    memset(s_hw.pipe_ht, -1, sizeof(s_hw.pipe_ht));
    for (uint32_t i = 0; i < VRSX_PIPE_CACHE_CAP; ++i) {
        if (!s_hw.pipe_cache[i].in_use) continue;
        uint32_t h = hash_pipe_key(&s_hw.pipe_cache[i].key) & (VRSX_PIPE_HT_SIZE - 1u);
        for (uint32_t p = 0; p < VRSX_PIPE_HT_SIZE; ++p) {
            if (s_hw.pipe_ht[h] < 0) { s_hw.pipe_ht[h] = (int16_t)i; break; }
            h = (h + 1u) & (VRSX_PIPE_HT_SIZE - 1u);
        }
    }
}

static uint32_t hash_vbo_key(const VrsxVboKey *k) {
    uint64_t h = 0xCBF29CE484222325ULL;
    const uint32_t *w = (const uint32_t *)k;
    for (size_t i = 0; i < sizeof(*k) / sizeof(uint32_t); ++i) {
        h ^= (uint64_t)w[i];
        h *= 0x100000001B3ULL;
    }
    return (uint32_t)(h ^ (h >> 32));
}

static void vbo_ht_rebuild(void) {
    memset(s_hw.vbo_ht, -1, sizeof(s_hw.vbo_ht));
    for (uint32_t i = 0; i < VRSX_VBO_CACHE_CAP; ++i) {
        if (!s_hw.vbo_cache[i].in_use) continue;
        uint32_t h = hash_vbo_key(&s_hw.vbo_cache[i].key) & (VRSX_VBO_HT_SIZE - 1u);
        for (uint32_t p = 0; p < VRSX_VBO_HT_SIZE; ++p) {
            if (s_hw.vbo_ht[h] < 0) { s_hw.vbo_ht[h] = (int16_t)i; break; }
            h = (h + 1u) & (VRSX_VBO_HT_SIZE - 1u);
        }
    }
}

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

static uint32_t encode_blend_op(uint16_t op) {
    switch (op) {
    case VRSX_BLEND_OP_MIN:              return 1u;
    case VRSX_BLEND_OP_MAX:              return 2u;
    case VRSX_BLEND_OP_SUBTRACT:         return 3u;
    case VRSX_BLEND_OP_REVERSE_SUBTRACT: return 4u;
    case VRSX_BLEND_OP_ADD:
    default:                             return 0u;
    }
}

static uint32_t encode_blend_factor(uint16_t f) {
    switch (f) {
    case VRSX_BLEND_ZERO:                return 0u;
    case VRSX_BLEND_ONE:                 return 1u;
    case VRSX_BLEND_SRC_COLOR:           return 2u;
    case VRSX_BLEND_ONE_MINUS_SRC_COLOR: return 3u;
    case VRSX_BLEND_SRC_ALPHA:           return 4u;
    case VRSX_BLEND_ONE_MINUS_SRC_ALPHA: return 5u;
    case VRSX_BLEND_DST_ALPHA:           return 6u;
    case VRSX_BLEND_ONE_MINUS_DST_ALPHA: return 7u;
    case VRSX_BLEND_DST_COLOR:           return 8u;
    case VRSX_BLEND_ONE_MINUS_DST_COLOR: return 9u;
    default:                             return 1u;
    }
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
    s_hw.tex_cap = g_vrsx.desc.max_tex_cache ? g_vrsx.desc.max_tex_cache : 128u;
    s_hw.tex_cache = (VrsxTexCacheSlot *)calloc(s_hw.tex_cap, sizeof(VrsxTexCacheSlot));
    if (!s_hw.tex_cache) return VRSX_ERR_OUT_OF_MEMORY;
    uint32_t ht_sz = 256u;
    while (ht_sz < s_hw.tex_cap * 2u) ht_sz <<= 1u;
    s_hw.tex_ht = (int32_t *)malloc((size_t)ht_sz * sizeof(int32_t));
    if (!s_hw.tex_ht) {
        free(s_hw.tex_cache);
        s_hw.tex_cache = NULL;
        return VRSX_ERR_OUT_OF_MEMORY;
    }
    s_hw.tex_ht_mask = ht_sz - 1u;
    memset(s_hw.tex_ht,  -1, (size_t)ht_sz * sizeof(int32_t));
    memset(s_hw.pipe_ht, -1, sizeof(s_hw.pipe_ht));
    memset(s_hw.vbo_ht,  -1, sizeof(s_hw.vbo_ht));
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
    for (uint32_t i = 0; i < VRSX_VBO_CACHE_CAP; ++i) {
        if (s_hw.vbo_cache[i].in_use && s_hw.vbo_cache[i].buf) {
            vgxm_buffer_destroy(s_hw.vbo_cache[i].buf);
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
    free(s_hw.tex_ht);
    free(s_hw.idx_scratch);
    free(s_hw.vbo_unpack_scratch);
    memset(&s_hw, 0, sizeof(s_hw));
}

static VgxmTexture *resolve_rsx_texture(const VrsxTextureState *ts) {
    if (!ts || !ts->enabled || ts->width == 0u || ts->height == 0u) return NULL;
    size_t avail = 0u;
    const void *src = vrsx_addr_to_host(ts->location, ts->offset, &avail);
    if (!src || avail == 0u) return NULL;

    uint32_t elem = vrsx_tex_element_bytes(ts->format);
    if (elem == 0u) return NULL;
    size_t required_bytes;
    if (vrsx_tex_is_dxt(ts->format)) {
        size_t bw = ((size_t)ts->width + 3u) / 4u;
        size_t bh = ((size_t)ts->height + 3u) / 4u;
        size_t tight_row = bw * elem;
        size_t src_row = (vrsx_tex_is_linear(ts->format) && ts->pitch >= tight_row) ? ts->pitch : tight_row;
        required_bytes = (bh > 0u) ? ((bh - 1u) * src_row + tight_row) : 0u;
    } else if (vrsx_tex_is_linear(ts->format)) {
        size_t tight_row = (size_t)ts->width * elem;
        size_t src_row = ts->pitch ? ts->pitch : tight_row;
        if (src_row < tight_row) return NULL;
        required_bytes = ((size_t)ts->height - 1u) * src_row + tight_row;
    } else {
        required_bytes = (size_t)ts->width * ts->height * elem;
    }
    if (required_bytes == 0u || required_bytes > avail) return NULL;

    /* O(1) open-addressed lookup + dirty-generation gating (avoids re-hashing up to 1 MiB
     * of texture bytes per draw unless RSX DMA / surface transfer / L2 invalidation occurred). */
    const uint32_t mask = s_hw.tex_ht_mask;
    uint32_t hslot = hash_tex_slot_key(ts->location, ts->offset, ts->format, ts->width, ts->height, ts->pitch) & mask;
    int32_t matched_idx = -1;
    uint64_t chash = 0u;
    bool chash_valid = false;
    for (uint32_t p = 0; p <= mask; ++p) {
        int32_t idx = s_hw.tex_ht[hslot];
        if (idx < 0) break;
        VrsxTexCacheSlot *e = &s_hw.tex_cache[idx];
        if (e->in_use && e->offset == ts->offset && e->location == ts->location &&
            e->format == ts->format && e->width == ts->width && e->height == ts->height &&
            e->pitch == ts->pitch) {
            if (e->mem_gen == g_vrsx.tex_mem_gen) {
                matched_idx = idx;
                break;
            }
            if (!chash_valid) {
                chash = vrsx_tex_hash_bytes(src, required_bytes);
                chash_valid = true;
            }
            if (e->content_hash == chash) {
                e->mem_gen = g_vrsx.tex_mem_gen;
                matched_idx = idx;
                break;
            }
        }
        hslot = (hslot + 1u) & mask;
    }

    if (matched_idx >= 0) {
        VrsxTexCacheSlot *e = &s_hw.tex_cache[matched_idx];
        e->last_frame = s_hw.frame_id;
        vgxm_texture_set_sampler(e->tex, map_filter(ts->min_filter), map_filter(ts->mag_filter),
                                 map_wrap(ts->wrap_s), map_wrap(ts->wrap_t));
        g_vrsx.stats.tex_cache_hits++;
        return e->tex;
    }

    if (!chash_valid) {
        chash = vrsx_tex_hash_bytes(src, required_bytes);
    }

    uint32_t evict = 0u;
    uint64_t oldest = UINT64_MAX;
    for (uint32_t i = 0; i < s_hw.tex_cap; ++i) {
        VrsxTexCacheSlot *e = &s_hw.tex_cache[i];
        if (!e->in_use) {
            evict = i;
            break;
        }
        if (e->last_frame < oldest) {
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
    bool was_used = slot->in_use;
    if (was_used && slot->tex) vgxm_texture_destroy(slot->tex);
    slot->in_use       = true;
    slot->offset       = ts->offset;
    slot->location     = ts->location;
    slot->format       = ts->format;
    slot->width        = ts->width;
    slot->height       = ts->height;
    slot->pitch        = ts->pitch;
    slot->mem_gen      = g_vrsx.tex_mem_gen;
    slot->content_hash = chash;
    slot->last_frame   = s_hw.frame_id;
    slot->tex          = gpu;
    if (was_used) {
        tex_ht_rebuild();
    } else {
        s_hw.tex_ht[hslot] = (int32_t)evict;
    }
    return gpu;
}

static VrsxPipeSlot *resolve_pipeline(const VrsxState *st, bool use_u32_idx,
                                      uint32_t *out_max_const) {
    *out_max_const = 0u;
    if (st->vp_insn_count == 0u) return NULL;

    uint32_t bkey = st->blend_enable
        ? (1u | (encode_blend_factor(st->blend_sfactor_rgb) << 1)
              | (encode_blend_factor(st->blend_dfactor_rgb) << 5)
              | (encode_blend_factor(st->blend_sfactor_a)   << 9)
              | (encode_blend_factor(st->blend_dfactor_a)   << 13)
              | (encode_blend_op(st->blend_op_rgb)          << 17)
              | (encode_blend_op(st->blend_op_a)            << 20))
        : 0u;
    uint8_t cmask = map_color_mask(st->color_mask);

    /* Fast path: when VP/FP/pipeline state is unchanged, skip shader_lookup_cb and hash lookup */
    if (s_hw.last_pslot && s_hw.vp_info_valid && !g_vrsx.vp_dirty &&
        s_hw.fp_info_valid && !g_vrsx.fp_dirty &&
        s_hw.fp_cached_loc == st->fp_location && s_hw.fp_cached_off == st->fp_offset &&
        s_hw.last_pslot->key.blend_key == bkey &&
        s_hw.last_pslot->key.color_mask == cmask &&
        s_hw.last_pslot->key.use_u32_idx == use_u32_idx) {
        s_hw.last_pslot->last_frame = s_hw.frame_id;
        *out_max_const = s_hw.last_max_const;
        return s_hw.last_pslot;
    }

    if (!s_hw.vp_info_valid || g_vrsx.vp_dirty) {
        if (vrsx_vp_analyze(st->vp_ucode, st->vp_insn_count, &s_hw.vp_info_cache) != VRSX_OK) {
            s_hw.vp_info_valid = false;
            return NULL;
        }
        s_hw.vp_info_valid = true;
        g_vrsx.vp_dirty = false;
    }
    const VrsxShaderInfo *vp_info = &s_hw.vp_info_cache;
    uint32_t max_const = vp_info->max_const ? vp_info->max_const : 4u;
    *out_max_const = max_const;

    uint64_t fp_hash = 0u;
    size_t fp_avail = 0u;
    const uint32_t *fp_words = (const uint32_t *)vrsx_addr_to_host(st->fp_location, st->fp_offset, &fp_avail);
    uint32_t max_fp_insns = (fp_words && fp_avail >= 16u) ? (uint32_t)(fp_avail / 16u) : 0u;
    if (max_fp_insns > 0u) {
        if (!s_hw.fp_info_valid || g_vrsx.fp_dirty ||
            s_hw.fp_cached_loc != st->fp_location || s_hw.fp_cached_off != st->fp_offset) {
            if (vrsx_fp_analyze(fp_words, max_fp_insns, &s_hw.fp_info_cache) == VRSX_OK) {
                s_hw.fp_info_valid = true;
                s_hw.fp_cached_loc = st->fp_location;
                s_hw.fp_cached_off = st->fp_offset;
                g_vrsx.fp_dirty    = false;
            } else {
                s_hw.fp_info_valid = false;
            }
        }
        if (s_hw.fp_info_valid) fp_hash = s_hw.fp_info_cache.hash;
    }
    if (!s_hw.fp_info_valid || fp_hash == 0u) return NULL;

    VrsxPipeKey key;
    memset(&key, 0, sizeof(key));
    key.vp_hash     = vp_info->hash;
    key.fp_hash     = fp_hash;
    key.blend_key   = bkey;
    key.color_mask  = cmask;
    key.use_u32_idx = use_u32_idx;

    /* O(1) pipeline hash lookup BEFORE invoking shader_lookup_cb */
    uint32_t ph = hash_pipe_key(&key) & (VRSX_PIPE_HT_SIZE - 1u);
    for (uint32_t p = 0; p < VRSX_PIPE_HT_SIZE; ++p) {
        int16_t idx = s_hw.pipe_ht[ph];
        if (idx < 0) break;
        VrsxPipeSlot *ps = &s_hw.pipe_cache[idx];
        if (ps->in_use && memcmp(&ps->key, &key, sizeof(key)) == 0) {
            ps->last_frame     = s_hw.frame_id;
            s_hw.last_pslot    = ps;
            s_hw.last_max_const = max_const;
            return ps;
        }
        ph = (ph + 1u) & (VRSX_PIPE_HT_SIZE - 1u);
    }

    VgxmShader *vs = g_vrsx.shader_lookup_cb
        ? g_vrsx.shader_lookup_cb(true, vp_info->hash, g_vrsx.shader_lookup_user) : NULL;
    if (vs) {
        g_vrsx.stats.shader_hits++;
    } else {
        g_vrsx.stats.shader_misses++;
        if (g_vrsx.shader_miss_cb) {
            int len = vrsx_vp_decompile_cg(st->vp_ucode, st->vp_insn_count,
                                           s_hw.cg_scratch, sizeof(s_hw.cg_scratch), NULL);
            if (len > 0) {
                g_vrsx.shader_miss_cb(true, vp_info->hash, s_hw.cg_scratch, (size_t)len, g_vrsx.shader_miss_user);
                if (g_vrsx.shader_lookup_cb) {
                    vs = g_vrsx.shader_lookup_cb(true, vp_info->hash, g_vrsx.shader_lookup_user);
                }
            }
        }
    }

    VgxmShader *fs = g_vrsx.shader_lookup_cb
        ? g_vrsx.shader_lookup_cb(false, fp_hash, g_vrsx.shader_lookup_user) : NULL;
    if (fs) {
        g_vrsx.stats.shader_hits++;
    } else {
        g_vrsx.stats.shader_misses++;
        if (g_vrsx.shader_miss_cb && fp_words && max_fp_insns > 0u) {
            int len = vrsx_fp_decompile_cg(fp_words, max_fp_insns,
                                           s_hw.cg_scratch, sizeof(s_hw.cg_scratch), NULL);
            if (len > 0) {
                g_vrsx.shader_miss_cb(false, fp_hash, s_hw.cg_scratch, (size_t)len, g_vrsx.shader_miss_user);
                if (g_vrsx.shader_lookup_cb) {
                    fs = g_vrsx.shader_lookup_cb(false, fp_hash, g_vrsx.shader_lookup_user);
                }
            }
        }
    }

    if (!vs || !fs) return NULL;

    uint32_t evict = 0u;
    uint64_t oldest = UINT64_MAX;
    for (uint32_t i = 0; i < VRSX_PIPE_CACHE_CAP; ++i) {
        VrsxPipeSlot *p = &s_hw.pipe_cache[i];
        if (!p->in_use) {
            evict = i;
            break;
        }
        if (p->last_frame < oldest) {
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

    static const char *const kSemFlat[4]   = { "v0", "v1", "v2", "v3" };
    static const char *const kSemStruct[4] = { "vin.v0", "vin.v1", "vin.v2", "vin.v3" };
    pd.attrib_count = 0u;
    for (uint32_t a = 0; a < 4u; ++a) {
        const char *sem = vgxm_shader_param(vs, kSemFlat[a])   ? kSemFlat[a]
                        : (vgxm_shader_param(vs, kSemStruct[a]) ? kSemStruct[a] : NULL);
        if (sem != NULL) {
            VgxmVertexAttrib *va = &pd.attribs[pd.attrib_count++];
            va->semantic        = sem;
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
    bool was_used = slot->in_use;
    if (was_used && slot->pipe) {
        if (s_hw.last_pslot == slot) s_hw.last_pslot = NULL;
        if (s_hw.last_bound_pipe == slot->pipe) s_hw.last_bound_pipe = NULL;
        vgxm_pipeline_destroy(slot->pipe);
    }
    slot->in_use     = true;
    slot->key        = key;
    slot->last_frame = s_hw.frame_id;
    slot->pipe       = pipe;
    slot->u_vc       = vgxm_shader_uniform(vs, "u_vc");
    if (was_used) {
        pipe_ht_rebuild();
    } else {
        s_hw.pipe_ht[ph] = (int16_t)evict;
    }
    s_hw.last_pslot     = slot;
    s_hw.last_max_const = max_const;
    return slot;
}

static const void *resolve_or_unpack_vbo(const VrsxState *st, uint32_t min_vtx,
                                         uint32_t vtx_count, VgxmDeferredCtx *dctx) {
    /* Build static VBO cache key from the 4 active RSX semantic attributes */
    uint32_t s_pos = 0u;
    uint32_t s_nrm = (st->attribs[2].size > 0u) ? 2u : 1u;
    uint32_t s_col = (st->attribs[3].size > 0u) ? 3u : ((s_nrm != 2u) ? 2u : 4u);
    uint32_t s_tex = (st->attribs[8].size > 0u) ? 8u : ((s_col != 3u) ? 3u : 9u);
    uint32_t slots[4] = { s_pos, s_nrm, s_col, s_tex };

    VrsxVboKey key;
    memset(&key, 0, sizeof(key));
    for (int k = 0; k < 4; ++k) {
        const VrsxVertexAttrib *a = &st->attribs[slots[k]];
        key.offsets[k] = a->offset;
        key.fmt_sig[k] = ((uint32_t)a->location << 24) |
                         ((uint32_t)a->stride << 16) |
                         ((uint32_t)a->size << 8) |
                         (uint32_t)a->type;
    }
    key.min_vtx   = min_vtx;
    key.vtx_count = vtx_count;

    uint32_t vh = hash_vbo_key(&key) & (VRSX_VBO_HT_SIZE - 1u);
    int32_t stale_slot = -1;
    for (uint32_t p = 0; p < VRSX_VBO_HT_SIZE; ++p) {
        int16_t idx = s_hw.vbo_ht[vh];
        if (idx < 0) break;
        VrsxVboSlot *e = &s_hw.vbo_cache[idx];
        if (e->in_use && memcmp(&e->key, &key, sizeof(key)) == 0) {
            if (e->mem_gen == g_vrsx.vbo_mem_gen && e->buf) {
                e->last_frame = s_hw.frame_id;
                return vgxm_buffer_ptr(e->buf);
            }
            stale_slot = idx;
            break;
        }
        vh = (vh + 1u) & (VRSX_VBO_HT_SIZE - 1u);
    }

    /* Static VBO cache miss: unpack into scratch and upload to resident GPU buffer (<=65536 verts) */
    if (vtx_count <= 65536u) {
        if (vtx_count > s_hw.vbo_unpack_cap) {
            VrsxStdVertex *nb = (VrsxStdVertex *)realloc(s_hw.vbo_unpack_scratch,
                                                         (size_t)vtx_count * sizeof(VrsxStdVertex));
            if (nb) {
                s_hw.vbo_unpack_scratch = nb;
                s_hw.vbo_unpack_cap     = vtx_count;
            }
        }
        if (s_hw.vbo_unpack_scratch && s_hw.vbo_unpack_cap >= vtx_count) {
            if (vrsx_vtx_unpack_std(st, min_vtx, vtx_count, s_hw.vbo_unpack_scratch) != VRSX_OK) {
                return NULL;
            }
            VgxmBufferDesc bd = {
                (size_t)vtx_count * sizeof(VrsxStdVertex),
                16u,
                VGXM_MEM_CDRAM,
                s_hw.vbo_unpack_scratch
            };
            VgxmBuffer *buf = vgxm_buffer_create(&bd);
            if (!buf && g_vrsx.desc.use_lpddr_fallback) {
                bd.domain = VGXM_MEM_LPDDR;
                buf = vgxm_buffer_create(&bd);
            }
            if (buf) {
                uint32_t evict = 0u;
                bool was_used = false;
                if (stale_slot >= 0) {
                    evict = (uint32_t)stale_slot;
                    was_used = true;
                } else {
                    uint64_t oldest = UINT64_MAX;
                    for (uint32_t i = 0; i < VRSX_VBO_CACHE_CAP; ++i) {
                        if (!s_hw.vbo_cache[i].in_use) { evict = i; was_used = false; break; }
                        if (s_hw.vbo_cache[i].last_frame < oldest) {
                            oldest = s_hw.vbo_cache[i].last_frame;
                            evict = i;
                            was_used = true;
                        }
                    }
                }
                VrsxVboSlot *slot = &s_hw.vbo_cache[evict];
                if (slot->in_use && slot->buf) vgxm_buffer_destroy(slot->buf);
                slot->in_use     = true;
                slot->key        = key;
                slot->mem_gen    = g_vrsx.vbo_mem_gen;
                slot->last_frame = s_hw.frame_id;
                slot->buf        = buf;
                if (was_used) {
                    vbo_ht_rebuild();
                } else {
                    s_hw.vbo_ht[vh] = (int16_t)evict;
                }
                return vgxm_buffer_ptr(buf);
            }
        }
    }

    /* Fallback: unpack directly into transient ring (deferred ctx ring if recording) */
    size_t vbytes = (size_t)vtx_count * sizeof(VrsxStdVertex);
    VrsxStdVertex *tv = (VrsxStdVertex *)(dctx ? vgxm_dctx_alloc_transient(dctx, vbytes, 16u)
                                               : vgxm_alloc_transient(vbytes, 16u));
    if (!tv) return NULL;
    if (vrsx_vtx_unpack_std(st, min_vtx, vtx_count, tv) != VRSX_OK) return NULL;
    return tv;
}

void vrsx_backend_on_clear(uint32_t mask, const VrsxState *state, void *user) {
    (void)user;
    if (s_hw.active_record != NULL) return; /* Deferred command lists cannot clear/split passes */
    VgxmClear cl;
    memset(&cl, 0, sizeof(cl));
    cl.clear_color   = (mask & 0xF0u) != 0u;
    cl.a = (float)((state->clear_color >> 24) & 0xFFu) / 255.0f;
    cl.r = (float)((state->clear_color >> 16) & 0xFFu) / 255.0f;
    cl.g = (float)((state->clear_color >>  8) & 0xFFu) / 255.0f;
    cl.b = (float)((state->clear_color >>  0) & 0xFFu) / 255.0f;
    cl.clear_depth   = (mask & 0x01u) != 0u;
    cl.depth         = (float)(state->clear_zstencil >> 8) / 16777215.0f;
    cl.clear_stencil = (mask & 0x02u) != 0u;
    cl.stencil       = (uint8_t)(state->clear_zstencil & 0xFFu);

    /* In-pass clear avoids forcing a full SGX543 TBDR tile flush + scene split */
    if (s_hw.pass_active) {
        vgxm_clear(&cl);
        s_hw.last_bound_pipe = NULL;
    } else if (vgxm_begin_pass(NULL, &cl) == VGXM_OK) {
        s_hw.pass_active     = true;
        s_hw.last_bound_pipe = NULL;
    }
}

static void submit_draw_common(VrsxPrimitive prim, uint32_t first, uint32_t count,
                               bool indexed, const VrsxState *st) {
    VrsxCmdList *rec = s_hw.active_record;
    VgxmDeferredCtx *dctx = rec ? rec->dctx : NULL;

    if (!dctx) {
        if (!s_hw.pass_active) {
            VgxmClear cl;
            memset(&cl, 0, sizeof(cl));
            if (vgxm_begin_pass(NULL, &cl) == VGXM_OK) {
                s_hw.pass_active     = true;
                s_hw.last_bound_pipe = NULL;
            }
        }
        if (!s_hw.pass_active) return;
    }

    uint32_t max_idx = vrsx_idx_max_expanded(prim, count);
    if (max_idx == 0u) return;

    /* Reuse persistent index expansion scratch buffer instead of per-draw malloc/free */
    if (max_idx > s_hw.idx_scratch_cap) {
        uint32_t *nb = (uint32_t *)realloc(s_hw.idx_scratch, (size_t)max_idx * sizeof(uint32_t));
        if (!nb) return;
        s_hw.idx_scratch = nb;
        s_hw.idx_scratch_cap = max_idx;
    }
    uint32_t *idx32 = s_hw.idx_scratch;

    VrsxIndexExpandInfo einfo;
    if (vrsx_idx_expand_triangles(st, prim, indexed, first, count,
                                  NULL, idx32, max_idx, &einfo) != VRSX_OK ||
        einfo.tri_index_count == 0u) {
        return;
    }

    /* Guard against wrap or huge sparse vertex index spans */
    if (einfo.max_vertex < einfo.min_vertex) return;
    uint32_t span = einfo.max_vertex - einfo.min_vertex;
    if (span >= 262144u) return;
    uint32_t vtx_count = span + 1u;

    uint32_t max_const = 0u;
    VrsxPipeSlot *pslot = resolve_pipeline(st, einfo.use_u32, &max_const);
    if (!pslot) {
        return;
    }

    const void *vbo = resolve_or_unpack_vbo(st, einfo.min_vertex, vtx_count, dctx);
    size_t ibo_bytes = (size_t)einfo.tri_index_count * (einfo.use_u32 ? 4u : 2u);
    void *ibo = dctx ? vgxm_dctx_alloc_transient(dctx, ibo_bytes, 4u)
                     : vgxm_alloc_transient(ibo_bytes, 4u);
    if (!vbo || !ibo) {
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

    /* Bind pipeline FIRST so SceGxm vertex/fragment programs are active before
     * setting dynamic raster overrides, textures, streams, and uniforms. */
    VgxmPipeline **last_pipe_slot = rec ? &rec->rec_last_pipe : &s_hw.last_bound_pipe;
    bool pipe_changed = (pslot->pipe != *last_pipe_slot);
    if (pipe_changed) {
        if (dctx) vgxm_dctx_bind_pipeline(dctx, pslot->pipe);
        else      vgxm_bind_pipeline(pslot->pipe);
        *last_pipe_slot = pslot->pipe;
    }

    VgxmDepthFunc dfunc = map_depth_func(st->depth_func);
    VgxmCullMode  cmode = map_cull_mode(st);
    if (dctx) {
        vgxm_dctx_set_depth_state(dctx, st->depth_test_enable, st->depth_write_enable, dfunc);
        vgxm_dctx_set_cull(dctx, cmode);
    } else {
        vgxm_set_depth_state(st->depth_test_enable, st->depth_write_enable, dfunc);
        vgxm_set_cull(cmode);
    }

    uint32_t rw = 960u, rh = 544u;
    vgxm_get_render_resolution(&rw, &rh);
    uint32_t surf_w = st->surface.clip_w ? st->surface.clip_w : rw;
    uint32_t surf_h = st->surface.clip_h ? st->surface.clip_h : rh;
    float sx = (float)rw / (float)surf_w;
    float sy = (float)rh / (float)surf_h;

    float vx = st->vp_w ? ((float)st->vp_x * sx) : 0.0f;
    float vy = st->vp_h ? ((float)st->vp_y * sy) : 0.0f;
    float vw = st->vp_w ? ((float)st->vp_w * sx) : (float)rw;
    float vh = st->vp_h ? ((float)st->vp_h * sy) : (float)rh;
    if (g_vrsx.desc.flip_vertical) {
        if (dctx) vgxm_dctx_set_viewport(dctx, vx, vy + vh, vw, -vh, st->clip_min, st->clip_max);
        else      vgxm_set_viewport(vx, vy + vh, vw, -vh, st->clip_min, st->clip_max);
    } else {
        if (dctx) vgxm_dctx_set_viewport(dctx, vx, vy, vw, vh, st->clip_min, st->clip_max);
        else      vgxm_set_viewport(vx, vy, vw, vh, st->clip_min, st->clip_max);
    }

    if (st->sc_w > 0u && st->sc_h > 0u) {
        uint32_t scx = (uint32_t)((float)st->sc_x * sx);
        uint32_t scy = (uint32_t)((float)st->sc_y * sy);
        uint32_t scw = (uint32_t)((float)st->sc_w * sx + 0.5f);
        uint32_t sch = (uint32_t)((float)st->sc_h * sy + 0.5f);
        if (scx >= rw || scy >= rh || scw == 0u || sch == 0u) {
            if (dctx) vgxm_dctx_set_scissor(dctx, 0u, 0u, 0u, 0u);
            else      vgxm_set_scissor(0u, 0u, 0u, 0u);
        } else {
            if (scw > rw - scx) scw = rw - scx;
            if (sch > rh - scy) sch = rh - scy;
            if (g_vrsx.desc.flip_vertical) {
                scy = (rh > scy + sch) ? (rh - scy - sch) : 0u;
            }
            if (dctx) vgxm_dctx_set_scissor(dctx, scx, scy, scw, sch);
            else      vgxm_set_scissor(scx, scy, scw, sch);
        }
    } else {
        if (dctx) vgxm_dctx_set_scissor(dctx, 0u, 0u, rw, rh);
        else      vgxm_set_scissor(0u, 0u, rw, rh);
    }

    for (uint32_t u = 0; u < VRSX_MAX_FRAG_TEXTURES; ++u) {
        if (st->textures[u].enabled) {
            VgxmTexture *t = resolve_rsx_texture(&st->textures[u]);
            if (t) {
                if (dctx) vgxm_dctx_bind_texture(dctx, u, t);
                else      vgxm_bind_texture(u, t);
            }
        }
    }

    if (dctx) vgxm_dctx_bind_vertex_stream(dctx, 0u, vbo);
    else      vgxm_bind_vertex_stream(0u, vbo);

    /* Dirty VP constant range gating: skip reserving & uploading up to 7.5 KiB on unchanged draws */
    if (max_const > 0u && pslot->u_vc.param != NULL) {
        if (max_const > VRSX_MAX_VP_CONSTANTS) max_const = VRSX_MAX_VP_CONSTANTS;
        bool consts_dirty = (g_vrsx.vp_const_dirty_min < max_const &&
                             g_vrsx.vp_const_dirty_max > 0u);
        if (pipe_changed || consts_dirty) {
            void *ub = dctx ? vgxm_dctx_reserve_vertex_uniforms(dctx)
                            : vgxm_reserve_vertex_uniforms();
            if (ub) {
                vgxm_uniform_write_fast(ub, pslot->u_vc, &st->vp_constants[0][0], max_const * 4u);
            }
            if (g_vrsx.vp_const_dirty_max <= max_const) {
                g_vrsx.vp_const_dirty_min = VRSX_MAX_VP_CONSTANTS;
                g_vrsx.vp_const_dirty_max = 0u;
            }
        }
    }

    VgxmIndexType itype = einfo.use_u32 ? VGXM_INDEX_U32 : VGXM_INDEX_U16;
    if (dctx) {
        vgxm_dctx_draw_indexed(dctx, VGXM_PRIM_TRIANGLES, itype, ibo, einfo.tri_index_count);
        rec->draw_count++;
        rec->tri_count += einfo.tri_index_count / 3u;
    } else {
        vgxm_draw_indexed(VGXM_PRIM_TRIANGLES, itype, ibo, einfo.tri_index_count);
    }
}

void vrsx_backend_on_draw_arrays(VrsxPrimitive prim, uint32_t first, uint32_t count,
                                 const VrsxState *state, void *user) {
    (void)user;
    if (!s_hw.active_record) {
        g_vrsx.stats.triangles_submitted += prim_to_triangles(prim, count);
    }
    submit_draw_common(prim, first, count, false, state);
}

void vrsx_backend_on_draw_indexed(VrsxPrimitive prim, uint32_t first, uint32_t count,
                                  const VrsxState *state, void *user) {
    (void)user;
    if (!s_hw.active_record) {
        g_vrsx.stats.triangles_submitted += prim_to_triangles(prim, count);
    }
    submit_draw_common(prim, first, count, true, state);
}

VrsxResult vrsx_backend_flip(void) {
    if (s_hw.pass_active) {
        vgxm_end_pass();
        s_hw.pass_active     = false;
        s_hw.last_bound_pipe = NULL;
    }
    s_hw.frame_id++;
    return VRSX_OK;
}

VrsxCmdList *vrsx_cmdlist_create(const VrsxCmdListDesc *desc) {
    if (!g_vrsx.initialized) return NULL;
    VrsxCmdList *list = (VrsxCmdList *)calloc(1u, sizeof(VrsxCmdList));
    if (!list) return NULL;
    VgxmDeferredDesc dd;
    vgxm_deferred_desc_defaults(&dd);
    if (desc) {
        if (desc->vdm_bytes)       dd.vdm_bytes       = desc->vdm_bytes;
        if (desc->vertex_bytes)    dd.vertex_bytes    = desc->vertex_bytes;
        if (desc->fragment_bytes)  dd.fragment_bytes  = desc->fragment_bytes;
        if (desc->transient_bytes) dd.transient_bytes = desc->transient_bytes;
    }
    list->dctx = vgxm_deferred_create(&dd);
    if (!list->dctx) {
        free(list);
        return NULL;
    }
    return list;
}

void vrsx_cmdlist_destroy(VrsxCmdList *list) {
    if (!list) return;
    if (s_hw.active_record == list) {
        s_hw.active_record = NULL;
        list->recording    = false;
    }
    if (list->dctx) {
        vgxm_deferred_destroy(list->dctx);
    }
    free(list);
}

VrsxResult vrsx_cmdlist_begin_record(VrsxCmdList *list) {
    if (!g_vrsx.initialized) return VRSX_ERR_NOT_INIT;
    if (!list || !list->dctx || list->recording || s_hw.active_record != NULL) {
        return VRSX_ERR_INVALID_ARG;
    }
    if (vgxm_cmdlist_begin(list->dctx) != VGXM_OK) {
        return VRSX_ERR_GXM;
    }
    vgxm_cmdlist_reset(&list->gxm_list);
    list->recording     = true;
    list->valid         = false;
    list->draw_count    = 0u;
    list->tri_count     = 0u;
    list->rec_last_pipe = NULL;
    s_hw.active_record  = list;
    g_vrsx.vp_const_dirty_min = 0u;
    g_vrsx.vp_const_dirty_max = VRSX_MAX_VP_CONSTANTS;
    return VRSX_OK;
}

VrsxResult vrsx_cmdlist_end_record(VrsxCmdList *list) {
    if (!g_vrsx.initialized) return VRSX_ERR_NOT_INIT;
    if (!list || !list->dctx || !list->recording || s_hw.active_record != list) {
        return VRSX_ERR_INVALID_ARG;
    }
    s_hw.active_record = NULL;
    list->recording    = false;
    g_vrsx.vp_const_dirty_min = 0u;
    g_vrsx.vp_const_dirty_max = VRSX_MAX_VP_CONSTANTS;
    if (vgxm_cmdlist_end(list->dctx, &list->gxm_list) != VGXM_OK) {
        list->valid = false;
        return VRSX_ERR_GXM;
    }
    list->valid = vgxm_cmdlist_is_valid(&list->gxm_list);
    return list->valid ? VRSX_OK : VRSX_ERR_GXM;
}

VrsxResult vrsx_cmdlist_execute(const VrsxCmdList *list) {
    if (!g_vrsx.initialized) return VRSX_ERR_NOT_INIT;
    if (!list || !list->valid || list->recording || s_hw.active_record != NULL) {
        return VRSX_ERR_INVALID_ARG;
    }
    if (!s_hw.pass_active) {
        VgxmClear cl;
        memset(&cl, 0, sizeof(cl));
        if (vgxm_begin_pass(NULL, &cl) != VGXM_OK) {
            return VRSX_ERR_GXM;
        }
        s_hw.pass_active     = true;
        s_hw.last_bound_pipe = NULL;
    }
    VgxmResult rc = vgxm_cmdlist_execute(&list->gxm_list);
    /* Synchronize VitaGXM and VitaRSX state shadow caches after hardware replay */
    vgxm_flush_state_cache();
    s_hw.last_bound_pipe      = NULL;
    g_vrsx.vp_const_dirty_min = 0u;
    g_vrsx.vp_const_dirty_max = VRSX_MAX_VP_CONSTANTS;
    if (rc != VGXM_OK) {
        return VRSX_ERR_GXM;
    }
    g_vrsx.stats.cmdlist_executes++;
    g_vrsx.stats.draw_calls          += list->draw_count;
    g_vrsx.stats.triangles_submitted += list->tri_count;
    return VRSX_OK;
}

bool vrsx_cmdlist_is_valid(const VrsxCmdList *list) {
    return list != NULL && list->valid && !list->recording &&
           vgxm_cmdlist_is_valid(&list->gxm_list);
}

uint32_t vrsx_cmdlist_draw_count(const VrsxCmdList *list) {
    return list ? list->draw_count : 0u;
}

#endif /* VITARSX_HOST_ONLY */
