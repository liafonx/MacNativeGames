/* The memory of the game's textures (update 131072): agl's texture manager, agl::TextureDataMgr.

   The game keeps its textures in one heap of 2,432 MB. A texture that nothing uses stays there until less than 120 MB are
   free, and a thread ("aglTextureDataMgr::Compaction") moves the others together until the heap has a single hole. On a
   Mac with 16 GB the unused ones are 700 to 1,500 MB in the compressor and in swap. The compaction reads all of that back,
   150 to 300 MB in 150 frames for 30 to 40 s after each arrival, and each texture that moved is a new one for Metal: Hyrule
   Field had frames of 45 to 75 ms.

   Once a frame, before the manager's own update (main+0x777240, called only at main+0x31bfe74):
   - The free space that the manager keeps is set to the whole heap, so its update releases an unused texture at once.
     Coming back to an area takes as long as with the textures still there (8 to 12 s).
   - The bit that asks for a compaction in every frame is set only while the largest hole is small. The largest texture
     seen has 57 MB.
   A walk over the heap's blocks holds the heap's read lock, as the game's own walks do (main+0x112ddd4): no block changes
   meanwhile.
   Mac only. OOT_TEXTURE_HEAP=0 leaves the game's own cache and compaction. */
#pragma once
#include "runtime.h"
#include "oot_stub_area.h"
#include "oot_vr_veneer.h"
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    OOT_TEX_HEAP = 0x40, OOT_TEX_MEMORY = 0x2d0, OOT_TEX_MEMORY_END = 0x2d8,   /* the manager */
    OOT_TEX_KEEP_FREE = 0x340, OOT_TEX_FLAGS = 0x3c0, OOT_TEX_READY = 1, OOT_TEX_COMPACT = 2,
    OOT_TEX_FIRST = 0x1ed0, OOT_TEX_LAST = 0x1ee0,               /* the heap: the headers of its blocks */
    OOT_TEX_NEXT = 4, OOT_TEX_AT = 0x18, OOT_TEX_SIZE = 0x20,    /* a header: the way to the next one in 8 bytes, address, size */
    OOT_TEX_TURN = 16,                                           /* frames from one walk to the next */
    OOT_TEX_WORDS = 26, OOT_TEX_STUB = 0x3800,                   /* the veneer, its place in the stub area */
};
#define OOT_TEX_HOLE 0xd15ab1edu
#define OOT_TEX_SMALL (128ull << 20)     /* the largest hole: a compaction starts below the first and ends above the second */
#define OOT_TEX_LARGE (256ull << 20)

static uint64_t oot_tex_u64(const uint8_t *p) { uint64_t v; memcpy(&v, p, 8); return v; }
static uint32_t oot_tex_u32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

static uint64_t oot_tex_largest_hole(const uint8_t *heap) {
    const uint8_t *b = (const uint8_t *)(uintptr_t)oot_tex_u64(heap + OOT_TEX_FIRST), *last = (const uint8_t *)(uintptr_t)oot_tex_u64(heap + OOT_TEX_LAST);
    uint64_t largest = 0;
    while (b && b != last) {
        const int32_t next = (int32_t)oot_tex_u32(b + OOT_TEX_NEXT);
        if (oot_tex_u32(b) == OOT_TEX_HOLE && oot_tex_u64(b + OOT_TEX_SIZE) > largest) largest = oot_tex_u64(b + OOT_TEX_SIZE);
        if (!next) break;
        b += (int64_t)next * 8;
    }
    return largest;
}

/* On the game's thread that calls the update: first without the lock (1: a walk is due), then with it. */
static uint64_t oot_texture_heap_turn(uint8_t *mgr, uint64_t locked) {
    static unsigned frames;
    if (!locked) {
        const uint64_t all = oot_tex_u64(mgr + OOT_TEX_MEMORY_END) - oot_tex_u64(mgr + OOT_TEX_MEMORY);
        memcpy(mgr + OOT_TEX_KEEP_FREE, &all, 8);
        return ++frames % OOT_TEX_TURN == 0;
    }
    const uint64_t largest = oot_tex_largest_hole((const uint8_t *)(uintptr_t)oot_tex_u64(mgr + OOT_TEX_HEAP));
    _Atomic uint32_t *flags = (_Atomic uint32_t *)(void *)(mgr + OOT_TEX_FLAGS);
    const int on = (atomic_load(flags) & OOT_TEX_COMPACT) != 0, want = largest < (on ? OOT_TEX_LARGE : OOT_TEX_SMALL);
    if (want != on) {
        static int said;
        if (want) atomic_fetch_or(flags, OOT_TEX_COMPACT); else atomic_fetch_and(flags, ~(uint32_t)OOT_TEX_COMPACT);
        if (said++ < 20) fprintf(stderr, "[oot] texture heap: largest hole %llu MB, compaction %s\n", (unsigned long long)(largest >> 20), want ? "on" : "off");
    }
    return 0;
}

/* The veneer in place of `bl update`: x0 the manager, nothing else is alive in the argument registers. Before the
   manager is ready its heap has no memory, and the update returns at once. */
static const char *oot_texture_heap_veneer(uint64_t stub, uint64_t update, uint64_t lock, uint64_t unlock, uint64_t host, uint32_t out[OOT_TEX_WORDS]) {
    const uint32_t bl = 0x80000000u, a = oot_vr_b(stub + 12 * 4, lock), b = oot_vr_b(stub + 20 * 4, unlock), c = oot_vr_b(stub + 23 * 4, update);
    if (!a || !b || !c) return "out of branch range";
    const uint32_t w[OOT_TEX_WORDS] = {
        0x394f0008u,   /*  0 ldrb w8, [x0, #0x3c0] */
        0x360002c8u,   /*  1 tbz  w8, #0, 23 */
        0xa9be7bfdu,   /*  2 stp  x29, x30, [sp, #-32]! */
        0x910003fdu,   /*  3 mov  x29, sp */
        0xf9000be0u,   /*  4 str  x0, [sp, #16] */
        0x52800001u,   /*  5 mov  w1, #0 */
        0x58000250u,   /*  6 ldr  x16, 24 */
        0xd63f0200u,   /*  7 blr  x16 */
        0x340001a0u,   /*  8 cbz  w0, 21 */
        0xf9400be0u,   /*  9 ldr  x0, [sp, #16] */
        0xf9402000u,   /* 10 ldr  x0, [x0, #0x40] */
        0x91002000u,   /* 11 add  x0, x0, #8: the heap's reader and writer lock */
        a | bl,        /* 12 bl   nn::os::AcquireReadLock */
        0xf9400be0u,   /* 13 ldr  x0, [sp, #16] */
        0x52800021u,   /* 14 mov  w1, #1 */
        0x58000130u,   /* 15 ldr  x16, 24 */
        0xd63f0200u,   /* 16 blr  x16 */
        0xf9400be0u,   /* 17 ldr  x0, [sp, #16] */
        0xf9402000u,   /* 18 ldr  x0, [x0, #0x40] */
        0x91002000u,   /* 19 add  x0, x0, #8 */
        b | bl,        /* 20 bl   nn::os::ReleaseReadLock */
        0xf9400be0u,   /* 21 ldr  x0, [sp, #16] */
        0xa8c27bfdu,   /* 22 ldp  x29, x30, [sp], #32 */
        c,             /* 23 b    update */
        (uint32_t)host, (uint32_t)(host >> 32),
    };
    memcpy(out, w, sizeof w);
    return NULL;
}
static const uint64_t OOT_TEX_SITE = 0x31bfe74, OOT_TEX_UPDATE = 0x777240, OOT_TEX_LOCK = 0x3c41f40, OOT_TEX_UNLOCK = 0x3c41f50;
/* The offsets above, as the game's own code has them. */
static const struct { uint64_t at; unsigned n; uint32_t w[24]; } OOT_TEX_CONTEXT[] = {
    { 0x31bfe74, 1, { 0x9756dcf3 } },                              /* bl update */
    { 0x777258, 2, { 0x394f0008, 0x360006c8 } },                   /* not ready: return */
    { 0x777274, 2, { 0x394f0268, 0x36080088 } },                   /* the compaction bit */
    { 0x7772ec, 3, { 0xf94f7508, 0xf941a269, 0xeb09011f } },       /* free < keep free */
    { 0x112ddbc, 24, { 0xf9402277, 0x910022f5, 0xaa1503e0, 0x94ac5072, 0x370020e0, 0xaa1503e0, 0x94ac505b, 0xf94f6ae9,   /* a walk under the lock */
                       0xf94f72e8, 0x52963daa, 0x2a1f03f6, 0x72ba2b4a, 0x2940312b, 0x93407d8c, 0x8b0c0d29, 0x6b0a017f,
                       0x1a9616d6, 0x7100019f, 0x9a8903e9, 0xeb09011f, 0x54ffff01, 0xb4000075, 0xaa1503e0, 0x94ac504e } },
};
static void oot_texture_heap_install(Module *m) {
    const char *e = getenv("OOT_TEXTURE_HEAP");
    if (oot_pad_in_text()) return;
    if (e && *e == '0') { fprintf(stderr, "[oot] texture heap: the game's own cache and compaction (OOT_TEXTURE_HEAP=0)\n"); return; }
    for (unsigned i = 0; i < sizeof OOT_TEX_CONTEXT / sizeof *OOT_TEX_CONTEXT; i++)
        if (OOT_TEX_CONTEXT[i].at + OOT_TEX_CONTEXT[i].n * 4 > m->text_end || memcmp(m->base + OOT_TEX_CONTEXT[i].at, OOT_TEX_CONTEXT[i].w, OOT_TEX_CONTEXT[i].n * 4)) {
            fprintf(stderr, "[oot] texture heap: main+%#llx differs from update 131072 (a code mod?); the game's own cache and compaction\n",
                    (unsigned long long)OOT_TEX_CONTEXT[i].at);
            return;
        }
    const uint64_t stub = oot_pad_begin(m) + OOT_TEX_STUB;
    uint32_t code[OOT_TEX_WORDS];
    int used = stub + sizeof code > oot_pad_end(m);
    for (unsigned i = 0; !used && i < sizeof code; i++) used = m->base[stub + i] != 0;
    if (used) { fprintf(stderr, "[oot] texture heap: stub area in use; the game's own cache and compaction\n"); return; }
    void *host = runtime_hle_wrap_named((void *)oot_texture_heap_turn, "OoT texture heap");
    const char *err = host ? oot_texture_heap_veneer(stub, OOT_TEX_UPDATE, OOT_TEX_LOCK, OOT_TEX_UNLOCK, (uint64_t)(uintptr_t)host, code) : "no host call left";
    if (err) { fprintf(stderr, "[oot] texture heap: %s; the game's own cache and compaction\n", err); return; }
    const uint32_t call = oot_vr_b(OOT_TEX_SITE, stub) | 0x80000000u;
    memcpy(m->base + stub, code, sizeof code);
    memcpy(m->base + OOT_TEX_SITE, &call, 4);
    fprintf(stderr, "[oot] texture heap: unused textures released at once, compaction only when the largest hole is under %llu MB\n", OOT_TEX_SMALL >> 20);
}
