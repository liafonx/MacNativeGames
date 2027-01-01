#ifndef NVN_PACE_LEAD_H
#define NVN_PACE_LEAD_H
#include <math.h>
#include <stdint.h>

/* When a game held to a frame rate may start its next frame (nvn_mtl.m mtl_link_wait_tick).

   The display shows a picture for `step` refreshes. A frame used to start at least that long after the one before it, so a
   late frame moved every later one back: the pictures waiting for the display, which a late frame uses up, never came
   back, and then every late frame was seen. A frame now starts as soon as its picture is due within `lead` refreshes.
   After a late frame the next ones start early, in the time they normally spend waiting, until the display again has
   pictures in hand. When the display had to keep a picture longer, the turns of all later ones move with it, so what is
   in hand never grows. Pure C: tests/pace_lead_probe.c runs it on made-up frame times. */

#define NVN_LEAD_QUEUE 3   /* pictures under way when a frame starts, at most: the present ring holds five (nvn_mtl.m) */

/* The refreshes from the start of a frame to its picture's turn: the frame's own time and `ms` more, for the drawing and
   for late frames. 0: off. */
static inline unsigned nvn_lead_ticks(double ms, int hz, unsigned step) { return ms > 0 && hz > 0 ? step + (unsigned)ceil(ms * hz / 1000 - 0.01) : 0; }

/* The refresh at which the picture of a frame that starts now has its turn. now: this refresh; took: the refresh that took
   the last picture; before: the pictures of earlier frames that the display has not taken yet. */
static inline uint64_t nvn_lead_turn(uint64_t now, uint64_t took, uint64_t before, unsigned step) { return (took + step > now ? took + step : now) + before * step; }
static inline int nvn_lead_due(uint64_t now, uint64_t took, uint64_t before, unsigned step, unsigned lead) {
    return before <= NVN_LEAD_QUEUE && now + lead >= nvn_lead_turn(now, took, before, step);
}

/* The pictures of earlier frames that the display has not taken: each counts from its present call until the display takes it or
   its present has left it out. called, ran: the presents called, and those that ran; in: the pictures queued when the last of
   those had run; read: the pictures the display took. */
static inline uint64_t nvn_lead_before(uint64_t called, uint64_t ran, uint64_t in, uint64_t read) { return called - ran + in - read; }

/* The picture a refresh takes: the oldest, so that none is left out. With more waiting than a lead can make (the game was
   paced another way until now): the newest, as without a lead. */
static inline uint64_t nvn_lead_ticket(uint64_t read, uint64_t in) { return in - read > NVN_LEAD_QUEUE + 1 ? in : read + 1; }

/* The game's time step for a game that takes one a frame: from the last picture's turn to this one's, in whole refreshes. A frame
   that starts early to make up for a late one is shorter than its picture stays up. In seconds; 0: one of the two had no turn. */
static inline double nvn_lead_step(double last, double turn, int hz) {
    const double n = last > 0 && turn > 0 && hz > 0 ? floor((turn - last) * hz + 0.5) : 0;
    return n > 0 ? n / hz : 0;
}

/* The display link's callback found no picture: whether one is due at the target tts, so that it is worth a wait (nvn_mtl.m late_take).
   shown: the target of the last picture; ticks: the refreshes it stays up. A game that has brought none for a while (a load, a
   pause) is not waited for. */
#define NVN_LATE_TAKE_MARGIN 0.001   /* s before the link's deadline: the copy into the drawable */
static inline int nvn_late_take_due(double tts, double shown, int ticks, double tick) {
    const double due = shown + ticks * tick - 0.001;
    return ticks > 0 && tts >= due && tts < due + 0.1;
}
/* The refreshes from the last callback's target to this one's: one, or more after a callback that waited. */
static inline uint64_t nvn_link_refreshes(double last, double tts, int hz) {
    const double n = last > 0 && hz > 0 ? (tts - last) * hz : 1;
    return n > 1.5 && n < 12.5 ? (uint64_t)(n + 0.5) : 1;
}

/* The clock for the game's time step. The game moves everything by the time a frame takes; the player sees each picture for
   the time the display keeps it. So the clock steps from turn to turn: a late frame that the pictures in hand covered makes
   no jump, and one that was seen counts in full. turn: this frame's turn in seconds (0: its start was not paced by a lead);
   now: ns. Returns ns, never back. */
typedef struct { uint64_t clock, last; double turn; } nvn_lead_clock;
static inline uint64_t nvn_lead_clock_at(nvn_lead_clock *c, uint64_t now, double turn) {
    if (c->last) c->clock += turn > 0 && c->turn > 0 ? (turn > c->turn ? (uint64_t)((turn - c->turn) * 1e9) : 0) : now - c->last;
    else c->clock = now;
    c->last = now; c->turn = turn;
    return c->clock;
}
#endif
