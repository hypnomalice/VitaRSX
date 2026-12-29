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
    VP_SCA_EX2 = 0x0C, VP_SCA_LG2 = 0x0D, VP_SCA_SIN = 0x0E, VP_SCA_COS = 0x0F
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

void vrsx_vp_decode_insn(const uint32_t w[4], VrsxVpInsnInfo *out) {
    if (!w || !out) return;
    memset(out, 0, sizeof(*out));
    out->sca_op     = (uint8_t)((w[1] >> 27) & 0x1Fu);
    out->vec_op     = (uint8_t)((w[1] >> 22) & 0x1Fu);
    out->const_src  = (uint16_t)((w[1] >> 12) & 0x3FFu);
    out->input_src  = (uint8_t)((w[1] >> 8) & 0x0Fu);
    out->dst_reg    = (uint8_t)((w[0] >> 2) & 0x3Fu);
    out->out_reg    = (uint8_t)((w[3] >> 2) & 0x1Fu);
    out->has_output = ((w[3] >> 2) & 0x1Fu) != 0x1Fu;
    out->vec_wmask  = (uint8_t)((w[3] >> 13) & 0x0Fu);
    out->sca_wmask  = (uint8_t)((w[3] >> 9) & 0x0Fu);
    out->is_end     = (w[3] & 1u) != 0u;
}

void vrsx_fp_decode_insn(const uint32_t w[4], VrsxFpInsnInfo *out) {
    if (!w || !out) return;
    memset(out, 0, sizeof(*out));
    out->is_end    = (w[0] & 1u) != 0u;
    out->dst_reg   = (uint8_t)((w[0] >> 1) & 0x3Fu);
    out->wmask     = (uint8_t)((w[0] >> 9) & 0x0Fu);
    out->tex_unit  = (uint8_t)((w[0] >> 13) & 0x0Fu);
    out->precision = (uint8_t)((w[0] >> 17) & 0x03u);
    out->saturate  = ((w[0] >> 31) & 1u) != 0u;
    out->opcode    = (uint8_t)((w[0] >> 24) & 0x3Fu);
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
            out->input_mask |= (1u << (inf.input_src & 15u));
            if (inf.const_src < VRSX_MAX_VP_CONSTANTS && inf.const_src + 1u > out->max_const) {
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

    for (uint32_t i = 0; i < limit; ++i) {
        uint32_t w[4];
        for (int k = 0; k < 4; ++k) {
            w[k] = fp_read_word(raw_be_words, (size_t)i * 4u + (size_t)k);
            h = fnv1a_u32(h, w[k]);
        }
        VrsxFpInsnInfo inf;
        vrsx_fp_decode_insn(w, &inf);
        out->insn_count++;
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
    sb_appendf(&sb, "    o[0] = vin.v0; o[1] = vin.v2; o[7] = vin.v3;\n");

    for (uint32_t i = 0; i < info.insn_count; ++i) {
        VrsxVpInsnInfo inf;
        vrsx_vp_decode_insn(insns[i], &inf);
        char wm[6];
        format_wmask(inf.vec_wmask, wm);
        uint32_t dst = inf.dst_reg & 31u;
        uint32_t cidx = (inf.const_src < c_cnt) ? inf.const_src : 0u;
        const char *vsrc = (inf.input_src == 0u) ? "vin.v0"
                         : (inf.input_src == 1u) ? "vin.v1"
                         : (inf.input_src == 2u) ? "vin.v2" : "vin.v3";

        switch (inf.vec_op) {
        case VP_VEC_MOV:
            sb_appendf(&sb, "    r[%u].%s = (%s).%s;\n", dst, wm, vsrc, wm);
            break;
        case VP_VEC_MUL:
            sb_appendf(&sb, "    r[%u].%s = (%s * u_vc[%u]).%s;\n", dst, wm, vsrc, cidx, wm);
            break;
        case VP_VEC_ADD:
            sb_appendf(&sb, "    r[%u].%s = (%s + u_vc[%u]).%s;\n", dst, wm, vsrc, cidx, wm);
            break;
        case VP_VEC_MAD:
            sb_appendf(&sb, "    r[%u].%s = (%s * u_vc[%u] + r[%u]).%s;\n", dst, wm, vsrc, cidx, dst, wm);
            break;
        case VP_VEC_DP3:
            sb_appendf(&sb, "    r[%u].%s = dot((%s).xyz, u_vc[%u].xyz);\n", dst, wm, vsrc, cidx);
            break;
        case VP_VEC_DP4:
            sb_appendf(&sb, "    r[%u].%s = dot(%s, u_vc[%u]);\n", dst, wm, vsrc, cidx);
            break;
        case VP_VEC_MIN:
            sb_appendf(&sb, "    r[%u].%s = min(%s, u_vc[%u]).%s;\n", dst, wm, vsrc, cidx, wm);
            break;
        case VP_VEC_MAX:
            sb_appendf(&sb, "    r[%u].%s = max(%s, u_vc[%u]).%s;\n", dst, wm, vsrc, cidx, wm);
            break;
        case VP_VEC_FRC:
            sb_appendf(&sb, "    r[%u].%s = frac(%s).%s;\n", dst, wm, vsrc, wm);
            break;
        case VP_VEC_FLR:
            sb_appendf(&sb, "    r[%u].%s = floor(%s).%s;\n", dst, wm, vsrc, wm);
            break;
        default:
            break;
        }
        if (inf.has_output && inf.out_reg < 16u && inf.vec_op != VP_VEC_NOP) {
            sb_appendf(&sb, "    o[%u].%s = r[%u].%s;\n", inf.out_reg, wm, dst, wm);
        }
    }

    sb_appendf(&sb, "    VsOut vo;\n");
    sb_appendf(&sb, "    vo.pos = o[0]; vo.col0 = o[1]; vo.tex0 = o[7];\n");
    sb_appendf(&sb, "    return vo;\n}\n");
    return sb.overflow ? (int)VRSX_ERR_OUT_OF_MEMORY : (int)sb.len;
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
    sb_appendf(&sb, "\nfloat4 main(float4 v_col0 : COLOR0, float4 v_tex0 : TEXCOORD0) : COLOR {\n");
    sb_appendf(&sb, "    float4 r[32];\n");
    sb_appendf(&sb, "    r[0] = v_col0; r[1] = v_tex0;\n");

    for (uint32_t i = 0; i < info.insn_count; ++i) {
        uint32_t w[4];
        for (int k = 0; k < 4; ++k) w[k] = fp_read_word(raw_be_words, (size_t)i * 4u + (size_t)k);
        VrsxFpInsnInfo inf;
        vrsx_fp_decode_insn(w, &inf);
        char wm[6];
        format_wmask(inf.wmask, wm);
        uint32_t dst = inf.dst_reg & 31u;
        const char *sat_l = inf.saturate ? "saturate(" : "";
        const char *sat_r = inf.saturate ? ")" : "";

        switch (inf.opcode) {
        case FP_OP_MOV:
            sb_appendf(&sb, "    r[%u].%s = %s(r[0]).%s%s;\n", dst, wm, sat_l, wm, sat_r);
            break;
        case FP_OP_MUL:
            sb_appendf(&sb, "    r[%u].%s = %s(r[0] * v_col0).%s%s;\n", dst, wm, sat_l, wm, sat_r);
            break;
        case FP_OP_ADD:
            sb_appendf(&sb, "    r[%u].%s = %s(r[0] + v_col0).%s%s;\n", dst, wm, sat_l, wm, sat_r);
            break;
        case FP_OP_MAD:
            sb_appendf(&sb, "    r[%u].%s = %s(r[0] * v_col0 + r[1]).%s%s;\n", dst, wm, sat_l, wm, sat_r);
            break;
        case FP_OP_TEX:
            sb_appendf(&sb, "    r[%u].%s = %stex2D(u_tex%u, v_tex0.xy).%s%s;\n",
                       dst, wm, sat_l, inf.tex_unit & 15u, wm, sat_r);
            break;
        case FP_OP_TXP:
            sb_appendf(&sb, "    r[%u].%s = %stex2Dproj(u_tex%u, v_tex0).%s%s;\n",
                       dst, wm, sat_l, inf.tex_unit & 15u, wm, sat_r);
            break;
        case FP_OP_KIL:
            sb_appendf(&sb, "    if (any(r[%u] < 0.0)) discard;\n", dst);
            break;
        default:
            break;
        }
    }

    sb_appendf(&sb, "    return r[0];\n}\n");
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
