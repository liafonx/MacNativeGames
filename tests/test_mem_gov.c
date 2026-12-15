/* The memory governor's level controller (games/totk/third_party/d2r_gfx/gfx/nvn/totk_mem_gov.h). */
#include <stdio.h>
#include "../games/totk/third_party/d2r_gfx/gfx/nvn/totk_mem_gov.h"

#define S 1000000000ull
static int failed;
#define CHECK(cond) do { if (!(cond)) { printf("FAILED line %d: %s\n", __LINE__, #cond); failed = 1; } } while (0)

static void test_dispatch_values(void) {
    CHECK(memgov_level_from_dispatch(1) == MEMGOV_NORMAL);
    CHECK(memgov_level_from_dispatch(2) == MEMGOV_WARN);
    CHECK(memgov_level_from_dispatch(4) == MEMGOV_CRITICAL);
    CHECK(memgov_level_from_dispatch(0) == MEMGOV_NORMAL);
    CHECK(memgov_level_from_dispatch(3) == MEMGOV_NORMAL);
    CHECK(memgov_level_from_dispatch(8) == MEMGOV_NORMAL);
    memgov_t g; memgov_init(&g, NULL);
    CHECK(memgov_step(&g, memgov_level_from_dispatch(2), 0, 1 * S) == MEMGOV_WARN);
    CHECK(memgov_step(&g, memgov_level_from_dispatch(4), 0, 1 * S + 1) == MEMGOV_CRITICAL);
    CHECK(memgov_step(&g, memgov_level_from_dispatch(1), 0, 2 * S) == MEMGOV_NORMAL);
    CHECK(g.changed && !g.trim);   /* back to normal: nothing to trim */
}

static void test_forced_level(void) {
    memgov_t g; memgov_init(&g, NULL);
    CHECK(memgov_step(&g, 0, 1, S) == MEMGOV_WARN);
    CHECK(memgov_step(&g, 0, 2, S) == MEMGOV_CRITICAL);
    CHECK(memgov_step(&g, 2, 1, S) == MEMGOV_CRITICAL);   /* the larger of source and force */
    CHECK(memgov_step(&g, 1, 2, S) == MEMGOV_CRITICAL);
    CHECK(memgov_step(&g, 1, 0, S) == MEMGOV_WARN);       /* force 0 = no force */
    CHECK(memgov_step(&g, 0, 0, S) == MEMGOV_NORMAL);
    CHECK(memgov_step(&g, 7, -3, S) == MEMGOV_CRITICAL);  /* out of range values are clamped */
}

static void test_trim_cadence(void) {
    memgov_t g; memgov_init(&g, NULL);
    uint64_t t = 10 * S;
    for (int i = 0; i < 5; i++) { memgov_step(&g, 0, 0, t + (uint64_t)i * S); CHECK(!g.trim && !g.changed); }   /* never at normal */
    memgov_step(&g, 1, 0, t);                 CHECK(g.changed && g.trim);               /* change: now */
    memgov_step(&g, 1, 0, t + S);             CHECK(!g.changed && !g.trim);
    memgov_step(&g, 1, 0, t + 2 * S - 1);     CHECK(!g.trim);
    memgov_step(&g, 1, 0, t + 2 * S);         CHECK(g.trim);                            /* warn: every 2 s */
    memgov_step(&g, 1, 0, t + 3 * S);         CHECK(!g.trim);
    memgov_step(&g, 1, 0, t + 4 * S);         CHECK(g.trim);
    memgov_step(&g, 2, 0, t + 4 * S + 1);     CHECK(g.changed && g.trim);               /* warn -> critical: now */
    memgov_step(&g, 2, 0, t + 5 * S);         CHECK(!g.trim);
    memgov_step(&g, 2, 0, t + 5 * S + 1);     CHECK(g.trim);                            /* critical: every 1 s */
    memgov_step(&g, 2, 0, t + 6 * S);         CHECK(!g.trim);
    memgov_step(&g, 1, 0, t + 6 * S + 2);     CHECK(g.changed && g.trim);               /* critical -> warn: now */
    memgov_step(&g, 0, 0, t + 7 * S);         CHECK(g.changed && !g.trim);              /* to normal: none */
    memgov_step(&g, 0, 0, t + 20 * S);        CHECK(!g.changed && !g.trim);
    memgov_step(&g, 0, 2, t + 21 * S);        CHECK(g.changed && g.trim);               /* a forced level counts as a change */
}

static void test_thresholds(void) {
    CHECK(memgov_copy_age_s(0) == 0 && memgov_copy_age_s(1) == 10 && memgov_copy_age_s(2) == 2);
    CHECK(memgov_alloc_idle(0) == 4000 && memgov_alloc_idle(1) == 240 && memgov_alloc_idle(2) == 60);
    CHECK(memgov_arena_idle(0) == 600 && memgov_arena_idle(1) == 60 && memgov_arena_idle(2) == 60);
    CHECK(memgov_alloc_idle(9) == 60 && memgov_arena_idle(-1) == 600);
}

static void test_off(void) {
    memgov_t g; memgov_init(&g, "0");
    CHECK(!g.enabled);
    CHECK(memgov_step(&g, 2, 2, S) == MEMGOV_NORMAL);
    CHECK(!g.changed && !g.trim);
    memgov_init(&g, "1"); CHECK(g.enabled);
    memgov_init(&g, ""); CHECK(g.enabled);
    memgov_init(&g, NULL); CHECK(g.enabled);
}

int main(void) {
    test_dispatch_values(); test_forced_level(); test_trim_cadence(); test_thresholds(); test_off();
    if (failed) return 1;
    puts("mem_gov: ok");
    return 0;
}
