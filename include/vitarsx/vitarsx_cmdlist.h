/* SPDX-License-Identifier: MIT */
#ifndef VITARSX_CMDLIST_H
#define VITARSX_CMDLIST_H

#include "vitarsx_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Opaque handle to a hardware-backed deferred RSX command list.
 *
 * On PlayStation Vita, wraps VitaGXM's `VgxmDeferredCtx` + `VgxmCmdList` so static RSX
 * pushbuffer draw ranges or multi-core passes can be recorded once and replayed in a single
 * `sceGxmExecuteCommandList` call (with automatic `vgxm_flush_state_cache()` synchronization).
 *
 * On Host builds (`VITARSX_HOST_ONLY`), records parsed RSX draw commands and replays them
 * through the host draw callback while tracking draw count and telemetry accurately.
 */
typedef struct VrsxCmdList VrsxCmdList;

/** Optional sizing descriptor for the underlying deferred recording buffers. */
typedef struct {
    uint32_t vdm_bytes;       /* Default: 64 KiB per frame slot */
    uint32_t vertex_bytes;    /* Default: 512 KiB per frame slot */
    uint32_t fragment_bytes;  /* Default: 256 KiB per frame slot */
    uint32_t transient_bytes; /* Default: 1 MiB per frame slot (IBO/UBO/VBO scratch) */
} VrsxCmdListDesc;

/** Populate `desc` with balanced PS Vita deferred command list defaults. */
void vrsx_cmdlist_desc_defaults(VrsxCmdListDesc *desc);

/**
 * Create a reusable deferred RSX command list.
 * Pass `NULL` for `desc` to use balanced PS Vita defaults.
 */
VrsxCmdList *vrsx_cmdlist_create(const VrsxCmdListDesc *desc);

/** Destroy a deferred RSX command list and release its underlying GPU/host buffers. */
void vrsx_cmdlist_destroy(VrsxCmdList *list);

/**
 * Begin recording subsequent RSX FIFO draw submissions into `list`.
 * Resets any previous recording stored in `list`. Nested recordings are disallowed.
 */
VrsxResult vrsx_cmdlist_begin_record(VrsxCmdList *list);

/**
 * Finalize recording into `list` so it can be replayed with `vrsx_cmdlist_execute()`.
 */
VrsxResult vrsx_cmdlist_end_record(VrsxCmdList *list);

/**
 * Replay a finalized command list inside the current RSX/VitaGXM render pass.
 * Synchronizes VitaGXM's state shadow cache via `vgxm_flush_state_cache()` on Vita hardware.
 */
VrsxResult vrsx_cmdlist_execute(const VrsxCmdList *list);

/** Returns true if `list` contains a finalized, executable command list. */
bool vrsx_cmdlist_is_valid(const VrsxCmdList *list);

/** Returns the number of RSX draw calls recorded in `list`. */
uint32_t vrsx_cmdlist_draw_count(const VrsxCmdList *list);

#ifdef __cplusplus
}
#endif

#endif /* VITARSX_CMDLIST_H */
