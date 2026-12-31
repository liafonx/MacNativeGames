/* Ocarina of Time on the Mac: the 3D picture of the resolution row's screen-size entry. It has the canvas's size while the
   GPU has the time for that, and down to 80 % of its width and height while a frame would take longer than the frame lock
   gives it (game_patches_ns2.c; tests/test_oot_drs.c runs it against a simulated GPU).

   Every present brings the newest finished frame's GPU cost (gpu_cost.h). A frame's cost is a fixed part plus a part that
   goes with the 3D's pixels, so the cost at another size can be estimated from it:
   - too long: the picture is a frame or two behind the game, which covers a few long frames. What frames take beyond the
     limit adds up and shorter frames pay it back; at OOT_DRS_DEBT the 3D goes down at once to the size whose estimate
     fits. One long frame alone (a new shader, a loaded texture) does not get there.
   - room: when the estimate of a larger size has fitted for a while, the 3D goes up to it. When that has to be taken back
     soon after, the next step up waits twice as long.
   The frames right after a change were still drawn at the former size and do not count. */
#pragma once

enum {
    OOT_DRS_FULL = 20,        /* sizes are counted in steps of 5 % of the canvas's width and height: 20 is the canvas, */
    OOT_DRS_LEAST = 16,       /* 16 the smallest 3D picture */
    OOT_DRS_SETTLE = 4,       /* frames after a change that do not count */
    OOT_DRS_CALM = 30, OOT_DRS_CALM_MAX = 480,   /* frames with room before a step up, at first and at most */
    OOT_DRS_SOON = 180,       /* a step down within this many frames of a step up takes it back */
};
#define OOT_DRS_LIMIT 0.985   /* a steady cost up to this part of the target keeps the frame rate (measured at 0.966) */
#define OOT_DRS_FITS 0.955    /* a new size's estimate stays under this part */
#define OOT_DRS_DEBT 4.0      /* ms beyond the limit, at most OOT_DRS_DEBT / 2 from one frame */
#define OOT_DRS_ENLARGE 1.0   /* ms that filling the canvas costs at every size below it */

typedef struct {
    double last;              /* the newest cost taken: the same number again is the same frame */
    double mean, debt;        /* ms: the mean of the last few frames; the time owed */
    int least, size;          /* steps */
    int settle, calm;
    int need, since_up;
} OotDrs;

static inline void oot_drs_begin(OotDrs *d, int least) {
    *d = (OotDrs){.least = least < OOT_DRS_LEAST ? OOT_DRS_LEAST : least > OOT_DRS_FULL ? OOT_DRS_FULL : least,
                  .size = OOT_DRS_FULL, .settle = OOT_DRS_SETTLE, .need = OOT_DRS_CALM, .since_up = OOT_DRS_SOON};
}
/* The estimate of a frame's cost at size `to`, when `share` of its cost at size `from` goes with the pixels. */
static inline double oot_drs_estimate(double ms, double share, int from, int to) {
    double r = (double)to / from;
    ms -= from < OOT_DRS_FULL ? OOT_DRS_ENLARGE : 0;
    return ms * (1 + share * (r * r - 1)) + (to < OOT_DRS_FULL ? OOT_DRS_ENLARGE : 0);
}
/* Takes a finished frame's GPU cost; the new size, or 0 when it stays. The two shares err on the safe side of the measured
   one (0.65 at a river that fills the picture): a step up is expected to cost more, a step down to gain less. */
static inline int oot_drs_frame(OotDrs *d, double ms, double target) {
    if (!(ms > 0) || ms == d->last) return 0;
    d->last = ms;
    if (d->since_up < OOT_DRS_SOON) d->since_up++;
    if (d->settle) { d->settle--; return 0; }
    double most = 2 * target, over = ms - OOT_DRS_LIMIT * target;
    if (ms > most) ms = most;
    d->mean = d->mean > 0 ? d->mean + (ms - d->mean) / 4 : ms;
    d->debt += over > OOT_DRS_DEBT / 2 ? OOT_DRS_DEBT / 2 : over;
    if (d->debt < 0) d->debt = 0;
    int to = d->size;
    if (d->debt >= OOT_DRS_DEBT) {
        d->calm = 0;
        if (d->size <= d->least) { d->debt = OOT_DRS_DEBT; return 0; }
        do to--; while (to > d->least && oot_drs_estimate(d->mean, 0.58, d->size, to) > OOT_DRS_FITS * target);
        if (d->since_up < OOT_DRS_SOON) d->need = d->need * 2 > OOT_DRS_CALM_MAX ? OOT_DRS_CALM_MAX : d->need * 2;
    } else {
        while (to < OOT_DRS_FULL && oot_drs_estimate(d->mean, 0.72, d->size, to + 1) <= OOT_DRS_FITS * target) to++;
        if (to == d->size) { d->calm = d->calm > 2 ? d->calm - 2 : 0; return 0; }
        if (++d->calm < d->need) return 0;
        if (d->since_up >= OOT_DRS_SOON) d->need = OOT_DRS_CALM;   /* the last step up held */
        d->since_up = 0;
    }
    d->size = to; d->debt = d->mean = 0; d->calm = 0; d->settle = OOT_DRS_SETTLE;
    return to;
}

/* The canvas's width or height at a size in steps, as the game makes it: it divides the canvas by 1 / scale, rounded down to
   a multiple of 1/40, and rounds the pixels up. */
static inline unsigned oot_drs_pixels(unsigned canvas, int size) {
    unsigned n = 40u * OOT_DRS_FULL / (unsigned)size;
    return (canvas * 40 + n - 1) / n;
}
/* The size at 100 % of a render target that the game made for a smaller 3D picture: the canvas (cw x ch) or its half,
   quarter, eighth or sixteenth, both sides at one scale and rounded to whole pixels. 0 for any other texture. */
static inline int oot_drs_full_size(unsigned cw, unsigned ch, unsigned w, unsigned h, unsigned *fw, unsigned *fh) {
    for (unsigned k = 1; k <= 16; k *= 2) {
        long W = (cw + k - 1) / k, H = (ch + k - 1) / k, skew = (long)w * H - (long)h * W;
        if (w >= W || h >= H || (w + 1) * OOT_DRS_FULL < W * OOT_DRS_LEAST || skew > W + H || skew < -(W + H)) continue;
        *fw = (unsigned)W; *fh = (unsigned)H;
        return 1;
    }
    return 0;
}
