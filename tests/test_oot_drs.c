/* Ocarina of Time's 3D size that follows the GPU time (games/oot/runtime/oot_drs.h) against a simulated GPU: a frame costs a
   fixed part plus a part that goes with the 3D's pixels, and filling the canvas from a smaller 3D; a new size shows in the
   costs a few presents later, and the costs vary from frame to frame. Run from the repository root (make check-c). */
#include "../games/oot/runtime/oot_drs.h"
#include <stdint.h>
#include <stdio.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

enum { DELAY = 3 };   /* presents until a frame drawn at a new size is the newest finished one */
static const double TARGET = 1000.0 / 30;
static uint32_t seed;
static double noise(double part) { seed = seed * 1664525u + 1013904223u; return 1 + part * ((double)(seed >> 8) / (1 << 23) - 1); }

typedef struct { OotDrs d; int drawn[DELAY + 1]; int changes, ups, lowest, highest; double sum; int n; } Sim;
static void sim_clear(Sim *s) { s->changes = s->ups = s->n = 0; s->sum = 0; s->lowest = OOT_DRS_FULL; s->highest = 0; }
static void sim_begin(Sim *s, int least) {
    *s = (Sim){0}; oot_drs_begin(&s->d, least); sim_clear(s);
    for (int i = 0; i <= DELAY; i++) s->drawn[i] = s->d.size;
}
/* fixed: ms whatever the size; pixels: ms at the canvas's size */
static double cost(double fixed, double pixels, int size) { double r = (double)size / OOT_DRS_FULL; return fixed + pixels * r * r + (size < OOT_DRS_FULL ? 1.15 : 0.25); }
static void sim_run(Sim *s, int frames, double fixed, double pixels, double part) {
    for (int f = 0; f < frames; f++) {
        double ms = cost(fixed, pixels, s->drawn[0]) * noise(part);
        for (int i = 0; i < DELAY; i++) s->drawn[i] = s->drawn[i + 1];
        int before = s->d.size, to = oot_drs_frame(&s->d, ms, TARGET);
        if (to) { s->changes++; if (to > before) s->ups++; s->drawn[DELAY] = to; }
        if (s->d.size < s->lowest) s->lowest = s->d.size;
        if (s->d.size > s->highest) s->highest = s->d.size;
        s->sum += ms; s->n++;
    }
}

int main(void) {
    Sim s;
    sim_begin(&s, OOT_DRS_LEAST);
    CHECK(s.d.size == OOT_DRS_FULL, "the start: size %d", s.d.size);

    /* steady scenes, from light to one that no size holds: the mean cost ends under the target (or at the smallest size), at
       the largest size that fits or one or two steps below it, and the size comes to rest */
    for (int heavy = 0; heavy <= 48; heavy += 2) {
        double pixels = 12 + heavy, fixed = 6 + heavy / 8.0;
        seed = 7 + (uint32_t)heavy; sim_begin(&s, OOT_DRS_LEAST);
        sim_run(&s, 900, fixed, pixels, 0.04);          /* 30 s to find it */
        sim_clear(&s); sim_run(&s, 1800, fixed, pixels, 0.04);
        int fits = OOT_DRS_FULL; while (fits > OOT_DRS_LEAST && cost(fixed, pixels, fits) > OOT_DRS_LIMIT * TARGET) fits--;
        double mean = s.sum / s.n;
        CHECK(mean <= 0.99 * TARGET || s.highest == OOT_DRS_LEAST, "%.0f + %.0f ms: mean %.1f ms at sizes %d..%d", fixed, pixels, mean, s.lowest, s.highest);
        CHECK(s.highest <= fits + 1 && s.lowest >= fits - 2, "%.0f + %.0f ms: sizes %d..%d where %d fits", fixed, pixels, s.lowest, s.highest, fits);
        CHECK(s.changes <= 8, "%.0f + %.0f ms: %d changes in a minute at rest", fixed, pixels, s.changes);
    }

    /* a scene that no longer fits: down within 10 frames, and after one more change at most the costs fit */
    seed = 3; sim_begin(&s, OOT_DRS_LEAST); sim_run(&s, 300, 7, 18, 0.03);
    CHECK(s.d.size == OOT_DRS_FULL && !s.changes, "a scene that fits: size %d", s.d.size);
    sim_clear(&s); sim_run(&s, 10, 9, 27, 0.03);
    CHECK(s.changes >= 1 && s.ups == 0, "a heavy scene: %d changes, %d up, in 10 frames", s.changes, s.ups);
    sim_run(&s, 30, 9, 27, 0.03); sim_clear(&s); sim_run(&s, 300, 9, 27, 0.03);
    CHECK(s.sum / s.n <= OOT_DRS_LIMIT * TARGET, "a heavy scene: mean %.1f ms after 40 frames", s.sum / s.n);
    CHECK(s.lowest >= 17, "a heavy scene: size %d where 18 fits", s.lowest);

    /* and light again: back at the canvas's size within 2 s */
    sim_run(&s, 60, 7, 18, 0.03);
    CHECK(s.d.size == OOT_DRS_FULL, "light again: size %d after 2 s", s.d.size);

    /* a cutscene that cuts between a light and a heavy view every second: the size does not follow every cut */
    seed = 9; sim_begin(&s, OOT_DRS_LEAST);
    for (int k = 0; k < 20; k++) { sim_run(&s, 30, 6, 18, 0.02); sim_run(&s, 30, 9, 30, 0.02); }
    sim_clear(&s);
    for (int k = 0; k < 20; k++) { sim_run(&s, 30, 6, 18, 0.02); sim_run(&s, 30, 9, 30, 0.02); }
    CHECK(s.changes <= 10, "cuts every second: %d changes in 40 s", s.changes);

    /* one long frame a second (a new shader) in a scene with room to spare never takes the size down */
    seed = 5; sim_begin(&s, OOT_DRS_LEAST);
    for (int k = 0; k < 20; k++) { sim_run(&s, 29, 7, 18, 0.02); sim_run(&s, 1, 120, 18, 0); }
    CHECK(s.changes == 0, "single long frames: %d changes", s.changes);

    /* the same measurement again (no frame finished since the last present) counts once; no measurement counts not at all */
    oot_drs_begin(&s.d, OOT_DRS_LEAST);
    for (int k = 0; k < 500; k++) CHECK(!oot_drs_frame(&s.d, 60.0, TARGET) && !oot_drs_frame(&s.d, -1, TARGET), "a repeated measurement moved the size");

    /* 100 % as the smallest size: always the canvas */
    sim_begin(&s, OOT_DRS_FULL); sim_run(&s, 600, 9, 60, 0.05); sim_run(&s, 600, 1, 2, 0.05);
    CHECK(s.changes == 0 && s.d.size == OOT_DRS_FULL, "no smaller size allowed: %d changes, size %d", s.changes, s.d.size);

    /* the targets of a 3D picture at 95 and 80 % (the sizes the game asked for on a 3456x1944 canvas), and textures of others */
    static const struct { unsigned w, h, fw, fh; } t[] = {
        {3292, 1852, 3456, 1944}, {1646, 926, 1728, 972}, {823, 463, 864, 486}, {206, 116, 216, 122},
        {2765, 1556, 3456, 1944}, {1382, 778, 1728, 972}, {692, 389, 864, 486}, {691, 389, 864, 486}, {173, 98, 216, 122},
        {3456, 1944, 0, 0}, {1728, 972, 0, 0}, {864, 486, 0, 0}, {1600, 1600, 0, 0}, {1000, 1000, 0, 0}, {2560, 1440, 0, 0}, {341, 341, 0, 0}, {260, 260, 0, 0}, {56, 32, 0, 0}, {8, 8, 0, 0}, {1, 1, 0, 0}};
    for (unsigned i = 0; i < sizeof t / sizeof *t; i++) {
        unsigned w = 0, h = 0; int ok = oot_drs_full_size(3456, 1944, t[i].w, t[i].h, &w, &h);
        CHECK(ok == (t[i].fw != 0) && w == t[i].fw && h == t[i].fh, "%ux%u: %d, %ux%u", t[i].w, t[i].h, ok, w, h);
    }

    /* the picture's size at every step below the canvas, as the game made it in a run at 3456x1944 */
    static const unsigned made[][3] = {{19, 3292, 1852}, {18, 3142, 1768}, {17, 2942, 1655}, {16, 2765, 1556}};
    for (unsigned i = 0; i < sizeof made / sizeof *made; i++)
        CHECK(oot_drs_pixels(3456, (int)made[i][0]) == made[i][1] && oot_drs_pixels(1944, (int)made[i][0]) == made[i][2], "a size differs from the game's");
    CHECK(oot_drs_pixels(3456, OOT_DRS_FULL) == 3456, "the canvas's own size");

    if (fails) return 1;
    puts("test_oot_drs: ok");
    return 0;
}
