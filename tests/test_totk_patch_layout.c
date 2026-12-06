/* games/totk/runtime/patch_layout_v143.h: no two TOTK 1.4.3 patches share bytes of the patch area tail or of the data page. */
#define FONT_RASTER_PURE
#include "../games/totk/runtime/patch_layout_v143.h"
#include <stdio.h>

#define DATA_PAGE_LEN 0x4000u   /* the page the loader maps after main */

/* the range as [start, end) in its space: the tail's offsets run from T (a "top" range is counted down from D), the data page's from D */
static void span(const pl_range *r, uint32_t *s, uint32_t *e) {
    *s = r->space == PL_TOP ? PL_TAIL_LEN - r->at : r->at;
    *e = *s + r->len;
}

int main(void) {
    int fails = 0;
    uint32_t words[1024];   /* the font raster's stubs must fit their entry: the builder returns the words it wrote */
    FontRasterOffsets at;
    unsigned font_words = font_raster_build(words, 0x100000000ull, 0x44f26c0 + FR_STUB_OFF, 0x44f4000, &at);
    if (font_words > FR_WORDS) {
        fprintf(stderr, "FAIL font raster stubs: %u words, the entry holds %u\n", font_words, (unsigned)FR_WORDS);
        fails++;
    }
    const unsigned n = sizeof patch_layout_v143 / sizeof *patch_layout_v143;
    for (unsigned i = 0; i < n; i++) {
        const pl_range *a = &patch_layout_v143[i];
        uint32_t as, ae;
        span(a, &as, &ae);
        uint32_t limit = a->space == PL_DATA ? DATA_PAGE_LEN : PL_TAIL_LEN;
        if (!a->len || a->at > limit || a->len > limit - a->at || (a->space == PL_TOP && a->at < a->len) || (a->space != PL_DATA && (as | a->len) % 4)) {
            fprintf(stderr, "FAIL %s: [%#x, %#x) is empty, outside its space (%#x) or not word-aligned\n", a->name, as, ae, limit);
            fails++;
        }
        for (unsigned j = i + 1; j < n; j++) {
            const pl_range *b = &patch_layout_v143[j];
            if ((a->space == PL_DATA) != (b->space == PL_DATA)) continue;
            uint32_t bs, be;
            span(b, &bs, &be);
            if (as < be && bs < ae) {
                fprintf(stderr, "FAIL %s [%#x, %#x) overlaps %s [%#x, %#x) on the %s\n", a->name, as, ae, b->name, bs, be,
                        a->space == PL_DATA ? "data page" : "patch area tail");
                fails++;
            }
        }
    }
    if (fails) return 1;
    printf("totk patch layout: %u ranges, no overlap\n", n);
    return 0;
}
