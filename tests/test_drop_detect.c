/* The fps-drop detector of games/totk/runtime/drop_detect.h on per-second traces. Run from the repository root
   (make check-c). */
#include "../games/totk/runtime/drop_detect.h"
#include <stdio.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

typedef struct { int starts, grows, ends, counted; int64_t first, last, start_t; double base; } result;

static dd_state st;
static int64_t now;
static result res;

static void reset(double cap) { dd_init(&st, 0.85, cap, 500); now = 0; memset(&res, 0, sizeof res); }
static void feed(int n, double fps, double draws, int held) {
    for (int i = 0; i < n; i++, now++) {
        dd_sec x = {fps, draws, held};
        int e = dd_step(&st, now, &x, NULL, NULL);
        if (e == DD_START) { res.starts++; res.first = st.first; res.last = st.last; res.start_t = now; res.base = st.drop_base; res.counted = (int)(st.last - st.first + 1); }
        if (e == DD_GROW) { res.grows++; CHECK(st.grow_from == res.last + 1, "grow_from %lld after last %lld", (long long)st.grow_from, (long long)res.last); res.counted += (int)(st.last - st.grow_from + 1); res.last = st.last; }
        if (e == DD_END) { res.ends++; res.first = st.first; res.last = st.last; CHECK(res.counted == (int)(st.last - st.first + 1), "counted %d seconds of %lld", res.counted, (long long)(st.last - st.first + 1)); }
    }
}

int main(void) {
    /* steady fps: no drop, base 60 */
    reset(55); feed(200, 60, 1500, 0);
    CHECK(res.starts == 0, "steady: %d starts", res.starts);
    CHECK(dd_base(&st) == 60, "steady base %.1f", dd_base(&st));

    /* no base before DD_BASE_MIN eligible seconds: a dip at the start is not judged */
    reset(55); feed(10, 60, 1500, 0); feed(5, 30, 1500, 0);
    CHECK(res.starts == 0, "early dip: %d starts", res.starts);

    /* a 2 s dip at 50 fps (dynamic resolution recovers): no drop */
    reset(55); feed(60, 60, 1500, 0); feed(2, 50, 1500, 0); feed(30, 60, 1500, 0);
    CHECK(res.starts == 0, "2 s dip: %d starts", res.starts);

    /* a 3 s dip: one drop of exactly those seconds */
    reset(55); feed(60, 60, 1500, 0); feed(3, 45, 1500, 0); feed(10, 60, 1500, 0);
    CHECK(res.starts == 1 && res.ends == 1, "3 s dip: %d starts %d ends", res.starts, res.ends);
    CHECK(res.first == 60 && res.last == 62 && res.start_t == 62, "3 s dip: %lld..%lld start at %lld", (long long)res.first, (long long)res.last, (long long)res.start_t);
    CHECK(res.base == 60, "3 s dip base %.1f", res.base);

    /* a sustained miss with one good second inside: one drop that spans it */
    reset(55); feed(60, 60, 1500, 0); feed(20, 42, 1500, 0); feed(1, 60, 1500, 0); feed(20, 42, 1500, 0); feed(3, 60, 1500, 0);
    CHECK(res.starts == 1 && res.ends == 1, "sustained: %d starts %d ends", res.starts, res.ends);
    CHECK(res.first == 60 && res.last == 100, "sustained: %lld..%lld", (long long)res.first, (long long)res.last);
    /* drop seconds stay out of the base */
    CHECK(dd_base(&st) == 60, "base after drop %.1f", dd_base(&st));

    /* slow to frozen: stall seconds are low and keep the drop open (no end while frozen) */
    reset(55); feed(60, 60, 1500, 0); feed(1, 40, 1500, 0); feed(1, 20, 1500, 0); feed(10, 0, 0, 0);
    CHECK(res.starts == 1 && res.ends == 0, "frozen: %d starts %d ends", res.starts, res.ends);
    CHECK(res.first == 60 && res.last == 71, "frozen: %lld..%lld", (long long)res.first, (long long)res.last);

    /* stall seconds after a non-eligible second (loading) are not eligible */
    reset(55); feed(60, 60, 1500, 0); feed(2, 30, 100, 0); feed(10, 0, 0, 0); feed(5, 60, 1500, 0);
    CHECK(res.starts == 0, "loading stall: %d starts", res.starts);

    /* low-draw seconds (menu, title) are not eligible and do not move the base */
    reset(55); feed(60, 60, 1500, 0); feed(30, 30, 200, 0);
    CHECK(res.starts == 0, "low draws: %d starts", res.starts);
    CHECK(dd_base(&st) == 60, "low draws base %.1f", dd_base(&st));

    /* a held stretch (cutscene at 30 fps) is not eligible */
    reset(55); feed(60, 60, 1500, 0); feed(30, 30, 1500, 1); feed(10, 60, 1500, 0);
    CHECK(res.starts == 0, "held: %d starts", res.starts);

    /* stall seconds while held (window not active) are not low */
    reset(55); feed(60, 60, 1500, 0); feed(10, 0, 0, 1); feed(5, 60, 1500, 0);
    CHECK(res.starts == 0, "held stall: %d starts", res.starts);

    /* a non-eligible second ends the low run before a drop */
    reset(55); feed(60, 60, 1500, 0); feed(2, 45, 1500, 0); feed(1, 45, 100, 0); feed(2, 45, 1500, 0); feed(5, 60, 1500, 0);
    CHECK(res.starts == 0, "broken run: %d starts", res.starts);

    /* non-eligible seconds end a drop */
    reset(55); feed(60, 60, 1500, 0); feed(5, 45, 1500, 0); feed(3, 30, 100, 0);
    CHECK(res.starts == 1 && res.ends == 1 && res.last == 64, "drop into menu: %d starts %d ends last %lld", res.starts, res.ends, (long long)res.last);

    /* a light scene at 90 fps, then 70 fps: below 0.85 x base but above the cap, so no drop */
    reset(55); feed(60, 90, 1500, 0); feed(30, 70, 1500, 0);
    CHECK(res.starts == 0, "light scene: %d starts", res.starts);
    /* the same base, then 50 fps: below both, a drop */
    feed(5, 50, 1500, 0);
    CHECK(res.starts == 1, "light scene then 50: %d starts", res.starts);

    /* a 20 ms target (50 fps, cap 46): 44 fps is above 0.85 x 50, 40 fps is below both */
    reset(0.92 * 50); feed(60, 50, 1500, 0); feed(5, 44, 1500, 0);
    CHECK(res.starts == 0, "20 ms target, 44 fps: %d starts", res.starts);
    feed(5, 40, 1500, 0);
    CHECK(res.starts == 1, "20 ms target, 40 fps: %d starts", res.starts);

    if (fails) { fprintf(stderr, "%d failed\n", fails); return 1; }
    puts("drop_detect: ok");
    return 0;
}
