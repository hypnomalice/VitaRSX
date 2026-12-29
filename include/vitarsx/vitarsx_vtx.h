/* SPDX-License-Identifier: MIT */
#ifndef VITARSX_VTX_H
#define VITARSX_VTX_H

#include "vitarsx_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Standard 64-byte interleaved vertex unpacked from RSX big-endian attribute streams
 * for zero-stall VitaGXM transient VBO submission (4 x float4, 16-byte aligned).
 * Attribute mapping: v0=POS(0), v1=NORMAL(2 or 1), v2=COLOR0(3 or 2), v3=TEX0(8 or 3).
 */
typedef struct {
    float v0[4];
    float v1[4];
    float v2[4];
    float v3[4];
} VrsxStdVertex;

/** Summary of an expanded triangle index buffer ready for SGX543/VitaGXM submission. */
typedef struct {
    uint32_t tri_index_count; /* Always a multiple of 3 for triangle topologies */
    uint32_t min_vertex;      /* Smallest guest vertex index referenced (used to rebase VBO) */
    uint32_t max_vertex;      /* Largest guest vertex index referenced (inclusive) */
    bool     use_u32;         /* True if (max_vertex - min_vertex) > 65535 */
} VrsxIndexExpandInfo;

/** Convert an IEEE-754 binary16 half-float (host-endian) to float32. */
float vrsx_f16_to_f32(uint16_t h);

/** Unpack a packed RSX 11-11-10 signed normal word (host-endian) into xyz in [-1, 1]. */
void vrsx_cmp11_11_10_to_f32(uint32_t word, float out_xyz[3]);

/**
 * Unpack one RSX big-endian vertex attribute stream for vertices `[first_vtx, first_vtx + count)`
 * into `out_xyzw` (`count * 4` floats). Missing components default to (0, 0, 0, 1).
 * Supports F32, F16, S1 (SNORM16), S32K (SINT16), U8N (UNORM8), U8 (UINT8), and CMP (11-11-10).
 */
VrsxResult vrsx_vtx_unpack_attrib(const VrsxVertexAttrib *attr,
                                  uint32_t first_vtx, uint32_t count,
                                  float (*out_xyzw)[4]);

/**
 * Unpack RSX attributes from `state` for `[first_vtx, first_vtx + count)` into `out_verts`.
 * Uses canonical RSX semantic slots (0=pos, 2=normal, 3=color0, 8=tex0) with automatic fallback
 * to sequential slots (1, 2, 3) when canonical slots are disabled.
 */
VrsxResult vrsx_vtx_unpack_std(const VrsxState *state,
                               uint32_t first_vtx, uint32_t count,
                               VrsxStdVertex *out_verts);

/**
 * Compute worst-case triangle index count needed to expand `prim` with `in_count` vertices/indices.
 */
uint32_t vrsx_idx_max_expanded(VrsxPrimitive prim, uint32_t in_count);

/**
 * Expand RSX non-indexed or big-endian indexed primitives (TRIANGLES, TRIANGLE_STRIP,
 * TRIANGLE_FAN, QUADS, QUAD_STRIP, POLYGON) into a little-endian triangle list rebased by
 * `out_info->min_vertex`.
 *
 * - If `indexed == false`: generates sequential indices starting at `first`.
 * - If `indexed == true`: reads big-endian U16 or U32 indices from `state->index_offset`
 *   starting at `first`, honoring primitive restart sentinels (0xFFFF / 0xFFFFFFFF).
 * - Writes `uint16_t` indices into `out_u16` when `out_u16 != NULL` and range fits 16-bit,
 *   or `uint32_t` indices into `out_u32` when `out_u32 != NULL`.
 */
VrsxResult vrsx_idx_expand_triangles(const VrsxState *state,
                                     VrsxPrimitive prim,
                                     bool indexed,
                                     uint32_t first,
                                     uint32_t count,
                                     uint16_t *out_u16,
                                     uint32_t *out_u32,
                                     uint32_t out_cap,
                                     VrsxIndexExpandInfo *out_info);

#ifdef __cplusplus
}
#endif

#endif /* VITARSX_VTX_H */
