/* SPDX-License-Identifier: MIT */
#ifndef VITARSX_FIFO_H
#define VITARSX_FIFO_H

#include "vitarsx_types.h"

#ifdef __cplusplus
extern "C" {
#endif

/** Callback hooks invoked by the RSX FIFO parser on side-effecting commands. */
typedef struct {
    void (*on_clear)(uint32_t mask, const VrsxState *state, void *user);
    void (*on_draw_arrays)(VrsxPrimitive prim, uint32_t first, uint32_t count,
                           const VrsxState *state, void *user);
    void (*on_draw_indexed)(VrsxPrimitive prim, uint32_t first, uint32_t count,
                            const VrsxState *state, void *user);
    void (*on_semaphore_release)(uint32_t offset, uint32_t value, void *user);
    void (*on_reference)(uint32_t value, void *user);
} VrsxFifoCallbacks;

/** Map a 1 MiB-aligned host region into RSX Main IO space (mirrors cellGcmMapMainMemory). */
VrsxResult vrsx_map_io_memory(void *host_ptr, uint32_t io_offset, size_t size_bytes);

/** Unmap a previously mapped RSX Main IO region. */
VrsxResult vrsx_unmap_io_memory(uint32_t io_offset, size_t size_bytes);

/** Translate an RSX (location, offset) address to a host pointer, or NULL if unmapped. */
void *vrsx_addr_to_host(uint8_t location, uint32_t offset, size_t *out_avail_bytes);

/**
 * Execute a big-endian NV47/RSX DMA push-buffer spanning `[put_start, put_end)` in RSX IO space
 * (or directly from a caller-provided big-endian word array when `words` is non-NULL).
 * Handles incrementing methods, non-incrementing methods (0x40000000), JUMP (0x20000000),
 * CALL (0x00000002), RETURN (0x00020000), and NOP.
 */
VrsxResult vrsx_fifo_exec_words(const uint32_t *be_words, size_t word_count,
                                VrsxState *state, VrsxStats *stats,
                                const VrsxFifoCallbacks *cbs, void *user);

/**
 * Execute a push-buffer residing in mapped RSX IO space starting at `io_get` up to `io_put`.
 * Supports JUMP and CALL/RETURN across mapped Main/Local buffers.
 */
VrsxResult vrsx_fifo_exec_io(uint32_t io_get, uint32_t io_put,
                             VrsxState *state, VrsxStats *stats,
                             const VrsxFifoCallbacks *cbs, void *user);

#ifdef __cplusplus
}
#endif

#endif /* VITARSX_FIFO_H */
