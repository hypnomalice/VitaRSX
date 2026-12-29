/* SPDX-License-Identifier: MIT */
#include "vitarsx/vitarsx.h"
#include "vrsx_test.h"
#include <stdlib.h>
#include <string.h>

static uint32_t to_be32(uint32_t v) {
    return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
           ((v & 0x00FF0000u) >> 8)  | ((v & 0xFF000000u) >> 24);
}

static uint32_t pkt_inc(uint32_t method, uint32_t count) {
    return to_be32((count << 18) | (method & 0x1FFCu));
}

typedef struct {
    uint32_t clears;
    uint32_t draws;
    uint32_t last_count;
    uint32_t last_ref;
    uint32_t last_sema_val;
} FifoLog;

static void on_clear(uint32_t mask, const VrsxState *st, void *u) {
    (void)mask; (void)st;
    ((FifoLog *)u)->clears++;
}
static void on_draw(VrsxPrimitive prim, uint32_t first, uint32_t count, const VrsxState *st, void *u) {
    (void)prim; (void)first; (void)st;
    FifoLog *l = (FifoLog *)u;
    l->draws++;
    l->last_count = count;
}
static void on_sema(uint32_t off, uint32_t val, void *u) {
    (void)off;
    ((FifoLog *)u)->last_sema_val = val;
}
static void on_ref(uint32_t val, void *u) {
    ((FifoLog *)u)->last_ref = val;
}

int main(void) {
    VrsxDesc d;
    vrsx_desc_defaults(&d);
    VRSX_CHECK(vrsx_init(&d) == VRSX_OK);

    /* Build a big-endian RSX FIFO command stream */
    uint32_t fifo[] = {
        pkt_inc(VRSX_NV4097_SET_COLOR_CLEAR_VALUE, 2u),
        to_be32(0xFF112233u), /* CLEAR_COLOR */
        to_be32(0x000000F1u), /* CLEAR_SURFACE */
        pkt_inc(VRSX_NV4097_SET_BEGIN_END, 1u),
        to_be32(VRSX_PRIM_TRIANGLES),
        pkt_inc(VRSX_NV4097_DRAW_ARRAYS, 1u),
        to_be32(((35u) << 24) | 0u), /* count = 35 + 1 = 36 verts */
        pkt_inc(VRSX_NV4097_SET_SEMAPHORE_OFFSET, 2u),
        to_be32(0x00000040u),
        to_be32(0xCAFEBABEu),
        pkt_inc(VRSX_NV4097_SET_REFERENCE, 1u),
        to_be32(0x12345678u)
    };

    VrsxState st;
    VrsxStats stats;
    memset(&st, 0, sizeof(st));
    memset(&stats, 0, sizeof(stats));
    FifoLog log = {0};
    VrsxFifoCallbacks cbs = { on_clear, on_draw, NULL, on_sema, on_ref };

    VRSX_CHECK(vrsx_fifo_exec_words(fifo, sizeof(fifo) / sizeof(fifo[0]), &st, &stats, &cbs, &log) == VRSX_OK);
    VRSX_CHECK(st.clear_color == 0xFF112233u);
    VRSX_CHECK(log.clears == 1u);
    VRSX_CHECK(log.draws == 1u && log.last_count == 36u);
    VRSX_CHECK(log.last_sema_val == 0xCAFEBABEu);
    VRSX_CHECK(log.last_ref == 0x12345678u);
    VRSX_CHECK(stats.draw_calls == 1u && stats.clear_calls == 1u);

    /* Test IO memory mapping + CALL/RETURN subroutine execution */
    uint8_t *io_buf = (uint8_t *)calloc(1u, VRSX_IO_PAGE_SIZE);
    VRSX_CHECK(io_buf != NULL);
    VRSX_CHECK(vrsx_map_io_memory(io_buf, 0u, VRSX_IO_PAGE_SIZE) == VRSX_OK);

    uint32_t *main_stream = (uint32_t *)(io_buf + 0x0000u);
    uint32_t *sub_stream  = (uint32_t *)(io_buf + 0x0100u);
    /* Main: CALL 0x100, then SET_REFERENCE 0x99 */
    main_stream[0] = to_be32(0x00000100u | 0x00000002u); /* CALL 0x100 */
    main_stream[1] = pkt_inc(VRSX_NV4097_SET_REFERENCE, 1u);
    main_stream[2] = to_be32(0x00000099u);
    /* Sub: SET_COLOR_CLEAR_VALUE 0xAABBCCDD, RETURN */
    sub_stream[0] = pkt_inc(VRSX_NV4097_SET_COLOR_CLEAR_VALUE, 1u);
    sub_stream[1] = to_be32(0xAABBCCDDu);
    sub_stream[2] = to_be32(0x00020000u); /* RETURN */

    VRSX_CHECK(vrsx_fifo_exec_io(0u, 12u, &st, &stats, &cbs, &log) == VRSX_OK);
    VRSX_CHECK(st.clear_color == 0xAABBCCDDu);
    VRSX_CHECK(log.last_ref == 0x00000099u);

    /* Guard io_put overshoot on misaligned packet count */
    main_stream[0] = pkt_inc(VRSX_NV4097_SET_REFERENCE, 4u);
    main_stream[1] = to_be32(0x11111111u);
    VRSX_CHECK(vrsx_fifo_exec_io(0u, 8u, &st, &stats, &cbs, &log) == VRSX_ERR_BAD_FIFO);

    /* Non-incrementing SET_TRANSFORM_PROGRAM advances vp_load_slot every 4 words */
    uint32_t vp_noninc[11];
    vp_noninc[0] = pkt_inc(VRSX_NV4097_SET_TRANSFORM_PROGRAM_LOAD, 1u);
    vp_noninc[1] = to_be32(0u);
    vp_noninc[2] = to_be32(0x40000000u | (8u << 18) | (VRSX_NV4097_SET_TRANSFORM_PROGRAM & 0x1FFCu));
    for (uint32_t k = 0; k < 8u; ++k) vp_noninc[3u + k] = to_be32(0xA000u + k);
    st.vp_insn_count = 0u;
    VRSX_CHECK(vrsx_fifo_exec_words(vp_noninc, 11u, &st, &stats, &cbs, &log) == VRSX_OK);
    VRSX_CHECK(st.vp_load_slot == 2u && st.vp_insn_count == 2u);
    VRSX_CHECK(st.vp_ucode[0][3] == 0xA003u && st.vp_ucode[1][0] == 0xA004u && st.vp_ucode[1][3] == 0xA007u);

    VRSX_CHECK(vrsx_unmap_io_memory(0u, VRSX_IO_PAGE_SIZE) == VRSX_OK);
    free(io_buf);
    vrsx_shutdown();
    printf("[PASS] test_vrsx_fifo (NV47 packets, IO page table, CALL/RETURN, semaphores)\n");
    return 0;
}
