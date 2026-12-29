/* games/totk/third_party/d2r_gfx/gfx/nvn/oot_frame_wait.inc without a GPU: when the game's frame wait may end before the
   last submission is done, what is marked with its fence, and who writes its timestamps. */
#include <assert.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MLOG(...) ((void)0)
typedef struct { int kind; uint64_t addr; } post_op;
static uint64_t g_done, g_fence, g_asked, g_synced;
static struct { uint64_t a, n, fence; } g_marked[1024]; static int g_marks, g_protected, g_untracked;
static uint64_t gpu_ticks(void) { return 4711; }
static void mtl_aq_sync(uint64_t fence) { g_synced = fence; }
static int mtl_wait(uint64_t fence, uint64_t timeout) { g_asked = fence; if (!timeout) return 0; if (g_done < fence) g_done = fence; return 1; }
static void nvn_dirty_read_fence_setup(const uint64_t *done, const uint64_t *next) { assert(done == &g_done && next == &g_fence); }
static int nvn_dirty_tracked(const void *a, size_t n) { (void)a; (void)n; return !g_untracked; }
static void nvn_dirty_protect(const void *a, size_t n) { (void)a; (void)n; g_protected++; }
static int nvn_dirty_read_mark_span(const void *a, size_t n, uint64_t fence) {
    assert(g_done >= fence - 1);   // only once everything before is done: a mark ends with its fence
    g_marked[g_marks].a = (uint64_t)(uintptr_t)a; g_marked[g_marks].n = n; g_marked[g_marks++].fence = fence; return 1;
}
static void nvn_dirty_read_wait_stats(uint64_t *a, uint64_t *b, uint64_t *c, uint64_t *d, uint64_t *e, uint64_t *f) { *a = *b = *c = *d = *e = *f = 0; }
#include "../games/totk/third_party/d2r_gfx/gfx/nvn/oot_frame_wait.inc"

static uint64_t begin(void) { fw_begin(g_fence + 1); g_marks = g_protected = 0; g_asked = g_synced = 0; return g_fence + 1; }
static int end(const post_op *ops, int n) { fw_commit(++g_fence, ops, n); return mtl_frame_wait(g_fence, UINT64_MAX); }

int main(void) {
    uint64_t rec[3][2]; memset(rec, 0, sizeof rec);
    const post_op stamps[2] = { { 0, (uint64_t)(uintptr_t)rec[0] }, { 0, (uint64_t)(uintptr_t)rec[1] } };

    /* reads, a uniform update and timestamps: the wait ends with the submission before it */
    uint64_t f = begin(); assert(fw_on());
    fw_read(0x10000, 64); fw_read(0x10000, 256); fw_read(0, 64); fw_read(0x20000, 0); fw_read(0x20000, 16);
    g_fw_update = 1; fw_write(0x30000, 32); assert(fw_on() && !g_fw_update);
    assert(end(stamps, 2) == 1 && g_asked == f - 1 && g_done == f - 1 && g_synced == f);
    assert(g_marks == 3 && g_protected == 3 && g_marked[0].a == 0x10000 && g_marked[0].n == 256 && g_marked[1].a == 0x20000 && g_marked[2].a == 0x30000 && g_marked[2].fence == f);
    assert(rec[0][0] == 0 && rec[0][1] == 4711 && rec[1][1] == 4711);
    assert(!fw_stamp_turn(f));          // its completion handler leaves the timestamps
    mtl_frame_settle(); assert(g_done == f);
    /* done already: the game's own check ends the wait */
    assert(!mtl_frame_wait(f, UINT64_MAX));
    /* the handler was first: it writes them, the wait goes to the end */
    f = begin(); fw_read(0x10000, 64); fw_commit(++g_fence, stamps, 2); assert(fw_stamp_turn(f)); assert(!mtl_frame_wait(f, UINT64_MAX) && g_fw_not[FW_DONE] == 1);
    g_done = f;

    /* everything that the CPU could notice, or that is not known: the wait covers the submission, and nothing is marked */
    const post_op event = { 1, 0x1000 }, count = { 3, 0x1000 }; post_op many[FW_STAMPS + 1]; for (int i = 0; i <= FW_STAMPS; i++) many[i] = stamps[0];
    for (int k = 0; k < 7; k++) {
        const int why[7] = { FW_WRITE, FW_POINTER, FW_EVENT, FW_COUNT, FW_MANY, FW_MANY, FW_UNTRACKED };
        const uint64_t before = g_fw_not[why[k]]; f = begin(); fw_read(0x10000, 64); int r;
        if (k == 0) { fw_write(0x40000, 4); assert(!fw_on()); r = end(NULL, 0); }
        else if (k == 1) { fw_whole(FW_POINTER); fw_write(0x40000, 4); r = end(NULL, 0); }   // the first reason counts
        else if (k == 2) r = end(&event, 1);
        else if (k == 3) r = end(&count, 1);
        else if (k == 4) { for (uint64_t i = 0; i < FW_READS; i++) fw_read(0x100000 + i * 64, 64); r = end(NULL, 0); }
        else if (k == 5) r = end(many, FW_STAMPS + 1);
        else { g_untracked = 1; r = end(NULL, 0); g_untracked = 0; }
        assert(r == 0 && g_marks == 0 && g_fw_not[why[k]] == before + 1 && g_asked == 0 && fw_stamp_turn(f)); g_done = f;
    }
    /* a wait that ends too early for the work before it: the caller waits on */
    f = begin(); fw_read(0x10000, 64); fw_commit(++g_fence, stamps, 1); assert(!mtl_frame_wait(f, 0) && g_marks == 0 && fw_stamp_turn(f)); g_done = f;
    /* an older submission took the same place: nothing is known about this one */
    assert(!mtl_frame_wait(g_fence + 1, UINT64_MAX) && fw_stamp_turn(g_fence + 1));

    /* switched off */
    atomic_store(&g_fw_on, 0); f = begin(); fw_read(0x10000, 64); assert(!fw_on() && !end(stamps, 2) && fw_stamp_turn(f));
    fw_report();
    puts("oot frame wait: ends early only when nothing of the last submission can be noticed: ok");
    return 0;
}
