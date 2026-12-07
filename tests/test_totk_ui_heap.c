/* games/totk/runtime/ui_heap_v143.h: the amount UIHeap grows by, the movk that sets its size and the stub on the module
   heap size lookup (branch targets, literal, layout entry). */
#define UI_HEAP_PURE
#define FONT_RASTER_PURE
#include "../games/totk/runtime/ui_heap_v143.h"
#include "../games/totk/runtime/patch_layout_v143.h"
#include <stdio.h>

static int fails;
static void expect(int ok, const char *what) {
    if (!ok) { fprintf(stderr, "FAIL %s\n", what); fails++; }
}
static int64_t sext(uint32_t v, unsigned bits) { return (int32_t)(v << (32 - bits)) >> (32 - bits); }
static uint64_t target19(const uint32_t *w, unsigned i) { return i + (uint64_t)sext((w[i] >> 5) & 0x7ffff, 19); }   /* cbz / cbnz / b.cond / ldr literal, in words */

int main(void) {
    (void)font_raster_build;   /* patch_layout_v143.h brings it in; tests/test_totk_patch_layout.c checks it */
    const uint64_t mib = 1ull << 20;
    expect(ui_heap_extra_bytes_for(1.0) == 0, "1080p: no growth");
    expect(ui_heap_extra_bytes_for(0.5) == 0, "below 1080p: no growth");
    expect(ui_heap_extra_bytes_for(NAN) == 0, "NaN: no growth");
    expect(ui_heap_extra_bytes_for(2160.0 / 1080.0) == 12 * mib, "4K: 12 MiB");
    expect(ui_heap_extra_bytes_for(1944.0 / 1080.0) == 10 * mib, "1944p: 10 MiB");
    expect(ui_heap_extra_bytes_for(2880.0 / 1080.0) == 26 * mib, "5K: 26 MiB");
    expect(ui_heap_extra_bytes_for(1188.0 / 1080.0) == 2 * mib, "just above 1080p: 2 MiB");
    expect(ui_heap_extra_bytes_for(8192.0 / 1080.0) % (64u << 10) == 0 && ((UH_MOVK >> 5) & 0xffff) + (ui_heap_extra_bytes_for(8192.0 / 1080.0) >> 16) <= 0xffff,
           "the largest canvas still fits the movk");

    expect(ui_heap_movk(0) == UH_MOVK, "no growth: the shipped movk");
    expect(ui_heap_movk(12 * mib) == 0x72a04ee8u, "12 MiB: movk w8, #0x277, lsl #16");

    const uint64_t stub = 0x44f26c0 + PL_T_UI_HEAP;
    uint32_t w[UH_STUB_WORDS];
    ui_heap_stub(w, stub, 12 * mib);
    expect(stub % 8 == 0, "the stub and its literal are 8-byte aligned");
    expect(4 * UH_STUB_WORDS == PL_LEN_UI_HEAP, "the stub fills its layout entry");
    expect((w[1] & 0xfc000000u) == 0x94000000u && stub + 4 + 4 * (uint64_t)sext(w[1] & 0x03ffffff, 26) == UH_GETTER, "bl reaches the size lookup");
    const unsigned done = 17, to_done[] = {3, 8, 10, 13};
    for (unsigned i = 0; i < sizeof to_done / sizeof *to_done; i++) expect(target19(w, to_done[i]) == done, "every skip reaches done");
    expect(w[done] == 0xa8c17bfdu && w[done + 1] == 0xd65f03c0u, "done restores the frame and returns");
    expect(target19(w, 14) == UH_LITERAL, "ldr x10 reads the literal");
    expect(((uint64_t)w[UH_LITERAL + 1] << 32 | w[UH_LITERAL]) == 12 * mib, "the literal holds the growth");
    const uint32_t call = ui_heap_call(stub);
    expect((call & 0xfc000000u) == 0x94000000u && UH_CALL + 4 * (uint64_t)sext(call & 0x03ffffff, 26) == stub, "the call site is a bl to the stub");
    if (fails) return 1;
    printf("totk UI heap: growth, movk and stub as expected\n");
    return 0;
}
