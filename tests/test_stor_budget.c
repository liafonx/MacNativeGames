/* The holder-less storage budget's picker (games/totk/third_party/d2r_gfx/gfx/nvn/totk_stor_budget.h). */
#include <stdio.h>
#include <string.h>
#include "../games/totk/third_party/d2r_gfx/gfx/nvn/totk_stor_budget.h"

static int failed;
#define CHECK(cond) do { if (!(cond)) { printf("FAILED line %d: %s\n", __LINE__, #cond); failed = 1; } } while (0)
#define MIN_IDLE 16
#define FENCE 1000

/* id: what picks report; an idle entry went idle at idle_fence. */
static storb_ent held(uint64_t lo, uint64_t hi, uint64_t acq) { return (storb_ent){ .lo = lo, .hi = hi, .acq = acq, .bytes = hi - lo, .held = 1 }; }
static storb_ent idle(int id, uint64_t lo, uint64_t hi, uint64_t acq, uint64_t idle_fence) {
    return (storb_ent){ .lo = lo, .hi = hi, .acq = acq, .idle_fence = idle_fence, .bytes = hi - lo, .ref = (void *)(intptr_t)id };
}
static int pick(storb_ent *e, int n, uint64_t budget, void **picks, storb_result *r) { return storb_pick(e, n, FENCE, budget, MIN_IDLE, picks, r); }
static int has(void **picks, int n, int id) { for (int i = 0; i < n; i++) if (picks[i] == (void *)(intptr_t)id) return 1; return 0; }

static void test_cover(void) {
    void *p[8]; storb_result r;
    { storb_ent e[] = { idle(1, 100, 200, 5, 10), held(100, 200, 6) };   /* one held newer layout over the same range */
      CHECK(pick(e, 2, 0, p, &r) == 1 && has(p, 1, 1) && r.covered == 100 && r.picked == 100); }
    { storb_ent e[] = { idle(1, 100, 200, 5, 10), held(50, 150, 6), held(150, 260, 7) };   /* two adjacent ones */
      CHECK(pick(e, 3, 0, p, &r) == 1 && has(p, 1, 1)); }
    { storb_ent e[] = { idle(1, 100, 200, 5, 10), held(100, 140, 6), held(150, 200, 7) };   /* a gap */
      CHECK(pick(e, 3, 0, p, &r) == 0 && r.uncovered == 100); }
    { storb_ent e[] = { idle(1, 100, 200, 5, 10), held(100, 200, 4) };   /* the held layout is older */
      CHECK(pick(e, 2, 0, p, &r) == 0 && r.uncovered == 100); }
    { storb_ent e[] = { idle(1, 100, 200, 5, 10), held(100, 180, 6) };   /* partial */
      CHECK(pick(e, 2, 0, p, &r) == 0 && r.uncovered == 100); }
    { storb_ent e[] = { idle(1, 100, 200, 5, 10), idle(2, 100, 200, 6, 20) };   /* a newer layout that is not held covers nothing */
      CHECK(pick(e, 2, 0, p, &r) == 0 && r.uncovered == 200); }
    { storb_ent e[] = { held(0, 1000, 9), idle(1, 900, 950, 5, 10) };   /* a long held range starting far below */
      CHECK(pick(e, 2, 0, p, &r) == 1 && has(p, 1, 1)); }
    { storb_ent e[] = { held(0, 120, 6), held(110, 130, 2), held(120, 300, 7), idle(1, 100, 200, 5, 10) };   /* an older one in between is skipped */
      CHECK(pick(e, 4, 0, p, &r) == 1); }
}

static void test_rules(void) {
    void *p[8]; storb_result r;
    { storb_ent e[] = { held(100, 200, 6), held(100, 200, 7) };   /* held entries are never picked */
      CHECK(pick(e, 2, 0, p, &r) == 0 && r.idle == 0); }
    { storb_ent e[] = { idle(1, 100, 200, 5, 10), held(100, 200, 6) }; e[0].keep = 1;   /* keep */
      CHECK(pick(e, 2, 0, p, &r) == 0 && r.kept == 100); }
    { storb_ent e[] = { idle(1, 100, 200, 5, FENCE - MIN_IDLE + 1), held(100, 200, 6) };   /* young */
      CHECK(pick(e, 2, 0, p, &r) == 0 && r.young == 100); }
    { storb_ent e[] = { idle(1, 100, 200, 5, FENCE - MIN_IDLE), held(100, 200, 6) };   /* exactly min_idle */
      CHECK(pick(e, 2, 0, p, &r) == 1); }
}

static void test_budget(void) {
    void *p[8]; storb_result r;
    /* three covered idle entries of 100 bytes, idle since 30, 10, 20 */
    #define THREE storb_ent e[] = { idle(1, 0, 100, 1, 30), idle(2, 100, 200, 2, 10), idle(3, 200, 300, 3, 20), held(0, 300, 9) }
    { THREE; CHECK(pick(e, 4, 300, p, &r) == 0 && r.idle == 300 && r.covered == 0); }   /* nothing over the budget */
    { THREE; CHECK(pick(e, 4, 250, p, &r) == 1 && has(p, 1, 2)); }                     /* oldest idle first */
    { THREE; CHECK(pick(e, 4, 150, p, &r) == 2 && has(p, 2, 2) && has(p, 2, 3) && r.picked == 200); }   /* stops when it fits */
    { THREE; CHECK(pick(e, 4, 0, p, &r) == 3 && r.picked == 300); }                    /* budget 0 */
    #undef THREE
    { storb_ent e[] = { idle(1, 0, 100, 1, 10), idle(2, 100, 200, 2, 10), held(0, 200, 9) };   /* same idle fence: older layout first */
      CHECK(pick(e, 3, 100, p, &r) == 1 && has(p, 1, 1)); }
    { storb_ent e[] = { idle(1, 0, 100, 1, 10), idle(2, 500, 600, 2, FENCE), idle(3, 700, 800, 3, 10), held(0, 100, 9) };   /* split */
      e[2].keep = 1;
      CHECK(pick(e, 4, 0, p, &r) == 1 && r.idle == 300 && r.young == 100 && r.kept == 100 && r.covered == 100 && r.uncovered == 0);
      CHECK(r.idle == r.young + r.kept + r.uncovered + r.covered); }
    { storb_result z; CHECK(storb_pick(NULL, 0, FENCE, 0, MIN_IDLE, p, &z) == 0 && z.idle == 0); }   /* empty */
}

int main(void) {
    test_cover(); test_rules(); test_budget();
    if (!failed) printf("stor_budget: ok\n");
    return failed;
}
