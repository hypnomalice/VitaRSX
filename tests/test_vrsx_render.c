/* SPDX-License-Identifier: MIT */
#include "vitarsx/vitarsx.h"
#include "vrsx_test.h"

static uint32_t to_be32(uint32_t v) {
    return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) |
           ((v & 0x00FF0000u) >> 8)  | ((v & 0xFF000000u) >> 24);
}

static uint32_t pkt_inc(uint32_t method, uint32_t count) {
    return to_be32((count << 18) | (method & 0x1FFCu));
}

static uint32_t g_draws_seen = 0u;
static void on_host_draw(VrsxPrimitive prim, uint32_t first, uint32_t count,
                         bool indexed, const VrsxState *st, void *u) {
    (void)first; (void)st; (void)u;
    VRSX_CHECK(prim == VRSX_PRIM_QUADS);
    VRSX_CHECK(count == 8u);
    VRSX_CHECK(!indexed);
    g_draws_seen++;
}

int main(void) {
    VrsxDesc d;
    vrsx_desc_defaults(&d);
    VRSX_CHECK(vrsx_init(&d) == VRSX_OK);
    vrsx_host_set_draw_callback(on_host_draw, NULL);

    uint32_t cmds[] = {
        pkt_inc(VRSX_NV4097_SET_DEPTH_TEST_ENABLE, 3u),
        to_be32(1u),
        to_be32(1u),
        to_be32(VRSX_CMP_LEQUAL),
        pkt_inc(VRSX_NV4097_SET_BEGIN_END, 1u),
        to_be32(VRSX_PRIM_QUADS),
        pkt_inc(VRSX_NV4097_DRAW_ARRAYS, 1u),
        to_be32((7u << 24) | 0u) /* 8 verts = 2 quads = 4 triangles */
    };
    VRSX_CHECK(vrsx_submit_fifo_words(cmds, sizeof(cmds) / sizeof(cmds[0])) == VRSX_OK);
    VRSX_CHECK(vrsx_flip() == VRSX_OK);

    VRSX_CHECK(g_draws_seen == 1u);
    VRSX_CHECK(vrsx_get_state()->depth_test_enable);
    VRSX_CHECK(vrsx_get_state()->depth_func == VRSX_CMP_LEQUAL);
    VRSX_CHECK(vrsx_get_stats()->triangles_submitted == 4u);

    vrsx_shutdown();
    printf("[PASS] test_vrsx_render (state machine, quad->tri stats, host draw callback)\n");
    return 0;
}
