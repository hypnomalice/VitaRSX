/* SPDX-License-Identifier: MIT */
#include "vrsx_internal.h"
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* Clean-room NV47 Vertex Program vector/scalar opcode IDs (public Nouveau/NV40 spec) */
enum {
    VP_VEC_NOP = 0x00, VP_VEC_MOV = 0x01, VP_VEC_MUL = 0x02, VP_VEC_ADD = 0x03,
    VP_VEC_MAD = 0x04, VP_VEC_DP3 = 0x05, VP_VEC_DPH = 0x06, VP_VEC_DP4 = 0x07,
    VP_VEC_DST = 0x08, VP_VEC_MIN = 0x09, VP_VEC_MAX = 0x0A, VP_VEC_SLT = 0x0B,
    VP_VEC_SGE = 0x0C, VP_VEC_ARL = 0x0D, VP_VEC_FRC = 0x0E, VP_VEC_FLR = 0x0F,
    VP_VEC_SEQ = 0x10, VP_VEC_SFL = 0x11, VP_VEC_SGT = 0x12, VP_VEC_SLE = 0x13,
    VP_VEC_SNE = 0x14, VP_VEC_STR = 0x15
};

enum {
    VP_SCA_NOP = 0x00, VP_SCA_MOV = 0x01, VP_SCA_RCP = 0x02, VP_SCA_RCC = 0x03,
    VP_SCA_RSQ = 0x04, VP_SCA_EXP = 0x05, VP_SCA_LOG = 0x06, VP_SCA_LIT = 0x07,
    VP_SCA_BRA = 0x08, VP_SCA_BRI = 0x09, VP_SCA_CAL = 0x0A, VP_SCA_CLI = 0x0B,
    VP_SCA_EX2 = 0x0C, VP_SCA_LG2 = 0x0D, VP_SCA_SIN = 0x0E, VP_SCA_COS = 0x0F,
    VP_SCA_RET = 0x10
};

enum {
    VP_SRC_NONE  = 0u,
    VP_SRC_TEMP  = 1u,
    VP_SRC_INPUT = 2u,
    VP_SRC_CONST = 3u
};

/* Clean-room NV47 Fragment Program opcode IDs */
enum {
    FP_OP_NOP = 0x00, FP_OP_MOV = 0x01, FP_OP_MUL = 0x02, FP_OP_ADD = 0x03,
    FP_OP_MAD = 0x04, FP_OP_DP3 = 0x05, FP_OP_DP4 = 0x06, FP_OP_DST = 0x07,
    FP_OP_MIN = 0x08, FP_OP_MAX = 0x09, FP_OP_SLT = 0x0A, FP_OP_SGE = 0x0B,
    FP_OP_SLE = 0x0C, FP_OP_SGT = 0x0D, FP_OP_SNE = 0x0E, FP_OP_SEQ = 0x0F,
    FP_OP_FRC = 0x10, FP_OP_FLR = 0x11, FP_OP_KIL = 0x12, FP_OP_TEX = 0x17,
    FP_OP_TXP = 0x18, FP_OP_TXD = 0x19, FP_OP_RCP = 0x1A, FP_OP_RSQ = 0x1B,
    FP_OP_EX2 = 0x1C, FP_OP_LG2 = 0x1D, FP_OP_SIN = 0x20, FP_OP_COS = 0x21,
    FP_OP_LRP = 0x25, FP_OP_TXB = 0x28, FP_OP_NRM = 0x2B, FP_OP_POW = 0x35
};

enum {
    FP_REG_TEMP  = 0u,
    FP_REG_INPUT = 1u,
    FP_REG_CONST = 2u
};

typedef struct {
    char  *buf;
    size_t cap;
    size_t len;
    bool   overflow;
} StrBuilder;

static void sb_appendf(StrBuilder *sb, const char *fmt, ...) {
    if (sb->overflow) return;
    va_list ap;
    va_start(ap, fmt);
    size_t rem = (sb->len < sb->cap) ? (sb->cap - sb->len) : 0u;
    int n = vsnprintf(sb->buf + sb->len, rem, fmt, ap);
    va_end(ap);
    if (n < 0) {
        sb->overflow = true;
        return;
    }
    if ((size_t)n >= rem) {
        sb->len = (sb->cap > 0u) ? (sb->cap - 1u) : 0u;
        sb->overflow = true;
    } else {
        sb->len += (size_t)n;
    }
}

static uint64_t fnv1a_u32(uint64_t h, uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        h ^= (uint64_t)((v >> (i * 8)) & 0xFFu);
        h *= 0x100000001B3ull;
    }
    return h;
}

static uint32_t fp_read_word(const uint32_t *raw_be_words, size_t idx) {
    /* PS3 stores NV47 FP 32-bit words as big-endian with 16-bit halfwords swapped */
    uint32_t w = vrsx_bswap32(raw_be_words[idx]);
    return (w << 16) | (w >> 16);
}

static void decode_vp_src_bits(uint32_t raw17, bool abs_val, VrsxShaderSrc *s) {
    /* NV47 VP 17-bit source operand layout:
     * [1:0]  reg_type (0=NONE, 1=TEMP, 2=INPUT, 3=CONST)
     * [7:2]  tmp_reg  (6 bits)
     * [15:8] swizzle  (x=[15:14], y=[13:12], z=[11:10], w=[9:8])
     * [16]   negate
     */
    memset(s, 0, sizeof(*s));
    s->reg_type   = (uint8_t)(raw17 & 0x03u);
    s->reg_idx    = (uint8_t)((raw17 >> 2) & 0x3Fu);
    s->swizzle[0] = (uint8_t)((raw17 >> 14) & 0x03u);
    s->swizzle[1] = (uint8_t)((raw17 >> 12) & 0x03u);
    s->swizzle[2] = (uint8_t)((raw17 >> 10) & 0x03u);
    s->swizzle[3] = (uint8_t)((raw17 >> 8)  & 0x03u);
    s->negate     = ((raw17 >> 16) & 1u) != 0u;
    s->abs_val    = abs_val;
}

void vrsx_vp_decode_insn(const uint32_t w[4], VrsxVpInsnInfo *out) {
    if (!w || !out) return;
    memset(out, 0, sizeof(*out));
    /* Standard NV40/NV47 (RSX) 128-bit VP VLIW bitfields (zero overlap across w[0]..w[3]):
     * w[0]: [3:2] cond_swz_w, [5:4] cond_swz_z, [7:6] cond_swz_y, [9:8] cond_swz_x,
     *       [12:10] cond_func, [13] cond_enable, [14] cond_update0, [20:15] dst_reg,
     *       [21..23] src0..2_abs, [24] cond_update1
     * w[1]: [31:27] sca_op, [26:22] vec_op, [21:12] const_src, [11:8] input_src, [7:0] src0[16:9]
     * w[2]: [31:23] src0[8:0], [22:6] src1[16:0], [5:0] src2[16:11]
     * w[3]: [31:21] src2[10:0], [20:17] sca_wmask, [16:13] vec_wmask, [12:7] sca_dst_reg,
     *       [6:2] out_reg (0x1F=none), [1] const_rel (index_const), [0] is_end */
    out->sca_op      = (uint8_t)((w[1] >> 27) & 0x1Fu);
    out->vec_op      = (uint8_t)((w[1] >> 22) & 0x1Fu);
    out->const_src   = (uint16_t)((w[1] >> 12) & 0x3FFu);
    out->input_src   = (uint8_t)((w[1] >> 8) & 0x0Fu);
    out->dst_reg     = (uint8_t)((w[0] >> 15) & 0x3Fu);
    out->sca_dst_reg = (uint8_t)((w[3] >> 7) & 0x3Fu);
    out->out_reg     = (uint8_t)((w[3] >> 2) & 0x1Fu);
    out->has_output  = ((w[3] >> 2) & 0x1Fu) != 0x1Fu;
    out->vec_wmask   = (uint8_t)((w[3] >> 13) & 0x0Fu);
    out->sca_wmask   = (uint8_t)((w[3] >> 17) & 0x0Fu);
    out->const_rel   = ((w[3] >> 1) & 1u) != 0u;
    out->cond_enable = ((w[0] >> 13) & 1u) != 0u;
    out->cond_update = (((w[0] >> 24) & 1u) != 0u) || (((w[0] >> 14) & 1u) != 0u);
    out->cond_func   = (uint8_t)((w[0] >> 10) & 0x07u);
    out->cond_swz[0] = (uint8_t)((w[0] >> 8) & 0x03u);
    out->cond_swz[1] = (uint8_t)((w[0] >> 6) & 0x03u);
    out->cond_swz[2] = (uint8_t)((w[0] >> 4) & 0x03u);
    out->cond_swz[3] = (uint8_t)((w[0] >> 2) & 0x03u);
    out->is_end      = (w[3] & 1u) != 0u;

    /* Extract 3 x 17-bit source operand fields packed across w[1][7:0], w[2][31:0], w[3][31:21] */
    uint32_t s0 = ((w[1] & 0xFFu) << 9) | ((w[2] >> 23) & 0x1FFu);
    uint32_t s1 = (w[2] >> 6) & 0x1FFFFu;
    uint32_t s2 = ((w[2] & 0x3Fu) << 11) | ((w[3] >> 21) & 0x7FFu);

    decode_vp_src_bits(s0, ((w[0] >> 21) & 1u) != 0u, &out->src[0]);
    decode_vp_src_bits(s1, ((w[0] >> 22) & 1u) != 0u, &out->src[1]);
    decode_vp_src_bits(s2, ((w[0] >> 23) & 1u) != 0u, &out->src[2]);
}

static void decode_fp_src_word(uint32_t sw, VrsxShaderSrc *s) {
    /* NV47 FP 32-bit source operand word:
     * [1:0]  reg_type  (0=TEMP, 1=INPUT, 2=CONST)
     * [7:2]  reg_idx   (6 bits)
     * [8]    half_prec (0=R, 1=H)
     * [10:9] swz_x, [12:11] swz_y, [14:13] swz_z, [16:15] swz_w
     * [17]   negate
     * [18]   abs_val
     * [20:19] scale/bias
     */
    memset(s, 0, sizeof(*s));
    s->reg_type   = (uint8_t)(sw & 0x03u);
    s->reg_idx    = (uint8_t)((sw >> 2) & 0x3Fu);
    s->half_prec  = ((sw >> 8) & 1u) != 0u;
    s->swizzle[0] = (uint8_t)((sw >> 9)  & 0x03u);
    s->swizzle[1] = (uint8_t)((sw >> 11) & 0x03u);
    s->swizzle[2] = (uint8_t)((sw >> 13) & 0x03u);
    s->swizzle[3] = (uint8_t)((sw >> 15) & 0x03u);
    s->negate     = ((sw >> 17) & 1u) != 0u;
    s->abs_val    = ((sw >> 18) & 1u) != 0u;
    s->scale      = (uint8_t)((sw >> 19) & 0x03u);
}

void vrsx_fp_decode_insn(const uint32_t w[4], VrsxFpInsnInfo *out) {
    if (!w || !out) return;
    memset(out, 0, sizeof(*out));
    out->is_end    = (w[0] & 1u) != 0u;
    out->dst_reg   = (uint8_t)((w[0] >> 1) & 0x3Fu);
    out->wmask     = (uint8_t)((w[0] >> 9) & 0x0Fu);
    out->tex_unit  = (uint8_t)((w[0] >> 13) & 0x0Fu);
    out->precision = (uint8_t)((w[0] >> 17) & 0x03u);
    out->src_attr  = (uint8_t)((w[0] >> 19) & 0x0Fu);
    out->opcode    = (uint8_t)((w[0] >> 24) & 0x3Fu);
    out->saturate  = ((w[0] >> 31) & 1u) != 0u;

    decode_fp_src_word(w[1], &out->src[0]);
    decode_fp_src_word(w[2], &out->src[1]);
    decode_fp_src_word(w[3], &out->src[2]);

    out->has_const = (out->src[0].reg_type == FP_REG_CONST) ||
                     (out->src[1].reg_type == FP_REG_CONST) ||
                     (out->src[2].reg_type == FP_REG_CONST);
}

VrsxResult vrsx_vp_analyze(const uint32_t (*insns)[4], uint32_t max_insns, VrsxShaderInfo *out) {
    if (!insns || !out || max_insns == 0u) return VRSX_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    uint64_t h = 0xCBF29CE484222325ull ^ 0x56505F525358ULL;
    uint32_t limit = (max_insns > VRSX_MAX_VP_INSNS) ? VRSX_MAX_VP_INSNS : max_insns;

    for (uint32_t i = 0; i < limit; ++i) {
        VrsxVpInsnInfo inf;
        vrsx_vp_decode_insn(insns[i], &inf);
        for (int k = 0; k < 4; ++k) h = fnv1a_u32(h, insns[i][k]);
        out->insn_count++;
        if (inf.vec_op != VP_VEC_NOP || inf.sca_op != VP_SCA_NOP) {
            bool reads_input = (inf.src[0].reg_type == VP_SRC_INPUT) ||
                               (inf.src[1].reg_type == VP_SRC_INPUT) ||
                               (inf.src[2].reg_type == VP_SRC_INPUT);
            bool reads_const = (inf.src[0].reg_type == VP_SRC_CONST) ||
                               (inf.src[1].reg_type == VP_SRC_CONST) ||
                               (inf.src[2].reg_type == VP_SRC_CONST);
            if (reads_input) {
                out->input_mask |= (1u << (inf.input_src & 15u));
            }
            if (reads_const && inf.const_src < VRSX_MAX_VP_CONSTANTS &&
                inf.const_src + 1u > out->max_const) {
                out->max_const = inf.const_src + 1u;
            }
            if (inf.has_output && inf.out_reg < 32u) {
                out->output_mask |= (1u << inf.out_reg);
            }
        }
        if (inf.is_end) break;
    }
    out->hash = h;
    return VRSX_OK;
}

VrsxResult vrsx_fp_analyze(const uint32_t *raw_be_words, uint32_t max_insns, VrsxShaderInfo *out) {
    if (!raw_be_words || !out || max_insns == 0u) return VRSX_ERR_INVALID_ARG;
    memset(out, 0, sizeof(*out));
    uint64_t h = 0xCBF29CE484222325ull ^ 0x46505F525358ULL;
    uint32_t limit = (max_insns > 1024u) ? 1024u : max_insns;

    uint32_t slot = 0u;
    while (slot < limit) {
        uint32_t w[4];
        for (int k = 0; k < 4; ++k) {
            w[k] = fp_read_word(raw_be_words, (size_t)slot * 4u + (size_t)k);
            h = fnv1a_u32(h, w[k]);
        }
        VrsxFpInsnInfo inf;
        vrsx_fp_decode_insn(w, &inf);
        out->insn_count++;
        slot++;

        /* Inline 128-bit float4 constant occupies the next 4 words */
        if (inf.has_const && slot < limit) {
            for (int k = 0; k < 4; ++k) {
                uint32_t cw = fp_read_word(raw_be_words, (size_t)slot * 4u + (size_t)k);
                h = fnv1a_u32(h, cw);
            }
            slot++;
        }

        if (inf.src[0].reg_type == FP_REG_INPUT ||
            inf.src[1].reg_type == FP_REG_INPUT ||
            inf.src[2].reg_type == FP_REG_INPUT) {
            out->input_mask |= (1u << (inf.src_attr & 15u));
        }
        if (inf.opcode == FP_OP_TEX || inf.opcode == FP_OP_TXP ||
            inf.opcode == FP_OP_TXB || inf.opcode == FP_OP_TXD) {
            out->tex_mask |= (1u << (inf.tex_unit & 15u));
        }
        if (inf.opcode == FP_OP_KIL) {
            out->uses_kil = true;
        }
        out->output_mask |= 1u;
        if (inf.is_end) break;
    }
    out->hash = h;
    return VRSX_OK;
}

static void format_wmask(uint8_t m, char out[6]) {
    size_t n = 0u;
    if (m & 8u) out[n++] = 'x';
    if (m & 4u) out[n++] = 'y';
    if (m & 2u) out[n++] = 'z';
    if (m & 1u) out[n++] = 'w';
    if (n == 0u) {
        strcpy(out, "xyzw");
    } else {
        out[n] = '\0';
    }
}

static void format_swizzle(const uint8_t sw[4], char out[6]) {
    static const char kCh[4] = { 'x', 'y', 'z', 'w' };
    if (sw[0] == 0u && sw[1] == 1u && sw[2] == 2u && sw[3] == 3u) {
        out[0] = '\0';
        return;
    }
    out[0] = '.';
    out[1] = kCh[sw[0] & 3u];
    out[2] = kCh[sw[1] & 3u];
    out[3] = kCh[sw[2] & 3u];
    out[4] = kCh[sw[3] & 3u];
    out[5] = '\0';
}

static const char *vp_input_expr(uint8_t idx) {
    switch (idx) {
    case 0u: return "vin.v0";
    case 1u:
    case 2u: return "vin.v1";
    case 3u: return "vin.v2";
    default: return "vin.v3";
    }
}

static void format_vp_src(const VrsxVpInsnInfo *inf, uint32_t op_idx, uint32_t c_cnt,
                          char out[96]) {
    const VrsxShaderSrc *s = &inf->src[op_idx];
    char base[48];
    if (s->reg_type == VP_SRC_TEMP) {
        snprintf(base, sizeof(base), "r[%u]", (unsigned)(s->reg_idx & 31u));
    } else if (s->reg_type == VP_SRC_INPUT) {
        snprintf(base, sizeof(base), "%s", vp_input_expr(inf->input_src));
    } else if (s->reg_type == VP_SRC_CONST) {
        uint32_t cidx = (inf->const_src < c_cnt) ? inf->const_src : 0u;
        if (inf->const_rel) {
            snprintf(base, sizeof(base), "u_vc[clamp(%u + a0, 0, %u)]", cidx, c_cnt ? (c_cnt - 1u) : 0u);
        } else {
            snprintf(base, sizeof(base), "u_vc[%u]", cidx);
        }
    } else {
        /* Fallback when caller encoded minimal opcode without explicit source type bits */
        if (op_idx == 0u) {
            snprintf(base, sizeof(base), "%s", vp_input_expr(inf->input_src));
        } else if (op_idx == 1u) {
            uint32_t cidx = (inf->const_src < c_cnt) ? inf->const_src : 0u;
            snprintf(base, sizeof(base), "u_vc[%u]", cidx);
        } else {
            snprintf(base, sizeof(base), "r[%u]", (unsigned)(inf->dst_reg & 31u));
        }
    }

    char swz[6];
    /* Only apply swizzle when source type was explicitly encoded */
    if (s->reg_type != VP_SRC_NONE) {
        format_swizzle(s->swizzle, swz);
    } else {
        swz[0] = '\0';
    }

    if (s->negate && s->abs_val) {
        snprintf(out, 96u, "(-abs(%s%s))", base, swz);
    } else if (s->abs_val) {
        snprintf(out, 96u, "abs(%s%s)", base, swz);
    } else if (s->negate) {
        snprintf(out, 96u, "(-%s%s)", base, swz);
    } else {
        snprintf(out, 96u, "%s%s", base, swz);
    }
}

static void format_fp_src(const VrsxFpInsnInfo *inf, uint32_t op_idx, const float cval[4],
                          uint32_t fp_f32_mask, char out[160]) {
    const VrsxShaderSrc *s = &inf->src[op_idx];
    char base[96];

    if (s->reg_type == FP_REG_CONST) {
        if (s->half_prec) {
            snprintf(base, sizeof(base), "half4(%.6fh, %.6fh, %.6fh, %.6fh)",
                     cval[0], cval[1], cval[2], cval[3]);
        } else {
            snprintf(base, sizeof(base), "float4(%.6ff, %.6ff, %.6ff, %.6ff)",
                     cval[0], cval[1], cval[2], cval[3]);
        }
    } else if (s->reg_type == FP_REG_INPUT) {
        if (inf->src_attr == 1u) {
            snprintf(base, sizeof(base), s->half_prec ? "(half4)v_col0" : "v_col0");
        } else {
            snprintf(base, sizeof(base), s->half_prec ? "(half4)v_tex0" : "v_tex0");
        }
    } else {
        uint32_t idx = (uint32_t)(s->reg_idx & 31u);
        if (s->half_prec && (fp_f32_mask & (1u << idx))) {
            snprintf(base, sizeof(base), "(half4)r%u", idx);
        } else {
            snprintf(base, sizeof(base), "r%u", idx);
        }
    }

    char swz[6];
    format_swizzle(s->swizzle, swz);

    char inner[112];
    snprintf(inner, sizeof(inner), "%s%s", base, swz);

    char scaled[136];
    switch (s->scale) {
    case 1u: snprintf(scaled, sizeof(scaled), "(2.0f * %s)", inner); break;
    case 2u: snprintf(scaled, sizeof(scaled), "(%s - 0.5f)", inner); break;
    case 3u: snprintf(scaled, sizeof(scaled), "(2.0f * %s - 1.0f)", inner); break;
    default: snprintf(scaled, sizeof(scaled), "%s", inner); break;
    }

    if (s->negate && s->abs_val) {
        snprintf(out, 160u, "(-abs(%s))", scaled);
    } else if (s->abs_val) {
        snprintf(out, 160u, "abs(%s)", scaled);
    } else if (s->negate) {
        snprintf(out, 160u, "(-%s)", scaled);
    } else {
        snprintf(out, 160u, "%s", scaled);
    }
}

int vrsx_vp_decompile_cg(const uint32_t (*insns)[4], uint32_t max_insns,
                         char *out_buf, size_t out_cap, VrsxShaderInfo *out_info) {
    if (!insns || !out_buf || out_cap < 64u) return (int)VRSX_ERR_INVALID_ARG;
    VrsxShaderInfo info;
    VrsxResult r = vrsx_vp_analyze(insns, max_insns, &info);
    if (r != VRSX_OK) return (int)r;
    if (out_info) *out_info = info;

    uint32_t c_cnt = info.max_const ? info.max_const : 4u;
    if (c_cnt > VRSX_MAX_VP_CONSTANTS) c_cnt = VRSX_MAX_VP_CONSTANTS;

    StrBuilder sb = { out_buf, out_cap, 0u, false };
    sb_appendf(&sb, "// VitaRSX clean-room NV47 VP -> Vita Cg (hash=0x%016llx, insns=%u)\n",
               (unsigned long long)info.hash, info.insn_count);
    sb_appendf(&sb, "uniform float4 u_vc[%u];\n\n", c_cnt);
    sb_appendf(&sb, "struct VsIn {\n");
    sb_appendf(&sb, "    float4 v0 : POSITION;\n");
    sb_appendf(&sb, "    float4 v1 : NORMAL;\n");
    sb_appendf(&sb, "    float4 v2 : COLOR0;\n");
    sb_appendf(&sb, "    float4 v3 : TEXCOORD0;\n");
    sb_appendf(&sb, "};\n\n");
    sb_appendf(&sb, "struct VsOut {\n");
    sb_appendf(&sb, "    float4 pos  : POSITION;\n");
    sb_appendf(&sb, "    float4 col0 : COLOR0;\n");
    sb_appendf(&sb, "    float4 tex0 : TEXCOORD0;\n");
    sb_appendf(&sb, "};\n\n");
    sb_appendf(&sb, "VsOut main(VsIn vin) {\n");
    sb_appendf(&sb, "    float4 r[32];\n");
    sb_appendf(&sb, "    float4 o[16];\n");
    sb_appendf(&sb, "    float4 cc0 = float4(0.0f, 0.0f, 0.0f, 0.0f);\n");
    sb_appendf(&sb, "    int a0 = 0;\n");

    /* Zero-initialize all touched temp and non-default output registers before partial-mask writes */
    uint32_t vp_r_mask = 0u;
    uint32_t vp_o_mask = 0u;
    for (uint32_t i = 0; i < info.insn_count; ++i) {
        VrsxVpInsnInfo inf;
        vrsx_vp_decode_insn(insns[i], &inf);
        if (inf.vec_op != VP_VEC_NOP) {
            if (inf.dst_reg < 32u) vp_r_mask |= (1u << inf.dst_reg);
            if (inf.has_output && inf.out_reg < 16u) vp_o_mask |= (1u << inf.out_reg);
        }
        if (inf.sca_op != VP_SCA_NOP && inf.sca_dst_reg < 32u) {
            vp_r_mask |= (1u << inf.sca_dst_reg);
        }
        for (uint32_t k = 0; k < 3u; ++k) {
            if (inf.src[k].reg_type == VP_SRC_TEMP) {
                vp_r_mask |= (1u << (inf.src[k].reg_idx & 31u));
            }
        }
    }
    for (uint32_t k = 0; k < 32u; ++k) {
        if (vp_r_mask & (1u << k)) {
            sb_appendf(&sb, "    r[%u] = float4(0.0f, 0.0f, 0.0f, 0.0f);\n", k);
        }
    }
    sb_appendf(&sb, "    o[0] = vin.v0; o[1] = vin.v2; o[7] = vin.v3;\n");
    for (uint32_t k = 0; k < 16u; ++k) {
        if (k != 0u && k != 1u && k != 7u && (vp_o_mask & (1u << k))) {
            sb_appendf(&sb, "    o[%u] = float4(0.0f, 0.0f, 0.0f, 0.0f);\n", k);
        }
    }

    for (uint32_t i = 0; i < info.insn_count; ++i) {
        VrsxVpInsnInfo inf;
        vrsx_vp_decode_insn(insns[i], &inf);
        char wm[6], s0[96], s1[96], s2[96];
        format_wmask(inf.vec_wmask, wm);
        format_vp_src(&inf, 0u, c_cnt, s0);
        format_vp_src(&inf, 1u, c_cnt, s1);
        format_vp_src(&inf, 2u, c_cnt, s2);
        uint32_t dst = inf.dst_reg & 31u;

        if (inf.vec_op != VP_VEC_NOP) {
            char expr[512];
            expr[0] = '\0';
            switch (inf.vec_op) {
            case VP_VEC_MOV: snprintf(expr, sizeof(expr), "(%s)", s0); break;
            case VP_VEC_MUL: snprintf(expr, sizeof(expr), "(%s * %s)", s0, s1); break;
            case VP_VEC_ADD: snprintf(expr, sizeof(expr), "(%s + %s)", s0, s2); break;
            case VP_VEC_MAD: snprintf(expr, sizeof(expr), "(%s * %s + %s)", s0, s1, s2); break;
            case VP_VEC_DP3: snprintf(expr, sizeof(expr), "float4(dot((%s).xyz, (%s).xyz))", s0, s1); break;
            case VP_VEC_DPH: snprintf(expr, sizeof(expr), "float4(dot(float4((%s).xyz, 1.0f), %s))", s0, s1); break;
            case VP_VEC_DP4: snprintf(expr, sizeof(expr), "float4(dot(%s, %s))", s0, s1); break;
            case VP_VEC_DST: snprintf(expr, sizeof(expr), "float4(1.0f, (%s).y * (%s).y, (%s).z, (%s).w)", s0, s1, s0, s1); break;
            case VP_VEC_MIN: snprintf(expr, sizeof(expr), "min(%s, %s)", s0, s1); break;
            case VP_VEC_MAX: snprintf(expr, sizeof(expr), "max(%s, %s)", s0, s1); break;
            case VP_VEC_SLT: snprintf(expr, sizeof(expr), "float4((%s) < (%s))", s0, s1); break;
            case VP_VEC_SGE: snprintf(expr, sizeof(expr), "step(%s, %s)", s1, s0); break;
            case VP_VEC_SEQ: snprintf(expr, sizeof(expr), "float4(%s == %s)", s0, s1); break;
            case VP_VEC_SNE: snprintf(expr, sizeof(expr), "float4(%s != %s)", s0, s1); break;
            case VP_VEC_SGT: snprintf(expr, sizeof(expr), "float4(%s > %s)", s0, s1); break;
            case VP_VEC_SLE: snprintf(expr, sizeof(expr), "float4(%s <= %s)", s0, s1); break;
            case VP_VEC_SFL: snprintf(expr, sizeof(expr), "float4(0.0f, 0.0f, 0.0f, 0.0f)"); break;
            case VP_VEC_STR: snprintf(expr, sizeof(expr), "float4(1.0f, 1.0f, 1.0f, 1.0f)"); break;
            case VP_VEC_FRC: snprintf(expr, sizeof(expr), "frac(%s)", s0); break;
            case VP_VEC_FLR: snprintf(expr, sizeof(expr), "floor(%s)", s0); break;
            case VP_VEC_ARL:
                sb_appendf(&sb, "    a0 = (int)floor((%s).x);\n", s0);
                break;
            default:
                break;
            }
            if (expr[0] != '\0') {
                sb_appendf(&sb, "    { float4 _t = %s; r[%u].%s = _t.%s;", expr, dst, wm, wm);
                if (inf.cond_update) {
                    sb_appendf(&sb, " cc0.%s = _t.%s;", wm, wm);
                }
                if (inf.has_output && inf.out_reg < 16u) {
                    sb_appendf(&sb, " o[%u].%s = _t.%s;", inf.out_reg, wm, wm);
                }
                sb_appendf(&sb, " }\n");
            }
        }

        if (inf.sca_op != VP_SCA_NOP) {
            char swm[6];
            format_wmask(inf.sca_wmask, swm);
            uint32_t sdst = inf.sca_dst_reg & 31u;
            char sexpr[384];
            sexpr[0] = '\0';
            switch (inf.sca_op) {
            case VP_SCA_MOV: snprintf(sexpr, sizeof(sexpr), "(%s)", s2); break;
            case VP_SCA_RCP:
            case VP_SCA_RCC: snprintf(sexpr, sizeof(sexpr), "float4(1.0f / (%s).x)", s2); break;
            case VP_SCA_RSQ: snprintf(sexpr, sizeof(sexpr), "float4(rsqrt(abs((%s).x)))", s2); break;
            case VP_SCA_EX2:
            case VP_SCA_EXP: snprintf(sexpr, sizeof(sexpr), "float4(exp2((%s).x))", s2); break;
            case VP_SCA_LG2:
            case VP_SCA_LOG: snprintf(sexpr, sizeof(sexpr), "float4(log2(max(abs((%s).x), 1e-12f)))", s2); break;
            case VP_SCA_SIN: snprintf(sexpr, sizeof(sexpr), "float4(sin((%s).x))", s2); break;
            case VP_SCA_COS: snprintf(sexpr, sizeof(sexpr), "float4(cos((%s).x))", s2); break;
            case VP_SCA_LIT: snprintf(sexpr, sizeof(sexpr), "lit((%s).x, (%s).y, (%s).w)", s2, s2, s2); break;
            case VP_SCA_RET: sb_appendf(&sb, "    /* vp ret */\n"); break;
            default: break;
            }
            if (sexpr[0] != '\0') {
                sb_appendf(&sb, "    r[%u].%s = (%s).%s;\n", sdst, swm, sexpr, swm);
            }
        }
    }

    sb_appendf(&sb, "    VsOut vo;\n");
    sb_appendf(&sb, "    vo.pos = o[0]; vo.col0 = o[1]; vo.tex0 = o[7];\n");
    sb_appendf(&sb, "    return vo;\n}\n");
    return sb.overflow ? (int)VRSX_ERR_OUT_OF_MEMORY : (int)sb.len;
}

static uint32_t fp_opcode_src_count(uint8_t op) {
    switch (op) {
    case FP_OP_NOP: return 0u;
    case FP_OP_MOV:
    case FP_OP_FRC:
    case FP_OP_FLR:
    case FP_OP_RCP:
    case FP_OP_RSQ:
    case FP_OP_EX2:
    case FP_OP_LG2:
    case FP_OP_SIN:
    case FP_OP_COS:
    case FP_OP_NRM:
    case FP_OP_TEX:
    case FP_OP_TXP:
    case FP_OP_TXB:
    case FP_OP_KIL: return 1u;
    case FP_OP_MUL:
    case FP_OP_ADD:
    case FP_OP_DP3:
    case FP_OP_DP4:
    case FP_OP_MIN:
    case FP_OP_MAX:
    case FP_OP_DST:
    case FP_OP_SLT:
    case FP_OP_SGE:
    case FP_OP_SLE:
    case FP_OP_SGT:
    case FP_OP_SNE:
    case FP_OP_SEQ:
    case FP_OP_POW: return 2u;
    default:        return 3u; /* MAD, LRP, TXD */
    }
}

int vrsx_fp_decompile_cg(const uint32_t *raw_be_words, uint32_t max_insns,
                         char *out_buf, size_t out_cap, VrsxShaderInfo *out_info) {
    if (!raw_be_words || !out_buf || out_cap < 64u) return (int)VRSX_ERR_INVALID_ARG;
    VrsxShaderInfo info;
    VrsxResult r = vrsx_fp_analyze(raw_be_words, max_insns, &info);
    if (r != VRSX_OK) return (int)r;
    if (out_info) *out_info = info;

    StrBuilder sb = { out_buf, out_cap, 0u, false };
    sb_appendf(&sb, "// VitaRSX clean-room NV47 FP -> Vita Cg (hash=0x%016llx, insns=%u)\n",
               (unsigned long long)info.hash, info.insn_count);
    for (uint32_t u = 0; u < 16u; ++u) {
        if (info.tex_mask & (1u << u)) {
            sb_appendf(&sb, "uniform sampler2D u_tex%u : TEXUNIT%u;\n", u, u);
        }
    }
    uint32_t limit = (max_insns > 1024u) ? 1024u : max_insns;
    /* Pre-scan touched FP temp registers and NV47 precision bits (0=FP32, 1=FP16, 2=FX12) so we
     * emit individual half4/float4 locals ONLY for registers in fp_r_mask instead of float4 r[32]. */
    uint32_t fp_r_mask   = 1u; /* r0 always declared as output color */
    uint32_t fp_f32_mask = 0u;
    {
        uint32_t s = 0u;
        while (s < limit) {
            uint32_t w[4];
            for (int k = 0; k < 4; ++k) w[k] = fp_read_word(raw_be_words, (size_t)s * 4u + (size_t)k);
            VrsxFpInsnInfo inf;
            vrsx_fp_decode_insn(w, &inf);
            s++;
            if (inf.has_const && s < limit) s++;
            if (inf.opcode != FP_OP_NOP && inf.opcode != FP_OP_KIL) {
                uint32_t d = inf.dst_reg & 31u;
                fp_r_mask |= (1u << d);
                if (inf.precision == 0u) fp_f32_mask |= (1u << d);
            }
            uint32_t nsrc = fp_opcode_src_count(inf.opcode);
            for (uint32_t k = 0; k < nsrc; ++k) {
                if (inf.src[k].reg_type == FP_REG_TEMP) {
                    uint32_t idx = inf.src[k].reg_idx & 31u;
                    fp_r_mask |= (1u << idx);
                    if (!inf.src[k].half_prec) fp_f32_mask |= (1u << idx);
                    if (k == 0u && (inf.opcode == FP_OP_TEX || inf.opcode == FP_OP_TXP ||
                                    inf.opcode == FP_OP_TXB || inf.opcode == FP_OP_TXD)) {
                        fp_f32_mask |= (1u << idx); /* Keep UV coordinates FP32 */
                    }
                }
            }
            if (inf.is_end) break;
        }
    }

    const bool out_is_half = ((fp_f32_mask & 1u) == 0u);
    sb_appendf(&sb, "\n%s main(%s v_col0 : COLOR0, float4 v_tex0 : TEXCOORD0) : COLOR {\n",
               out_is_half ? "half4" : "float4",
               out_is_half ? "half4" : "float4");
    sb_appendf(&sb, "    %s r0 = v_col0;\n", out_is_half ? "half4" : "float4");
    if (fp_r_mask & 2u) {
        if (fp_f32_mask & 2u) sb_appendf(&sb, "    float4 r1 = v_tex0;\n");
        else                  sb_appendf(&sb, "    half4 r1 = (half4)v_tex0;\n");
    }
    for (uint32_t k = 2u; k < 32u; ++k) {
        if (fp_r_mask & (1u << k)) {
            if (fp_f32_mask & (1u << k)) {
                sb_appendf(&sb, "    float4 r%u = float4(0.0f, 0.0f, 0.0f, 0.0f);\n", k);
            } else {
                sb_appendf(&sb, "    half4 r%u = half4(0.0h, 0.0h, 0.0h, 0.0h);\n", k);
            }
        }
    }

    uint32_t slot = 0u;
    while (slot < limit) {
        uint32_t w[4];
        for (int k = 0; k < 4; ++k) w[k] = fp_read_word(raw_be_words, (size_t)slot * 4u + (size_t)k);
        VrsxFpInsnInfo inf;
        vrsx_fp_decode_insn(w, &inf);
        slot++;

        float cval[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
        if (inf.has_const && slot < limit) {
            for (int k = 0; k < 4; ++k) {
                cval[k] = vrsx_u32_to_f32(fp_read_word(raw_be_words, (size_t)slot * 4u + (size_t)k));
            }
            slot++;
        }

        char wm[6], s0[160], s1[160], s2[160];
        format_wmask(inf.wmask, wm);
        format_fp_src(&inf, 0u, cval, fp_f32_mask, s0);
        format_fp_src(&inf, 1u, cval, fp_f32_mask, s1);
        format_fp_src(&inf, 2u, cval, fp_f32_mask, s2);
        uint32_t dst = inf.dst_reg & 31u;
        const bool dst_half = ((fp_f32_mask & (1u << dst)) == 0u) || (inf.precision >= 1u);
        const char *vt = dst_half ? "half4" : "float4";
        const char *hcast = dst_half ? "(half4)" : "";
        const char *sat_l = inf.saturate ? "saturate(" : "";
        const char *sat_r = inf.saturate ? ")" : "";

        switch (inf.opcode) {
        case FP_OP_MOV:
            sb_appendf(&sb, "    r%u.%s = %s%s(%s).%s%s;\n", dst, wm, sat_l, hcast, s0, wm, sat_r);
            break;
        case FP_OP_MUL:
            sb_appendf(&sb, "    r%u.%s = %s%s(%s * %s).%s%s;\n", dst, wm, sat_l, hcast, s0, s1, wm, sat_r);
            break;
        case FP_OP_ADD:
            sb_appendf(&sb, "    r%u.%s = %s%s(%s + %s).%s%s;\n", dst, wm, sat_l, hcast, s0, s1, wm, sat_r);
            break;
        case FP_OP_MAD:
            sb_appendf(&sb, "    r%u.%s = %s%s(%s * %s + %s).%s%s;\n", dst, wm, sat_l, hcast, s0, s1, s2, wm, sat_r);
            break;
        case FP_OP_DP3:
            sb_appendf(&sb, "    r%u.%s = %s%s(dot((%s).xyz, (%s).xyz)).%s%s;\n", dst, wm, sat_l, vt, s0, s1, wm, sat_r);
            break;
        case FP_OP_DP4:
            sb_appendf(&sb, "    r%u.%s = %s%s(dot(%s, %s)).%s%s;\n", dst, wm, sat_l, vt, s0, s1, wm, sat_r);
            break;
        case FP_OP_MIN:
            sb_appendf(&sb, "    r%u.%s = %s%smin(%s, %s).%s%s;\n", dst, wm, sat_l, hcast, s0, s1, wm, sat_r);
            break;
        case FP_OP_MAX:
            sb_appendf(&sb, "    r%u.%s = %s%smax(%s, %s).%s%s;\n", dst, wm, sat_l, hcast, s0, s1, wm, sat_r);
            break;
        case FP_OP_DST:
            sb_appendf(&sb, "    r%u.%s = %s%s(1.0f, (%s).y * (%s).y, (%s).z, (%s).w).%s%s;\n",
                       dst, wm, sat_l, vt, s0, s1, s0, s1, wm, sat_r);
            break;
        case FP_OP_SLT:
            sb_appendf(&sb, "    r%u.%s = %s%s((%s) < (%s)).%s%s;\n", dst, wm, sat_l, vt, s0, s1, wm, sat_r);
            break;
        case FP_OP_SGE:
            sb_appendf(&sb, "    r%u.%s = %s%sstep(%s, %s).%s%s;\n", dst, wm, sat_l, hcast, s1, s0, wm, sat_r);
            break;
        case FP_OP_SLE:
            sb_appendf(&sb, "    r%u.%s = %s%s((%s) <= (%s)).%s%s;\n", dst, wm, sat_l, vt, s0, s1, wm, sat_r);
            break;
        case FP_OP_SGT:
            sb_appendf(&sb, "    r%u.%s = %s%s((%s) > (%s)).%s%s;\n", dst, wm, sat_l, vt, s0, s1, wm, sat_r);
            break;
        case FP_OP_SNE:
            sb_appendf(&sb, "    r%u.%s = %s%s((%s) != (%s)).%s%s;\n", dst, wm, sat_l, vt, s0, s1, wm, sat_r);
            break;
        case FP_OP_SEQ:
            sb_appendf(&sb, "    r%u.%s = %s%s((%s) == (%s)).%s%s;\n", dst, wm, sat_l, vt, s0, s1, wm, sat_r);
            break;
        case FP_OP_TXD:
            sb_appendf(&sb, "    r%u.%s = %s%stex2D(u_tex%u, (%s).xy, (%s).xy, (%s).xy).%s%s;\n",
                       dst, wm, sat_l, hcast, inf.tex_unit & 15u, s0, s1, s2, wm, sat_r);
            break;
        case FP_OP_FRC:
            sb_appendf(&sb, "    r%u.%s = %s%sfrac(%s).%s%s;\n", dst, wm, sat_l, hcast, s0, wm, sat_r);
            break;
        case FP_OP_FLR:
            sb_appendf(&sb, "    r%u.%s = %s%sfloor(%s).%s%s;\n", dst, wm, sat_l, hcast, s0, wm, sat_r);
            break;
        case FP_OP_RCP:
            sb_appendf(&sb, "    r%u.%s = %s%s(1.0f / (%s).x).%s%s;\n", dst, wm, sat_l, vt, s0, wm, sat_r);
            break;
        case FP_OP_RSQ:
            sb_appendf(&sb, "    r%u.%s = %s%s(rsqrt(abs((%s).x))).%s%s;\n", dst, wm, sat_l, vt, s0, wm, sat_r);
            break;
        case FP_OP_EX2:
            sb_appendf(&sb, "    r%u.%s = %s%s(exp2((%s).x)).%s%s;\n", dst, wm, sat_l, vt, s0, wm, sat_r);
            break;
        case FP_OP_LG2:
            sb_appendf(&sb, "    r%u.%s = %s%s(log2(max(abs((%s).x), 1e-12f))).%s%s;\n", dst, wm, sat_l, vt, s0, wm, sat_r);
            break;
        case FP_OP_SIN:
            sb_appendf(&sb, "    r%u.%s = %s%s(sin((%s).x)).%s%s;\n", dst, wm, sat_l, vt, s0, wm, sat_r);
            break;
        case FP_OP_COS:
            sb_appendf(&sb, "    r%u.%s = %s%s(cos((%s).x)).%s%s;\n", dst, wm, sat_l, vt, s0, wm, sat_r);
            break;
        case FP_OP_LRP:
            sb_appendf(&sb, "    r%u.%s = %s%slerp(%s, %s, %s).%s%s;\n", dst, wm, sat_l, hcast, s2, s1, s0, wm, sat_r);
            break;
        case FP_OP_NRM:
            sb_appendf(&sb, "    r%u.%s = %s%s(normalize((%s).xyz), 1.0f).%s%s;\n", dst, wm, sat_l, vt, s0, wm, sat_r);
            break;
        case FP_OP_POW:
            sb_appendf(&sb, "    r%u.%s = %s%s(pow(max((%s).x, 0.0f), (%s).x)).%s%s;\n", dst, wm, sat_l, vt, s0, s1, wm, sat_r);
            break;
        case FP_OP_TEX:
            sb_appendf(&sb, "    r%u.%s = %s%stex2D(u_tex%u, (%s).xy).%s%s;\n",
                       dst, wm, sat_l, hcast, inf.tex_unit & 15u, s0, wm, sat_r);
            break;
        case FP_OP_TXP:
            sb_appendf(&sb, "    r%u.%s = %s%stex2Dproj(u_tex%u, %s).%s%s;\n",
                       dst, wm, sat_l, hcast, inf.tex_unit & 15u, s0, wm, sat_r);
            break;
        case FP_OP_TXB:
            sb_appendf(&sb, "    r%u.%s = %s%stex2Dbias(u_tex%u, %s).%s%s;\n",
                       dst, wm, sat_l, hcast, inf.tex_unit & 15u, s0, wm, sat_r);
            break;
        case FP_OP_KIL:
            sb_appendf(&sb, "    if (any((%s) < 0.0f)) discard;\n", s0);
            break;
        default:
            break;
        }
        if (inf.is_end) break;
    }

    sb_appendf(&sb, "    return r0;\n}\n");
    return sb.overflow ? (int)VRSX_ERR_OUT_OF_MEMORY : (int)sb.len;
}

void vrsx_shader_set_miss_callback(VrsxShaderMissFn fn, void *user) {
    g_vrsx.shader_miss_cb   = fn;
    g_vrsx.shader_miss_user = user;
}

#ifndef VITARSX_HOST_ONLY
void vrsx_shader_set_lookup_callback(VrsxShaderLookupFn fn, void *user) {
    g_vrsx.shader_lookup_cb   = fn;
    g_vrsx.shader_lookup_user = user;
}
#endif
