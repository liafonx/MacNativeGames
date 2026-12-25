// raw_base_gpu <before.metallib> <after.metallib>: the kernel of raw_base.py before and after RawBase.cs against a scan of the pools
#import <Metal/Metal.h>
#include "../../totk/third_party/d2r_gfx/gfx/nvn/nvn_gmem_pages.h"
#define POOLS 48u
#define QUERIES 4096u
#define RECORDS 256u
#define FIRST UINT64_C(0x1ffffe)   // the pools lie on both sides of a 4 GB line
#define PAGES 512u
#define REQ(x, ...) do { if (!(x)) { printf(__VA_ARGS__); puts(""); return 1; } } while (0)
static uint64_t seed = UINT64_C(0x9e3779b97f4a7c15);
static uint64_t rnd(uint64_t n) { seed ^= seed << 13; seed ^= seed >> 7; seed ^= seed << 17; return seed % n; }
int main(int argc, char **argv) { @autoreleasepool {
    REQ(argc == 3, "usage: raw_base_gpu <before.metallib> <after.metallib>");
    id<MTLDevice> d = MTLCreateSystemDefaultDevice(); NSError *e = nil; REQ(d, "no Metal device");
    id<MTLComputePipelineState> ps[2];
    for (int i = 0; i < 2; i++) { id<MTLLibrary> l = [d newLibraryWithURL:[NSURL fileURLWithPath:@(argv[i + 1])] error:&e]; id<MTLFunction> f = [l newFunctionWithName:@"main0"];
        ps[i] = f ? [d newComputePipelineStateWithFunction:f error:&e] : nil; REQ(ps[i], "%s: %s", argv[i + 1], e.localizedDescription.UTF8String); }
    // sorted pools of 1 to 16 pages, some side by side, some with a hole between them
    static id<MTLBuffer> mem[POOLS]; static gmem_range now[POOLS]; uint64_t at = FIRST; uint32_t n = 0;
    for (; n < POOLS; n++) { uint64_t len = 1 + rnd(rnd(3) ? 4 : 16); at += rnd(2) ? 0 : rnd(6); if (at + len > FIRST + PAGES) break;
        mem[n] = [d newBufferWithLength:(NSUInteger)(len << GMEM_PAGE_SHIFT) options:MTLResourceStorageModeShared]; REQ(mem[n], "pool buffer");
        for (uint32_t *w = mem[n].contents, i = 0; i < (len << GMEM_PAGE_SHIFT) / 4; i++) w[i] = 1 + (uint32_t)rnd(UINT32_MAX);
        now[n] = (gmem_range){at << GMEM_PAGE_SHIFT, (at + len) << GMEM_PAGE_SHIFT, 0, 0}; now[n].delta = mem[n].gpuAddress - now[n].lo; at += len; }
    REQ(n > 20, "only %u pools", n);
    id<MTLBuffer> pages = [d newBufferWithLength:sizeof(gmem_page_head) + RECORDS * sizeof(gmem_record) + (PAGES + 1) * 2 options:MTLResourceStorageModeShared]; uint8_t *c = pages.contents; const size_t head = sizeof(gmem_page_head), map = head + RECORDS * sizeof(gmem_record);
    *(gmem_page_head *)c = (gmem_page_head){pages.gpuAddress + map, pages.gpuAddress + head, FIRST, PAGES}; static uint32_t freed[RECORDS];
    gmem_pages t = {(uint16_t *)(c + map), (gmem_record *)(c + head), FIRST, PAGES, RECORDS, 1, freed, 0, 0}; REQ(gmem_pages_update(&t, NULL, 0, now, n), "records");
    id<MTLBuffer> table = [d newBufferWithLength:(n + 1) * 32 options:MTLResourceStorageModeShared]; memcpy((uint8_t *)table.contents + 32, now, n * 32); ((uint64_t *)table.contents)[0] = pages.gpuAddress; ((uint32_t *)table.contents)[4] = n + 1;   // as gmem_map_gpu
    id<MTLBuffer> s0 = [d newBufferWithLength:64 options:MTLResourceStorageModeShared], in = [d newBufferWithLength:QUERIES * 16 options:MTLResourceStorageModeShared], args = [d newBufferWithLength:16 options:MTLResourceStorageModeShared], out[2];
    ((uint64_t *)args.contents)[0] = s0.gpuAddress; ((uint64_t *)args.contents)[1] = table.gpuAddress; for (int i = 0; i < 2; i++) out[i] = [d newBufferWithLength:QUERIES * 20 options:MTLResourceStorageModeShared];
    id<MTLCommandQueue> q = [d newCommandQueue]; unsigned long checked = 0, hits = 0, outside = 0;
    uint32_t (^host)(uint64_t) = ^uint32_t(uint64_t a) { for (uint32_t i = 0; i < n; i++) if (a >= now[i].lo && a < now[i].hi) return *(uint32_t *)((uint8_t *)mem[i].contents + (a - now[i].lo)); return 0; };
    for (uint32_t round = 0; round < 3 * POOLS; round++) {
        uint32_t k = (uint32_t)rnd(n); uint64_t base = round % 8 == 7 ? rnd(UINT64_MAX) & ~UINT64_C(3) : round % 8 == 6 ? 0 : now[k].lo + (rnd(now[k].hi - now[k].lo) & ~UINT64_C(3)); ((uint64_t *)s0.contents)[1] = base;
        uint32_t *v = in.contents; static uint64_t want[QUERIES][2];
        for (uint32_t i = 0; i < QUERIES; i++) { uint64_t a[2]; for (int j = 0; j < 2; j++) { uint32_t m = i % 4 == 0 ? (uint32_t)rnd(n) : k; uint64_t edge = rnd(2) ? now[m].lo : now[m].hi;
                a[j] = i % 4 == 1 ? edge + (rnd(12) - 6) * 4 : i % 4 == 2 ? (FIRST << GMEM_PAGE_SHIFT) - 65536 + (rnd((PAGES << GMEM_PAGE_SHIFT) + 131072) & ~UINT64_C(3)) : now[m].lo + (rnd(now[m].hi - now[m].lo) & ~UINT64_C(3)); }
            // the kernel adds the offset with the carry of the low halves: offset = address - pointer
            uint64_t offset = a[0] - base; v[i * 4] = (uint32_t)offset; v[i * 4 + 1] = (uint32_t)(offset >> 32); v[i * 4 + 2] = (uint32_t)a[1]; v[i * 4 + 3] = (uint32_t)(a[1] >> 32); want[i][0] = a[0]; want[i][1] = a[1]; }
        id<MTLCommandBuffer> cb = [q commandBuffer];
        for (int i = 0; i < 2; i++) { id<MTLComputeCommandEncoder> ce = [cb computeCommandEncoder]; [ce setComputePipelineState:ps[i]]; [ce setBuffer:args offset:0 atIndex:0]; [ce setBuffer:in offset:0 atIndex:1]; [ce setBuffer:out[i] offset:0 atIndex:2];
            for (uint32_t p = 0; p < n; p++) [ce useResource:mem[p] usage:MTLResourceUsageRead]; [ce useResource:pages usage:MTLResourceUsageRead]; [ce useResource:table usage:MTLResourceUsageRead]; [ce useResource:s0 usage:MTLResourceUsageRead];
            [ce dispatchThreads:MTLSizeMake(QUERIES, 1, 1) threadsPerThreadgroup:MTLSizeMake(32, 1, 1)]; [ce endEncoding]; }
        [cb commit]; [cb waitUntilCompleted]; REQ(cb.status == MTLCommandBufferStatusCompleted, "GPU: %s", cb.error.localizedDescription.UTF8String);
        for (int i = 0; i < 2; i++) for (uint32_t j = 0; j < QUERIES; j++) { const uint32_t *o = (const uint32_t *)out[i].contents + j * 5; uint64_t a = want[j][0]; const uint32_t x[5] = {host(a), host(a), host(a + 4), host(a + 8), host(want[j][1])};
            for (int w = 0; w < 5; w++) { REQ(o[w] == x[w], "%s: round %u query %u value %d: address %#llx pointer %#llx got %#x expected %#x", i ? "after" : "before", round, j, w, (unsigned long long)(w == 4 ? want[j][1] : a), (unsigned long long)base, o[w], x[w]); checked++; hits += x[w] != 0; }
            if (i) outside += !(base >= now[k].lo && base < now[k].hi && a >= now[k].lo && a < now[k].hi); }
    }
    REQ(hits > checked / 4 && hits < checked && outside > 1000, "the queries miss a case: %lu of %lu in a pool, %lu outside the pointer's pool", hits, checked, outside);
    printf("{\"probe\":\"raw_base\",\"status\":\"pass\",\"checked\":%lu,\"in_pool\":%lu,\"outside_pointer_pool\":%lu,\"device\":\"%s\"}\n", checked, hits, outside, d.name.UTF8String); return 0; } }
