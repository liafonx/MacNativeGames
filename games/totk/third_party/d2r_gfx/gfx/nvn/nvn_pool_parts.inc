/* The parts of a large memory pool that the GPU uses (part of nvn_mtl.m).

   The residency set wires every page of an allocation, and a page nobody has written gets its memory at that moment. Ocarina
   of Time binds 3 MiB of its render-target pool (686 MiB, the pictures themselves are Metal textures) to a compute shader, and
   keeps 6 MiB of small buffers in a pool of 88 MiB: with whole pools 740 MiB of a 16 GB Mac were wired for nothing, and macOS
   compressed and read back the game's own memory all the time.

   So a pool of mtl_pool_part_min() bytes or more enters the set in parts of whole MiB. A part is made for the bytes a lookup
   names, for each NVN buffer in the pool and for a picture whose address the game asks for (mtl_range_addressed), and stays
   until the pool goes. The parts of a pool never overlap: one that would is made again over the whole of them, and the Metal
   buffer of the smaller one stays in the set, because encoded commands may name it. A lookup without a length (a pointer the
   shader loads) takes the part that holds the address: the NVN buffer around it lies in one part. The whole pool enters the
   set, as every smaller pool does, when the game asks for the pool's own address (any byte of it may be read) and when such an
   address lies in no part. OOT_POOL_PARTS=<MiB> sets the size a pool needs, 0: whole pools.

   Every function here runs with g_mu held, but pool_part_make gives it back while Metal makes the buffer: that waits for
   pages other threads hold (nvn_dirty_map_begin), and those may be waiting for g_mu. */
#ifdef GAME_OOT
#define POOL_PART_MIN 32
#else
#define POOL_PART_MIN 0
#endif
#define POOL_PART_UNIT ((uintptr_t)1 << 20)
static pidx_ent *pool_query(uintptr_t addr, uint64_t len);
static pidx g_parts;   // key: the pool's (its guest address)
typedef struct { const void *pool; void *buf; uint64_t bytes; } pool_part_buf;
static pool_part_buf *g_part_bufs; static int g_npart_bufs, g_cpart_bufs;   // every buffer made for a part that is still in the set
uint64_t mtl_pool_part_min(void) {
    static uint64_t min = UINT64_MAX;
    if (min == UINT64_MAX) { const char *e = getenv("OOT_POOL_PARTS"); min = (uint64_t)(e ? atol(e) : POOL_PART_MIN) << 20;
        if (e) MLOG("OOT_POOL_PARTS=%s: memory pools of %llu MiB or more enter the residency set in parts (0: whole pools)", e, (unsigned long long)(min >> 20)); }
    return min;
}
static int pool_in_parts(const pidx_ent *p) { uint64_t min = mtl_pool_part_min(); return min && !p->res && p->hi - p->lo >= min; }
static const pidx_ent *pool_part_find(const pidx_ent *p, uintptr_t lo, uintptr_t hi) {
    for (int i = pidx_upper(&g_parts, lo) - 1; i >= 0 && g_parts.maxhi[i] >= hi; i--)
        if (g_parts.e[i].key == p->key && g_parts.e[i].hi >= hi) return &g_parts.e[i];
    return NULL;
}
/* The pages a new part over [lo, hi) takes: whole MiB, and all of each part it overlaps; with `take` those leave the index.
   One pass finds them all: the parts are disjoint, so none overlaps another one that joins. */
static void pool_part_span(const pidx_ent *p, uintptr_t lo, uintptr_t hi, int take, uintptr_t *from, uintptr_t *to) {
    const uintptr_t pg = (uintptr_t)getpagesize(), end = (p->hi + pg - 1) & ~(pg - 1);
    const uintptr_t a = MAX(p->base, lo & ~(POOL_PART_UNIT - 1)), b = MIN(end, (hi + POOL_PART_UNIT - 1) & ~(POOL_PART_UNIT - 1));
    *from = a; *to = b;
    for (int i = 0; i < g_parts.n; i++) {
        const pidx_ent q = g_parts.e[i];
        if (q.key != p->key || q.hi <= a || q.lo >= b) continue;
        *from = MIN(*from, q.base); *to = MAX(*to, (q.hi + pg - 1) & ~(pg - 1));
        if (take) { memmove(g_parts.e + i, g_parts.e + i + 1, (size_t)(g_parts.n - i - 1) * sizeof *g_parts.e); g_parts.n--; pidx_fix_maxhi(&g_parts, i--); }
    }
}
static void pool_part_make(const pidx_ent *pool, uintptr_t lo, uintptr_t hi) {   // the caller looks everything up again
    uintptr_t a, b, a2, b2;
    pool_part_span(pool, lo, hi, 0, &a, &b);
    pthread_mutex_unlock(&g_mu);
    id<MTLBuffer> buf = pool_buffer_make(a, b, (const void *)a, b - a);
    pthread_mutex_lock(&g_mu);
    const pidx_ent *p = pool_query(lo, hi - lo);
    if (!p || !pool_in_parts(p) || pool_part_find(p, lo, hi)) return;   // the pool went, or another thread was here meanwhile
    pool_part_span(p, lo, hi, 0, &a2, &b2); if (a2 != a || b2 != b) return;
    pool_part_span(p, lo, hi, 1, &a2, &b2);
    if (g_npart_bufs == g_cpart_bufs) { g_cpart_bufs = g_cpart_bufs ? g_cpart_bufs * 2 : 32; g_part_bufs = realloc(g_part_bufs, (size_t)g_cpart_bufs * sizeof *g_part_bufs); if (!g_part_bufs) MDIE("memory pool parts: out of memory"); }
    g_part_bufs[g_npart_bufs++] = (pool_part_buf){p->key, (__bridge void *)buf, b - a};
    [g_keep addObject:buf]; res_add(buf); res_commit(); g_pool_res_n++; g_pool_res_bytes += b - a;
    pidx_ent e = {.lo = MAX(a, p->lo), .hi = MIN(b, p->hi), .base = a, .buf = (__bridge void *)buf, .gpu = buf.gpuAddress, .key = p->key, .res = 1};
    if (!pidx_insert(&g_parts, &e)) MDIE("memory pool parts: index");
    atomic_store_explicit(&g_pool_drop_gen, atomic_fetch_add_explicit(&g_pool_gen, 1, memory_order_release) + 1, memory_order_release);   // the raw table and the threads' lookups are made again
    static unsigned made; if (++made <= 8 || !(made & (made - 1)))
        MLOG("[pool-part] #%u: %llu KiB at +%#llx of the %llu MiB pool %#llx (%d parts, %d buffers)", made, (unsigned long long)((b - a) >> 10), (unsigned long long)(a - p->base),
             (unsigned long long)((p->hi - p->lo) >> 20), (unsigned long long)p->lo, g_parts.n, g_npart_bufs);
}
static void pool_part_whole(pidx_ent *p, int origin) {   // all of a pool that has been in parts
    pool_res(p, origin);
    atomic_store_explicit(&g_pool_drop_gen, atomic_fetch_add_explicit(&g_pool_gen, 1, memory_order_release) + 1, memory_order_release);   // the raw table has only its parts
}
/* The pool that holds [addr, addr + len], and in *part what a lookup answers with: the pool itself, or the part of a large
   one. In the residency set on return. NULL: in no pool. */
static pidx_ent *pool_find_resident(uintptr_t addr, uint64_t len, int origin, const pidx_ent **part) {
    for (;;) {
        pidx_ent *p = pool_query(addr, len);
        if (!p) return NULL;
        *part = p;
        if (pool_in_parts(p)) {
            const pidx_ent *q = pool_part_find(p, addr, addr + (uintptr_t)len);
            if (q) { *part = q; return p; }
            if (len > 1) { pool_part_make(p, addr, addr + (uintptr_t)len); continue; }
            static int said; if (said++ < 8) MLOG("【红】[pool-part] pointer %#llx (+%#llx) lies in no part of its %llu MiB pool: the whole pool enters the residency set", (unsigned long long)addr,
                                                   (unsigned long long)(addr - p->lo), (unsigned long long)((p->hi - p->lo) >> 20));
            pool_part_whole(p, origin);
        }
        pool_res(p, origin);
        return p;
    }
}
/* The game knows the GPU address of these bytes: a shader may load it as a pointer. */
void mtl_range_addressed(const void *mem, uint64_t size) {
    const uintptr_t lo = (uintptr_t)mem; const pidx_ent *p;
    if (!lo || !size || !mtl_pool_part_min()) return;
    pthread_mutex_lock(&g_mu);
    while ((p = pool_query(lo, size)) && pool_in_parts(p) && !pool_part_find(p, lo, lo + size)) pool_part_make(p, lo, lo + size);
    pthread_mutex_unlock(&g_mu);
}
/* The game knows the address of the pool itself. */
void mtl_pool_addressed_whole(const void *mem, uint64_t size) {
    if (!mem || !size || !mtl_pool_part_min()) return;
    pthread_mutex_lock(&g_mu);
    pidx_ent *p = pool_query((uintptr_t)mem, size);
    if (p && pool_in_parts(p)) pool_part_whole(p, 2);
    pthread_mutex_unlock(&g_mu);
}
static void pool_parts_drop(const void *pool) {   // the pool is gone (mtl_pool_del)
    while (pidx_remove(&g_parts, pool, NULL)) {}
    for (int i = 0; i < g_npart_bufs;) {
        if (g_part_bufs[i].pool != pool) { i++; continue; }
        __unsafe_unretained id<MTLBuffer> buf = (__bridge id<MTLBuffer>)g_part_bufs[i].buf;
        res_remove(buf); g_pool_res_n--; g_pool_res_bytes -= g_part_bufs[i].bytes;
        g_part_bufs[i] = g_part_bufs[--g_npart_bufs];
        [g_keep removeObjectIdenticalTo:buf];
    }
}
