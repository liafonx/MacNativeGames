/* games/oot/runtime/oot_texture_heap.h without the game: the veneer runs natively, and the walk finds the largest hole of a
   made-up heap. */
#include "../games/oot/runtime/oot_texture_heap.h"
#include <assert.h>
#include <sys/mman.h>

void *runtime_hle_wrap_named(void *fn, const char *name) { (void)name; return fn; }
void runtime_fail(const char *what) { fprintf(stderr, "%s\n", what); abort(); }

/* A heap of blocks: headers of 0x40 bytes one after the other, as the walk reads them. */
enum { BLOCKS = 600, HEADER = 0x40 };
#define MEMORY (1024ull << 20)
static uint8_t g_mgr[0x400], g_heap[0x2000];
static _Alignas(8) uint8_t g_blocks[(BLOCKS + 1) * HEADER];
static const uint64_t g_memory = 0x123450000;   /* nobody reads it */
static uint64_t g_at; static int g_n;
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void block(int hole, uint64_t size) {
    uint8_t *b = g_blocks + g_n++ * HEADER;
    assert(g_n <= BLOCKS && g_at + size <= MEMORY);
    put32(b, hole ? OOT_TEX_HOLE : 0x1234u); put32(b + OOT_TEX_NEXT, HEADER / 8);
    put64(b + OOT_TEX_AT, g_memory + g_at); put64(b + OOT_TEX_SIZE, size);
    g_at += size; put64(g_heap + OOT_TEX_LAST, (uint64_t)(uintptr_t)(g_blocks + g_n * HEADER));
}
static void begin(void) { g_at = 0; g_n = 0; put64(g_heap + OOT_TEX_FIRST, (uint64_t)(uintptr_t)g_blocks); }

/* What the veneer calls, in order. */
static char g_calls[64]; static uintptr_t g_arg[64]; static unsigned g_ncalls;
static void note(char c, const void *a) { assert(g_ncalls < 63); g_calls[g_ncalls] = c; g_arg[g_ncalls++] = (uintptr_t)a; g_calls[g_ncalls] = 0; }
static void f_lock(void *l) { note('l', l); }
static void f_unlock(void *l) { note('u', l); }
static void f_update(void *m) { note('U', m); }
static uint64_t f_host(uint8_t *m, uint64_t locked) { note(locked ? 'H' : 'h', m); return oot_texture_heap_turn(m, locked); }

static uint32_t *g_code;
static void jump(unsigned at, void (*f)(void *)) { g_code[at] = 0x58000050u; g_code[at + 1] = 0xd61f0200u; memcpy(g_code + at + 2, &f, 8); }   /* ldr x16, 8; br x16 */
static void veneer(void) {
    const size_t page = 0x4000; const uint64_t base = 0x10000;
    g_code = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0); assert(g_code != MAP_FAILED);
    jump(64, f_lock); jump(80, f_unlock); jump(96, f_update);
    uint32_t w[OOT_TEX_WORDS];
    assert(!oot_texture_heap_veneer(base, base + 96 * 4, base + 64 * 4, base + 80 * 4, (uint64_t)(uintptr_t)f_host, w));
    memcpy(g_code, w, sizeof w);
    assert(oot_texture_heap_veneer(base, base + (1ull << 30), base, base, 1, w));   /* too far */
    assert(!mprotect(g_code, page, PROT_READ | PROT_EXEC)); __builtin___clear_cache((char *)g_code, (char *)g_code + page);
}
static void frame(void) { void (*f)(void *); memcpy(&f, &(void *){g_code}, sizeof f); f(g_mgr); }
static void frames(unsigned n) { for (unsigned i = 0; i < n; i++) { g_ncalls = 0; frame(); } }
static int compaction(void) { return (oot_tex_u32(g_mgr + OOT_TEX_FLAGS) & OOT_TEX_COMPACT) != 0; }

static uint32_t g_seed = 7;
static unsigned rnd(unsigned n) { g_seed = g_seed * 1664525u + 1013904223u; return (g_seed >> 8) % n; }

int main(void) {
    put64(g_mgr + OOT_TEX_HEAP, (uint64_t)(uintptr_t)g_heap);
    put64(g_mgr + OOT_TEX_MEMORY, g_memory); put64(g_mgr + OOT_TEX_MEMORY_END, g_memory + MEMORY);
    veneer();

    /* not ready: the game's update alone */
    frame(); assert(!strcmp(g_calls, "U") && g_arg[0] == (uintptr_t)g_mgr);
    /* ready: the host before the update; the walk under the lock in every 16th frame */
    put32(g_mgr + OOT_TEX_FLAGS, 0x20 | OOT_TEX_READY | OOT_TEX_COMPACT);
    begin(); block(0, 100ull << 20); block(1, MEMORY - g_at);
    for (unsigned i = 1; i <= 2 * OOT_TEX_TURN; i++) {
        frames(1);
        assert(!strcmp(g_calls, i % OOT_TEX_TURN ? "hU" : "hlHuU"));
        if (i % OOT_TEX_TURN == 0) assert(g_arg[1] == (uintptr_t)g_heap + 8 && g_arg[3] == g_arg[1]);
        assert(g_arg[g_ncalls - 1] == (uintptr_t)g_mgr && oot_tex_u64(g_mgr + OOT_TEX_KEEP_FREE) == MEMORY);
    }
    assert(oot_tex_u32(g_mgr + OOT_TEX_FLAGS) == (0x20 | OOT_TEX_READY));   /* one large hole: no compaction */

    /* the compaction starts below 128 MB and ends at 256 MB */
    const struct { unsigned hole; int on; } S[] = { { 300, 0 }, { 200, 0 }, { 129, 0 }, { 127, 1 }, { 200, 1 }, { 255, 1 }, { 256, 0 }, { 130, 0 } };
    for (unsigned i = 0; i < sizeof S / sizeof *S; i++) {
        begin(); block(1, 50ull << 20); block(0, 1ull << 20); block(1, (uint64_t)S[i].hole << 20); block(0, MEMORY - g_at);
        frames(OOT_TEX_TURN); assert(compaction() == S[i].on);
    }

    /* random heaps */
    for (unsigned turn = 0; turn < 300; turn++) {
        begin(); uint64_t largest = 0;
        for (int hole = (int)rnd(2); g_n < BLOCKS - 1 && g_at < MEMORY; hole = !hole) {
            uint64_t n = (1 + rnd(rnd(4) ? 40 : 4000)) * 0x1000ull; if (g_at + n > MEMORY) n = MEMORY - g_at;
            if (hole && n > largest) largest = n;
            block(hole, n);
        }
        assert(oot_tex_largest_hole(g_heap) == largest);
    }

    /* the installer: another build keeps the game's own code; update 131072 gets the call */
    Module m = {0}; m.size = 0x5000000; m.base = mmap(NULL, m.size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0); assert(m.base != MAP_FAILED);
    m.text_end = 0x3c461d0; m.key_off = 0x4ea0000; m.patch_off = 0x4eb0000; m.file_size = m.patch_off;
    static uint8_t zero[OOT_TEX_WORDS * 4]; const uint64_t stub = oot_pad_begin(&m) + OOT_TEX_STUB;
    oot_texture_heap_install(&m); assert(!memcmp(m.base + stub, zero, sizeof zero));
    for (unsigned i = 0; i < sizeof OOT_TEX_CONTEXT / sizeof *OOT_TEX_CONTEXT; i++) memcpy(m.base + OOT_TEX_CONTEXT[i].at, OOT_TEX_CONTEXT[i].w, OOT_TEX_CONTEXT[i].n * 4);
    m.base[stub + 40] = 1; oot_texture_heap_install(&m); assert(oot_tex_u32(m.base + OOT_TEX_SITE) == OOT_TEX_CONTEXT[0].w[0]); m.base[stub + 40] = 0;   /* somebody else's code there */
    oot_texture_heap_install(&m);
    assert(oot_tex_u32(m.base + OOT_TEX_SITE) == (oot_vr_b(OOT_TEX_SITE, stub) | 0x80000000u) && oot_tex_u32(m.base + stub + 23 * 4) == oot_vr_b(stub + 23 * 4, OOT_TEX_UPDATE));
    puts("oot texture heap: veneer, compaction bit, largest hole: ok");
    return 0;
}
