/* Byte budget for render-target storage that no texture holds (Tears of the Kingdom NS2 on the Mac): picks the entries to
   drop. Pure C, no Metal: nvn_mtl.m (stor_budget_pass) fills the entry array under g_smu; tests/test_stor_budget.c runs it.

   An entry is the Metal texture the port keeps for one guest storage range and layout (stor_ent). An entry no texture
   holds is idle: the port keeps it so that a texture made again at the same storage and layout finds it with its content.
   Each dynamic-resolution change makes a new render-target set, and the old set stays idle until the age rule drops it
   (STOR_IDLE_SUBMITS): 1.4-2.4 GB in a dragon fight. When the idle bytes exceed the budget, storb_pick drops idle entries
   whose whole guest range is covered by entries the game made later and still holds: on the console those bytes now
   belong to the newer layouts. Oldest idle first, until the idle bytes fit the budget.
   Never picked: held entries, entries idle fewer than min_idle submissions (a texture made again every frame), keep
   entries (handed to a caller that has not registered them yet, or with a detached entry of the same key) and entries a
   held newer layout does not cover (they keep the age rule). */
#ifndef TOTK_STOR_BUDGET_H
#define TOTK_STOR_BUDGET_H
#include <stdint.h>
#include <stdlib.h>

typedef struct {
    uint64_t lo, hi;        /* guest range [lo, hi) */
    uint64_t acq;           /* order of the last texture the game made over it: larger = later */
    uint64_t idle_fence;    /* submission at which the last holder left (idle entries) */
    uint64_t bytes;         /* Metal allocated size */
    int held;               /* a texture holds it */
    int keep;               /* never dropped by the budget */
    void *ref;              /* the caller's entry */
} storb_ent;

typedef struct {
    uint64_t idle;          /* bytes of all idle entries */
    uint64_t young;         /* idle fewer than min_idle submissions */
    uint64_t kept;          /* keep entries */
    uint64_t uncovered;     /* no held newer layout covers the whole range */
    uint64_t covered;       /* the candidates */
    uint64_t picked;        /* bytes of the picks */
    int npicked;
} storb_result;

static inline int storb_by_lo(const void *a, const void *b) {
    const storb_ent *x = a, *y = b;
    return x->lo < y->lo ? -1 : x->lo > y->lo ? 1 : x->hi < y->hi ? -1 : x->hi > y->hi;
}
static inline int storb_by_age(const void *a, const void *b) {
    const storb_ent *x = *(const storb_ent *const *)a, *y = *(const storb_ent *const *)b;
    return x->idle_fence < y->idle_fence ? -1 : x->idle_fence > y->idle_fence ? 1 : x->acq < y->acq ? -1 : x->acq > y->acq;
}

/* e sorted by lo; max_len: the longest held range. 1 when held entries made after e[c] cover all of its range. */
static inline int storb_covered(const storb_ent *e, int n, int c, uint64_t max_len) {
    const uint64_t lo = e[c].lo, hi = e[c].hi, from = lo > max_len ? lo - max_len : 0;
    int j = 0, top = n;   /* first entry with lo >= from: no held range starting earlier reaches lo */
    while (j < top) { int mid = j + (top - j) / 2; if (e[mid].lo < from) j = mid + 1; else top = mid; }
    uint64_t reach = lo;
    for (; j < n && e[j].lo < hi; j++) {
        if (!e[j].held || e[j].acq <= e[c].acq || e[j].hi <= reach) continue;
        if (e[j].lo > reach) return 0;   /* a gap: later entries start later still */
        reach = e[j].hi;
        if (reach >= hi) return 1;
    }
    return 0;
}

/* Reorders e (by lo). picks: room for n refs. Returns the number of picks; r gets the byte split. */
static inline int storb_pick(storb_ent *e, int n, uint64_t fence, uint64_t budget, uint64_t min_idle, void **picks, storb_result *r) {
    *r = (storb_result){0};
    for (int i = 0; i < n; i++) if (!e[i].held) r->idle += e[i].bytes;
    if (r->idle <= budget) return 0;
    qsort(e, (size_t)n, sizeof *e, storb_by_lo);
    uint64_t max_len = 0;
    for (int i = 0; i < n; i++) if (e[i].held && e[i].hi - e[i].lo > max_len) max_len = e[i].hi - e[i].lo;
    const storb_ent **cand = malloc((size_t)(n ? n : 1) * sizeof *cand);
    if (!cand) return 0;
    int nc = 0;
    for (int i = 0; i < n; i++) {
        if (e[i].held) continue;
        if (e[i].keep) r->kept += e[i].bytes;
        else if (fence < e[i].idle_fence + min_idle) r->young += e[i].bytes;
        else if (!storb_covered(e, n, i, max_len)) r->uncovered += e[i].bytes;
        else { cand[nc++] = &e[i]; r->covered += e[i].bytes; }
    }
    qsort(cand, (size_t)nc, sizeof *cand, storb_by_age);
    uint64_t left = r->idle;
    for (int k = 0; k < nc && left > budget; k++) { picks[r->npicked++] = cand[k]->ref; left -= cand[k]->bytes; r->picked += cand[k]->bytes; }
    free(cand);
    return r->npicked;
}

#endif
