/* Two GPU queues for a game that orders its own queues (Ocarina of Time): the bookkeeping. The Metal part is
   oot_async_queue.inc, the test tests/test_oot_async_queue.c.

   The game has queues of its own for compute work and orders all its queues with timeline events. A guest queue that has
   opened no render pass runs on the second Metal queue, so its work overlaps with the drawing.

   Submissions are replayed and committed one after the other, and numbered (the fence). Each Metal queue has an event whose
   values are points of that queue: fence << 16 when a submission is committed as a whole, (last fence << 16) + k for a part
   of the next one. The points of a queue only rise, and a wait names a point that is committed already, so the two queues
   can never wait for each other. */
#pragma once
#include <stdint.h>
enum { AQ_MAIN, AQ_SECOND };   // the Metal queues
#define AQ_GUESTS 16
#define AQ_RING 4096   // more submissions in flight than there are command allocators
typedef struct { uint64_t id, last; int draws, side; } aq_guest;   // a guest queue, its last submission and where that ran
typedef struct {
    aq_guest guest[AQ_GUESTS]; int guests;
    int side;             // where the submission being encoded runs
    uint8_t ran[AQ_RING]; // by fence: where that submission ran
    uint64_t last[2];     // the last point given to each queue
    uint64_t waited[2];   // the newest point of the other queue that each queue waits for already
    uint64_t need[2];     // the newest point of the other queue that the next commit of each queue must wait for
} aq_state;

static inline uint64_t aq_point(uint64_t fence) { return fence << 16; }
static inline aq_guest *aq_guest_of(aq_state *s, uint64_t id) {
    for (int i = 0; i < s->guests; i++) if (s->guest[i].id == id) return &s->guest[i];
    if (!id || s->guests == AQ_GUESTS) return 0;   // such a queue runs on the main queue
    s->guest[s->guests] = (aq_guest){.id = id}; return &s->guest[s->guests++];
}
/* The next commit on `side` must wait for this point of the other queue. */
static inline void aq_need(aq_state *s, int side, uint64_t point) { if (point > s->need[side]) s->need[side] = point; }
/* A submission of guest queue `id` starts; `on`: the second queue may be used. Before any queue has drawn, nothing tells the
   compute queues from the drawing one, and all run on the main queue. A guest queue that changes sides waits for its own
   earlier work. */
static inline int aq_begin(aq_state *s, uint64_t id, int on) {
    aq_guest *g = aq_guest_of(s, id); int drawn = 0;
    for (int i = 0; i < s->guests; i++) drawn |= s->guest[i].draws;
    s->side = on && g && drawn && !g->draws ? AQ_SECOND : AQ_MAIN;
    if (g && g->last && g->side != s->side) aq_need(s, s->side, aq_point(g->last));
    return s->side;
}
static inline void aq_draws(aq_state *s, uint64_t id) { aq_guest *g = aq_guest_of(s, id); if (g) g->draws = 1; }
/* The submission being encoded waits for an event that submission `fence` signalled: the point to wait for, or 0 when the
   order is given already (completed, the same submission, the same Metal queue, or waited for before). */
static inline uint64_t aq_wait_point(const aq_state *s, uint64_t fence, uint64_t committed, uint64_t done) {
    if (!fence || fence <= done || fence > committed || s->ran[fence % AQ_RING] == s->side) return 0;
    uint64_t p = aq_point(fence); return p > s->waited[s->side] && p > s->need[s->side] ? p : 0;
}
/* The point of `side` that covers what it ran of the submissions up to `fence`, or 0. */
static inline uint64_t aq_up_to(const aq_state *s, int side, uint64_t fence, uint64_t done) {
    for (; fence > done; fence--) if (s->ran[fence % AQ_RING] == side) return aq_point(fence);
    return 0;
}
/* The submission being encoded waits for a sync, which stands for all submissions up to `fence`. */
static inline void aq_sync(aq_state *s, uint64_t fence, uint64_t done) { aq_need(s, s->side, aq_up_to(s, !s->side, fence, done)); }
/* A command buffer outside the submissions goes to `side` and reads memory that submission `writer` writes: the point of the
   other queue to wait for, or 0. The needs of `side` stay for the next submission: one of them can be a point of the
   submission being encoded, which itself waits for this command buffer. */
static inline uint64_t aq_reads(aq_state *s, int side, uint64_t writer, uint64_t committed, uint64_t done) {
    uint64_t p = aq_up_to(s, !side, writer < committed ? writer : committed, done);
    return p > s->waited[side] ? s->waited[side] = p : 0;
}
/* The last submission up to which all have completed; `reached`: the point that each queue has signalled. */
static inline uint64_t aq_done_at(const aq_state *s, const uint64_t reached[2], uint64_t committed, uint64_t done) {
    while (done < committed && reached[s->ran[(done + 1) % AQ_RING]] >= aq_point(done + 1)) done++;
    return done;
}
/* Before a commit on `side`: the point of the other queue to wait for, or 0. */
static inline uint64_t aq_take(aq_state *s, int side) {
    uint64_t p = s->need[side]; s->need[side] = 0;
    if (p <= s->waited[side]) return 0;
    return s->waited[side] = p;
}
/* The point for what `side` was given since the last whole submission, `committed`. */
static inline uint64_t aq_part(aq_state *s, int side, uint64_t committed) {
    uint64_t p = aq_point(committed); if (p < s->last[side]) p = s->last[side];
    return s->last[side] = p + 1;
}
/* The submission is committed as a whole under `fence`: its point. */
static inline uint64_t aq_commit(aq_state *s, uint64_t id, uint64_t fence) {
    aq_guest *g = aq_guest_of(s, id); if (g) { g->last = fence; g->side = s->side; }
    s->ran[fence % AQ_RING] = (uint8_t)s->side; return s->last[s->side] = aq_point(fence);
}

/* Numbers that complete out of order: `done` is the last one up to which all have. */
typedef struct { uint64_t done; uint8_t complete[AQ_RING]; } aq_prefix;
static inline uint64_t aq_complete(aq_prefix *p, uint64_t n) {
    p->complete[n % AQ_RING] = 1;
    while (p->complete[(p->done + 1) % AQ_RING]) p->complete[++p->done % AQ_RING] = 0;
    return p->done;
}
