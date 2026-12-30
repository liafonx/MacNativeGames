/* nvn_deswizzle_rows (shared/third_party/d2r_gfx/gfx/tex/nvn_deswizzle.c): a level read in strips of rows, and the whole level
   nvn_deswizzle reads with it (Ocarina of Time, Tears of the Kingdom NS2), have the bytes that nvn_bl_offset_order names one
   by one, in both orders inside a GOB; nothing is written between the rows. */
#include "../shared/third_party/d2r_gfx/gfx/tex/nvn_deswizzle.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint32_t g_seed = 1;
static unsigned rnd(unsigned n) { g_seed = g_seed * 1664525u + 1013904223u; return (g_seed >> 8) % n; }

int main(void) {
    static const uint32_t formats[] = {0x25, 0x0a, 0x0d, 0x49, 0x4b, 0x79, 0x7b, 0x8b, 0x29}, targets[] = {1, 2, 4, 8}; unsigned levels = 0;
    for (int i = 0; i < 600; i++) {
        nvn_texdesc d = {0}; d.target = targets[rnd(4)]; d.format = formats[rnd(sizeof formats / sizeof *formats)]; d.gob_switch2 = rnd(2);
        d.width = 1 + rnd(300); d.height = d.target == 8 ? d.width : 1 + rnd(300); d.depth = d.target == 2 ? 1 + rnd(20) : d.target == 4 ? 1 + rnd(4) : 1;
        uint32_t side = d.width > d.height ? d.width : d.height, most = 1; while (side >> most) most++;
        d.levels = 1 + rnd(most);
        int bw, bh; size_t bpb = (size_t)nvn_fmt_bpb(d.format, &bw, &bh); nvn_texlayout L; nvn_tex_layout(&d, &L); assert(bpb && L.size);
        uint8_t *mem = malloc(L.size); for (size_t k = 0; k < L.size; k++) mem[k] = (uint8_t)rnd(256);
        for (unsigned l = 0; l < (unsigned)d.levels; l++) for (unsigned y = 0; y < (unsigned)L.layers; y++) {
            uint32_t row, rows, slices, b; uint64_t base; unsigned th, td; assert(!nvn_deswizzle_geom(&d, l, y, &row, &rows, &slices, &base, &th, &td, &b));
            size_t pitch = row + rnd(3) * 16; uint8_t *want = calloc(rows * slices, pitch), *got = calloc(rows * slices, pitch);
            for (uint32_t z = 0; z < slices; z++) for (uint32_t r = 0; r < rows; r++) for (uint32_t x = 0; x < row; x++)
                want[((size_t)z * rows + r) * pitch + x] = mem[base + nvn_bl_offset_order(x, r, z, row, rows, th, td, d.gob_switch2)];
            assert(!nvn_deswizzle(&d, l, y, mem, got, pitch) && !memcmp(want, got, rows * slices * pitch)); memset(got, 0, rows * slices * pitch);
            for (uint32_t z = 0; z < slices; z++) for (uint32_t r = 0, n; r < rows; r += n) {
                n = 1 + rnd(rows - r); assert(!nvn_deswizzle_rows(&d, l, y, z, r, n, mem, got + ((size_t)z * rows + r) * pitch, pitch)); }
            assert(!memcmp(want, got, rows * slices * pitch)); levels++;
            assert(nvn_deswizzle_rows(&d, l, y, slices, 0, 1, mem, got, pitch) && nvn_deswizzle_rows(&d, l, y, 0, rows, 1, mem, got, pitch) && nvn_deswizzle_rows(&d, l, y, 0, 0, 1, mem, got, row - 1));
            free(want); free(got);
        }
        free(mem);
    }
    assert(levels > 2000); puts("oot_deswizzle_rows: ok"); return 0;
}
