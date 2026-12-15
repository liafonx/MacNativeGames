/* Memory governor of Tears of the Kingdom NS2 on the Mac: the level controller (pure C, no Metal; tests/test_mem_gov.c
   includes it). nvn_mtl.m gives each cache trim a level; this file decides which level is in force and when the trims run.

   Level 0 normal, 1 warn, 2 critical. The effective level is the larger of the macOS memory-pressure level and the level
   the in-game flag "memgov <0|1|2>" forces (0 = no force). TOTK_MEMGOV=0 turns the governor off: the level stays 0.
   "Trim now" is true when the effective level changes to warn or critical, then at most every 2 s at warn and every 1 s at
   critical; it is never true at normal (the normal-level recycle cadence belongs to the caller). */
#ifndef TOTK_MEM_GOV_H
#define TOTK_MEM_GOV_H
#include <stdint.h>
#include <stdlib.h>

#define MEMGOV_NORMAL 0
#define MEMGOV_WARN 1
#define MEMGOV_CRITICAL 2

typedef struct {
    int enabled;
    int level;                 /* effective level after the last step */
    int changed;               /* the last step changed the level */
    int trim;                  /* the last step says: trim now */
    uint64_t last_trim_ns;
} memgov_t;

/* DISPATCH_MEMORYPRESSURE_NORMAL 1, _WARN 2, _CRITICAL 4 (the source's data); any other value is normal. */
static inline int memgov_level_from_dispatch(unsigned long v) {
    if (v == 4ul) return MEMGOV_CRITICAL;
    if (v == 2ul) return MEMGOV_WARN;
    return MEMGOV_NORMAL;
}

static inline int memgov_clamp(int level) { return level < MEMGOV_NORMAL ? MEMGOV_NORMAL : level > MEMGOV_CRITICAL ? MEMGOV_CRITICAL : level; }

/* env: the value of TOTK_MEMGOV (NULL when unset); "0" turns the governor off. */
static inline void memgov_init(memgov_t *g, const char *env) {
    g->enabled = !(env && *env && !atoi(env));
    g->level = MEMGOV_NORMAL; g->changed = 0; g->trim = 0; g->last_trim_ns = 0;
}

/* One step per submission: returns the effective level; sets g->changed and g->trim. now_ns is monotonic. */
static inline int memgov_step(memgov_t *g, int source_level, int forced_level, uint64_t now_ns) {
    int src = memgov_clamp(source_level), frc = memgov_clamp(forced_level);
    int eff = !g->enabled ? MEMGOV_NORMAL : src > frc ? src : frc;
    g->changed = eff != g->level;
    g->level = eff;
    g->trim = 0;
    if (eff != MEMGOV_NORMAL) {
        uint64_t gap = eff == MEMGOV_CRITICAL ? 1000000000ull : 2000000000ull;
        if (g->changed || now_ns - g->last_trim_ns >= gap) { g->trim = 1; g->last_trim_ns = now_ns; }
    }
    return eff;
}

/* Per-level values. Index: the level. */
/* Age after which an unused texture copy goes, in seconds (0 = the normal age rules). */
static inline unsigned memgov_copy_age_s(int level) { static const unsigned v[3] = {0, 10, 2}; return v[memgov_clamp(level)]; }
/* Submissions the last main command allocator stays unused before it is released. */
static inline unsigned memgov_alloc_idle(int level) { static const unsigned v[3] = {4000, 240, 60}; return v[memgov_clamp(level)]; }
/* Submissions an argument block stays unused before it is released. */
static inline unsigned memgov_arena_idle(int level) { static const unsigned v[3] = {600, 60, 60}; return v[memgov_clamp(level)]; }

#endif
