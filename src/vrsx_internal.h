/* SPDX-License-Identifier: MIT */
#ifndef VRSX_INTERNAL_H
#define VRSX_INTERNAL_H

#include "vitarsx/vitarsx.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool                 initialized;
    VrsxDesc             desc;
    VrsxState            state;
    VrsxStats            stats;
    uint8_t             *io_pages[VRSX_MAX_IO_MAPPINGS];
    bool                 vp_dirty;
    bool                 fp_dirty;
    uint8_t              vp_noninc_lane;
    uint32_t             tex_mem_gen;        /* Bumped on DMA/surface/L2 invalidation */
    uint32_t             vbo_mem_gen;        /* Bumped on vertex cache invalidation / IO map */
    uint32_t             vp_const_dirty_min; /* Inclusive min dirty VP constant slot */
    uint32_t             vp_const_dirty_max; /* Exclusive max dirty VP constant slot */

    VrsxShaderMissFn     shader_miss_cb;
    void                *shader_miss_user;
#ifndef VITARSX_HOST_ONLY
    VrsxShaderLookupFn   shader_lookup_cb;
    void                *shader_lookup_user;
#else
    VrsxHostDrawFn       host_draw_cb;
    void                *host_draw_user;
#endif
} VrsxGlobal;

extern VrsxGlobal g_vrsx;

static inline uint32_t vrsx_bswap32(uint32_t v) {
#if defined(__GNUC__) || defined(__clang__)
    return __builtin_bswap32(v);
#else
    return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
           ((v & 0x00FF0000u) >> 8)  | ((v & 0xFF000000u) >> 24);
#endif
}

static inline uint16_t vrsx_bswap16(uint16_t v) {
    return (uint16_t)((v >> 8) | (v << 8));
}

static inline float vrsx_u32_to_f32(uint32_t u) {
    union { uint32_t i; float f; } cvt;
    cvt.i = u;
    return cvt.f;
}

VrsxResult vrsx_backend_init(void);
void       vrsx_backend_shutdown(void);
void       vrsx_backend_on_clear(uint32_t mask, const VrsxState *state, void *user);
void       vrsx_backend_on_draw_arrays(VrsxPrimitive prim, uint32_t first, uint32_t count,
                                       const VrsxState *state, void *user);
void       vrsx_backend_on_draw_indexed(VrsxPrimitive prim, uint32_t first, uint32_t count,
                                        const VrsxState *state, void *user);
VrsxResult vrsx_backend_flip(void);

#ifdef __cplusplus
}
#endif

#endif /* VRSX_INTERNAL_H */
