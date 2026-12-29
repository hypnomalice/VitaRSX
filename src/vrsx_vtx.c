/* SPDX-License-Identifier: MIT */
#include "vrsx_internal.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

float vrsx_f16_to_f32(uint16_t h) {
    uint32_t sign = (uint32_t)(h & 0x8000u) << 16;
    uint32_t exp  = (uint32_t)((h >> 10) & 0x1Fu);
    uint32_t frac = (uint32_t)(h & 0x03FFu);
    uint32_t f;

    if (exp == 0u) {
        if (frac == 0u) {
            f = sign;
        } else {
            /* Subnormal binary16 -> normalized binary32 */
            exp = 127u - 14u;
            while ((frac & 0x0400u) == 0u) {
                frac <<= 1;
                exp--;
            }
            frac &= 0x03FFu;
            f = sign | (exp << 23) | (frac << 13);
        }
    } else if (exp == 31u) {
        f = sign | 0x7F800000u | (frac << 13);
    } else {
        f = sign | ((exp + (127u - 15u)) << 23) | (frac << 13);
    }
    return vrsx_u32_to_f32(f);
}

void vrsx_cmp11_11_10_to_f32(uint32_t word, float out_xyz[3]) {
    if (!out_xyz) return;
    /* NV47 CMP: bits [10:0] = signed 11-bit X, [21:11] = signed 11-bit Y, [31:22] = signed 10-bit Z */
    int32_t ix = (int32_t)(word & 0x7FFu);
    int32_t iy = (int32_t)((word >> 11) & 0x7FFu);
    int32_t iz = (int32_t)((word >> 22) & 0x3FFu);
    if (ix & 0x400) ix -= 0x800;
    if (iy & 0x400) iy -= 0x800;
    if (iz & 0x200) iz -= 0x400;
    out_xyz[0] = (float)ix / 1023.0f;
    out_xyz[1] = (float)iy / 1023.0f;
    out_xyz[2] = (float)iz / 511.0f;
    if (out_xyz[0] < -1.0f) out_xyz[0] = -1.0f;
    if (out_xyz[1] < -1.0f) out_xyz[1] = -1.0f;
    if (out_xyz[2] < -1.0f) out_xyz[2] = -1.0f;
}

static inline uint16_t read_be16(const uint8_t *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

static inline uint32_t read_be32(const uint8_t *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8)  | (uint32_t)p[3];
}

static void unpack_one_elem(const uint8_t *p, uint8_t type, uint8_t comps, float dst[4]) {
    dst[0] = 0.0f;
    dst[1] = 0.0f;
    dst[2] = 0.0f;
    dst[3] = 1.0f;

    if (comps > 4u) comps = 4u;
    switch ((VrsxVertexType)type) {
    case VRSX_VTX_F32:
        for (uint8_t c = 0; c < comps; ++c) {
            dst[c] = vrsx_u32_to_f32(read_be32(p + (size_t)c * 4u));
        }
        break;
    case VRSX_VTX_F16:
        for (uint8_t c = 0; c < comps; ++c) {
            dst[c] = vrsx_f16_to_f32(read_be16(p + (size_t)c * 2u));
        }
        break;
    case VRSX_VTX_S1:
        for (uint8_t c = 0; c < comps; ++c) {
            int16_t s = (int16_t)read_be16(p + (size_t)c * 2u);
            float v = (float)s / 32767.0f;
            dst[c] = (v < -1.0f) ? -1.0f : v;
        }
        break;
    case VRSX_VTX_S32K:
        for (uint8_t c = 0; c < comps; ++c) {
            int16_t s = (int16_t)read_be16(p + (size_t)c * 2u);
            dst[c] = (float)s;
        }
        break;
    case VRSX_VTX_U8N:
        for (uint8_t c = 0; c < comps; ++c) {
            dst[c] = (float)p[c] * (1.0f / 255.0f);
        }
        break;
    case VRSX_VTX_U8:
        for (uint8_t c = 0; c < comps; ++c) {
            dst[c] = (float)p[c];
        }
        break;
    case VRSX_VTX_CMP: {
        float xyz[3];
        vrsx_cmp11_11_10_to_f32(read_be32(p), xyz);
        dst[0] = xyz[0];
        dst[1] = xyz[1];
        dst[2] = xyz[2];
        dst[3] = 1.0f;
        break;
    }
    default:
        break;
    }
}

static size_t elem_byte_size(uint8_t type, uint8_t comps) {
    if (comps > 4u) comps = 4u;
    switch ((VrsxVertexType)type) {
    case VRSX_VTX_F32:  return (size_t)comps * 4u;
    case VRSX_VTX_F16:
    case VRSX_VTX_S1:
    case VRSX_VTX_S32K: return (size_t)comps * 2u;
    case VRSX_VTX_U8N:
    case VRSX_VTX_U8:   return (size_t)comps;
    case VRSX_VTX_CMP:  return 4u;
    default:            return 0u;
    }
}

VrsxResult vrsx_vtx_unpack_attrib(const VrsxVertexAttrib *attr,
                                  uint32_t first_vtx, uint32_t count,
                                  float (*out_xyzw)[4]) {
    if (!attr || !out_xyzw) return VRSX_ERR_INVALID_ARG;
    if (count == 0u) return VRSX_OK;
    if (attr->size == 0u) {
        for (uint32_t i = 0; i < count; ++i) {
            out_xyzw[i][0] = 0.0f;
            out_xyzw[i][1] = 0.0f;
            out_xyzw[i][2] = 0.0f;
            out_xyzw[i][3] = 1.0f;
        }
        return VRSX_OK;
    }

    size_t elem_sz = elem_byte_size(attr->type, attr->size);
    if (elem_sz == 0u) return VRSX_ERR_UNSUPPORTED;
    size_t stride = (size_t)attr->stride;
    size_t avail = 0u;
    const uint8_t *base = (const uint8_t *)vrsx_addr_to_host(attr->location, attr->offset, &avail);
    if (!base) return VRSX_ERR_BAD_FIFO;

    for (uint32_t i = 0; i < count; ++i) {
        uint32_t vidx = first_vtx + i;
        size_t off = (stride == 0u) ? 0u : (size_t)vidx * stride;
        if (off + elem_sz > avail) {
            out_xyzw[i][0] = 0.0f;
            out_xyzw[i][1] = 0.0f;
            out_xyzw[i][2] = 0.0f;
            out_xyzw[i][3] = 1.0f;
            continue;
        }
        unpack_one_elem(base + off, attr->type, attr->size, out_xyzw[i]);
    }
    return VRSX_OK;
}

VrsxResult vrsx_vtx_unpack_std(const VrsxState *state,
                               uint32_t first_vtx, uint32_t count,
                               VrsxStdVertex *out_verts) {
    if (!state || !out_verts) return VRSX_ERR_INVALID_ARG;
    if (count == 0u) return VRSX_OK;

    /* Pick canonical RSX semantic slots with sequential fallback:
     * v0 = slot 0 (POS)
     * v1 = slot 2 (NORMAL) else slot 1
     * v2 = slot 3 (COLOR0) else slot 2 (if not already used as v1)
     * v3 = slot 8 (TEX0)   else slot 3 (if not already used as v2) */
    uint32_t s_pos = 0u;
    uint32_t s_nrm = (state->attribs[2].size > 0u) ? 2u : 1u;
    uint32_t s_col = (state->attribs[3].size > 0u) ? 3u : ((s_nrm != 2u) ? 2u : 4u);
    uint32_t s_tex = (state->attribs[8].size > 0u) ? 8u : ((s_col != 3u) ? 3u : 9u);

    const VrsxVertexAttrib *attrs[4] = {
        &state->attribs[s_pos],
        &state->attribs[s_nrm],
        &state->attribs[s_col],
        &state->attribs[s_tex]
    };

    const uint8_t *bases[4] = { NULL, NULL, NULL, NULL };
    size_t avails[4] = { 0u, 0u, 0u, 0u };
    size_t elem_szs[4] = { 0u, 0u, 0u, 0u };

    for (int k = 0; k < 4; ++k) {
        if (attrs[k]->size > 0u) {
            elem_szs[k] = elem_byte_size(attrs[k]->type, attrs[k]->size);
            if (elem_szs[k] > 0u) {
                bases[k] = (const uint8_t *)vrsx_addr_to_host(attrs[k]->location, attrs[k]->offset, &avails[k]);
            }
        }
    }

    for (uint32_t i = 0; i < count; ++i) {
        uint32_t vidx = first_vtx + i;
        /* Stage into cacheable stack struct, then stream sequentially to uncached transient memory */
        VrsxStdVertex tmp __attribute__((aligned(16)));
        float *dsts[4] = { tmp.v0, tmp.v1, tmp.v2, tmp.v3 };
        for (int k = 0; k < 4; ++k) {
            if (bases[k]) {
                size_t stride = (size_t)attrs[k]->stride;
                size_t off = (stride == 0u) ? 0u : (size_t)vidx * stride;
                if (off + elem_szs[k] <= avails[k]) {
                    unpack_one_elem(bases[k] + off, attrs[k]->type, attrs[k]->size, dsts[k]);
                    continue;
                }
            }
            dsts[k][0] = 0.0f;
            dsts[k][1] = 0.0f;
            dsts[k][2] = 0.0f;
            dsts[k][3] = 1.0f;
            if (k == 2) {
                /* Default color0 = white (1, 1, 1, 1) when attribute is unbound */
                dsts[k][0] = 1.0f;
                dsts[k][1] = 1.0f;
                dsts[k][2] = 1.0f;
            }
        }
#if defined(__ARM_NEON)
        float *d = out_verts[i].v0;
        vst1q_f32(d + 0u,  vld1q_f32(tmp.v0));
        vst1q_f32(d + 4u,  vld1q_f32(tmp.v1));
        vst1q_f32(d + 8u,  vld1q_f32(tmp.v2));
        vst1q_f32(d + 12u, vld1q_f32(tmp.v3));
#else
        out_verts[i] = tmp;
#endif
    }
    return VRSX_OK;
}

uint32_t vrsx_idx_max_expanded(VrsxPrimitive prim, uint32_t in_count) {
    switch (prim) {
    case VRSX_PRIM_TRIANGLES:
        return (in_count / 3u) * 3u;
    case VRSX_PRIM_TRIANGLE_STRIP:
    case VRSX_PRIM_TRIANGLE_FAN:
    case VRSX_PRIM_POLYGON:
        return (in_count >= 3u) ? (in_count - 2u) * 3u : 0u;
    case VRSX_PRIM_QUADS:
        return (in_count / 4u) * 6u;
    case VRSX_PRIM_QUAD_STRIP:
        return (in_count >= 4u) ? ((in_count - 2u) / 2u) * 6u : 0u;
    default:
        return 0u;
    }
}

static bool fetch_guest_index(const uint8_t *src, size_t avail, VrsxIndexType itype,
                              uint32_t pos, uint32_t *out_idx, bool *is_restart) {
    *is_restart = false;
    if (itype == VRSX_INDEX_U16) {
        size_t off = (size_t)pos * 2u;
        if (off + 2u > avail) return false;
        uint16_t v = read_be16(src + off);
        if (v == 0xFFFFu) *is_restart = true;
        *out_idx = v;
        return true;
    } else {
        size_t off = (size_t)pos * 4u;
        if (off + 4u > avail) return false;
        uint32_t v = read_be32(src + off);
        if (v == 0xFFFFFFFFu) *is_restart = true;
        *out_idx = v;
        return true;
    }
}

VrsxResult vrsx_idx_expand_triangles(const VrsxState *state,
                                     VrsxPrimitive prim,
                                     bool indexed,
                                     uint32_t first,
                                     uint32_t count,
                                     uint16_t *out_u16,
                                     uint32_t *out_u32,
                                     uint32_t out_cap,
                                     VrsxIndexExpandInfo *out_info) {
    if (!state || !out_info) return VRSX_ERR_INVALID_ARG;
    memset(out_info, 0, sizeof(*out_info));
    if (count < 3u) return VRSX_OK;

    const uint8_t *idx_base = NULL;
    size_t idx_avail = 0u;
    VrsxIndexType itype = (VrsxIndexType)state->index_type;
    if (indexed) {
        idx_base = (const uint8_t *)vrsx_addr_to_host(state->index_location, state->index_offset, &idx_avail);
        if (!idx_base) return VRSX_ERR_BAD_FIFO;
    }

    uint32_t max_out = vrsx_idx_max_expanded(prim, count);
    if (max_out == 0u) return VRSX_OK;
    if (max_out > out_cap) return VRSX_ERR_OUT_OF_MEMORY;

    /* Scratch buffer in heap only if out_u32 isn't provided, so we can rebase cleanly to u16 */
    uint32_t *tmp = out_u32 ? out_u32 : (uint32_t *)malloc((size_t)max_out * sizeof(uint32_t));
    if (!tmp) return VRSX_ERR_OUT_OF_MEMORY;

    uint32_t n = 0u;
    uint32_t min_v = UINT32_MAX;
    uint32_t max_v = 0u;

    #define FETCH(i_var, val_var, rst_var) do { \
        if (indexed) { \
            if (!fetch_guest_index(idx_base, idx_avail, itype, first + (i_var), &(val_var), &(rst_var))) { \
                if (!out_u32) free(tmp); \
                return VRSX_ERR_BAD_FIFO; \
            } \
        } else { \
            (val_var) = first + (i_var); \
            (rst_var) = false; \
        } \
    } while (0)

    #define EMIT_TRI(a, b, c) do { \
        if ((a) != (b) && (b) != (c) && (a) != (c)) { \
            if (n + 3u <= out_cap) { \
                tmp[n++] = (a); tmp[n++] = (b); tmp[n++] = (c); \
                if ((a) < min_v) { min_v = (a); } \
                if ((a) > max_v) { max_v = (a); } \
                if ((b) < min_v) { min_v = (b); } \
                if ((b) > max_v) { max_v = (b); } \
                if ((c) < min_v) { min_v = (c); } \
                if ((c) > max_v) { max_v = (c); } \
            } \
        } \
    } while (0)

    switch (prim) {
    case VRSX_PRIM_TRIANGLES:
        for (uint32_t i = 0; i + 2u < count; i += 3u) {
            uint32_t i0, i1, i2;
            bool r0, r1, r2;
            FETCH(i, i0, r0);
            FETCH(i + 1u, i1, r1);
            FETCH(i + 2u, i2, r2);
            if (!r0 && !r1 && !r2) EMIT_TRI(i0, i1, i2);
        }
        break;
    case VRSX_PRIM_TRIANGLE_STRIP: {
        uint32_t ring[2] = { 0u, 0u };
        uint32_t run = 0u;
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t v;
            bool rst;
            FETCH(i, v, rst);
            if (rst) { run = 0u; continue; }
            if (run < 2u) {
                ring[run++] = v;
            } else {
                if ((run & 1u) == 0u) {
                    EMIT_TRI(ring[0], ring[1], v);
                } else {
                    EMIT_TRI(ring[1], ring[0], v);
                }
                ring[0] = ring[1];
                ring[1] = v;
                run++;
            }
        }
        break;
    }
    case VRSX_PRIM_TRIANGLE_FAN:
    case VRSX_PRIM_POLYGON: {
        uint32_t pivot = 0u, prev = 0u;
        uint32_t run = 0u;
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t v;
            bool rst;
            FETCH(i, v, rst);
            if (rst) { run = 0u; continue; }
            if (run == 0u) {
                pivot = v;
                run = 1u;
            } else if (run == 1u) {
                prev = v;
                run = 2u;
            } else {
                EMIT_TRI(pivot, prev, v);
                prev = v;
                run++;
            }
        }
        break;
    }
    case VRSX_PRIM_QUADS:
        for (uint32_t i = 0; i + 3u < count; i += 4u) {
            uint32_t i0, i1, i2, i3;
            bool r0, r1, r2, r3;
            FETCH(i, i0, r0);
            FETCH(i + 1u, i1, r1);
            FETCH(i + 2u, i2, r2);
            FETCH(i + 3u, i3, r3);
            if (!r0 && !r1 && !r2 && !r3) {
                EMIT_TRI(i0, i1, i2);
                EMIT_TRI(i0, i2, i3);
            }
        }
        break;
    case VRSX_PRIM_QUAD_STRIP: {
        uint32_t p0 = 0u, p1 = 0u;
        bool have_prev = false;
        for (uint32_t i = 0; i + 1u < count; i += 2u) {
            uint32_t q0, q1;
            bool r0, r1;
            FETCH(i, q0, r0);
            FETCH(i + 1u, q1, r1);
            if (r0 || r1) { have_prev = false; continue; }
            if (!have_prev) {
                p0 = q0; p1 = q1; have_prev = true;
            } else {
                EMIT_TRI(p0, p1, q1);
                EMIT_TRI(p0, q1, q0);
                p0 = q0; p1 = q1;
            }
        }
        break;
    }
    default:
        break;
    }

    #undef FETCH
    #undef EMIT_TRI

    if (n == 0u) {
        if (!out_u32) free(tmp);
        return VRSX_OK;
    }

    uint32_t span = max_v - min_v;
    out_info->tri_index_count = n;
    out_info->min_vertex      = min_v;
    out_info->max_vertex      = max_v;
    out_info->use_u32         = (span > 65535u);

    if (out_info->use_u32 && !out_u32) {
        free(tmp);
        return VRSX_ERR_INVALID_ARG;
    }

    if (out_u16 && !out_info->use_u32) {
        for (uint32_t i = 0; i < n; ++i) {
            out_u16[i] = (uint16_t)(tmp[i] - min_v);
        }
    }
    if (out_u32) {
        for (uint32_t i = 0; i < n; ++i) {
            out_u32[i] = tmp[i] - min_v;
        }
    } else {
        free(tmp);
    }
    return VRSX_OK;
}
