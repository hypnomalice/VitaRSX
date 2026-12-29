/* SPDX-License-Identifier: MIT */
#ifndef VITARSX_TYPES_H
#define VITARSX_TYPES_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define VITARSX_VERSION_MAJOR 1
#define VITARSX_VERSION_MINOR 0
#define VITARSX_VERSION_PATCH 0

#define VRSX_MAX_VERTEX_ATTRIBS  16u
#define VRSX_MAX_FRAG_TEXTURES   16u
#define VRSX_MAX_VERT_TEXTURES   4u
#define VRSX_MAX_VP_INSNS        512u
#define VRSX_MAX_VP_CONSTANTS    468u
#define VRSX_MAX_CALL_DEPTH      16u
#define VRSX_MAX_IO_MAPPINGS     256u /* 1 MiB granularity -> 256 MiB XDR window */
#define VRSX_IO_PAGE_SHIFT       20u
#define VRSX_IO_PAGE_SIZE        (1u << VRSX_IO_PAGE_SHIFT)

typedef enum {
    VRSX_OK = 0,
    VRSX_ERR_INVALID_ARG = -1,
    VRSX_ERR_NOT_INIT = -2,
    VRSX_ERR_OUT_OF_MEMORY = -3,
    VRSX_ERR_UNSUPPORTED = -4,
    VRSX_ERR_BAD_FIFO = -5,
    VRSX_ERR_CALL_OVERFLOW = -6,
    VRSX_ERR_SHADER = -7,
    VRSX_ERR_GXM = -8
} VrsxResult;

/* Clean-room NV47 / RSX 3D class (0x4097) method offsets */
typedef enum {
    VRSX_NV4097_NO_OPERATION                   = 0x0100u,
    VRSX_NV4097_SET_SURFACE_CLIP_HORIZONTAL    = 0x0200u,
    VRSX_NV4097_SET_SURFACE_CLIP_VERTICAL      = 0x0204u,
    VRSX_NV4097_SET_SURFACE_FORMAT             = 0x0208u,
    VRSX_NV4097_SET_SURFACE_PITCH_A            = 0x020Cu,
    VRSX_NV4097_SET_SURFACE_COLOR_AOFFSET      = 0x0210u,
    VRSX_NV4097_SET_SURFACE_ZETA_OFFSET        = 0x0214u,
    VRSX_NV4097_SET_SURFACE_COLOR_BOFFSET      = 0x0218u,
    VRSX_NV4097_SET_SURFACE_PITCH_B            = 0x021Cu,
    VRSX_NV4097_SET_SURFACE_PITCH_Z            = 0x022Cu,
    VRSX_NV4097_SET_COLOR_MASK                 = 0x0304u,
    VRSX_NV4097_SET_ALPHA_TEST_ENABLE          = 0x030Cu,
    VRSX_NV4097_SET_ALPHA_FUNC                 = 0x0310u,
    VRSX_NV4097_SET_ALPHA_REF                  = 0x0314u,
    VRSX_NV4097_SET_BLEND_ENABLE               = 0x0318u,
    VRSX_NV4097_SET_BLEND_FUNC_SFACTOR         = 0x031Cu,
    VRSX_NV4097_SET_BLEND_FUNC_DFACTOR         = 0x0320u,
    VRSX_NV4097_SET_BLEND_COLOR                = 0x0324u,
    VRSX_NV4097_SET_BLEND_EQUATION             = 0x0328u,
    VRSX_NV4097_SET_CLIP_MIN                   = 0x0394u,
    VRSX_NV4097_SET_CLIP_MAX                   = 0x0398u,
    VRSX_NV4097_SET_SCISSOR_HORIZONTAL         = 0x08C0u,
    VRSX_NV4097_SET_SCISSOR_VERTICAL           = 0x08C4u,
    VRSX_NV4097_SET_SHADER_PROGRAM             = 0x08E4u,
    VRSX_NV4097_SET_VIEWPORT_HORIZONTAL        = 0x0A00u,
    VRSX_NV4097_SET_VIEWPORT_VERTICAL          = 0x0A04u,
    VRSX_NV4097_SET_DEPTH_TEST_ENABLE          = 0x0A74u,
    VRSX_NV4097_SET_DEPTH_MASK                 = 0x0A78u,
    VRSX_NV4097_SET_DEPTH_FUNC                 = 0x0A7Cu,
    VRSX_NV4097_SET_TRANSFORM_PROGRAM_LOAD     = 0x0B80u,
    VRSX_NV4097_SET_TRANSFORM_PROGRAM_START    = 0x0B84u,
    VRSX_NV4097_SET_TRANSFORM_PROGRAM_BASE     = 0x0B80u,
    VRSX_NV4097_SET_TRANSFORM_PROGRAM          = 0x0B88u,
    VRSX_NV4097_SET_VERTEX_DATA_ARRAY_OFFSET   = 0x1680u, /* 16 slots, +4 each */
    VRSX_NV4097_INVALIDATE_VERTEX_CACHE_FILE   = 0x1710u,
    VRSX_NV4097_INVALIDATE_VERTEX_FILE         = 0x1714u,
    VRSX_NV4097_SET_VERTEX_DATA_ARRAY_FORMAT   = 0x1740u, /* 16 slots, +4 each */
    VRSX_NV4097_SET_BEGIN_END                  = 0x1808u,
    VRSX_NV4097_DRAW_ARRAYS                    = 0x1814u,
    VRSX_NV4097_SET_INDEX_ARRAY_ADDRESS        = 0x181Cu,
    VRSX_NV4097_SET_INDEX_ARRAY_DMA            = 0x1820u,
    VRSX_NV4097_DRAW_INDEX_ARRAY               = 0x1824u,
    VRSX_NV4097_SET_CULL_FACE_ENABLE           = 0x183Cu,
    VRSX_NV4097_SET_CULL_FACE                  = 0x1840u,
    VRSX_NV4097_SET_FRONT_FACE                 = 0x1844u,
    VRSX_NV4097_SET_SEMAPHORE_OFFSET           = 0x1D6Cu,
    VRSX_NV4097_BACK_END_WRITE_SEMAPHORE       = 0x1D70u,
    VRSX_NV4097_SET_TEXTURE_OFFSET_BASE        = 0x1A00u, /* 16 units, stride 0x20 */
    VRSX_NV4097_INVALIDATE_L2                  = 0x1D60u,
    VRSX_NV4097_SET_ZSTENCIL_CLEAR_VALUE       = 0x1D8Cu,
    VRSX_NV4097_SET_COLOR_CLEAR_VALUE          = 0x1D90u,
    VRSX_NV4097_CLEAR_SURFACE                  = 0x1D94u,
    VRSX_NV4097_SET_TRANSFORM_CONSTANT_LOAD    = 0x1EFCu,
    VRSX_NV4097_SET_TRANSFORM_CONSTANT_BASE    = 0x1F00u, /* 32 words = 8 vec4 */
    VRSX_NV4097_SET_SHADER_CONTROL             = 0x1FF4u,
    VRSX_NV4097_SET_REFERENCE                  = 0x0050u
} VrsxMethod;

/* RSX memory location selector (0 = Local GDDR3 VRAM, 1 = Main XDR IO-mapped) */
typedef enum {
    VRSX_LOC_LOCAL = 0u,
    VRSX_LOC_MAIN  = 1u
} VrsxMemoryLocation;

/* RSX primitive topologies */
typedef enum {
    VRSX_PRIM_NONE           = 0u,
    VRSX_PRIM_POINTS         = 1u,
    VRSX_PRIM_LINES          = 2u,
    VRSX_PRIM_LINE_LOOP      = 3u,
    VRSX_PRIM_LINE_STRIP     = 4u,
    VRSX_PRIM_TRIANGLES      = 5u,
    VRSX_PRIM_TRIANGLE_STRIP = 6u,
    VRSX_PRIM_TRIANGLE_FAN   = 7u,
    VRSX_PRIM_QUADS          = 8u,
    VRSX_PRIM_QUAD_STRIP     = 9u,
    VRSX_PRIM_POLYGON        = 10u
} VrsxPrimitive;

/* RSX texture formats (low 5 bits of SET_TEXTURE_FORMAT; bit 5 = linear(1)/swizzled(0)) */
typedef enum {
    VRSX_TEX_FMT_B8                 = 0x81u,
    VRSX_TEX_FMT_A1R5G5B5           = 0x82u,
    VRSX_TEX_FMT_A4R4G4B4           = 0x83u,
    VRSX_TEX_FMT_R5G6B5             = 0x84u,
    VRSX_TEX_FMT_A8R8G8B8           = 0x85u,
    VRSX_TEX_FMT_COMPRESSED_DXT1    = 0x86u,
    VRSX_TEX_FMT_COMPRESSED_DXT23   = 0x87u,
    VRSX_TEX_FMT_COMPRESSED_DXT45   = 0x88u,
    VRSX_TEX_FMT_G8B8               = 0x8Bu,
    VRSX_TEX_FMT_DEPTH24_D8         = 0x90u,
    VRSX_TEX_FMT_DEPTH16            = 0x92u,
    VRSX_TEX_FMT_X16                = 0x93u,
    VRSX_TEX_FMT_Y16_X16            = 0x94u,
    VRSX_TEX_FMT_R5G5B5A1           = 0x97u,
    VRSX_TEX_FMT_W16_Z16_Y16_X16_F  = 0x9Au,
    VRSX_TEX_FMT_D8R8G8B8           = 0x9Eu
} VrsxTexFormat;

#define VRSX_TEX_FMT_LN_BIT  0x20u
#define VRSX_TEX_FMT_UN_BIT  0x40u
#define VRSX_TEX_FMT_BASE_MASK 0x9Fu

/* RSX vertex attribute data types */
typedef enum {
    VRSX_VTX_S1   = 1u, /* signed normalized int16 */
    VRSX_VTX_F32  = 2u, /* 32-bit IEEE float (big-endian) */
    VRSX_VTX_F16  = 3u, /* 16-bit IEEE half-float (big-endian) */
    VRSX_VTX_U8N  = 4u, /* unsigned normalized uint8 */
    VRSX_VTX_S32K = 5u, /* signed unnormalized int16 */
    VRSX_VTX_CMP  = 6u, /* packed 11-11-10 signed normal */
    VRSX_VTX_U8   = 7u  /* unsigned unnormalized uint8 */
} VrsxVertexType;

/* RSX index buffer types */
typedef enum {
    VRSX_INDEX_U32 = 0u,
    VRSX_INDEX_U16 = 1u
} VrsxIndexType;

/* Standard GL/RSX compare functions */
typedef enum {
    VRSX_CMP_NEVER    = 0x0200u,
    VRSX_CMP_LESS     = 0x0201u,
    VRSX_CMP_EQUAL    = 0x0202u,
    VRSX_CMP_LEQUAL   = 0x0203u,
    VRSX_CMP_GREATER  = 0x0204u,
    VRSX_CMP_NOTEQUAL = 0x0205u,
    VRSX_CMP_GEQUAL   = 0x0206u,
    VRSX_CMP_ALWAYS   = 0x0207u
} VrsxCompareFunc;

/* Standard GL/RSX blend factors */
typedef enum {
    VRSX_BLEND_ZERO                = 0x0000u,
    VRSX_BLEND_ONE                 = 0x0001u,
    VRSX_BLEND_SRC_COLOR           = 0x0300u,
    VRSX_BLEND_ONE_MINUS_SRC_COLOR = 0x0301u,
    VRSX_BLEND_SRC_ALPHA           = 0x0302u,
    VRSX_BLEND_ONE_MINUS_SRC_ALPHA = 0x0303u,
    VRSX_BLEND_DST_ALPHA           = 0x0304u,
    VRSX_BLEND_ONE_MINUS_DST_ALPHA = 0x0305u,
    VRSX_BLEND_DST_COLOR           = 0x0306u,
    VRSX_BLEND_ONE_MINUS_DST_COLOR = 0x0307u
} VrsxBlendFactor;

typedef enum {
    VRSX_BLEND_OP_ADD              = 0x8006u,
    VRSX_BLEND_OP_MIN              = 0x8007u,
    VRSX_BLEND_OP_MAX              = 0x8008u,
    VRSX_BLEND_OP_SUBTRACT         = 0x800Au,
    VRSX_BLEND_OP_REVERSE_SUBTRACT = 0x800Bu
} VrsxBlendOp;

typedef struct {
    uint32_t offset;
    uint8_t  location; /* VrsxMemoryLocation */
    uint8_t  stride;
    uint8_t  size;     /* component count 0..4 (0 = disabled) */
    uint8_t  type;     /* VrsxVertexType */
    uint16_t frequency;
} VrsxVertexAttrib;

typedef struct {
    uint32_t offset;
    uint8_t  location;   /* VrsxMemoryLocation */
    uint8_t  format;     /* raw RSX format byte (includes LN/UN flags) */
    uint8_t  mipmaps;
    uint8_t  dimension;  /* 1=1D, 2=2D, 3=3D */
    bool     cubemap;
    bool     enabled;
    uint16_t width;
    uint16_t height;
    uint16_t depth;
    uint32_t pitch;
    uint32_t remap;
    uint8_t  wrap_s, wrap_t, wrap_r;
    uint8_t  min_filter, mag_filter;
} VrsxTextureState;

typedef struct {
    uint16_t clip_x, clip_y, clip_w, clip_h;
    uint32_t color_format;
    uint32_t depth_format;
    uint32_t color_offset[2];
    uint32_t color_pitch[2];
    uint32_t zeta_offset;
    uint32_t zeta_pitch;
} VrsxSurfaceState;

typedef struct {
    VrsxSurfaceState surface;
    uint16_t         vp_x, vp_y, vp_w, vp_h;
    float            clip_min, clip_max;
    uint16_t         sc_x, sc_y, sc_w, sc_h;

    uint32_t         color_mask;
    uint32_t         clear_color;
    uint32_t         clear_zstencil;

    bool             blend_enable;
    uint16_t         blend_sfactor_rgb, blend_sfactor_a;
    uint16_t         blend_dfactor_rgb, blend_dfactor_a;
    uint16_t         blend_op_rgb, blend_op_a;
    uint32_t         blend_color;

    bool             depth_test_enable;
    bool             depth_write_enable;
    uint16_t         depth_func;

    bool             alpha_test_enable;
    uint16_t         alpha_func;
    uint8_t          alpha_ref;

    bool             cull_enable;
    uint16_t         cull_face;
    uint16_t         front_face;

    VrsxPrimitive    active_prim;
    uint32_t         index_offset;
    uint8_t          index_location;
    uint8_t          index_type;

    VrsxVertexAttrib attribs[VRSX_MAX_VERTEX_ATTRIBS];
    VrsxTextureState textures[VRSX_MAX_FRAG_TEXTURES];

    /* Active Vertex Program & Constants */
    uint32_t         vp_load_slot;
    uint32_t         vp_start_slot;
    uint32_t         vp_insn_count;
    uint32_t         vp_ucode[VRSX_MAX_VP_INSNS][4];
    uint32_t         vp_const_load_slot;
    float            vp_constants[VRSX_MAX_VP_CONSTANTS][4];

    /* Active Fragment Program pointer */
    uint32_t         fp_offset;
    uint8_t          fp_location;
    uint32_t         fp_control;

    /* Sync registers */
    uint32_t         semaphore_offset;
    uint32_t         reference;
} VrsxState;

typedef struct {
    uint64_t fifo_packets;
    uint64_t methods_executed;
    uint64_t draw_calls;
    uint64_t clear_calls;
    uint64_t triangles_submitted;
    uint64_t tex_cache_hits;
    uint64_t tex_cache_misses;
    uint64_t tex_downsamples;
    uint64_t shader_hits;
    uint64_t shader_misses;
    uint64_t cmdlist_executes;
} VrsxStats;

typedef struct {
    uint8_t *local_vram_base;    /* Host pointer backing RSX local VRAM window (nullable on host tests) */
    size_t   local_vram_size;    /* Size of backing buffer (e.g. 64 MiB..256 MiB logical) */
    uint32_t max_tex_dim;        /* Automatic 2x downsample cap for Vita 128 MiB CDRAM (default 512, 0=off) */
    uint32_t max_tex_cache;      /* LRU GPU texture slots (default 128) */
    bool     use_lpddr_fallback; /* Spill textures to LPDDR if CDRAM fills (default true) */
    bool     flip_vertical;      /* Flip Y to match PS3/Vita screen origin (default false) */
} VrsxDesc;

#ifdef __cplusplus
}
#endif

#endif /* VITARSX_TYPES_H */
