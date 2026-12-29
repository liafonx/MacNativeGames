#ifndef NVN_GMEM_PAGES_H
#define NVN_GMEM_PAGES_H
#include <stdint.h>
#include <stddef.h>

/* The pool that holds a guest address, in three reads and no loop: page number -> record number -> record. A shader looks up the
 * base pointer of its reads (as `constant` data, so the compiler does it once for a draw) and adds each read's offset; see
 * games/oot/tools/totk_xlate/RawBase.cs. The range table's header (nvn_gmem_index.h) carries the address of gmem_page_head.
 * The table is changed in place while the GPU works, so a record keeps its place and its bytes while its pool lives. A pool that
 * goes sets its record's size to 0, and the record waits behind all other free ones before it is used again. */
#define GMEM_PAGE_SHIFT 12u   // NVN pools start and end on 4 KB, so a page belongs to one pool
typedef struct { uint64_t lo, hi, delta, record; } gmem_range;   // an entry of the sorted range table; record: filled in by gmem_pages_update
typedef struct { uint64_t lo, size, delta, pad; } gmem_record;   // host address = guest address + delta where address - lo < size; record 0: no pool
typedef struct { uint64_t page, record, first, count; } gmem_page_head;   // GPU addresses of page[] and record[]; page[1 + p - first] is the record of page p, page[0] stays 0
typedef struct { uint16_t *page; gmem_record *record; uint64_t first, count; uint32_t capacity, used; uint32_t *freed, nfreed, head; } gmem_pages;   // used: records handed out at least once, record 0 included; freed: a queue of `capacity` places
static inline void gmem_pages_fill(gmem_pages *t, const gmem_range *r, uint32_t record) {
    for (uint64_t p = r->lo >> GMEM_PAGE_SHIFT, e = (r->hi - 1) >> GMEM_PAGE_SHIFT; p <= e; p++) t->page[1 + p - t->first] = (uint16_t)record;
}
/* From the ranges was[] to now[], both sorted and disjoint and within first..first+count. Returns 0 when the records run out. */
static inline int gmem_pages_update(gmem_pages *t, const gmem_range *was, size_t nwas, gmem_range *now, size_t nnow) {
    size_t k = 0;
    for (size_t i = 0; i < nnow; i++) now[i].record = 0;
    for (size_t i = 0; i < nwas; i++) {
        while (k < nnow && now[k].lo < was[i].lo) k++;
        if (k < nnow && now[k].lo == was[i].lo && now[k].hi == was[i].hi && now[k].delta == was[i].delta) { now[k].record = was[i].record; continue; }
        __atomic_store_n(&t->record[was[i].record].size, 0, __ATOMIC_RELEASE);
        gmem_pages_fill(t, &was[i], 0); t->freed[(t->head + t->nfreed++) % t->capacity] = (uint32_t)was[i].record;
    }
    for (k = 0; k < nnow; k++) {
        if (now[k].record) continue;
        if (t->used < t->capacity) now[k].record = t->used++;
        else if (t->nfreed) { now[k].record = t->freed[t->head]; t->head = (t->head + 1) % t->capacity; t->nfreed--; }
        else return 0;
        gmem_record *r = &t->record[now[k].record];
        r->lo = now[k].lo; r->delta = now[k].delta; __atomic_store_n(&r->size, now[k].hi - now[k].lo, __ATOMIC_RELEASE);
        gmem_pages_fill(t, &now[k], (uint32_t)now[k].record);
    }
    return 1;
}
#endif
