/* nvn_gmem_pages.h against a plain scan of the pools: after every change of a random pool set, the page table names for each
 * address the pool that holds it, a pool that stays keeps its record, and a freed record is not used again while others wait. */
#include "../games/totk/third_party/d2r_gfx/gfx/nvn/nvn_gmem_pages.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PAGES 4096u
#define FIRST UINT64_C(0x7000000)
#define RECORDS 512u
#define MOST 300u
static uint64_t seed = UINT64_C(0x231dcbe96897a17);
static uint64_t rnd(uint64_t n) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return seed % n; }
static gmem_record find(const gmem_pages *t, uint64_t a) {   // as dm_find in RawBase.cs
    uint64_t i = (a >> 12) - t->first;
    return t->record[t->page[i < t->count ? i + 1 : 0]];
}
static int host(const gmem_range *r, size_t n, uint64_t a, uint64_t *out) {
    for (size_t k = 0; k < n; k++) if (a >= r[k].lo && a < r[k].hi) { *out = a + r[k].delta; return 1; }
    return 0;
}
int main(void) {
    static uint16_t page[PAGES + 1]; static gmem_record record[RECORDS]; static uint32_t freed[RECORDS]; static uint8_t taken[PAGES];
    gmem_pages t = {page, record, FIRST, PAGES, RECORDS, 1, freed, 0, 0};
    gmem_range was[MOST], now[MOST]; size_t nwas = 0; unsigned long checked = 0, reused = 0;
    for (unsigned round = 0; round < 3000; round++) {
        size_t n = 0; memset(taken, 0, sizeof taken);
        for (size_t i = 0; i < nwas; i++) {   // most pools stay, some go, some move in place
            if (rnd(8) == 0) continue;
            now[n] = was[i]; if (rnd(16) == 0) now[n].delta += 4096;
            memset(taken + ((was[i].lo >> 12) - FIRST), 1, (was[i].hi - was[i].lo) >> 12); n++;
        }
        for (unsigned tries = 0; tries < 40 && n < MOST; tries++) {
            uint64_t p = rnd(PAGES), len = 1 + rnd(rnd(8) ? 4 : 64); if (p + len > PAGES) continue;
            int clash = 0; for (uint64_t k = p; k < p + len; k++) clash |= taken[k]; if (clash) continue;
            memset(taken + p, 1, len); size_t at = n; while (at && now[at - 1].lo > (FIRST + p) << 12) { now[at] = now[at - 1]; at--; }
            now[at] = (gmem_range){(FIRST + p) << 12, (FIRST + p + len) << 12, rnd(1u << 30) << 12, 0}; n++;
        }
        uint32_t used = t.used; assert(gmem_pages_update(&t, was, nwas, now, n)); reused += used == t.capacity && t.used == used;
        for (size_t i = 0, k = 0; i < nwas; i++) {
            while (k < n && now[k].lo < was[i].lo) k++;
            if (k < n && now[k].lo == was[i].lo && now[k].hi == was[i].hi && now[k].delta == was[i].delta) assert(now[k].record == was[i].record);
        }
        for (unsigned q = 0; q < 400; q++) {
            uint64_t a = q < 4 ? (const uint64_t[]){0, UINT64_MAX, (FIRST << 12) - 1, (FIRST + PAGES) << 12}[q] : q & 1 && n ? (q & 2 ? now[rnd(n)].lo : now[rnd(n)].hi - 1) + rnd(3) - 1 : (FIRST << 12) + rnd((uint64_t)PAGES << 12), want = 0;
            gmem_record r = find(&t, a); int in = a - r.lo < r.size;
            assert(in == host(now, n, a, &want)); assert(!in || a + r.delta == want); checked++;
        }
        assert(page[0] == 0 && record[0].size == 0); memcpy(was, now, n * sizeof *now); nwas = n;
    }
    // a freed record goes behind the ones freed before it
    assert(gmem_pages_update(&t, was, nwas, now, 0) && t.used == RECORDS && t.nfreed == RECORDS - 1);
    uint32_t next = freed[t.head]; gmem_range one = {FIRST << 12, (FIRST + 1) << 12, 4096, 0};
    for (unsigned i = 0; i < RECORDS - 1; i++) { gmem_range r = one; assert(gmem_pages_update(&t, NULL, 0, &r, 1) && (i || r.record == next) && (!i || r.record != next)); assert(gmem_pages_update(&t, &r, 1, NULL, 0)); }
    // no record left: refused, not overwritten
    gmem_range many[RECORDS]; for (unsigned i = 0; i < RECORDS; i++) many[i] = (gmem_range){(FIRST + i) << 12, (FIRST + i + 1) << 12, 0, 0};
    assert(!gmem_pages_update(&t, NULL, 0, many, RECORDS)); assert(reused > 100);
    printf("gmem_pages: %lu addresses, %lu rounds with reused records\n", checked, reused); return 0;
}
