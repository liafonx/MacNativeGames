/* Ocarina of Time's 3D size that follows the GPU time (games/oot/runtime/oot_drs.h) against a simulated GPU: a frame costs a
   fixed part plus a part that goes with the 3D's pixels, a new size shows in the costs a few presents later, and the costs
   vary from frame to frame. Run from the repository root (make check-c). */
#include "../games/oot/runtime/oot_drs.h"
#include <stdint.h>
#include <stdio.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

enum { DELAY = 3 };   /* presents until a frame drawn at a new size is the newest finished one */
static const double TARGET = 1000.0 / 60;
static uint32_t seed;
static double noise(double part) { seed = seed * 1664525u + 1013904223u; return 1 + part * ((double)(seed >> 8) / (1 << 23) - 1); }

typedef struct { OotDrs d; int drawn[DELAY + 1]; int changes, ups, lowest, highest; double sum; int n, late; } Sim;
static void sim_begin(Sim *s, unsigned canvas_h) {
    *s = (Sim){0}; oot_drs_begin(&s->d, canvas_h);
    for (int i = 0; i <= DELAY; i++) s->drawn[i] = s->d.size;
}
static void sim_clear(Sim *s) { s->changes = s->ups = s->n = s->late = 0; s->sum = 0; s->lowest = OOT_DRS_FULL; s->highest = 0; }
/* fixed: ms whatever the size; pixels: ms at the canvas's size */
static double cost(double fixed, double pixels, int size) { double r = (double)size / OOT_DRS_FULL; return fixed + pixels * r * r; }
static void sim_run(Sim *s, int frames, double fixed, double pixels, double part) {
    for (int f = 0; f < frames; f++) {
        double ms = cost(fixed, pixels, s->drawn[0]) * noise(part);
        for (int i = 0; i < DELAY; i++) s->drawn[i] = s->drawn[i + 1];
        int before = s->d.size, to = oot_drs_frame(&s->d, ms, TARGET);
        if (to) { s->changes++; if (to > before) s->ups++; s->drawn[DELAY] = to; }
        if (s->d.size < s->lowest) s->lowest = s->d.size;
        if (s->d.size > s->highest) s->highest = s->d.size;
        s->sum += ms; s->n++; if (ms > TARGET) s->late++;
    }
}

int main(void) {
    Sim s;
    CHECK(oot_drs_smallest(1944) == 6 && oot_drs_smallest(1080) == 10 && oot_drs_smallest(720) == 15 && oot_drs_smallest(500) == OOT_DRS_FULL,
          "smallest sizes: %d %d %d %d", oot_drs_smallest(1944), oot_drs_smallest(1080), oot_drs_smallest(720), oot_drs_smallest(500));

    /* steady scenes, from light to one that no size holds: the mean cost ends under the target (or at the smallest size), near
       the largest size that fits, and the size comes to rest */
    for (int light = 0; light <= 60; light += 4) {
        double pixels = 6 + light;
        seed = 7 + (uint32_t)light; sim_begin(&s, 1944);
        sim_run(&s, 1800, 3, pixels, 0.05);          /* 30 s to find it */
        sim_clear(&s); sim_run(&s, 3600, 3, pixels, 0.05);
        int fits = OOT_DRS_FULL; while (fits > s.d.smallest && cost(3, pixels, fits) > 0.98 * TARGET) fits--;
        double mean = s.sum / s.n;
        CHECK(mean <= TARGET || s.highest == s.d.smallest, "pixels %.0f ms: mean %.1f ms at sizes %d..%d", pixels, mean, s.lowest, s.highest);
        CHECK(s.highest <= fits + 1 && s.lowest >= fits - 3, "pixels %.0f ms: sizes %d..%d where %d fits", pixels, s.lowest, s.highest, fits);
        CHECK(s.changes <= 16, "pixels %.0f ms: %d changes in a minute at rest", pixels, s.changes);
    }

    /* a scene twice as heavy: down within 15 frames, and after one more change at most the costs fit */
    seed = 3; sim_begin(&s, 1944); sim_run(&s, 1800, 3, 20, 0.03);
    sim_clear(&s); sim_run(&s, 15, 4, 44, 0.03);
    CHECK(s.changes >= 1 && s.ups == 0, "a heavy scene: %d changes, %d up, in 15 frames", s.changes, s.ups);
    sim_run(&s, 30, 4, 44, 0.03); sim_clear(&s); sim_run(&s, 300, 4, 44, 0.03);
    CHECK(s.sum / s.n <= TARGET, "a heavy scene: mean %.1f ms after 45 frames", s.sum / s.n);
    CHECK(s.lowest >= 8, "a heavy scene: size %d where 10 fits", s.lowest);   /* costs of the former size taken for the new one's take it further down */

    /* and light again: back near the size before within 8 s */
    sim_run(&s, 480, 3, 20, 0.03);
    CHECK(s.d.size >= 14, "light again: size %d after 8 s", s.d.size);

    /* a cutscene that cuts between a light and a heavy view every second: the size does not follow every cut */
    seed = 9; sim_begin(&s, 1944);
    for (int k = 0; k < 20; k++) { sim_run(&s, 60, 3, 16, 0.02); sim_run(&s, 60, 4, 30, 0.02); }
    sim_clear(&s);
    for (int k = 0; k < 20; k++) { sim_run(&s, 60, 3, 16, 0.02); sim_run(&s, 60, 4, 30, 0.02); }
    CHECK(s.changes <= 10, "cuts every second: %d changes in 40 s", s.changes);

    /* one long frame a second (a new shader) in a scene with room to spare never takes the size down */
    seed = 5; sim_begin(&s, 1944); sim_run(&s, 1800, 3, 8, 0.02);
    CHECK(s.d.size == OOT_DRS_FULL, "a light scene: size %d", s.d.size);
    sim_clear(&s);
    for (int k = 0; k < 20; k++) { sim_run(&s, 59, 3, 8, 0.02); sim_run(&s, 1, 60, 8, 0); }
    CHECK(s.changes == 0, "single long frames: %d changes", s.changes);

    /* the same measurement again (no frame finished since the last present) counts once; no measurement counts not at all */
    oot_drs_begin(&s.d, 1944);
    int size = s.d.size;
    for (int k = 0; k < 500; k++) CHECK(!oot_drs_frame(&s.d, 40.0, TARGET) && !oot_drs_frame(&s.d, -1, TARGET), "a repeated measurement moved the size");
    CHECK(s.d.size == size, "a repeated measurement: size %d", s.d.size);

    /* a canvas whose smallest size is the canvas never changes */
    sim_begin(&s, 540); sim_clear(&s); sim_run(&s, 600, 3, 60, 0.05); sim_run(&s, 600, 1, 2, 0.05);
    CHECK(s.changes == 0 && s.d.size == OOT_DRS_FULL, "a 540-line canvas: %d changes, size %d", s.changes, s.d.size);

    if (fails) return 1;
    puts("test_oot_drs: ok");
    return 0;
}
