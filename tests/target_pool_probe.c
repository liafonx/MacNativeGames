/* target_pool_probe.c: the room for picture buffers (nvn_target_pool.h). A random run of takes and gives against a plain
   map of who has which byte: no two overlap, every place has its alignment, the holes and their sum are right at each step,
   and the blocks are whole again at the end. tests/test_target_pool.py builds and runs it. */
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include "../games/totk/third_party/d2r_gfx/gfx/nvn/nvn_target_pool.h"
enum { BLOCK = 4096, BLOCKS = 3, LIVE = 400 };
static tpool P; static uint8_t map[BLOCKS][BLOCK]; static struct { int b; uint64_t at, size; } live[LIVE]; static int nlive;
static uint32_t seed = 12345; static uint32_t rnd(void) { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5; return seed; }
static void holes_match_the_map(void) {
    for (int b = 0; b < P.n; b++) {
        uint64_t sum = 0, end = 0;
        for (int k = 0; k < P.block[b].n; k++) {
            const tpool_hole h = P.block[b].hole[k];
            assert(h.lo < h.hi && h.hi <= BLOCK && (k == 0 || h.lo > end));   // sorted, and used bytes between two holes
            for (uint64_t i = h.lo; i < h.hi; i++) assert(!map[b][i]);
            for (uint64_t i = end; i < h.lo; i++) assert(map[b][i]);
            sum += h.hi - h.lo; end = h.hi;
        }
        for (uint64_t i = end; i < BLOCK; i++) assert(map[b][i]);
        assert(sum == P.block[b].unused);
    }
}
static int fits_somewhere(uint64_t size, uint64_t align) {
    for (int b = 0; b < P.n; b++) for (uint64_t at = 0; at + size <= BLOCK; at += align) { uint64_t i = 0; while (i < size && !map[b][at + i]) i++; if (i == size) return 1; }
    return 0;
}
int main(void) {
    uint64_t at;
    assert(tpool_take(&P, 1, 1, &at) == -1);   // no block yet
    for (int b = 0; b < BLOCKS; b++) assert(tpool_add(&P, BLOCK) == b);
    assert(tpool_take(&P, BLOCK + 1, 1, &at) == -1 && tpool_take(&P, 0, 1, &at) == -1);
    int refused = 0, taken = 0;
    for (int step = 0; step < 60000; step++) {
        if (nlive < LIVE && rnd() % 100 < 54) {
            const uint64_t size = 1 + rnd() % (rnd() % 8 ? 60 : 1500), align = 1ull << rnd() % 7;
            const int b = tpool_take(&P, size, align, &at);
            if (b < 0) { assert(!fits_somewhere(size, align)); refused++; continue; }   // refused only when no hole has the room
            assert(at % align == 0 && at + size <= BLOCK);
            for (uint64_t i = 0; i < size; i++) { assert(!map[b][at + i]); map[b][at + i] = 1; }
            live[nlive].b = b; live[nlive].at = at; live[nlive++].size = size; taken++;
        } else if (nlive) {
            const int k = (int)(rnd() % (uint32_t)nlive);
            for (uint64_t i = 0; i < live[k].size; i++) map[live[k].b][live[k].at + i] = 0;
            assert(tpool_give(&P, live[k].b, live[k].at, live[k].size)); live[k] = live[--nlive];
        }
        if (step % 16 == 0) holes_match_the_map();
    }
    while (nlive) { nlive--; for (uint64_t i = 0; i < live[nlive].size; i++) map[live[nlive].b][live[nlive].at + i] = 0; assert(tpool_give(&P, live[nlive].b, live[nlive].at, live[nlive].size)); }
    for (int b = 0; b < BLOCKS; b++) assert(P.block[b].n == 1 && P.block[b].hole[0].lo == 0 && P.block[b].hole[0].hi == BLOCK);
    assert(tpool_unused(&P) == BLOCKS * BLOCK && tpool_largest(&P) == BLOCK);
    /* the smallest hole that has the room: 100 free bytes between two used parts go before the open end of the block */
    uint64_t a, c, d, e; assert(!tpool_take(&P, 500, 1, &a) && !tpool_take(&P, 100, 1, &c) && !tpool_take(&P, 500, 1, &d));
    tpool_give(&P, 0, c, 100); assert(!tpool_take(&P, 90, 1, &e) && e == c);
    printf("target pool ok: %d taken, %d refused for want of room\n", taken, refused);
    return refused > 100 && taken > 10000 ? 0 : 1;
}
