/* SPDX-License-Identifier: MIT */
#ifndef VITARSX_SHADER_H
#define VITARSX_SHADER_H

#include "vitarsx_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Decoded source operand for an NV47 VP or FP instruction. */
typedef struct {
    uint8_t reg_type;  /* VP: 0=NONE,1=TEMP,2=INPUT,3=CONST; FP: 0=TEMP,1=INPUT,2=CONST */
    uint8_t reg_idx;   /* Temp/input register index (0..63) */
    uint8_t swizzle[4];/* Channel swizzle 0=x, 1=y, 2=z, 3=w */
    bool    negate;    /* Apply unary minus */
    bool    abs_val;   /* Apply abs() before negate */
    uint8_t scale;     /* FP scale/bias modifier (0=none, 1=2*x, 2=x-0.5, 3=2*x-1) */
    bool    half_prec; /* FP half-precision (H) register selector */
} VrsxShaderSrc;

/** Decoded summary of a single 128-bit NV47 RSX Vertex Program VLIW instruction. */
typedef struct {
    uint8_t       vec_op;      /* 5-bit vector opcode (NOP, MOV, MUL, ADD, MAD, DP3, DP4, ...) */
    uint8_t       sca_op;      /* 5-bit scalar opcode (NOP, MOV, RCP, RCC, RSQ, EXP, LOG, ...) */
    uint8_t       dst_reg;     /* 6-bit temporary register destination (0..47) */
    uint8_t       sca_dst_reg; /* 6-bit scalar temporary register destination (0..47) */
    uint8_t       out_reg;     /* 5-bit output register (0=POS, 1=COL0, ..., 7..14=TEX0..7) */
    uint8_t       vec_wmask;   /* 4-bit vector write mask (xyzw) */
    uint8_t       sca_wmask;   /* 4-bit scalar write mask (xyzw) */
    uint8_t       input_src;   /* 4-bit vertex input attribute index (0..15) */
    uint16_t      const_src;   /* 9-bit constant register index (0..467) */
    bool          const_rel;   /* Indexed relative to address register a0.x */
    bool          cond_enable; /* Conditional write enable */
    bool          cond_update; /* Updates condition code register cc0 */
    uint8_t       cond_func;   /* 3-bit condition code (0=FL,1=LT,2=EQ,3=LE,4=GT,5=NE,6=GE,7=TR) */
    uint8_t       cond_swz[4]; /* Condition code swizzle */
    bool          has_output;  /* writes to vertex output register */
    bool          is_end;      /* last instruction in program */
    VrsxShaderSrc src[3];      /* Decoded NV47 VP source operands 0, 1, 2 */
} VrsxVpInsnInfo;

/** Decoded summary of a single 128-bit NV47 RSX Fragment Program instruction. */
typedef struct {
    uint8_t       opcode;      /* 6-bit FP opcode (NOP, MOV, MUL, ADD, MAD, DP3, DP4, TEX, KIL, ...) */
    uint8_t       dst_reg;     /* 6-bit destination reg */
    uint8_t       wmask;       /* 4-bit xyzw write mask */
    uint8_t       tex_unit;    /* 4-bit texture sampler unit (0..15) */
    uint8_t       src_attr;    /* 4-bit fragment input varying attribute index */
    uint8_t       precision;   /* 0=F32 (R), 1=F16 (H), 2=X12 */
    bool          saturate;    /* clamp output to [0, 1] */
    bool          has_const;   /* true if an inline 128-bit float4 constant follows this insn */
    bool          is_end;      /* last instruction in program */
    VrsxShaderSrc src[3];      /* Decoded NV47 FP source operands 0, 1, 2 */
} VrsxFpInsnInfo;

/** Summary metadata extracted from an RSX VP or FP microcode stream. */
typedef struct {
    uint64_t hash;
    uint32_t insn_count;
    uint32_t input_mask;   /* bitmask of vertex attributes or fragment varyings read */
    uint32_t output_mask;  /* bitmask of outputs written */
    uint32_t tex_mask;     /* bitmask of texture units sampled */
    uint32_t max_const;    /* highest constant register index referenced + 1 */
    bool     uses_kil;     /* true if fragment shader executes KIL/discard */
} VrsxShaderInfo;

/** Decode one 128-bit (4 x uint32 host-endian) NV47 Vertex Program instruction. */
void vrsx_vp_decode_insn(const uint32_t w[4], VrsxVpInsnInfo *out);

/** Decode one 128-bit (4 x uint32 halfword-unswapped host-endian) NV47 Fragment Program instruction. */
void vrsx_fp_decode_insn(const uint32_t w[4], VrsxFpInsnInfo *out);

/** Inspect a full RSX Vertex Program microcode array and compute canonical hash & IO masks. */
VrsxResult vrsx_vp_analyze(const uint32_t (*insns)[4], uint32_t max_insns, VrsxShaderInfo *out);

/**
 * Inspect an RSX Fragment Program in big-endian/halfword-swapped memory (as stored by PS3).
 * Stops at the first instruction with `end == 1` (capped at `max_insns`).
 */
VrsxResult vrsx_fp_analyze(const uint32_t *raw_be_words, uint32_t max_insns, VrsxShaderInfo *out);

/**
 * Clean-room decompile an NV47 RSX Vertex Program into portable PS Vita Cg source suitable for
 * offline `VitaBake` / `psp2cgc` compilation. Returns bytes written (excluding NUL) or negative error.
 */
int vrsx_vp_decompile_cg(const uint32_t (*insns)[4], uint32_t max_insns,
                         char *out_buf, size_t out_cap, VrsxShaderInfo *out_info);

/**
 * Clean-room decompile an NV47 RSX Fragment Program into portable PS Vita Cg source suitable for
 * offline `VitaBake` / `psp2cgc` compilation. Returns bytes written (excluding NUL) or negative error.
 */
int vrsx_fp_decompile_cg(const uint32_t *raw_be_words, uint32_t max_insns,
                         char *out_buf, size_t out_cap, VrsxShaderInfo *out_info);

/** Optional callback for logging/exporting shader misses into VitaLens/VitaBake pipelines. */
typedef void (*VrsxShaderMissFn)(bool is_vert, uint64_t hash, const char *cg_source,
                                 size_t cg_len, void *user);

void vrsx_shader_set_miss_callback(VrsxShaderMissFn fn, void *user);

#ifndef VITARSX_HOST_ONLY
typedef struct VgxmShader VgxmShader;
/** Optional external shader lookup callback (e.g. VitaBakeRT `.vgxb` offline shader bank). */
typedef VgxmShader *(*VrsxShaderLookupFn)(bool is_vert, uint64_t hash, void *user);
void vrsx_shader_set_lookup_callback(VrsxShaderLookupFn fn, void *user);
#endif

#ifdef __cplusplus
}
#endif

#endif /* VITARSX_SHADER_H */
