/* Residency of the guest heap by bucket (drop_recorder.c heap row; tests/test_heap_fill.py): mincore flags in, bytes out.
   Pure C, no system headers beyond the standard ones, so a test can include it. */
#ifndef HEAP_FILL_H
#define HEAP_FILL_H
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* The mincore flag bits of macOS (sys/mman.h). */
#define HEAP_FILL_INCORE 0x1
#define HEAP_FILL_MODIFIED 0x4
#define HEAP_FILL_PAGED_OUT 0x20

/* vec: one mincore byte for each of `pages` pages. Bucket i covers pages [i*pages/nb, (i+1)*pages/nb).
   dirty[i]: bytes of the pages that are in core and modified; paged_out[i]: bytes of the pages that are paged out.
   Both arrays (nb entries) are zeroed first. */
static inline void heap_fill_bucket(const unsigned char *vec, size_t pages, size_t page_size, unsigned nb, uint64_t *dirty, uint64_t *paged_out) {
    if (!nb) return;
    memset(dirty, 0, (size_t)nb * sizeof *dirty);
    memset(paged_out, 0, (size_t)nb * sizeof *paged_out);
    if (!vec || !pages) return;
    for (unsigned i = 0; i < nb; i++) {
        size_t lo = (size_t)(((uint64_t)i * pages) / nb), hi = (size_t)(((uint64_t)(i + 1) * pages) / nb);
        uint64_t nd = 0, np = 0;
        for (size_t p = lo; p < hi; p++) {
            unsigned char f = vec[p];
            if ((f & HEAP_FILL_INCORE) && (f & HEAP_FILL_MODIFIED)) nd++;
            if (f & HEAP_FILL_PAGED_OUT) np++;
        }
        dirty[i] = nd * (uint64_t)page_size;
        paged_out[i] = np * (uint64_t)page_size;
    }
}
#endif
