/* games/totk/third_party/d2r_gfx/gfx/nvn/oot_async_queue.h without a GPU: random submissions of guest queues that signal and
   wait for events, upload and replace textures. Every order the game or the host needs must follow from the two queues'
   own order and the points they signal and wait for; no wait may name a point that is not signalled yet. */
#include "../games/totk/third_party/d2r_gfx/gfx/nvn/oot_async_queue.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t g_seed = 1;
static unsigned rnd(unsigned n) { g_seed = g_seed * 1664525u + 1013904223u; return (g_seed >> 8) % n; }

/* What a command buffer runs after: all of its own queue before it, and the newest command buffer of the other queue that a
   wait of its queue covers. A command buffer is (queue, number on that queue). */
#define N 200000
typedef struct { unsigned after[2]; } cbuf;   // the first `after[q]` command buffers of queue q have completed before it starts
typedef struct { uint64_t point; unsigned n, other; } mark;   // a signalled point: command buffers of the queue before it, and of the other queue before those
static cbuf g_cb[2][N]; static unsigned g_n[2], g_reach[2]; static mark g_mark[2][N]; static unsigned g_marks[2];
static unsigned commit(int q) {
    assert(g_n[q] < N); cbuf *c = &g_cb[q][g_n[q]]; c->after[q] = g_n[q]; c->after[!q] = g_reach[q]; return g_n[q]++;
}
static void signal_point(int q, uint64_t p) {
    assert(!g_marks[q] || p > g_mark[q][g_marks[q] - 1].point);   // an event's values only rise
    g_mark[q][g_marks[q]++] = (mark){p, g_n[q], g_reach[q]};
}
static void wait_point(int q, uint64_t p) {
    unsigned lo = 0, hi = g_marks[!q];
    while (lo < hi) { unsigned m = (lo + hi) / 2; if (g_mark[!q][m].point < p) lo = m + 1; else hi = m; }
    assert(lo < g_marks[!q]);   // signalled before the wait is committed: the queues cannot wait for each other
    if (g_mark[!q][lo].n > g_reach[q]) g_reach[q] = g_mark[!q][lo].n;
}
typedef struct { int q; unsigned n; } where;
static int follows(where late, where early) { return g_cb[late.q][late.n].after[early.q] > early.n; }
static where take_and_commit(aq_state *s, int side) {
    uint64_t p = aq_take(s, side); if (p) wait_point(side, p);
    return (where){side, commit(side)};
}

static void random_run(int with_order) {
    static aq_state s; memset(&s, 0, sizeof s); memset(g_n, 0, sizeof g_n); memset(g_reach, 0, sizeof g_reach); memset(g_marks, 0, sizeof g_marks);
    enum { GUESTS = 5, EVENTS = 12, SUBS = 3000 };
    struct { uint64_t fence; where at; } event[EVENTS] = {{0}};
    where last[GUESTS] = {{0}}, upload = {0}, replaced[2] = {{0}}; int has_last[GUESTS] = {0}, has_upload = 0, has_replaced[2] = {0};
    uint64_t fence = 0, second = 0, missed = 0, unread = 0; static where ran[SUBS + 1];
    for (int i = 0; i < SUBS; i++) {
        int g = (int)rnd(GUESTS); uint64_t id = 0x1000 + (uint64_t)g;
        int side = aq_begin(&s, id, rnd(200) != 0); where first = {0}, at = {0}; int have_first = 0; second += side == AQ_SECOND;
        int nwaits = (int)rnd(3), synced = rnd(8) == 0; uint64_t done = fence > 20 ? fence - rnd(20) : 0; struct { where at; int on; } producer[3] = {{{0}, 0}};
        uint64_t sync = synced ? fence - rnd(fence < 4 ? 1 : 4) : 0; if (with_order) aq_sync(&s, sync, done);
        for (int k = 0; k < nwaits; k++) {
            int e = (int)rnd(EVENTS); if (!event[e].fence) continue;
            producer[k].at = event[e].at; producer[k].on = event[e].fence > done;   // a completed one needs nothing
            uint64_t p = with_order ? aq_wait_point(&s, event[e].fence, fence, done) : 0;
            if (p && side == AQ_MAIN && rnd(2)) { at = take_and_commit(&s, side); if (!have_first) { first = at; have_first = 1; } }   // what was encoded before the wait
            if (p) aq_need(&s, side, p);
        }
        if (g == 0 && rnd(3)) aq_draws(&s, id);
        int made = rnd(6) == 0;   // a texture replaced by a copy in this submission
        if (made) aq_need(&s, !side, aq_point(fence + 1));
        if (rnd(4) == 0) {   // an upload batch: always on the main queue, before the submission's own command buffer
            uint64_t writer = rnd(2) ? done + 1 + rnd((unsigned)(fence - done) + 1) : 0;   // it reads what an earlier submission or this one writes
            uint64_t r = with_order && writer ? aq_reads(&s, AQ_MAIN, writer, fence, done) : 0; if (r) wait_point(AQ_MAIN, r);
            upload = (where){AQ_MAIN, commit(AQ_MAIN)}; has_upload = 1;
            if (writer && writer <= fence && !follows(upload, ran[writer])) unread++;
            uint64_t p = aq_part(&s, AQ_MAIN, fence); signal_point(AQ_MAIN, p); if (with_order) aq_need(&s, AQ_SECOND, p);
        }
        at = take_and_commit(&s, side); if (!have_first) first = at;
        fence++; ran[fence] = at; signal_point(side, aq_commit(&s, id, fence));
        for (uint64_t f = done + 1; f <= sync; f++) if (!follows(first, ran[f])) missed++;
        for (int k = 0; k < nwaits; k++) if (producer[k].on && !follows(at, producer[k].at)) missed++;
        if (has_last[g] && !follows(first, last[g])) missed++;
        if (has_upload && !(at.q == upload.q && at.n == upload.n) && !follows(at, upload)) missed++;
        for (int q = 0; q < 2; q++) if (has_replaced[q] && side != q && !follows(first, replaced[q])) missed++;
        last[g] = at; has_last[g] = 1; if (made) { replaced[side] = at; has_replaced[side] = 1; }
        if (rnd(2)) { int e = (int)rnd(EVENTS); event[e].fence = fence; event[e].at = at; }
    }
    assert(second > SUBS / 4);   // the second queue was used
    if (with_order) assert(!missed && !unread); else assert(missed && unread);   // without the waits the test must see missed orders
}

static void sides(void) {
    aq_state s = {0};
    assert(aq_begin(&s, 7, 1) == AQ_MAIN);   // nobody has drawn yet
    assert(aq_commit(&s, 7, 1) == aq_point(1));
    assert(aq_begin(&s, 5, 1) == AQ_MAIN); aq_draws(&s, 5); aq_commit(&s, 5, 2);
    assert(aq_begin(&s, 7, 1) == AQ_SECOND && aq_take(&s, AQ_SECOND) == aq_point(1));   // its first work ran on the main queue
    assert(!aq_wait_point(&s, 3, 2, 0));   // signalled by this submission itself
    assert(aq_wait_point(&s, 2, 2, 0) == aq_point(2) && !aq_wait_point(&s, 2, 2, 2) && !aq_wait_point(&s, 0, 2, 0));
    aq_need(&s, AQ_SECOND, aq_point(2)); assert(!aq_wait_point(&s, 2, 2, 0) && aq_take(&s, AQ_SECOND) == aq_point(2) && !aq_wait_point(&s, 2, 2, 0) && !aq_take(&s, AQ_SECOND));
    aq_commit(&s, 7, 3);
    assert(aq_begin(&s, 7, 0) == AQ_MAIN && aq_take(&s, AQ_MAIN) == aq_point(3));   // switched off: back behind its own work
    assert(aq_begin(&s, 0, 1) == AQ_MAIN);   // no guest queue
    for (uint64_t id = 100; id < 100 + 2 * AQ_GUESTS; id++) assert(aq_begin(&s, id, 1) == (s.guests < AQ_GUESTS || s.guest[AQ_GUESTS - 1].id == id ? AQ_SECOND : AQ_MAIN));   // no room: the main queue
    assert(aq_part(&s, AQ_MAIN, 3) == aq_point(3) + 1 && aq_part(&s, AQ_MAIN, 3) == aq_point(3) + 2 && aq_part(&s, AQ_MAIN, 4) == aq_point(4) + 1);
}

/* What the CPU reads from the two events: the last submission up to which all have completed, and what to wait for. */
static void completed(void) {
    static aq_state s; memset(&s, 0, sizeof s); enum { SUBS = 3000 }; static int side[SUBS + 1];
    aq_begin(&s, 1, 1); aq_draws(&s, 1);
    for (uint64_t f = 1; f <= SUBS; f++) {
        side[f] = aq_begin(&s, rnd(2) ? 1 : 2, 1); if (rnd(3) == 0) aq_part(&s, side[f], f - 1); aq_commit(&s, side[f] == AQ_MAIN ? 1 : 2, f);
        uint64_t low = f > 30 ? f - 30 : 0, at[2] = {low + rnd((unsigned)(f - low) + 1), low + rnd((unsigned)(f - low) + 1)};   // all up to at[q] of queue q have completed
        uint64_t reached[2] = {aq_point(at[0]) + rnd(3), aq_point(at[1]) + rnd(3)}, want = low;
        while (want < f && at[side[want + 1]] > want) want++;
        assert(aq_done_at(&s, reached, f, low) == want);
        uint64_t to = low + rnd((unsigned)(f - low) + 1), newest[2] = {0, 0};
        for (uint64_t k = low + 1; k <= to; k++) newest[side[k]] = aq_point(k);
        for (int q = 0; q < 2; q++) assert(aq_up_to(&s, q, to, low) == newest[q]);
    }
}

static void prefix(void) {
    static aq_prefix p; uint64_t next = 1; uint64_t open[64]; int n = 0; uint64_t left = 100000;
    while (left || n) {
        if (left && n < 64 && rnd(2)) { open[n++] = next++; left--; continue; }
        if (!n) continue;
        int k = (int)rnd((unsigned)n); uint64_t f = open[k]; open[k] = open[--n];
        uint64_t lowest = next; for (int i = 0; i < n; i++) if (open[i] < lowest) lowest = open[i];
        assert(aq_complete(&p, f) == lowest - 1);
    }
    for (int i = 0; i < AQ_RING; i++) assert(!p.complete[i]);
}

/* When the second queue works: from the first frame that needs most of its time until the costs' peak has sunk. When it
   rests: when more than one frame in seven or so carries the sign of the driver's slow state, longer each time it comes back
   soon. The 3D's size follows no cost that the second queue lowers first, and none of a slow frame. */
#define FRAME 28.0   /* the time for a frame: one of 27 ms needs the second queue, one of 20 ms does not */
static int slow_until_rest(aq_watch *w, int every) {   // one frame in `every` is slow
    int n = 0;
    for (int slow; ; ) { slow = n++ % every == 0; if (!aq_watch_frame(w, slow ? 52 : 26, 33, 1, FRAME)) return n; assert(n < 200); }
}
static int rest_of(aq_watch *w) { int n = 1; while (!aq_watch_frame(w, 27, 27, 0, FRAME)) n++; return n; }

static void watch(void) {
    assert(!aq_slow_frame(30, 33, FRAME) && !aq_slow_frame(33, 33, FRAME) && !aq_slow_frame(9, 5, FRAME));
    assert(aq_slow_frame(38, 33, FRAME) && aq_slow_frame(75, 78, FRAME));                    // the second: the GPU times grow too
    aq_watch w = {0};
    for (int i = 0; i < 20000; i++) { assert(!aq_holds_size(&w, 20, 20, FRAME)); assert(!aq_watch_frame(&w, 20, 20, 0, FRAME)); }   // time to spare: one queue
    assert(aq_holds_size(&w, 32, 32, FRAME));                                                // too long: the second queue first, then the size
    assert(aq_watch_frame(&w, 32, 32, 0, FRAME));
    for (int i = 0; i < AQ_FRESH; i++) { assert(aq_holds_size(&w, 32, 32, FRAME)); assert(aq_watch_frame(&w, 32, 32, 1, FRAME)); }
    assert(!aq_holds_size(&w, 32, 37, FRAME));
    for (int i = 0; i < 20000; i++) assert(aq_watch_frame(&w, 24, 29, 1, FRAME));            // what it saves does not send it away
    for (int i = 0; i < 20000; i++) assert(aq_watch_frame(&w, 40, 31, 0, FRAME));            // it had no work
    for (int i = 0; i < 20000; i++) { assert(aq_watch_frame(&w, i % 12 ? 26 : 60, 32, 1, FRAME)); assert(aq_holds_size(&w, i % 12 ? 26 : 60, 32, FRAME) == !(i % 12)); }   // single long frames
    for (int length = AQ_REST, k = 0; k < 6; k++, length = length * 2 > AQ_REST_MAX ? AQ_REST_MAX : length * 2) {
        assert(slow_until_rest(&w, 1) <= 6 && w.length == length);
        assert(!aq_holds_size(&w, 40, 33, FRAME));                                           // one queue: the size is what is left
        assert(rest_of(&w) == length);
    }
    for (int i = 0; i < AQ_REST_HELD; i++) assert(aq_watch_frame(&w, 26, 32, 1, FRAME));
    for (int every = 2; every < 6; every++) {                                                // it held for a while: a short rest again
        assert(slow_until_rest(&w, every) < 60 && w.length == AQ_REST << (every - 2)); assert(rest_of(&w) == w.length);
    }
    int n = 0; while (aq_watch_frame(&w, 20, 23, 1, FRAME)) n++;                             // time to spare again
    assert(n > 30 && n < 120);
    for (int i = 0; i < 20000; i++) assert(!aq_watch_frame(&w, 1.0, 0.6, 0, FRAME));         // a loading screen
}

int main(void) {
    sides(); completed(); prefix(); watch();
    for (g_seed = 1; g_seed < 40; ) { uint32_t s = g_seed; random_run(1); g_seed = s; random_run(0); g_seed = s + 1; }
    puts("oot_async_queue: ok"); return 0;
}
