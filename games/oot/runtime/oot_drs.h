/* Ocarina of Time on the Mac: the size of the 3D picture follows the GPU time (the resolution row's screen-size entry,
   game_patches_ns2.c; tests/test_oot_drs.c runs it against a simulated GPU).

   Every present brings the newest finished frame's GPU cost (gpu_cost.h). A frame's cost is a fixed part plus a part that
   goes with the 3D's pixels, so the cost at another size can be estimated from it:
   - too long: frames over the target add up, frames under it take away; at OOT_DRS_LONG the 3D goes down at once to the
     size whose estimate fits. One long frame alone (a new shader, a loaded texture) does not get there.
   - room: when the estimate one step up has fitted for a while, the 3D goes one step up. When a step up has to be taken
     back soon after, the next one waits twice as long.
   The frames right after a change were still drawn at the former size and do not count. */
#pragma once

enum {
    OOT_DRS_FULL = 20,        /* sizes are counted in steps of 5 % of the canvas's width and height: 20 is the canvas */
    OOT_DRS_LINES = 540,      /* the smallest 3D picture, in lines, */
    OOT_DRS_SMALLEST = 6,     /* and in steps */
    OOT_DRS_SETTLE = 5,       /* frames after a change that do not count */
    OOT_DRS_LONG = 4,         /* the sum of long frames that takes the 3D down */
    OOT_DRS_CALM = 30, OOT_DRS_CALM_MAX = 480,   /* frames with room before a step up, at first and at most */
    OOT_DRS_SOON = 180,       /* a step down within this many frames of a step up takes it back */
};

typedef struct {
    double last;              /* the newest cost taken: the same number again is the same frame */
    int smallest, size;       /* steps */
    int settle, over, calm;
    int need, since_up;
} OotDrs;

static inline int oot_drs_smallest(unsigned canvas_h) {
    int s = canvas_h ? (int)((OOT_DRS_LINES * (unsigned)OOT_DRS_FULL + canvas_h - 1) / canvas_h) : OOT_DRS_FULL;
    return s < OOT_DRS_SMALLEST ? OOT_DRS_SMALLEST : s > OOT_DRS_FULL ? OOT_DRS_FULL : s;
}
static inline void oot_drs_begin(OotDrs *d, unsigned canvas_h) {
    *d = (OotDrs){.smallest = oot_drs_smallest(canvas_h), .need = OOT_DRS_CALM, .since_up = OOT_DRS_SOON};
    d->size = (d->smallest + OOT_DRS_FULL) / 2;
    d->settle = OOT_DRS_SETTLE;
}
/* The estimate of a frame's cost at size `to`, when `share` of its cost at size `from` goes with the pixels. */
static inline double oot_drs_estimate(double ms, double share, int from, int to) {
    double r = (double)to / from;
    return ms * (1 - share + share * r * r);
}
/* Takes a finished frame's GPU cost; the new size, or 0 when it stays. The two shares err on the safe side of the measured
   ones: a step up is expected to cost more, a step down to gain less. */
static inline int oot_drs_frame(OotDrs *d, double ms, double target) {
    if (!(ms > 0) || ms == d->last) return 0;
    d->last = ms;
    if (d->since_up < OOT_DRS_SOON) d->since_up++;
    if (d->settle) { d->settle--; return 0; }
    int to = d->size;
    if (ms > 0.98 * target) {
        d->calm = d->calm > 2 ? d->calm - 2 : 0;
        d->over += ms > 1.15 * target ? 2 : 1;
        if (d->over < OOT_DRS_LONG || d->size <= d->smallest) return 0;
        do to--; while (to > d->smallest && oot_drs_estimate(ms, 0.75, d->size, to) > 0.95 * target);
        if (d->since_up < OOT_DRS_SOON) d->need = d->need * 2 > OOT_DRS_CALM_MAX ? OOT_DRS_CALM_MAX : d->need * 2;
    } else {
        if (d->over) d->over--;
        if (d->size >= OOT_DRS_FULL) return 0;
        if (oot_drs_estimate(ms, 0.85, d->size, d->size + 1) > 0.93 * target) { d->calm = d->calm > 2 ? d->calm - 2 : 0; return 0; }
        if (++d->calm < d->need) return 0;
        if (d->since_up >= OOT_DRS_SOON) d->need = OOT_DRS_CALM;   /* the last step up held */
        to++; d->since_up = 0;
    }
    d->size = to; d->over = d->calm = 0; d->settle = OOT_DRS_SETTLE;
    return to;
}
