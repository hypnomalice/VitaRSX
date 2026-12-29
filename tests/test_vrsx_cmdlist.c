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

typedef struct {
    uint32_t      calls;
    uint32_t      total_verts;
    VrsxPrimitive last_prim;
    bool          last_indexed;
} DrawSpy;

static void on_spy_draw(VrsxPrimitive prim, uint32_t first, uint32_t count,
                        bool indexed, const VrsxState *st, void *user) {
    (void)first;
    (void)st;
    DrawSpy *spy = (DrawSpy *)user;
    spy->calls++;
    spy->total_verts += count;
    spy->last_prim    = prim;
    spy->last_indexed = indexed;
}

int main(void) {
    /* Creating before vrsx_init() must safely return NULL */
    VRSX_CHECK(vrsx_cmdlist_create(NULL) == NULL);
    VRSX_CHECK(!vrsx_cmdlist_is_valid(NULL));
    VRSX_CHECK(vrsx_cmdlist_draw_count(NULL) == 0u);

    VrsxDesc d;
    vrsx_desc_defaults(&d);
    VRSX_CHECK(vrsx_init(&d) == VRSX_OK);

    DrawSpy spy = { 0u, 0u, VRSX_PRIM_NONE, false };
    vrsx_host_set_draw_callback(on_spy_draw, &spy);

    VrsxCmdListDesc cd;
    vrsx_cmdlist_desc_defaults(&cd);
    VRSX_CHECK(cd.vdm_bytes > 0u && cd.transient_bytes > 0u);

    VrsxCmdList *cl = vrsx_cmdlist_create(&cd);
    VRSX_CHECK(cl != NULL);
    VRSX_CHECK(!vrsx_cmdlist_is_valid(cl));
    VRSX_CHECK(vrsx_cmdlist_draw_count(cl) == 0u);

    /* Invalid lifecycle transitions */
    VRSX_CHECK(vrsx_cmdlist_end_record(cl) == VRSX_ERR_INVALID_ARG);
    VRSX_CHECK(vrsx_cmdlist_execute(cl) == VRSX_ERR_INVALID_ARG);

    /* Record 2 draws (1 non-indexed quad draw + 1 indexed triangle draw) */
    VRSX_CHECK(vrsx_cmdlist_begin_record(cl) == VRSX_OK);
    VRSX_CHECK(vrsx_cmdlist_begin_record(cl) == VRSX_ERR_INVALID_ARG); /* No nested record */
    VRSX_CHECK(vrsx_cmdlist_execute(cl) == VRSX_ERR_INVALID_ARG);      /* Cannot execute while recording */

    uint32_t rec_cmds[] = {
        pkt_inc(VRSX_NV4097_SET_BEGIN_END, 1u),
        to_be32(VRSX_PRIM_QUADS),
        pkt_inc(VRSX_NV4097_DRAW_ARRAYS, 1u),
        to_be32((7u << 24) | 0u), /* 8 verts = 2 quads = 4 tris */
        pkt_inc(VRSX_NV4097_SET_BEGIN_END, 1u),
        to_be32(VRSX_PRIM_TRIANGLES),
        pkt_inc(VRSX_NV4097_DRAW_INDEX_ARRAY, 1u),
        to_be32((5u << 24) | 0u), /* 6 indices = 2 tris */
        pkt_inc(VRSX_NV4097_SET_BEGIN_END, 1u),
        to_be32(VRSX_PRIM_NONE)
    };
    VRSX_CHECK(vrsx_submit_fifo_words(rec_cmds, sizeof(rec_cmds) / sizeof(rec_cmds[0])) == VRSX_OK);

    /* Recording defers actual execution until vrsx_cmdlist_execute() */
    VRSX_CHECK(spy.calls == 0u);
    VRSX_CHECK(vrsx_cmdlist_draw_count(cl) == 2u);
    VRSX_CHECK(!vrsx_cmdlist_is_valid(cl));

    VRSX_CHECK(vrsx_cmdlist_end_record(cl) == VRSX_OK);
    VRSX_CHECK(vrsx_cmdlist_is_valid(cl));
    VRSX_CHECK(vrsx_cmdlist_draw_count(cl) == 2u);

    /* Replay across 3 frames */
    vrsx_reset_stats();
    for (uint32_t f = 0; f < 3u; ++f) {
        VRSX_CHECK(vrsx_cmdlist_execute(cl) == VRSX_OK);
        VRSX_CHECK(vrsx_flip() == VRSX_OK);
    }

    VRSX_CHECK(spy.calls == 6u);
    VRSX_CHECK(spy.total_verts == (8u + 6u) * 3u);
    VRSX_CHECK(spy.last_prim == VRSX_PRIM_TRIANGLES);
    VRSX_CHECK(spy.last_indexed);

    const VrsxStats *st = vrsx_get_stats();
    VRSX_CHECK(st->cmdlist_executes == 3u);
    VRSX_CHECK(st->draw_calls == 6u);
    VRSX_CHECK(st->triangles_submitted == (4u + 2u) * 3u);

    /* Re-recording resets previous draw list cleanly */
    VRSX_CHECK(vrsx_cmdlist_begin_record(cl) == VRSX_OK);
    uint32_t rec2[] = {
        pkt_inc(VRSX_NV4097_SET_BEGIN_END, 1u),
        to_be32(VRSX_PRIM_TRIANGLES),
        pkt_inc(VRSX_NV4097_DRAW_ARRAYS, 1u),
        to_be32((2u << 24) | 0u), /* 3 verts = 1 tri */
        pkt_inc(VRSX_NV4097_SET_BEGIN_END, 1u),
        to_be32(VRSX_PRIM_NONE)
    };
    VRSX_CHECK(vrsx_submit_fifo_words(rec2, sizeof(rec2) / sizeof(rec2[0])) == VRSX_OK);
    VRSX_CHECK(vrsx_cmdlist_end_record(cl) == VRSX_OK);
    VRSX_CHECK(vrsx_cmdlist_is_valid(cl));
    VRSX_CHECK(vrsx_cmdlist_draw_count(cl) == 1u);

    VRSX_CHECK(vrsx_cmdlist_execute(cl) == VRSX_OK);
    VRSX_CHECK(spy.calls == 7u);
    VRSX_CHECK(vrsx_get_stats()->cmdlist_executes == 4u);
    VRSX_CHECK(vrsx_get_stats()->triangles_submitted == 19u);

    vrsx_cmdlist_destroy(cl);
    vrsx_shutdown();
    printf("[PASS] test_vrsx_cmdlist (lifecycle, deferred recording, multi-frame replay, re-record)\n");
    return 0;
}
