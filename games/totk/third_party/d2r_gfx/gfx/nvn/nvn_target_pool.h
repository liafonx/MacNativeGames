#pragma once
/* Room for the game's picture buffers in a few big blocks of GPU memory that stay resident (Tears of the Kingdom NS2, Mac).

   New GPU memory is made ready on the thread that first asks for it: the system finds, clears and wires the pages, 0.1 to
   0.5 ms a megabyte. With dynamic resolution this game lays its picture buffers out anew at every step, 80 to 190 MB, and the
   drawing thread stood still for 20 to 82 ms at such a step: six of the eight longest stalls in 210 s of flying
   (2026-12-31), and more with less free memory. The blocks are made ready on another thread, so a new layout costs the
   drawing thread its texture objects and no memory.

   tpool: which parts of the blocks are free. The caller holds a lock. */
#include <stdint.h>
#include <string.h>
enum { TPOOL_BLOCKS = 16, TPOOL_HOLES = 1024 };
typedef struct { uint64_t lo, hi; } tpool_hole;
typedef struct { uint64_t size, unused; int n; tpool_hole hole[TPOOL_HOLES]; } tpool_block;   // hole[]: by address, with used bytes between any two
typedef struct { int n; tpool_block block[TPOOL_BLOCKS]; } tpool;

/* A block of `size` bytes, all free: its number, or -1 when the pool has as many blocks as it can hold. */
static inline int tpool_add(tpool *p, uint64_t size) {
    if (p->n == TPOOL_BLOCKS || !size) return -1;
    tpool_block *b = &p->block[p->n];
    b->size = b->unused = size; b->n = 1; b->hole[0] = (tpool_hole){0, size};
    return p->n++;
}
/* `size` bytes at a multiple of `align` (a power of two), in the smallest hole that has them: the block's number and *at, or -1. */
static inline int tpool_take(tpool *p, uint64_t size, uint64_t align, uint64_t *at) {
    int in = -1, h = 0; uint64_t rest = UINT64_MAX;
    if (!size) return -1;
    if (!align) align = 1;
    for (int i = 0; i < p->n; i++) {
        const tpool_block *b = &p->block[i];
        if (b->unused < size) continue;
        for (int k = 0; k < b->n; k++) {
            const uint64_t lo = (b->hole[k].lo + align - 1) & ~(align - 1), hi = b->hole[k].hi;
            if (lo >= hi || hi - lo < size || hi - b->hole[k].lo - size >= rest) continue;
            if (lo > b->hole[k].lo && lo + size < hi && b->n == TPOOL_HOLES) continue;   // no slot for a second hole
            rest = hi - b->hole[k].lo - size; in = i; h = k;
        }
    }
    if (in < 0) return -1;
    tpool_block *b = &p->block[in]; const tpool_hole was = b->hole[h];
    const uint64_t lo = (was.lo + align - 1) & ~(align - 1), hi = lo + size;
    if (lo > was.lo && hi < was.hi) {
        memmove(&b->hole[h + 2], &b->hole[h + 1], (size_t)(b->n - h - 1) * sizeof b->hole[0]);
        b->hole[h] = (tpool_hole){was.lo, lo}; b->hole[h + 1] = (tpool_hole){hi, was.hi}; b->n++;
    } else if (lo > was.lo) b->hole[h].hi = lo;
    else if (hi < was.hi) b->hole[h].lo = hi;
    else { memmove(&b->hole[h], &b->hole[h + 1], (size_t)(b->n - h - 1) * sizeof b->hole[0]); b->n--; }
    b->unused -= size; *at = lo;
    return in;
}
/* The bytes a take gave are free again. Returns 0 when the block has no slot left to note them: they stay used. */
static inline int tpool_give(tpool *p, int block, uint64_t at, uint64_t size) {
    tpool_block *b = &p->block[block]; int i = 0;
    while (i < b->n && b->hole[i].lo < at) i++;
    const int before = i > 0 && b->hole[i - 1].hi == at, after = i < b->n && b->hole[i].lo == at + size;
    if (before && after) {
        b->hole[i - 1].hi = b->hole[i].hi;
        memmove(&b->hole[i], &b->hole[i + 1], (size_t)(b->n - i - 1) * sizeof b->hole[0]); b->n--;
    } else if (before) b->hole[i - 1].hi = at + size;
    else if (after) b->hole[i].lo = at;
    else {
        if (b->n == TPOOL_HOLES) return 0;
        memmove(&b->hole[i + 1], &b->hole[i], (size_t)(b->n - i) * sizeof b->hole[0]);
        b->hole[i] = (tpool_hole){at, at + size}; b->n++;
    }
    b->unused += size;
    return 1;
}
static inline uint64_t tpool_unused(const tpool *p) { uint64_t n = 0; for (int i = 0; i < p->n; i++) n += p->block[i].unused; return n; }
static inline uint64_t tpool_largest(const tpool *p) {
    uint64_t n = 0;
    for (int i = 0; i < p->n; i++) for (int k = 0; k < p->block[i].n; k++) { const uint64_t s = p->block[i].hole[k].hi - p->block[i].hole[k].lo; if (s > n) n = s; }
    return n;
}

#ifdef __OBJC__
/* The blocks and the textures placed in them (nvn_mtl.m). A block joins a residency set of its own on a helper thread, and only
   then can textures lie in it. A texture's bytes are free again when the texture itself goes: the deferred release has waited
   for the last GPU work that used it. A texture that finds no room has memory of its own. The blocks are all made at the
   start, while the Mac has free memory: one more in the middle of a game stops every thread that needs a page (35 to 155 ms).
   TOTK_TARGET_POOL_MB: the size in MB (0: every picture buffer has memory of its own). With the pool on, picture buffers that
   nobody holds keep at most TPOOL_IDLE_MB (nvn_mtl.m stor_budget_mb): to make one again costs no new memory. */
enum { TPOOL_BLOCK_MB = 128, TPOOL_START_MB = 768, TPOOL_MOST_MB = 1024, TPOOL_IDLE_MB = 96 };
static tpool g_tpool; static id<MTLHeap> __strong g_tpool_heap[TPOOL_BLOCKS]; static id<MTLResidencySet> g_tpool_res;
static pthread_mutex_t g_tpool_mu = PTHREAD_MUTEX_INITIALIZER;   // the pool and the counts below
static uint64_t g_tpool_placed, g_tpool_live, g_tpool_most, g_tpool_missed, g_tpool_missed_bytes;
@interface NvPoolRoom : NSObject { @public int block; uint64_t at, size; } @end
@implementation NvPoolRoom
- (void)dealloc { pthread_mutex_lock(&g_tpool_mu); g_tpool_live--; tpool_give(&g_tpool, block, at, size); pthread_mutex_unlock(&g_tpool_mu); }
@end
static char g_tpool_room_key;

static int target_pool_mb(void) {
    static int mb = -1;
    if (mb < 0) { const char *e = getenv("TOTK_TARGET_POOL_MB"); mb = e && *e ? atoi(e) : TPOOL_START_MB; if (mb < 0) mb = 0; if (mb > TPOOL_MOST_MB) mb = TPOOL_MOST_MB; }
    return mb;
}
/* Once, when the queues exist: a helper thread makes the blocks, one after the other. */
static void target_pool_start(void) {
    const int blocks = (target_pool_mb() + TPOOL_BLOCK_MB - 1) / TPOOL_BLOCK_MB;
    if (!blocks) return;
    MTLResidencySetDescriptor *rd = [MTLResidencySetDescriptor new]; rd.initialCapacity = TPOOL_BLOCKS;
    g_tpool_res = [g_dev newResidencySetWithDescriptor:rd error:nil];
    if (!g_tpool_res) return;
    [g_q addResidencySet:g_tpool_res]; [g_q4 addResidencySet:g_tpool_res];
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ @autoreleasepool {
        MTLHeapDescriptor *hd = [MTLHeapDescriptor new];
        hd.type = MTLHeapTypePlacement; hd.storageMode = MTLStorageModePrivate; hd.hazardTrackingMode = MTLHazardTrackingModeUntracked; hd.size = (NSUInteger)TPOOL_BLOCK_MB << 20;
        const uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW); int n = 0;
        for (; n < blocks; n++) {
            id<MTLHeap> heap = [g_dev newHeapWithDescriptor:hd];
            if (!heap) break;
            [g_tpool_res addAllocation:heap]; [g_tpool_res commit]; [g_tpool_res requestResidency];
            pthread_mutex_lock(&g_tpool_mu); g_tpool_heap[tpool_add(&g_tpool, hd.size)] = heap; pthread_mutex_unlock(&g_tpool_mu);
        }
        MLOG("[target-pool] %d of %d blocks of %d MB ready in %.1f ms", n, blocks, TPOOL_BLOCK_MB, (clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0) / 1e6);
    } });
}
/* A private texture in the pool, or nil: the caller then makes one with memory of its own. */
static id<MTLTexture> target_pool_texture(MTLTextureDescriptor *d) {
    if (!g_tpool_res || d.storageMode != MTLStorageModePrivate || d.textureType == MTLTextureTypeTextureBuffer) return nil;
    const MTLSizeAndAlign need = [g_dev heapTextureSizeAndAlignWithDescriptor:d];
    if (!need.size) return nil;
    uint64_t at = 0; id<MTLHeap> heap = nil;
    pthread_mutex_lock(&g_tpool_mu);
    const int b = tpool_take(&g_tpool, need.size, need.align, &at);
    if (b >= 0) { heap = g_tpool_heap[b]; g_tpool_placed++; g_tpool_live++; }
    else { g_tpool_missed++; g_tpool_missed_bytes += need.size; }
    const uint64_t used = (uint64_t)g_tpool.n * ((uint64_t)TPOOL_BLOCK_MB << 20) - tpool_unused(&g_tpool);
    if (used > g_tpool_most) g_tpool_most = used;
    pthread_mutex_unlock(&g_tpool_mu);
    if (b < 0) return nil;
    NvPoolRoom *room = [NvPoolRoom new]; room->block = b; room->at = at; room->size = need.size;   // gives the bytes back also when the texture is not made
    const MTLHazardTrackingMode was = d.hazardTrackingMode; d.hazardTrackingMode = MTLHazardTrackingModeUntracked;   // the block's: a description copied from another texture can ask for tracking
    id<MTLTexture> t = [heap newTextureWithDescriptor:d offset:at];
    d.hazardTrackingMode = was;
    if (t) objc_setAssociatedObject(t, &g_tpool_room_key, room, OBJC_ASSOCIATION_RETAIN_NONATOMIC);
    return t;
}
static void target_pool_report(void) {
    if (!g_tpool_res) return;
    pthread_mutex_lock(&g_tpool_mu);
    MLOG("[target-pool] %d blocks of %d MB: %llu textures in %llu MB, at most %llu MB, largest hole %llu MB; placed %llu so far, no room for %llu (%llu MB)", g_tpool.n, TPOOL_BLOCK_MB, (unsigned long long)g_tpool_live,
         (unsigned long long)(((uint64_t)g_tpool.n * ((uint64_t)TPOOL_BLOCK_MB << 20) - tpool_unused(&g_tpool)) >> 20), (unsigned long long)(g_tpool_most >> 20), (unsigned long long)(tpool_largest(&g_tpool) >> 20),
         (unsigned long long)g_tpool_placed, (unsigned long long)g_tpool_missed, (unsigned long long)(g_tpool_missed_bytes >> 20));
    pthread_mutex_unlock(&g_tpool_mu);
}
#endif
