/* SPDX-License-Identifier: MIT */
#ifndef VITARSX_H
#define VITARSX_H

#include "vitarsx_types.h"
#include "vitarsx_fifo.h"
#include "vitarsx_tex.h"
#include "vitarsx_shader.h"
#include "vitarsx_vtx.h"
#include "vitarsx_cmdlist.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Populate `desc` with safe PlayStation Vita defaults (512px CDRAM budget cap, 128 LRU textures). */
void vrsx_desc_defaults(VrsxDesc *desc);

/** Initialize VitaRSX state machine and (on PS Vita) VitaGXM backend resources. */
VrsxResult vrsx_init(const VrsxDesc *desc);

/** Release all cached GPU textures, pipelines, and internal buffers. */
void vrsx_shutdown(void);

/** Reset RSX register state to PS3 power-on defaults. */
void vrsx_reset_state(void);

/** Execute big-endian RSX FIFO command words against the active VitaRSX context. */
VrsxResult vrsx_submit_fifo_words(const uint32_t *be_words, size_t word_count);

/** Execute an RSX FIFO range `[io_get, io_put)` in mapped RSX IO memory. */
VrsxResult vrsx_submit_fifo_io(uint32_t io_get, uint32_t io_put);

/** Mark end of RSX frame (flushes pending pass and resets per-frame counters). */
VrsxResult vrsx_flip(void);

/** Inspect current RSX register/pipeline state (read-only). */
const VrsxState *vrsx_get_state(void);

/** Inspect cumulative VitaRSX telemetry counters. */
const VrsxStats *vrsx_get_stats(void);

/** Reset telemetry counters (e.g. per-frame or per-benchmark). */
void vrsx_reset_stats(void);

#ifdef VITARSX_HOST_ONLY
typedef void (*VrsxHostDrawFn)(VrsxPrimitive prim, uint32_t first, uint32_t count,
                               bool indexed, const VrsxState *state, void *user);
void vrsx_host_set_draw_callback(VrsxHostDrawFn fn, void *user);
#endif

#ifdef __cplusplus
}
#endif

#endif /* VITARSX_H */
