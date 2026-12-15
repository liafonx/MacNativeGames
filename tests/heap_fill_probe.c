/* Probe of games/totk/runtime/heap_fill.h (tests/test_heap_fill.py): the bytes of dirty and paged-out pages by bucket.
   Prints one line per check and exits 1 on a failure. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "heap_fill.h"

#define KIB (UINT64_C(1) << 10)
#define PG (16 * KIB)
static int failed;
static void check(int ok, const char *what) { printf("%s: %s\n", ok ? "ok" : "FAILED", what); if (!ok) failed = 1; }
static int all_zero(const uint64_t *a, unsigned n) { for (unsigned i = 0; i < n; i++) if (a[i]) return 0; return 1; }

int main(void) {
    uint64_t d[32], o[32];
    /* 1. untouched anonymous pages (0x80) count for nothing */
    { unsigned char v[64]; memset(v, 0x80, sizeof v); memset(d, 0xff, sizeof d); memset(o, 0xff, sizeof o);
      heap_fill_bucket(v, 64, PG, 4, d, o);
      check(all_zero(d, 4) && all_zero(o, 4), "untouched pages: no dirty, no paged out (arrays zeroed first)"); }
    /* 2. 0x87 and 0x85 are dirty, in their own bucket */
    { unsigned char v[64]; memset(v, 0x80, sizeof v); v[0] = 0x87; v[17] = 0x85; v[18] = 0x87; v[63] = 0x87;
      heap_fill_bucket(v, 64, PG, 4, d, o);
      check(d[0] == PG && d[1] == 2 * PG && d[2] == 0 && d[3] == PG && all_zero(o, 4), "0x87 and 0x85 pages are dirty in the right bucket"); }
    /* 3. modified but not in core is not dirty; 0x20 and 0xA0 are paged out */
    { unsigned char v[8]; memset(v, 0x80, sizeof v); v[0] = 0x04; v[1] = 0x20; v[5] = 0xA0;
      heap_fill_bucket(v, 8, PG, 2, d, o);
      check(all_zero(d, 2), "0x04 (modified, not in core) is not dirty");
      check(o[0] == PG && o[1] == PG, "0x20 and 0xA0 are paged out"); }
    /* 4. pages not divisible by nb: [0,2) [2,4) [4,7) for 7 pages in 3 buckets */
    { unsigned char v[7]; memset(v, 0x87, sizeof v);
      heap_fill_bucket(v, 7, PG, 3, d, o);
      check(d[0] == 2 * PG && d[1] == 2 * PG && d[2] == 3 * PG, "7 pages in 3 buckets split 2, 2, 3"); }
    /* 5. more buckets than pages: every page counted once, the rest empty */
    { unsigned char v[3] = {0x87, 0x20, 0x87}; memset(d, 0xff, sizeof d);
      heap_fill_bucket(v, 3, PG, 32, d, o);
      uint64_t sd = 0, so = 0; for (int i = 0; i < 32; i++) { sd += d[i]; so += o[i]; }
      check(sd == 2 * PG && so == PG, "nb above pages: each page counted once"); }
    /* 6. no pages: zeros, no division by zero, no read of the vector */
    { memset(d, 0xff, sizeof d); memset(o, 0xff, sizeof o);
      heap_fill_bucket(NULL, 0, PG, 32, d, o);
      check(all_zero(d, 32) && all_zero(o, 32), "no pages: zeros"); }
    /* 7. a 64 GiB range of 16 KiB pages, one dirty page in the last bucket */
    { size_t pages = (size_t)((64 * KIB * KIB * KIB) / PG);
      unsigned char *v = malloc(pages);
      if (!v) { check(0, "allocate the vector of a 64 GiB range"); return 1; }
      memset(v, 0x80, pages); v[pages - 1] = 0x87; v[pages - 2] = 0x20;
      heap_fill_bucket(v, pages, PG, 32, d, o);
      int rest = 1; for (int i = 0; i < 31; i++) if (d[i] || o[i]) rest = 0;
      check(rest && d[31] == PG && o[31] == PG, "64 GiB: one dirty and one paged-out page in the last bucket, nothing else");
      free(v); }
    return failed;
}
