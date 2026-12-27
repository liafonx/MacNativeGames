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

/* The second queue saves 1.5 to 2.2 ms a frame, but the driver can fall into a slow state with it when the Mac is short of
   memory: it gives its shader stacks back whenever a queue runs empty and fetches them again at the next commit, 1.2 GB a
   frame, and every frame, or one in three to five, takes 45 to 140 ms. It ends as soon as all work runs on one queue. So
   - the second queue works only while the frames need most of the time that the frame lock gives them. The first such frame
     brings it in, before the 3D gets smaller (aq_holds_size);
   - in the slow state it rests, twice as long when the state comes back within AQ_REST_HELD frames of use. The sign is a frame that costs more
     than all its command buffers' GPU times together (gpu_cost.h: the cost has what the driver does between two of them), or
     nearly as much and far more than there is time for: at most one frame in 100 at 97 places, 99 in 100 in the slow state. */
enum { AQ_REST = 5400, AQ_REST_MAX = 43200, AQ_REST_HELD = 9000, AQ_FRESH = 4 };   // frames
#define AQ_WATCH_LEAST 10.0   /* ms of GPU work; loading screens stay below */
#define AQ_SLOW_SHARE 0.15    /* of the last 32 frames or so */
#define AQ_NEED 0.9           /* of the time for a frame: a cost above it brings the second queue in; */
#define AQ_SPARE 0.8          /* it goes when the costs' peak, which sinks in 2 to 6 seconds, gets below this part. */
#define AQ_PEAK 1.2           /* A longer frame counts as this much. */
typedef struct { int rest, length, held, need, used, fresh; double peak, slow; } aq_watch;
static inline int aq_slow_frame(double cost, double sum, double target) {
    return sum > AQ_WATCH_LEAST && (cost > 1.1 * sum || (cost > 0.95 * sum && cost > 1.5 * target));
}
/* A finished frame: its GPU cost and the sum of its GPU times, whether the second queue had work, and the time for a frame
   (all in ms); 1: the second queue is to be used. */
static inline int aq_watch_frame(aq_watch *w, double cost, double sum, int used, double target) {
    double c = cost < AQ_PEAK * target ? cost : AQ_PEAK * target; int before = w->need && !w->rest;
    w->peak = c > w->peak ? c : w->peak + (c - w->peak) / 64; w->used = used;
    if (w->peak > AQ_NEED * target) w->need = 1; else if (w->peak < AQ_SPARE * target) w->need = 0;
    if (w->rest) w->rest--;
    else {
        if (used && w->held < AQ_REST_HELD) w->held++;
        w->slow += ((used && aq_slow_frame(cost, sum, target)) - w->slow) / 32;
        if (w->slow > AQ_SLOW_SHARE) {
            w->length = !w->length || w->held >= AQ_REST_HELD ? AQ_REST : w->length * 2 > AQ_REST_MAX ? AQ_REST_MAX : w->length * 2;
            w->rest = w->length; w->slow = 0; w->held = 0;
        }
    }
    int on = w->need && !w->rest;
    if (on && !before) w->fresh = AQ_FRESH; else if (w->fresh) w->fresh--;
    return on;
}
/* 1: the 3D's size does not follow this frame's cost. The second queue lowers it first (it is about to come in, or its first
   frames are not finished), or the frame carries the sign of the slow state. */
static inline int aq_holds_size(const aq_watch *w, double cost, double sum, double target) {
    if (w->rest) return 0;
    return w->fresh || (!w->need && cost > AQ_NEED * target) || (w->used && aq_slow_frame(cost, sum, target));
}

/* Numbers that complete out of order: `done` is the last one up to which all have. */
typedef struct { uint64_t done; uint8_t complete[AQ_RING]; } aq_prefix;
static inline uint64_t aq_complete(aq_prefix *p, uint64_t n) {
    p->complete[n % AQ_RING] = 1;
    while (p->complete[(p->done + 1) % AQ_RING]) p->complete[++p->done % AQ_RING] = 0;
    return p->done;
}
