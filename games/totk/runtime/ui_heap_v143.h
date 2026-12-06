/* TOTK 1.4.3: more room in UIModule's UIHeap for the port's sharper UI (font_raster_v143.h, patch_capture_res).
   UIHeap is a fixed 28156 KiB child of the "UI" module heap: the UI config constructor writes its size, main+0xd3f9b0
   mov w8, #0xf000 / main+0xd3f9b4 movk w8, #0x1b7, lsl #16. Every UI layout's heap comes from UIHeap, and each save load
   makes LoadingFade_00 (1536 KiB) there without a null check (main+0x9db538, crash at main+0x9db544). With k = start
   canvas height / 1080, the sharper text and UI captures take about 376 KiB more of it per unit of k^2 - 1 (1.1 MiB at
   k = 2, measured with the HUD and the pause menu loaded); after some play less than 1536 KiB was left and a reload
   crashed.
   UIHeap and the "UI" module heap grow by the same amount: the movk's immediate, and a stub on the module system's
   HeapDef size lookup (bl main+0x92d868 at main+0x92c7b4; x1 = sp+0xa0 holds the module's name, x8 = sp+0x70 receives
   {size in bytes, valid byte}) that adds it to the size of "UI" only. The HeapDef entry alone cannot do it: the "UI"
   heap shrinks to its children once they are made. The application pool grows by the same amount
   (runtime_ui_heap_extra_bytes, services.c), so ModuleSystem keeps its free space.
   The amount: 4 MiB per unit of k^2 - 1, rounded up to 2 MiB (12 MiB at k = 2), ten times the measured use, for the
   menus the measurement did not open. */
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>

enum { UH_STUB_WORDS = 22, UH_LITERAL = 20 };
#define UH_CALL 0x92c7b4ull      /* bl main+0x92d868, the HeapDef size lookup of each module heap */
#define UH_GETTER 0x92d868ull
#define UH_SIZE_HI 0xd3f9b4ull   /* movk w8, #0x1b7, lsl #16: UIHeap's size, high half */
#define UH_MOVK 0x72a036e8u

/* Bytes UIHeap and the "UI" heap grow by for a start canvas k times 1080p: 0 for k <= 1. */
static inline uint64_t ui_heap_extra_bytes_for(double k) {
    if (!(k > 1.0)) return 0;
    return (uint64_t)ceil(4.0 * (k * k - 1.0) / 2.0) * (2ull << 20);
}

/* The movk that sets UIHeap's size to the shipped 28156 KiB plus `extra` (a multiple of 64 KiB). */
static inline uint32_t ui_heap_movk(uint64_t extra) { return UH_MOVK + ((uint32_t)(extra >> 16) << 5); }

/* The bl at main+0x92c7b4 that calls the stub at module offset `stub` in place of the size lookup. */
static inline uint32_t ui_heap_call(uint64_t stub) { return 0x94000000u | ((uint32_t)(((int64_t)stub - (int64_t)UH_CALL) / 4) & 0x03ffffff); }

/* The stub at module offset `stub` (8-byte aligned): the size lookup, then size += extra when the module is "UI". */
static inline void ui_heap_stub(uint32_t w[UH_STUB_WORDS], uint64_t stub, uint64_t extra) {
    static const uint32_t code[UH_LITERAL] = {
        0xa9bf7bfd,   /* stp x29, x30, [sp, #-16]! */
        0x94000000,   /* bl main+0x92d868 (below) */
        0x394223e9,   /* ldrb w9, [sp, #0x88]    the caller's valid byte */
        0x340001c9,   /* cbz w9, done */
        0xf9405be9,   /* ldr x9, [sp, #0xb0]     the caller's name */
        0x7940012a,   /* ldrh w10, [x9] */
        0x52892aab,   /* mov w11, #0x4955        "UI" */
        0x6b0b015f,   /* cmp w10, w11 */
        0x54000121,   /* b.ne done */
        0x3940092a,   /* ldrb w10, [x9, #2] */
        0x350000ea,   /* cbnz w10, done */
        0xf94043e9,   /* ldr x9, [sp, #0x80]     the caller's size in bytes */
        0xf100013f,   /* cmp x9, #0 */
        0x5400008d,   /* b.le done               not set (-1) or 0 */
        0x580000ca,   /* ldr x10, the literal */
        0x8b0a0129,   /* add x9, x9, x10 */
        0xf90043e9,   /* str x9, [sp, #0x80] */
        0xa8c17bfd,   /* done: ldp x29, x30, [sp], #16 */
        0xd65f03c0,   /* ret */
        0xd503201f,   /* nop: the literal on 8 bytes */
    };
    memcpy(w, code, sizeof code);
    w[1] |= (uint32_t)(((int64_t)UH_GETTER - (int64_t)(stub + 4)) / 4) & 0x03ffffff;
    w[UH_LITERAL] = (uint32_t)extra;
    w[UH_LITERAL + 1] = (uint32_t)(extra >> 32);
}

#ifndef UI_HEAP_PURE
#include "patch_layout_v143.h"
/* Writes the stub at T + PL_T_UI_HEAP, the call at main+0x92c7b4 and the movk. Returns 1 when installed. */
static int ui_heap_install(Module *m, uint64_t extra) {
    static const struct { uint64_t off; uint32_t word; } shipped[] = {
        {0x92c7a4, 0xf90053e0},    /* str x0, [sp, #0xa0]   the module's name */
        {0x92c7a8, 0x9101c3e8},    /* add x8, sp, #0x70     the lookup's result */
        {0x92c7ac, 0x910283e1},    /* add x1, sp, #0xa0 */
        {UH_CALL, 0x9400042d},     /* bl main+0x92d868 */
        {0xd3f9b0, 0x529e0008},    /* mov w8, #0xf000 */
        {UH_SIZE_HI, UH_MOVK},
    };
    for (unsigned i = 0; i < sizeof shipped / sizeof *shipped; i++) {
        uint32_t w; memcpy(&w, m->base + shipped[i].off, 4);
        if (w != shipped[i].word) {
            fprintf(stderr, "[totk] 1.4.3 UI heap: main+%#llx holds %08x, expected %08x; as shipped\n", (unsigned long long)shipped[i].off, w, shipped[i].word);
            return 0;
        }
    }
    const uint64_t data = (m->file_size + 0x3fff) & ~0x3fffULL, stub = ((m->file_size + 15) & ~15ULL) + PL_T_UI_HEAP;
    if (((UH_MOVK >> 5) & 0xffff) + (extra >> 16) > 0xffff || stub < m->patch_off || stub + PL_LEN_UI_HEAP > data - PL_TOP_DRS) {
        fprintf(stderr, "[totk] 1.4.3 UI heap: +%llu KiB does not fit the patch; as shipped\n", (unsigned long long)(extra >> 10));
        return 0;
    }
    for (unsigned i = 0; i < PL_LEN_UI_HEAP; i++)
        if (m->base[stub + i]) { fprintf(stderr, "[totk] 1.4.3 UI heap: the patch area at +%#llx is in use; as shipped\n", (unsigned long long)stub); return 0; }
    uint32_t w[UH_STUB_WORDS];
    ui_heap_stub(w, stub, extra);
    memcpy(m->base + stub, w, sizeof w);
    const uint32_t call = ui_heap_call(stub), movk = ui_heap_movk(extra);
    memcpy(m->base + UH_CALL, &call, 4);
    memcpy(m->base + UH_SIZE_HI, &movk, 4);
    return 1;
}
#endif
