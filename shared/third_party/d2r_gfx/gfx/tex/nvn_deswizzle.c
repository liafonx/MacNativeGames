// Tegra X1 块线性排布（公开描述见 deko3d / Ryujinx BlockLinearLayout）：
//   GOB = 64 字节 × 8 行 = 512 字节；GOB 内 (x 字节, y 行) 的偏移 =
//     (x%64/32)·256 + (y%8/2)·64 + (x%32/16)·32 + (y%2)·16 + x%16
//   块 = 1 个 GOB 宽 × 2^tileH 个 GOB 高 × 2^tileD 个 GOB 深，块内先排 y 再排 z；块按 x → y → z 行优先铺满本级。
// 级 / 层起点与本级实际块高块深取自 nvn_tex.c，这里只做级内寻址与搬运。
// Tegra X1 block-linear layout (public descriptions: deko3d / Ryujinx BlockLinearLayout):
//   GOB = 64 bytes × 8 rows = 512 bytes; offset of (x byte, y row) within a GOB =
//     (x%64/32)·256 + (y%8/2)·64 + (x%32/16)·32 + (y%2)·16 + x%16
//   block = 1 GOB wide × 2^tileH GOBs high × 2^tileD GOBs deep, ordered y first then z within a block; blocks fill the level in x → y → z row-major order.
// Level / layer start offsets and the actual block height and block depth of this level come from nvn_tex.c; here we only do intra-level addressing and copying.
#include "nvn_deswizzle.h"
#include <string.h>

#if defined(GAME_LM3) || defined(GAME_MVDK) || defined(GAME_ORI) || defined(GAME_TOMODACHI) || defined(GAME_UNICORN) || defined(GAME_WONDER)
static uint32_t gob_off(uint32_t x, uint32_t y) {
    return (x % 64 / 32) * 256 + (y % 8 / 2) * 64 + (x % 32 / 16) * 32 + (y % 2) * 16 + x % 16;
}
#else
#if defined(GAME_OT0) || defined(GAME_PLA) || defined(GAME_PSV) || defined(GAME_SSBU) || defined(GAME_TMNT) || defined(GAME_XC3)
static uint32_t gob_off(uint32_t x, uint32_t y) {
    return (x % 64 / 32) * 256 + (y % 8 / 2) * 64 + (x % 32 / 16) * 32 + (y % 2) * 16 + x % 16;
}
#else
#if defined(GAME_ALC) || defined(GAME_BY3) || defined(GAME_DREAD) || defined(GAME_XCX)
static uint32_t gob_off(uint32_t x, uint32_t y) {
    return (x % 64 / 32) * 256 + (y % 8 / 2) * 64 + (x % 32 / 16) * 32 + (y % 2) * 16 + x % 16;
}
#else
#if defined(GAME_KIRBY)
static uint32_t gob_off(uint32_t x, uint32_t y) {
    return (x % 64 / 32) * 256 + (y % 8 / 2) * 64 + (x % 32 / 16) * 32 + (y % 2) * 16 + x % 16;
}
#else
// The Switch 2's order inside a GOB: its 16-byte pieces go x5 y2 x4 y1 y0 where the Tegra X1's go x5 y2 y1 x4 y0, offset
// bits 5 and 6 exchanged; GOB size, block heights and level offsets unchanged. Found by seedds/nxnative (fdb3710d, MIT) on
// Donkey Kong Bananza's BNTX textures decoded in every order (docs/reference/nvn-objects.md there, "The Switch 2's order
// inside a GOB"). Which one a texture uses is its own (nvn_texdesc.gob_switch2): an NVN2 device asks for the X1's with
// flag 0x10000 (nvn_tex.h), as Tears of the Kingdom, Nintendo Switch 2 Edition does for the Switch 1 game's textures.
static uint32_t gob_off(uint32_t x, uint32_t y, unsigned switch2) {
    if (switch2) return (x % 64 / 32) * 256 + (y % 8 / 4) * 128 + (x % 32 / 16) * 64 + (y % 4 / 2) * 32 + (y % 2) * 16 + x % 16;
    return (x % 64 / 32) * 256 + (y % 8 / 2) * 64 + (x % 32 / 16) * 32 + (y % 2) * 16 + x % 16;
}
#endif
#endif
#endif
#endif

uint64_t nvn_bl_offset(uint32_t x, uint32_t y, uint32_t z, uint32_t row_bytes, uint32_t rows, unsigned th, unsigned td) {
#if defined(GAME_ALC) || defined(GAME_BY3) || defined(GAME_DREAD) || defined(GAME_KIRBY) || defined(GAME_LM3) || defined(GAME_MVDK) || defined(GAME_ORI) || defined(GAME_OT0) || defined(GAME_PLA) || defined(GAME_PSV) || defined(GAME_SSBU) || defined(GAME_TMNT) || defined(GAME_TOMODACHI) || defined(GAME_UNICORN) || defined(GAME_WONDER) || defined(GAME_XC3) || defined(GAME_XCX)
#else
    return nvn_bl_offset_order(x, y, z, row_bytes, rows, th, td, 0);
}

uint64_t nvn_bl_offset_order(uint32_t x, uint32_t y, uint32_t z, uint32_t row_bytes, uint32_t rows, unsigned th, unsigned td,
                             unsigned switch2) {
#endif
    uint32_t bh = 1u << th, bd = 1u << td;
    uint64_t gobs_x = (row_bytes + 63) / 64, blocks_y = (rows + 8 * bh - 1) / (8 * bh);
    uint64_t block = 512ull * bh * bd;                                  // 一个块的字节 | bytes in one block
    return (z / bd) * gobs_x * blocks_y * block                        // 第几层块（深度方向） | which block layer (along depth)
         + (y / (8 * bh)) * gobs_x * block                             // 第几行块 | which block row
         + (x / 64) * block                                            // 第几列块 | which block column
         + ((z % bd) * bh + (y % (8 * bh)) / 8) * 512ull               // 块内第几个 GOB | which GOB within the block
#if defined(GAME_ALC) || defined(GAME_BY3) || defined(GAME_DREAD) || defined(GAME_KIRBY) || defined(GAME_LM3) || defined(GAME_MVDK) || defined(GAME_ORI) || defined(GAME_OT0) || defined(GAME_PLA) || defined(GAME_PSV) || defined(GAME_SSBU) || defined(GAME_TMNT) || defined(GAME_TOMODACHI) || defined(GAME_UNICORN) || defined(GAME_WONDER) || defined(GAME_XC3) || defined(GAME_XCX)
         + gob_off(x, y);
#else
         + gob_off(x, y, switch2);
#endif
}

static uint32_t mip(uint32_t s, unsigned l) { s >>= l; return s ? s : 1; }

// 本级几何：块宽字节数、块行数、切片数，以及本级本层在存储里的起点；不支持的贴图返回 -1
// Geometry of this level: width-in-blocks byte count, block row count, slice count, and where this level and layer starts in storage; returns -1 for unsupported textures
int nvn_deswizzle_geom(const nvn_texdesc *d, unsigned level, unsigned layer,
                       uint32_t *row_bytes, uint32_t *rows, uint32_t *slices, uint64_t *base, unsigned *th, unsigned *td, uint32_t *bpb) {
    if (d->target == 5 || d->target == 6 || d->target == 10 || nvn_tex_is_linear(d) || d->samples > 1) return -1;   // MS / BUFFER / LINEAR
    int bw, bh; *bpb = (uint32_t)nvn_fmt_bpb(d->format, &bw, &bh);
    if (!*bpb || level >= (d->levels ? d->levels : 1)) return -1;
    nvn_texlayout L; nvn_tex_layout(d, &L);
    if (layer >= L.layers) return -1;
    int one_d = d->target == 0 || d->target == 3;
    uint32_t w = mip(d->width, level), h = one_d ? 1 : mip(d->height, level);
    *slices = d->target == 2 ? mip(d->depth ? d->depth : 1, level) : 1;
    *row_bytes = (w + bw - 1) / bw * *bpb; *rows = (h + bh - 1) / bh;
    *base = (uint64_t)layer * L.layer_size + nvn_tex_level_offset(d, level);
    nvn_tex_level_tiles(d, level, th, td);
    return 0;
}

static int move(const nvn_texdesc *d, unsigned level, unsigned layer, uint8_t *bl, uint8_t *lin, size_t pitch, int to_linear) {
    if (nvn_tex_is_linear(d)) {
        if (level || layer || d->samples > 1 || (d->target != 0 && d->target != 1 && d->target != 7)) return -1;
        int bw, bh, bpb = nvn_fmt_bpb(d->format, &bw, &bh);
        if (!bpb) return -1;
        size_t row = (size_t)((d->width + bw - 1) / bw) * bpb;
        uint32_t rows = d->target == 0 ? 1 : (d->height + bh - 1) / bh, stride = nvn_tex_linear_stride(d);
        if (pitch < row || stride < row) return -1;
        for (uint32_t y = 0; y < rows; y++) {
            if (to_linear) memcpy(lin + y * pitch, bl + (size_t)y * stride, row);
            else memcpy(bl + (size_t)y * stride, lin + y * pitch, row);
        }
        return 0;
    }
    uint32_t row_bytes, rows, slices, bpb; uint64_t base; unsigned th, td;
    if (nvn_deswizzle_geom(d, level, layer, &row_bytes, &rows, &slices, &base, &th, &td, &bpb)) return -1;
    if (pitch < row_bytes) return -1;
#ifdef GAME_TOTK2
    /* The loop below works out each 16-byte piece's place on its own: 2 to 3.5 GB/s on an M1 Pro, this 10 to 13. A new place
       in Tears of the Kingdom NS2 needs 100 to 350 MB of textures within a few frames (tests/test_oot_deswizzle_rows.c). */
    if (to_linear) {
        for (uint32_t z = 0; z < slices; z++) if (nvn_deswizzle_rows(d, level, layer, z, 0, rows, bl, lin + (size_t)z * rows * pitch, pitch)) return -1;
        return 0;
    }
#endif
    bl += base;
    for (uint32_t z = 0; z < slices; z++)
        for (uint32_t y = 0; y < rows; y++) {
            uint8_t *row = lin + ((size_t)z * rows + y) * pitch;
            for (uint32_t x = 0; x < row_bytes; x += 16) {             // 16 字节一段：GOB 内 16 字节连续，且整除所有块宽 | 16-byte segments: 16 bytes are contiguous within a GOB, and 16 divides all block widths
                uint32_t n = row_bytes - x < 16 ? row_bytes - x : 16;
#if defined(GAME_ALC) || defined(GAME_BY3) || defined(GAME_DREAD) || defined(GAME_KIRBY) || defined(GAME_LM3) || defined(GAME_MVDK) || defined(GAME_ORI) || defined(GAME_OT0) || defined(GAME_PLA) || defined(GAME_PSV) || defined(GAME_SSBU) || defined(GAME_TMNT) || defined(GAME_TOMODACHI) || defined(GAME_UNICORN) || defined(GAME_WONDER) || defined(GAME_XC3) || defined(GAME_XCX)
                uint8_t *p = bl + nvn_bl_offset(x, y, z, row_bytes, rows, th, td);
#else
                uint8_t *p = bl + nvn_bl_offset_order(x, y, z, row_bytes, rows, th, td, d->gob_switch2);
#endif
                if (to_linear) memcpy(row + x, p, n); else memcpy(p, row + x, n);
            }
        }
    return 0;
}

#if defined(GAME_LM3) || defined(GAME_MVDK) || defined(GAME_ORI) || defined(GAME_TOMODACHI) || defined(GAME_UNICORN) || defined(GAME_WONDER)
#else
#if defined(GAME_OT0) || defined(GAME_PLA) || defined(GAME_PSV) || defined(GAME_SSBU) || defined(GAME_TMNT) || defined(GAME_XC3)
#else
#if defined(GAME_DREAD)
/* A region of one level / layer (slice z of a 3D level) written straight into the storage: hb block rows of wb bytes,
   starting at byte x0 of block row y0, from src with src_row bytes per block row. Block-linear storage is addressed per
   run inside a 16-byte GOB segment (nvn_bl_offset), so only the region's bytes are touched. -1 when unsupported. */
int nvn_swizzle_region(const nvn_texdesc *d, unsigned level, unsigned layer, uint32_t z, uint32_t x0, uint32_t y0,
                       uint32_t wb, uint32_t hb, const void *src, size_t src_row, void *storage) {
    const uint8_t *s = src; uint8_t *st = storage;
    if (nvn_tex_is_linear(d)) {
        if (level || layer || z || d->samples > 1 || (d->target != 0 && d->target != 1 && d->target != 7)) return -1;
        uint32_t stride = nvn_tex_linear_stride(d);
        for (uint32_t y = 0; y < hb; y++) memcpy(st + (size_t)(y0 + y) * stride + x0, s + y * src_row, wb);
        return 0;
    }
    uint32_t row_bytes, rows, slices, bpb; uint64_t base; unsigned th, td;
    if (nvn_deswizzle_geom(d, level, layer, &row_bytes, &rows, &slices, &base, &th, &td, &bpb)) return -1;
    if (x0 + wb > row_bytes || y0 + hb > rows || z >= slices) return -1;
    st += base;
    for (uint32_t y = 0; y < hb; y++)
        for (uint32_t x = x0; x < x0 + wb;) {
            uint32_t n = 16 - x % 16; if (n > x0 + wb - x) n = x0 + wb - x;   // a run never leaves its 16-byte segment
            memcpy(st + nvn_bl_offset(x, y0 + y, z, row_bytes, rows, th, td), s + y * src_row + (x - x0), n);
            x += n;
        }
    return 0;
}

#endif
#endif
#endif
int nvn_deswizzle(const nvn_texdesc *d, unsigned level, unsigned layer, const void *src, void *dst, size_t dst_pitch) {
    return move(d, level, layer, (uint8_t *)src, (uint8_t *)dst, dst_pitch, 1);
}
#if defined(GAME_OOT) || defined(GAME_TOTK2)
int nvn_deswizzle_rows(const nvn_texdesc *d, unsigned level, unsigned layer, uint32_t z, uint32_t y0, uint32_t n, const void *src, void *dst, size_t dst_pitch) {
    uint32_t row_bytes, rows, slices, bpb; uint64_t base; unsigned th, td;
    if (nvn_deswizzle_geom(d, level, layer, &row_bytes, &rows, &slices, &base, &th, &td, &bpb)) return -1;
    if (z >= slices || y0 > rows || n > rows - y0 || dst_pitch < row_bytes) return -1;
    const uint8_t *bl = (const uint8_t *)src + base; const size_t block = 512ull << (th + td); size_t piece[4];
    /* The offset of a byte is a part of x plus a part of (y, z): one step from GOB to GOB and four pieces in each of its rows. */
    for (uint32_t k = 0; k < 4; k++) piece[k] = nvn_bl_offset_order(16 * k, 0, 0, row_bytes, rows, th, td, d->gob_switch2);
    for (uint32_t g = 0; g < n; g += 8) {
        const uint32_t m = n - g < 8 ? n - g : 8; const uint8_t *in[8]; uint8_t *out = (uint8_t *)dst + g * dst_pitch;
        for (uint32_t y = 0; y < m; y++) in[y] = bl + nvn_bl_offset_order(0, y0 + g + y, z, row_bytes, rows, th, td, d->gob_switch2);
        for (uint32_t x = 0; x < row_bytes; x += 64)
            for (uint32_t y = 0; y < m; y++) {
                const uint8_t *s = in[y] + x / 64 * block; uint8_t *o = out + y * dst_pitch + x;
                if (row_bytes - x >= 64) for (uint32_t k = 0; k < 4; k++) memcpy(o + 16 * k, s + piece[k], 16);
                else for (uint32_t k = 0, left = row_bytes - x; left; k++) { uint32_t c = left < 16 ? left : 16; memcpy(o + 16 * k, s + piece[k], c); left -= c; }
            }
    }
    return 0;
}
#endif
int nvn_swizzle(const nvn_texdesc *d, unsigned level, unsigned layer, const void *src, size_t src_pitch, void *dst) {
    return move(d, level, layer, (uint8_t *)dst, (uint8_t *)src, src_pitch, 0);
}

/* WriteTexels into a mirrored texture used to decode the whole level, patch the region and encode the whole level again:
   TOTK 1.4.3 writes a 5120x5120 BC texture (13 MB level 0) in 724x88 strips, ~7 ms each (owner play 2026-11-17). */
int nvn_swizzle_rect_bytes(const nvn_texdesc *d, unsigned level, unsigned layer, uint32_t x_bytes, uint32_t y, uint32_t z,
                       uint32_t w_bytes, uint32_t h, const void *src, size_t src_pitch, void *dst) {
    uint32_t row_bytes, rows, slices, bpb; uint64_t base; unsigned th, td;
    if (nvn_tex_is_linear(d) || nvn_deswizzle_geom(d, level, layer, &row_bytes, &rows, &slices, &base, &th, &td, &bpb)) return -1;
    if (!w_bytes || !h || x_bytes > row_bytes || w_bytes > row_bytes - x_bytes || y > rows || h > rows - y || z >= slices || src_pitch < w_bytes) return -1;
    uint8_t *bl = (uint8_t *)dst + base;
    const uint8_t *s = src;
    for (uint32_t j = 0; j < h; j++, s += src_pitch)
        for (uint32_t x = x_bytes, e = x_bytes + w_bytes; x < e;) {   /* 16-byte pieces are contiguous inside a GOB */
            uint32_t n = 16 - x % 16; if (n > e - x) n = e - x;
#if defined(GAME_ALC) || defined(GAME_BY3) || defined(GAME_DREAD) || defined(GAME_KIRBY) || defined(GAME_LM3) || defined(GAME_MVDK) || defined(GAME_ORI) || defined(GAME_OT0) || defined(GAME_PLA) || defined(GAME_PSV) || defined(GAME_SSBU) || defined(GAME_TMNT) || defined(GAME_TOMODACHI) || defined(GAME_UNICORN) || defined(GAME_WONDER) || defined(GAME_XC3) || defined(GAME_XCX)
            memcpy(bl + nvn_bl_offset(x, y + j, z, row_bytes, rows, th, td), s + (x - x_bytes), n);
#else
            memcpy(bl + nvn_bl_offset_order(x, y + j, z, row_bytes, rows, th, td, d->gob_switch2), s + (x - x_bytes), n);
#endif
            x += n;
        }
    return 0;
}
int nvn_swizzle_region_span(const nvn_texdesc *d, unsigned level, unsigned layer, uint32_t y, uint32_t z, uint32_t h, uint64_t *lo, uint64_t *hi) {
    uint32_t row_bytes, rows, slices, bpb; uint64_t base; unsigned th, td;
    if (nvn_tex_is_linear(d) || nvn_deswizzle_geom(d, level, layer, &row_bytes, &rows, &slices, &base, &th, &td, &bpb)) return -1;
    if (!h || y > rows || h > rows - y || z >= slices) return -1;
    uint32_t bh = 8u << th, bd = 1u << td;
    uint64_t gobs_x = (row_bytes + 63) / 64, blocks_y = (rows + bh - 1) / bh, brow = gobs_x * 512ull * (bh / 8) * bd, plane = brow * blocks_y;
    *lo = base + (z / bd) * plane + (y / bh) * brow;
    *hi = base + (z / bd) * plane + ((y + h - 1) / bh + 1) * brow;
    return 0;
}
