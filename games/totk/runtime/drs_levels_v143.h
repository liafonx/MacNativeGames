/* TOTK 1.4.3: finer dynamic-resolution levels, 100 % then 95, 90, 85, 80, 75 and 70 % of the canvas, all with the
   game's FSR pass (game_patches_v143.c drs_levels_install; tests/test_drs_levels.c).
   The dynamic resolution controller (renderer+0x9f0, "ctl"; per-frame update main+0x584300) keeps its levels in a
   doubly linked list of 0x28-byte nodes from an 8-node pool. Its builder main+0x5868c4 (ctl, palette list, palette
   index) fills the list from the Bootup pack's ModelSceneExtensionParam palette. On the Mac that palette is
   Console_900: 1.0, 0.8978 FSR, 0.8978, 0.8 FSR, 0.8. When the picker (main+0x584d70) charges FSR, the 1.0 FSR-off
   level is cheaper than any FSR level above 0.9, so a 95 % level behind it is never picked; when it does not, the 1.0
   level is never picked. So the new list drops it: a call-wrapper stub runs the builder, then drs_levels_built (host)
   clears the list and appends the new levels the way the builder does, before the builder's caller continues.
   The picker takes the first level whose predicted cost fits the budget and looks a level up by id == list position,
   so the ids are the positions. Each new level takes the stress values and FXAA flag of the shipped FSR level nearest
   in scale (ties to the lower). The current and previous level ids (ctl+0x134 / +0x138) stay as the builder left them,
   as after the game's own rebuild; the mode setup then has the scale computed again. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

enum { DL_CTL_FSR_CHARGE = 0x83, DL_CTL_LIST = 0x150, DL_CTL_COUNT = 0x160, DL_CTL_FREE = 0x168, DL_CTL_POOL = 0x170,
       DL_CTL_CAP = 0x178 };
enum { DL_POOL = 8, DL_MAX_STEPS = 6, DL_SHIPPED = 5 };
#define DL_SITE_SETUP 0x585e80ull     /* bl main+0x5868c4: the builder, from the renderer's mode setup main+0x585da0 */
#define DL_SITE_START 0xb755a8ull     /* b main+0x5868c4: the builder, tail call of the controller's constructor path */
#define DL_BUILDER 0x5868c4ull
#define DL_STUB_WORDS 20              /* 18 instructions and the host function's address (8-byte aligned) */
#define DL_STUB_ENTRY_START 8         /* byte offset of the entry for the tail call */

typedef struct DlLink { struct DlLink *prev, *next; } DlLink;   /* list pointers point at the link; the sentinel is ctl+0x150 */
typedef struct {
    float stress0;          /* +0x00 StressThresh or RecoverStress (a free node keeps the next free node here) */
    float scale;            /* +0x04 ResolutionReduceScale */
    uint8_t fsr, fxaa;      /* +0x08 EnableSuperResolution, +0x09 EnableFXAA */
    uint8_t pad0[2];
    float stress1;          /* +0x0c the other stress value */
    int32_t id;             /* +0x10 Priority: the level id, equal to the list position */
    uint32_t pad1;
    DlLink link;            /* +0x18 */
} DlNode;
_Static_assert(sizeof(DlNode) == 0x28, "level node size");
_Static_assert(offsetof(DlNode, scale) == 4 && offsetof(DlNode, fsr) == 8 && offsetof(DlNode, fxaa) == 9, "level node flags");
_Static_assert(offsetof(DlNode, stress1) == 0xc && offsetof(DlNode, id) == 0x10 && offsetof(DlNode, link) == 0x18, "level node link");

/* Console_900's scales as stored (raw float bits) and FSR flags. */
static const uint32_t dl_shipped_scale[DL_SHIPPED] = {0x3f800000u, 0x3f65d4e9u, 0x3f65d4c4u, 0x3f4ccccdu, 0x3f4ccccdu};
static const uint8_t dl_shipped_fsr[DL_SHIPPED] = {0, 1, 0, 1, 0};
static const uint8_t dl_default_steps[DL_MAX_STEPS] = {95, 90, 85, 80, 75, 70};

/* TOTK_DRS_STEPS: unset or empty -> the default ladder; "0" -> the game's own levels; one of the default steps -> that
   level as the only one below full size (the picker still takes full size while it fits the budget, so a forced-level
   shot also needs a low TOTK_DRS_TARGET_MS); anything else -> DL_BAD with the default ladder. */
enum { DL_OFF, DL_LADDER, DL_SINGLE, DL_BAD };
static inline int dl_steps_parse(const char *e, uint8_t steps[DL_MAX_STEPS], unsigned *n) {
    memcpy(steps, dl_default_steps, DL_MAX_STEPS);
    *n = DL_MAX_STEPS;
    if (!e || !*e) return DL_LADDER;
    if (!strcmp(e, "0")) { *n = 0; return DL_OFF; }
    for (unsigned i = 0; i < DL_MAX_STEPS; i++) {
        char want[4] = {(char)('0' + dl_default_steps[i] / 10), (char)('0' + dl_default_steps[i] % 10), 0, 0};
        if (!strcmp(e, want)) { steps[0] = dl_default_steps[i]; *n = 1; return DL_SINGLE; }
    }
    return DL_BAD;
}

static inline void *dl_ptr(const uint8_t *ctl, unsigned off) { void *p; memcpy(&p, ctl + off, sizeof p); return p; }
static inline void dl_set_ptr(uint8_t *ctl, unsigned off, void *p) { memcpy(ctl + off, &p, sizeof p); }
static inline int32_t dl_i32(const uint8_t *ctl, unsigned off) { int32_t v; memcpy(&v, ctl + off, 4); return v; }
static inline void dl_set_i32(uint8_t *ctl, unsigned off, int32_t v) { memcpy(ctl + off, &v, 4); }
static inline uint32_t dl_bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static inline DlNode *dl_node(DlLink *l) { return (DlNode *)(void *)((uint8_t *)l - offsetof(DlNode, link)); }
static inline DlNode *dl_free_next(const DlNode *n) { DlNode *next; memcpy(&next, (const uint8_t *)n, sizeof next); return next; }
static inline void dl_set_free_next(DlNode *n, DlNode *next) { memcpy((uint8_t *)n, &next, sizeof next); }

/* The pool index of node n, or -1 when n is not a node of the pool at pool. */
static inline int dl_pool_index(const uint8_t *pool, const DlNode *n) {
    uintptr_t p = (uintptr_t)pool, a = (uintptr_t)n;
    if (!p || a < p || a - p >= DL_POOL * sizeof(DlNode) || (a - p) % sizeof(DlNode)) return -1;
    return (int)((a - p) / sizeof(DlNode));
}

/* Reads the list into list[] (*n nodes) after checking the pool: capacity 8, every list and free node a pool node, no
   node twice or in both chains, links both ways, the count, and all 8 nodes accounted for. Returns 0 with *why set
   when any check fails; nothing is written. */
static inline int dl_walk(uint8_t *ctl, DlNode *list[DL_POOL], unsigned *n, const char **why) {
    const uint8_t *pool = dl_ptr(ctl, DL_CTL_POOL);
    uint8_t seen[DL_POOL] = {0};
    unsigned count = 0, free_count = 0;
    *n = 0;
    if (dl_i32(ctl, DL_CTL_CAP) != DL_POOL || !pool) { *why = "pool size"; return 0; }
    DlLink *sentinel = (DlLink *)(void *)(ctl + DL_CTL_LIST), *prev = sentinel;
    for (DlLink *l = sentinel->next; l != sentinel; prev = l, l = l->next) {
        int i = l ? dl_pool_index(pool, dl_node(l)) : -1;
        if (i < 0 || seen[i] || count == DL_POOL) { *why = "list node outside the pool or repeated"; return 0; }
        if (l->prev != prev) { *why = "list links"; return 0; }
        seen[i] = 1;
        list[count++] = dl_node(l);
    }
    if (sentinel->prev != prev) { *why = "list tail"; return 0; }
    if (dl_i32(ctl, DL_CTL_COUNT) != (int32_t)count) { *why = "list count"; return 0; }
    for (DlNode *f = dl_ptr(ctl, DL_CTL_FREE); f; f = dl_free_next(f)) {
        int i = dl_pool_index(pool, f);
        if (i < 0 || seen[i]) { *why = "free node outside the pool, repeated or in the list"; return 0; }
        seen[i] = 1;
        free_count++;
    }
    if (count + free_count != DL_POOL) { *why = "pool nodes unaccounted"; return 0; }
    *n = count;
    return 1;
}

/* 1 when the list is Console_900 as the builder made it: 5 levels, the shipped scales and FSR flags, ids 0 to 4. */
static inline int dl_is_shipped(DlNode *const list[], unsigned n) {
    if (n != DL_SHIPPED) return 0;
    for (unsigned i = 0; i < n; i++)
        if (dl_bits(list[i]->scale) != dl_shipped_scale[i] || list[i]->fsr != dl_shipped_fsr[i] || list[i]->id != (int32_t)i) return 0;
    return 1;
}

/* Replaces a checked Console_900 list (dl_walk, dl_is_shipped) with steps[0..n) percent, all FSR. The clear and the
   appends are the builder's own (main+0x586960, main+0x586a90): unlink from the head and push the node on the free
   list; pop a free node, fill it, link it at the tail. */
static inline void dl_rebuild(uint8_t *ctl, DlNode *const list[], const uint8_t steps[], unsigned n) {
    const DlNode fsr_hi = *list[1], fsr_lo = *list[3];   /* the shipped FSR levels, 0.8978 and 0.8 */
    DlLink *sentinel = (DlLink *)(void *)(ctl + DL_CTL_LIST);
    for (DlLink *l = sentinel->next; l != sentinel;) {
        DlLink *next = l->next;
        l->prev->next = next;
        next->prev = l->prev;
        l->prev = l->next = NULL;
        DlNode *node = dl_node(l), *free_head = dl_ptr(ctl, DL_CTL_FREE);
        dl_set_free_next(node, free_head);
        dl_set_ptr(ctl, DL_CTL_FREE, node);
        dl_set_i32(ctl, DL_CTL_COUNT, dl_i32(ctl, DL_CTL_COUNT) - 1);
        l = next;
    }
    for (unsigned i = 0; i < n; i++) {
        DlNode *node = dl_ptr(ctl, DL_CTL_FREE);
        dl_set_ptr(ctl, DL_CTL_FREE, dl_free_next(node));
        const float scale = (float)steps[i] / 100.0f;
        const float d_hi = scale - fsr_hi.scale, d_lo = scale - fsr_lo.scale;
        const DlNode *from = d_hi * d_hi < d_lo * d_lo ? &fsr_hi : &fsr_lo;
        node->stress0 = from->stress0;
        node->scale = scale;
        node->fsr = 1;
        node->fxaa = from->fxaa;
        node->stress1 = from->stress1;
        node->id = (int32_t)i;
        node->link.next = sentinel;
        node->link.prev = sentinel->prev;
        sentinel->prev->next = &node->link;
        sentinel->prev = &node->link;
        dl_set_i32(ctl, DL_CTL_COUNT, dl_i32(ctl, DL_CTL_COUNT) + 1);
    }
}

/* B / BL from module offset pc to target; 0 when out of range. */
static inline uint32_t dl_branch(uint64_t pc, uint64_t target, int link) {
    const int64_t delta = (int64_t)target - (int64_t)pc;
    if ((delta & 3) || delta < -(1ll << 27) || delta >= (1ll << 27)) return 0;
    return (link ? 0x94000000u : 0x14000000u) | ((uint32_t)(delta >> 2) & 0x03ffffffu);
}

/* The stub at module offset stub (8-byte aligned). Entry +0 for the bl at DL_SITE_SETUP, entry +8 for the tail b at
   DL_SITE_START (its x30 is the constructor caller's return address). Both run the builder with x0-x2 as given, then
   host(ctl, site) through the host-stack thunk, and return the builder's x0. The frame is 80 bytes: the thunk copies the
   64 bytes above the caller's sp and uses x9-x17. The callers' continuations use only callee-saved registers. */
static inline int dl_stub(uint32_t w[DL_STUB_WORDS], uint64_t stub, uint64_t builder, uint64_t host) {
    const uint32_t call = dl_branch(stub + 0x20, builder, 1);
    const uint32_t words[18] = {
        0x52800009u,              /* +0x00 mov w9, #0 (mode setup) */
        0x14000002u,              /* +0x04 b +0x0c */
        0x52800029u,              /* +0x08 mov w9, #1 (controller start) */
        0xa9bb7bfdu,              /* +0x0c stp x29, x30, [sp, #-0x50]! */
        0x910003fdu,              /* +0x10 mov x29, sp */
        0xa90153f3u,              /* +0x14 stp x19, x20, [sp, #0x10] */
        0xaa0003f3u,              /* +0x18 mov x19, x0 (ctl) */
        0x2a0903f4u,              /* +0x1c mov w20, w9 */
        call,                     /* +0x20 bl builder */
        0xf90013e0u,              /* +0x24 str x0, [sp, #0x20] */
        0xaa1303e0u,              /* +0x28 mov x0, x19 */
        0x2a1403e1u,              /* +0x2c mov w1, w20 */
        0x580000d0u,              /* +0x30 ldr x16, +0x48 */
        0xd63f0200u,              /* +0x34 blr x16 */
        0xf94013e0u,              /* +0x38 ldr x0, [sp, #0x20] */
        0xa94153f3u,              /* +0x3c ldp x19, x20, [sp, #0x10] */
        0xa8c57bfdu,              /* +0x40 ldp x29, x30, [sp], #0x50 */
        0xd65f03c0u,              /* +0x44 ret */
    };
    memcpy(w, words, sizeof words);
    memcpy(w + 18, &host, 8);    /* +0x48 */
    return (stub & 7) == 0 && call != 0;
}
