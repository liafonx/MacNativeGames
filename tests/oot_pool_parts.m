/* nvn_pool_parts.inc with stand-ins for Metal and the residency set (test_oot_pool_parts.py): which bytes of a large memory
   pool enter the set, what a lookup answers with, and what is left when the pool goes. No byte of the pools is touched. */
#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <pthread.h>
#include <stdatomic.h>
#include <unistd.h>
#include "nvn_pool_index.h"

static char g_log[8192];
#define MLOG(...) do { size_t n_ = strlen(g_log); snprintf(g_log + n_, sizeof g_log - n_, __VA_ARGS__); } while (0)
#define MDIE(...) do { printf(__VA_ARGS__); printf("\n"); exit(3); } while (0)

@interface Buffer : NSObject { @public uintptr_t a, b; } @property (readonly) uint64_t gpuAddress; @end
@implementation Buffer - (uint64_t)gpuAddress { return a ^ 0x100000000000; } @end

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static NSMutableArray *g_keep, *g_set;                 // the references; the residency set
static uint64_t g_pool_res_n, g_pool_res_bytes; static _Atomic uint64_t g_pool_gen, g_pool_drop_gen;
static pidx g_pools; static int g_made, g_pointers;    // Metal buffers made for parts; whole pools a lookup brought in
static void (^g_meanwhile)(void);                      // what another thread does while Metal makes a buffer
static void res_add(id b) { [g_set addObject:b]; }
static void res_remove(id b) { [g_set removeObjectIdenticalTo:b]; }
static void res_commit(void) {}
static id pool_buffer_make(uintptr_t a, uintptr_t b, const void *mem, uint64_t size) {
    if ((uintptr_t)mem != a || size != b - a || a % (uintptr_t)getpagesize() || b % (uintptr_t)getpagesize()) MDIE("not whole pages");
    if (pthread_mutex_trylock(&g_mu)) MDIE("Metal is asked with the pool mutex held");
    pthread_mutex_unlock(&g_mu);
    void (^other)(void) = g_meanwhile; g_meanwhile = nil; if (other) other();
    g_made++; Buffer *n = [Buffer new]; n->a = a; n->b = b; return n;
}
static void pool_res(pidx_ent *p, int origin) { (void)origin; if (p->res) return; res_add((__bridge id)p->buf); p->res = 1; g_pool_res_n++; g_pool_res_bytes += p->hi - p->lo; g_pointers++; }
#include "nvn_pool_parts.inc"
static pidx_ent *pool_query(uintptr_t addr, uint64_t len) { return pidx_find_mut(&g_pools, addr, len); }

static void add(uintptr_t lo, uint64_t size) {
    const uintptr_t pg = (uintptr_t)getpagesize(); Buffer *b = [Buffer new]; b->a = lo & ~(pg - 1); b->b = (lo + size + pg - 1) & ~(pg - 1); [g_keep addObject:b];
    pidx_ent e = {.lo = lo, .hi = lo + size, .base = b->a, .buf = (__bridge void *)b, .gpu = b.gpuAddress, .key = (void *)lo}; pidx_insert(&g_pools, &e);
}
static void del(uintptr_t lo) {
    pthread_mutex_lock(&g_mu); pidx_ent e;
    if (pidx_remove(&g_pools, (void *)lo, &e)) { id b = (__bridge id)e.buf; if (e.res) { res_remove(b); g_pool_res_n--; g_pool_res_bytes -= e.hi - e.lo; } [g_keep removeObjectIdenticalTo:b]; pool_parts_drop((void *)lo); }
    pthread_mutex_unlock(&g_mu);
}
static int g_checks, g_wrong;
#define CHECK(x) do { g_checks++; if (!(x)) { g_wrong++; printf("line %d: %s is not so\n  log: %s\n", __LINE__, #x, g_log); } } while (0)

/* A lookup, and everything that must hold for its answer and for the index of parts. */
static pidx_ent look(uintptr_t addr, uint64_t len) {
    const pidx_ent *q = NULL; pidx_ent out = {0};
    pthread_mutex_lock(&g_mu);
    pidx_ent *p = pool_find_resident(addr, len, 1, &q);
    if (p) {
        out = *q; Buffer *b = (__bridge id)q->buf;
        CHECK(q->lo <= addr && addr + len <= q->hi && q->lo >= p->lo && q->hi <= p->hi && q->key == p->key);
        CHECK(b->a == q->base && b->a <= q->lo && b->b >= q->hi && q->gpu == b.gpuAddress && [g_set indexOfObjectIdenticalTo:b] != NSNotFound);
    }
    for (int i = 0; i + 1 < g_parts.n; i++) CHECK(g_parts.e[i].hi <= g_parts.e[i + 1].base || g_parts.e[i].key != g_parts.e[i + 1].key);
    uint64_t bytes = 0, n = 0;
    for (int i = 0; i < g_pools.n; i++) if (g_pools.e[i].res) { bytes += g_pools.e[i].hi - g_pools.e[i].lo; n++; }
    for (int i = 0; i < g_npart_bufs; i++) { bytes += g_part_bufs[i].bytes; n++; }
    CHECK(n == g_pool_res_n && bytes == g_pool_res_bytes && n == g_set.count && g_keep.count == (NSUInteger)(g_pools.n + g_npart_bufs));
    pthread_mutex_unlock(&g_mu);
    return out;
}

int main(void) { @autoreleasepool {
    const uint64_t MiB = 1 << 20; const uintptr_t P = 0x7000001000, Q = 0x7100000000, S = 0x7200000000;   // P starts inside a page of the Mac
    g_keep = [NSMutableArray new]; g_set = [NSMutableArray new];
    add(P, 64 * MiB); add(Q, 40 * MiB); add(S, 16 * MiB);
#ifndef GAME_OOT
    CHECK(!mtl_pool_part_min()); pidx_ent w = look(P + 5 * MiB, 100); CHECK(w.lo == P && !g_made);   // another game: whole pools
    mtl_range_addressed((void *)Q, 100); mtl_pool_addressed_whole((void *)Q, 40 * MiB); CHECK(g_set.count == 1);
#else
    CHECK(mtl_pool_part_min() == 32 * MiB && !look(P - 1, 10).buf);
    pidx_ent s = look(S + 100, 100); CHECK(s.lo == S && s.hi == S + 16 * MiB && !g_made && g_pointers == 1);   // a small pool, whole
    pidx_ent a = look(P + 5 * MiB + 100, 200); CHECK(g_made == 1 && a.hi - a.lo <= 2 * MiB && g_pointers == 1);
    uint64_t gen = g_pool_gen; look(P + 5 * MiB + 150, 20); look(P + 5 * MiB + 150, 1); CHECK(g_made == 1 && g_pool_gen == gen);   // inside it: the same part
    look(P, 10); CHECK(g_made == 2 && g_parts.n == 2 && g_parts.e[0].lo == P);                               // the pool's first page
    look(P + 64 * MiB - 50, 50); CHECK(g_made == 3 && g_parts.e[2].hi == P + 64 * MiB);                      // and its last
    pidx_ent m = look(P + 4 * MiB, 3 * MiB); CHECK(g_made == 4 && g_parts.n == 3 && m.lo <= a.lo && m.hi >= a.hi);   // around the first part: one part, its buffer stays
    CHECK(g_pool_gen != gen && g_pool_drop_gen == g_pool_gen && g_set.count == 5);
    mtl_range_addressed((void *)(Q + 3 * MiB), 4 * MiB); CHECK(g_made == 5); look(Q + 5 * MiB, 1); CHECK(g_made == 5 && !strstr(g_log, "lies in no part"));

    // While Metal makes a buffer, another thread makes one over the same bytes, one beside them, or removes the pool.
    g_meanwhile = ^{ mtl_range_addressed((void *)(Q + 20 * MiB), 100); }; look(Q + 20 * MiB + 40, 40); CHECK(g_parts.n == 5 && g_npart_bufs == 6);   // that one is taken, the second goes
    g_meanwhile = ^{ mtl_range_addressed((void *)(Q + 30 * MiB), 2 * MiB); }; look(Q + 28 * MiB, 2 * MiB + 50); look(Q + 32 * MiB - 1, 1); CHECK(g_parts.n == 6 && !strstr(g_log, "lies in no part"));   // it reaches further: its last byte is still in a part
    g_meanwhile = ^{ del(Q); }; CHECK(!look(Q + 38 * MiB, 100).buf && g_parts.n == 3 && g_set.count == 5);

    add(Q, 40 * MiB); look(Q + 9 * MiB, 100); look(Q + 12 * MiB, 1); CHECK(strstr(g_log, "lies in no part") && g_pointers == 2);   // a pointer beside every part
    pidx_ent q = look(Q + 9 * MiB, 100); CHECK(q.lo == Q && q.hi == Q + 40 * MiB);                           // now the pool answers
    mtl_pool_addressed_whole((void *)P, 64 * MiB); CHECK(g_pointers == 3 && look(P + 5 * MiB, 9).lo == P);
    del(P); del(Q); del(S); CHECK(!g_set.count && !g_keep.count && !g_parts.n && !g_pool_res_bytes && !g_pool_res_n);

    srandom(7);
    for (int round = 0; round < 40; round++) {
        add(P, 64 * MiB); add(Q, 40 * MiB); const int before = g_pointers; __block int n = 0; uintptr_t asked_[240]; uintptr_t *asked = asked_;   // first and last byte of every range
        for (int i = 0; i < 60; i++) {
            int in_p = random() & 1; uint64_t size = (in_p ? 64 : 40) * MiB, len = 2 + (uint64_t)random() % (random() % 5 ? 70000 : 6 * MiB), at = (uint64_t)random() % (size - len);
            uint64_t len2 = 2 + (uint64_t)random() % 300000, at2 = (uint64_t)random() % (size - len2); uintptr_t pool = in_p ? P : Q;
            if (!(random() % 6)) g_meanwhile = ^{ mtl_range_addressed((void *)(pool + at2), len2); asked[n++] = pool + at2; asked[n++] = pool + at2 + len2 - 1; };
            pidx_ent r = look(pool + at, len); CHECK(r.buf && look(pool + at + len / 2, 1).buf == r.buf); g_meanwhile = nil; asked[n++] = pool + at; asked[n++] = pool + at + len - 1;
        }
        while (n) look(asked[--n], 1);
        CHECK(g_pointers == before); del(round & 1 ? P : Q); look(round & 1 ? Q : P, 100); del(round & 1 ? Q : P);
        CHECK(!g_set.count && !g_keep.count && !g_parts.n && !g_npart_bufs);
    }
#endif
    printf("%s: %d checks, %d wrong\n", g_wrong ? "FAILED" : "ok", g_checks, g_wrong);
    return g_wrong != 0;
}}
