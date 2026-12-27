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
   frame, and a frame takes 50 to 90 ms in place of 33. It ends as soon as all work runs on one queue. So the second queue
   works only while the frames need most of the time that the frame lock gives them. The sign of the slow state is a frame
   whose GPU cost (gpu_cost.h: with what the driver does between two command buffers) reaches the sum of its command buffers'
   GPU times: 0.76 to 0.92 of it while the queues overlap, 0.93 to 2.4 in the slow state. Then the second queue rests, twice
   as long each time when the state comes back soon. */
enum { AQ_SLOW_FRAMES = 6, AQ_REST = 1800, AQ_REST_MAX = 28800, AQ_REST_HELD = 1800 };   // frames
#define AQ_WATCH_LEAST 10.0   /* ms of GPU work; loading screens stay below */
#define AQ_SLOW_PART 0.95     /* of the sum of the GPU times */
#define AQ_NEED 0.9           /* of the time for a frame: a mean cost above it brings the second queue in, */
#define AQ_SPARE 0.8          /* one below this part sends it away */
typedef struct { int slow, rest, length, held, need; double mean; } aq_watch;
/* A finished frame: its GPU cost and the sum of its GPU times, whether the second queue had work, and the time for a frame
   (all in ms); 1: the second queue is to be used. */
static inline int aq_watch_frame(aq_watch *w, double cost, double sum, int used, double target) {
    w->mean += ((cost < 2 * target ? cost : 2 * target) - w->mean) / 16;
    if (w->mean > AQ_NEED * target) w->need = 1; else if (w->mean < AQ_SPARE * target) w->need = 0;
    if (w->rest) return !--w->rest && w->need;
    if (used && w->held < AQ_REST_HELD) w->held++;
    if (used && sum > AQ_WATCH_LEAST && cost > AQ_SLOW_PART * sum) w->slow++; else if (w->slow) w->slow--;
    if (w->slow < AQ_SLOW_FRAMES) return w->need;
    w->length = !w->length || w->held >= AQ_REST_HELD ? AQ_REST : w->length * 2 > AQ_REST_MAX ? AQ_REST_MAX : w->length * 2;
    w->rest = w->length; w->slow = w->held = 0; return 0;
}

/* Numbers that complete out of order: `done` is the last one up to which all have. */
typedef struct { uint64_t done; uint8_t complete[AQ_RING]; } aq_prefix;
static inline uint64_t aq_complete(aq_prefix *p, uint64_t n) {
    p->complete[n % AQ_RING] = 1;
    while (p->complete[(p->done + 1) % AQ_RING]) p->complete[++p->done % AQ_RING] = 0;
    return p->done;
}
