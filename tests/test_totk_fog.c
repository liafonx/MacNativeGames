/* games/totk/third_party/d2r_gfx/gfx/nvn/include/totk_fog_core.h: grid paint and sample, footprint.sav parse, fog table (both versions, the line
   section), the region of a place, shares and shrine reveal, place kinds, the place index, the icon sites and alpha chain,
   the Lightroot section and areas (disc share, cover, reveal bits), the tower text suffix, the grid file and the slot order
   (load, save, epochs; the Hero's Path only for a slot without a grid file). Synthetic data only. */
#include "../games/totk/third_party/d2r_gfx/gfx/nvn/include/totk_fog_core.h"
#include <stdio.h>
#include <sys/stat.h>

static int fails;
#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static uint8_t *cell(uint8_t *g, float x, float z) { return &g[(size_t)((z - TFOG_Z0) / TFOG_CELL) * TFOG_GW + (size_t)((x - TFOG_X0) / TFOG_CELL)]; }
static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }
static void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }
static void putf(uint8_t *p, float v) { memcpy(p, &v, 4); }
static uint32_t fp_word(int layer, int x, int z) {
    return (uint32_t)layer << 3 | (uint32_t)(x < 0) << 5 | (uint32_t)abs(x) << 6 | (uint32_t)(z < 0) << 19 | (uint32_t)abs(z) << 20;
}
/* footprint.sav: data at 0x40, ring of `ring` words */
static size_t make_fp(uint8_t *d, int32_t idx, int wrapped, uint32_t ring, const uint32_t *words) {
    size_t n = 0x40 + 16 + 4 * (size_t)ring;
    memset(d, 0, n);
    put32(d, 0x01020304); put32(d + 8, 0x40);
    put32(d + 0x20, TFOG_FP_WRAPPED); put32(d + 0x24, (uint32_t)wrapped);
    put32(d + 0x38, TFOG_FP_INDEX); put32(d + 0x3c, (uint32_t)idx);
    put32(d + 0x40 + 0xc, ring);
    for (uint32_t i = 0; i < ring; i++) put32(d + 0x40 + 16 + 4 * i, words[i]);
    return n;
}
/* a table with 3 tiles, 2 shrines, 1 tower; region: tower 0 on the cells of x 0..160, z -8..152. Version 2: tile 1's
   picture shows tower 0 unlocked, and a line section of 2 blocks follows the region map */
static uint8_t *make_table(size_t *n_out, int version) {
    size_t to = version == 2 ? 96 : 80, so = to + 3 * 16, wo = so + 2 * 16, ro = (wo + 12 + 7) & ~(size_t)7, lo = (ro + TFOG_NCELLS + 7) & ~(size_t)7,
           ln = TFOG_LINE_NODES + 2 * TFOG_LINE_BLOCK, n = version == 2 ? lo + ln : ro + TFOG_NCELLS;
    uint8_t *d = calloc(1, n);
    if (version == 2) {
        put32(d + 80, (uint32_t)lo); put32(d + 84, (uint32_t)ln);
        put32(d + lo, 2); d[lo + 8] = 1; d[lo + 8 + 2 * (TFOG_LINE_BW * TFOG_LINE_BH - 1)] = 2;   /* the first and the last block of the map */
        d[to + 16 + 13] = 1; d[to + 16 + 14] = 0x40;                                              /* regions 0 and 14 */
    }
    memcpy(d, "TOTKFOGT", 8); put32(d + 8, (uint32_t)version); put32(d + 12, 3); put32(d + 16, 2); put32(d + 20, 1);
    put32(d + 24, (uint32_t)to); put32(d + 28, (uint32_t)so); put32(d + 32, (uint32_t)wo); put32(d + 36, (uint32_t)ro);
    put32(d + 40, TFOG_GW); put32(d + 44, TFOG_GH);
    for (int z = 0; z < 5; z++) put32(d + 48 + 4 * z, 1000u + (uint32_t)z);
    put32(d + 68, (uint32_t)n);
    const uint64_t keys[3] = {5, 77, 0xfeedfacecafebeefull};
    for (int i = 0; i < 3; i++) { uint8_t *r = d + to + 16 * i; put64(r, keys[i]); r[8] = 1; r[9] = (uint8_t)(6 + i); r[10] = 5; r[11] = (uint8_t)i; r[12] = i == 1; }
    put32(d + so, 0x1111); putf(d + so + 4, 2000); putf(d + so + 8, 2000); d[so + 12] = 1; d[so + 13] = 0; d[so + 14] = 0;
    put32(d + so + 16, 0x2222); putf(d + so + 20, -3000); putf(d + so + 24, 100); d[so + 28] = 0; d[so + 29] = 1; d[so + 30] = 255;
    put32(d + wo, 0x3333); putf(d + wo + 4, 80); putf(d + wo + 8, 80);
    memset(d + ro, 255, TFOG_NCELLS);
    for (int j = 0; j < 10; j++) for (int i = 0; i < 10; i++) d[ro + (size_t)(5000 / 16 + j) * TFOG_GW + 6000 / 16 + i] = 0;
    *n_out = n;
    return d;
}

/* tfog_reveal_by's lit test: which Lightroots are lit, and how often each was asked */
typedef struct { uint8_t lit[4]; int asked[4]; } lit_ctx;
static int lit_of(void *ctx, uint32_t root) { lit_ctx *c = ctx; c->asked[root]++; return c->lit[root]; }

int main(void) {
    /* key: SHA-256("abc") = ba7816bf8f01cfea..., first 8 bytes as little endian */
    CHECK(tfog_key("abc", 3) == 0xeacf018fbf1678baull);

    /* paint and sample */
    static uint8_t g[TFOG_NCELLS];
    tfog_box box = tfog_box_empty;
    CHECK(tfog_paint_disc(g, 100, 200, 60, 32, &box));
    CHECK(*cell(g, 100, 200) == 255 && *cell(g, 100 + 70, 200) > 0 && *cell(g, 100 + 70, 200) < 255 && *cell(g, 100 + 120, 200) == 0);
    CHECK(box.x0 <= box.x1 && box.x0 <= (100 - TFOG_X0) / 16 && box.x1 >= (100 - TFOG_X0) / 16);
    CHECK(!tfog_paint_disc(g, 100, 200, 60, 32, NULL));   /* only raises */
    CHECK(tfog_sample(g, 100, 200) > 0.99f && tfog_sample(g, 1000, 1000) == 0 && tfog_sample(g, -7000, 0) == 0);
    CHECK(!tfog_paint_disc(g, NAN, 0, 60, 32, NULL) && !tfog_paint_disc(g, 1e30f, 0, 60, 32, NULL));
    tfog_paint_disc(g, 5990, 4990, 60, 32, NULL);   /* the corner cell */
    CHECK(g[TFOG_NCELLS - 1] == 255 && tfog_sample(g, 5999, 4999) > 0.25f);
    memset(g, 0, sizeof g);
    tfog_paint_line(g, -1000, 0, -700, 0, 60, 32, 400, NULL);
    CHECK(*cell(g, -850, 0) == 255);
    memset(g, 0, sizeof g);
    tfog_paint_line(g, -1000, 0, -500, 0, 60, 32, 400, NULL);   /* a 500 m step is a warp */
    CHECK(*cell(g, -750, 0) == 0 && *cell(g, -500, 0) == 255 && *cell(g, -1000, 0) == 0);

    /* footprint.sav */
    static uint8_t fp[0x40 + 16 + 4 * 8];
    static tfog_point pts[16];
    uint32_t words[8];
    for (int i = 0; i < 8; i++) words[i] = fp_word(i % 3, -100 * i, 50 * i - 200);
    size_t n = make_fp(fp, 2, 0, 8, words);
    CHECK(tfog_fp_parse(fp, n, pts, 16) == 3);
    CHECK(pts[0].x == 0 && pts[0].z == -200 && pts[0].layer == 0 && pts[2].x == -200 && pts[2].z == -100 && pts[2].layer == 2);
    n = make_fp(fp, 2, 1, 8, words);
    CHECK(tfog_fp_parse(fp, n, pts, 16) == 8 && pts[0].x == -300 && pts[0].layer == 0 && pts[7].x == -200);
    words[4] = 0; words[5] = 3u << 3;   /* empty word, layer 3: skipped */
    n = make_fp(fp, 2, 1, 8, words);
    CHECK(tfog_fp_parse(fp, n, pts, 16) == 6);
    CHECK(tfog_fp_parse(fp, n, pts, 2) == 2);
    n = make_fp(fp, -1, 0, 8, words);
    CHECK(tfog_fp_parse(fp, n, pts, 16) == 0);
    n = make_fp(fp, 8, 0, 8, words);
    CHECK(tfog_fp_parse(fp, n, pts, 16) == -1);   /* index past the ring */
    n = make_fp(fp, 1, 0, 8, words);
    CHECK(tfog_fp_parse(fp, n - 4, pts, 16) == -1);   /* ring past the file */
    fp[0] = 0;
    CHECK(tfog_fp_parse(fp, n, pts, 16) == -1);
    tfog_point p;
    CHECK(tfog_fp_word(fp_word(1, 4999, -3999), &p) && p.x == 4999 && p.z == -3999 && p.layer == 1);

    /* table */
    size_t tn;
    uint8_t *tb = make_table(&tn, 1);
    tfog_table t;
    CHECK(!tfog_table_parse(&t, tb, tn));
    CHECK(t.ntiles == 3 && t.nshrines == 2 && t.ntowers == 1 && t.img_size[4] == 1004 && !t.lines && !t.line_bytes);
    tfog_tile tile;
    CHECK(tfog_table_find(&t, 77, &tile) && tile.ambiguous && tile.col == 7 && tile.zoom == 1);
    CHECK(tfog_table_find(&t, 0xfeedfacecafebeefull, &tile) && !tile.ambiguous && tile.col == 8 && tile.row == 5 && tile.layer == 1);
    CHECK(tfog_table_find(&t, 5, &tile) && !tfog_table_find(&t, 6, &tile) && !tfog_table_find(&t, 0, &tile) && !tfog_table_find(&t, ~0ull, &tile));
    tfog_shrine s0 = tfog_shrine_at(&t, 0), s1 = tfog_shrine_at(&t, 1);
    CHECK(s0.hash == 0x1111 && s0.tower == 0 && s0.layer == 1 && s1.gated && s1.tower == 255 && tfog_tower_at(&t, 0).hash == 0x3333);
    CHECK(tfog_table_parse(&t, tb, tn - 1));                       /* size */
    put64(tb + 80, 100); CHECK(tfog_table_parse(&t, tb, tn)); put64(tb + 80, 5);   /* unsorted */
    tb[tn - 1] = 3; CHECK(tfog_table_parse(&t, tb, tn)); tb[tn - 1] = 255;          /* region names no tower */
    tb[0] = 'X'; CHECK(tfog_table_parse(&t, tb, tn)); tb[0] = 'T';
    tb[80 + 3 * 16 + 15] = TFOG_KIND_CHASM; CHECK(!tfog_table_parse(&t, tb, tn) && tfog_shrine_at(&t, 0).kind == TFOG_KIND_CHASM);   /* place kind */
    tb[80 + 3 * 16 + 15] = TFOG_KIND_DEPTHS; CHECK(!tfog_table_parse(&t, tb, tn) && tfog_shrine_at(&t, 0).kind == TFOG_KIND_DEPTHS);
    tb[80 + 3 * 16 + 15] = TFOG_KIND_WELL; CHECK(!tfog_table_parse(&t, tb, tn) && tfog_shrine_at(&t, 0).kind == TFOG_KIND_WELL);
    tb[80 + 3 * 16 + 15] = TFOG_KINDS; CHECK(tfog_table_parse(&t, tb, tn)); tb[80 + 3 * 16 + 15] = 0;
    CHECK(!tfog_table_parse(&t, tb, tn) && tfog_shrine_at(&t, 0).kind == TFOG_KIND_SHRINE && t.nroots == 0 && !t.roots);

    /* the tower region of a place: x 0..160 and z -8..152 (whole cells) are tower 0's; no region, off the map and no number give none */
    CHECK(tfog_region_at(&t, 1, -7) == 0 && tfog_region_at(&t, 159, 151) == 0 && tfog_region_at(&t, 161, 1) == TFOG_NO_TOWER);
    CHECK(tfog_region_at(&t, 1, 153) == TFOG_NO_TOWER && tfog_region_at(&t, 1, -9) == TFOG_NO_TOWER && tfog_region_at(&t, -6000, -5000) == TFOG_NO_TOWER && tfog_region_at(&t, 5999, 4999) == TFOG_NO_TOWER);
    CHECK(tfog_region_at(&t, 6000, 0) == TFOG_NO_TOWER && tfog_region_at(&t, 0, 5000) == TFOG_NO_TOWER && tfog_region_at(&t, -6001, 0) == TFOG_NO_TOWER);
    CHECK(tfog_region_at(&t, NAN, 0) == TFOG_NO_TOWER && tfog_region_at(&t, 0, NAN) == TFOG_NO_TOWER);

    /* version 2: the regions a tile's picture shows as unlocked, and the line section */
    size_t vn;
    uint8_t *vb = make_table(&vn, 2);
    const size_t lo = vn - TFOG_LINE_NODES - 2 * TFOG_LINE_BLOCK;
    CHECK(!tfog_table_parse(&t, vb, vn) && t.lines == vb + lo && t.line_bytes == vn - lo);
    CHECK(tfog_table_find(&t, 77, &tile) && tile.open == 0x4001 && tile.ambiguous && tfog_table_find(&t, 5, &tile) && tile.open == 0);
    CHECK(tfog_shrine_at(&t, 0).hash == 0x1111 && tfog_region_at(&t, 1, 1) == 0);
    CHECK(tfog_region_at(&t, -6000, nextafterf(5000, 0)) == TFOG_NO_TOWER);   /* not the bytes after the region map */
    CHECK(tfog_table_parse(&t, vb, vn - 1));
    put32(vb + 8, 3); CHECK(tfog_table_parse(&t, vb, vn)); put32(vb + 8, 2);                                   /* an unknown version */
    put32(vb + 80, (uint32_t)lo + 8); CHECK(tfog_table_parse(&t, vb, vn)); put32(vb + 80, (uint32_t)lo);       /* past the file */
    put32(vb + 80, 80); CHECK(tfog_table_parse(&t, vb, vn)); put32(vb + 80, (uint32_t)lo);                     /* in the header */
    put32(vb + 80, (uint32_t)lo - 4); CHECK(tfog_table_parse(&t, vb, vn)); put32(vb + 80, (uint32_t)lo);       /* not aligned */
    put32(vb + 84, TFOG_LINE_NODES - 8); CHECK(tfog_table_parse(&t, vb, vn)); put32(vb + 84, (uint32_t)(vn - lo));   /* no room for the blocks */
    put32(vb + lo, 1); CHECK(tfog_table_parse(&t, vb, vn)); put32(vb + lo, 0xffffffffu); CHECK(tfog_table_parse(&t, vb, vn)); put32(vb + lo, 2);   /* another count */
    vb[lo + 8 + 2 * 500] = 3; CHECK(tfog_table_parse(&t, vb, vn)); vb[lo + 8 + 2 * 500] = 2; CHECK(!tfog_table_parse(&t, vb, vn));   /* a block past the last */
    free(vb);
    CHECK(!tfog_table_parse(&t, tb, tn) && !t.lines);

    /* Lightroot section (+72 count, +76 offset) and areas */
    size_t rn = tn + 3 * 12;
    uint8_t *rb = calloc(1, rn);
    memcpy(rb, tb, tn); put32(rb + 68, (uint32_t)rn); put32(rb + 72, 3); put32(rb + 76, (uint32_t)tn);
    for (int i = 0; i < 3; i++) { put32(rb + tn + 12 * (size_t)i, 0x500u + (uint32_t)i); putf(rb + tn + 12 * (size_t)i + 4, 500.0f * (float)i); putf(rb + tn + 12 * (size_t)i + 8, 0); }
    CHECK(!tfog_table_parse(&t, rb, rn) && t.nroots == 3 && tfog_root_at(&t, 1).hash == 0x501 && tfog_root_at(&t, 2).x == 1000);
    put32(rb + 76, (uint32_t)tn + 4); CHECK(tfog_table_parse(&t, rb, rn)); put32(rb + 76, (uint32_t)tn);   /* past the file */
    put32(rb + 76, 40); CHECK(tfog_table_parse(&t, rb, rn)); put32(rb + 76, (uint32_t)tn);                /* in the header */
    put32(rb + 72, 255); CHECK(tfog_table_parse(&t, rb, rn)); put32(rb + 72, 3);                         /* too many */
    CHECK(!tfog_table_parse(&t, rb, rn));
    uint8_t cov[TFOG_ROOT_COVER];
    CHECK(tfog_root_cover(&t, 1100, 0, 300, cov, TFOG_ROOT_COVER) == 1 && cov[0] == 2);   /* 100 m from root 2, 600 m from root 1 */
    CHECK(tfog_root_cover(&t, -800, 0, 300, cov, TFOG_ROOT_COVER) == 1 && cov[0] == 0);   /* the nearest counts beyond the radius */
    CHECK(tfog_root_cover(&t, 400, 0, 600, cov, TFOG_ROOT_COVER) == 3 && cov[0] == 1 && cov[1] == 0 && cov[2] == 2);   /* 100, 400, 600 m */
    CHECK(tfog_root_cover(&t, 400, 0, 600, cov, 2) == 2 && cov[1] == 0);
    static uint8_t dg[TFOG_NCELLS];
    CHECK(tfog_disc_share(dg, 0, 0, 160) == 0);
    for (int j = 0; j < TFOG_GH; j++) for (int i = 0; i < TFOG_GW / 2; i++) dg[(size_t)j * TFOG_GW + i] = 255;   /* x < 0 visited */
    CHECK(tfog_disc_share(dg, 0, 0, 160) == 0.5);
    *cell(dg, -8, 8) = 127; CHECK(tfog_disc_share(dg, 0, 0, 160) < 0.5); *cell(dg, -8, 8) = 255;          /* 127 is not visited */
    CHECK(tfog_disc_share(dg, -20000, 0, 160) == 0 && tfog_disc_share(dg, -100, 0, 0) == 0);
    for (int j = 0; j < TFOG_GH; j++) for (int i = 0; i < TFOG_GW; i++) if (!tfog_in_field(i, j)) dg[(size_t)j * TFOG_GW + i] = 0;
    CHECK(tfog_disc_share(dg, -5000, 0, 160) == 1 && tfog_disc_share(dg, -4000, -4000, 160) == 1);   /* the unvisited margin is not counted */
    CHECK(tfog_disc_share(dg, -5500, 0, 160) == 0);                                                   /* a disc wholly in the margin */
    /* reveal bits: bit 0 the region, bit i + 1 cover root i visited enough; only those roots are asked if lit */
    uint8_t ok[3] = {1, 0, 1}, c3[3] = {1, 0, 2};
    CHECK(tfog_root_bits(c3, 3, ok) == (4 | 8) && tfog_root_bits(c3, 0, ok) == 0);
    uint8_t ok7[8] = {1, 1, 1, 1, 1, 1, 1, 1}, c7[TFOG_ROOT_COVER] = {0, 1, 2, 3, 4, 5, 6};
    CHECK(tfog_root_bits(c7, TFOG_ROOT_COVER, ok7) == 0xfe);                              /* seven cover roots fill bits 1-7 */
    lit_ctx lc = {{1, 0, 0, 0}, {0}};
    uint8_t c1[1] = {0};
    CHECK(tfog_reveal_by(tfog_root_bits(c1, 1, ok), c1, 1, lit_of, &lc) == 1);           /* a chasm off its region, by a lit root */
    lit_ctx neg = {{0, 1, 0, 0}, {0}};
    uint8_t c01[2] = {0, 1};                                                              /* root 0 visited, unlit; root 1 lit, not visited */
    CHECK(tfog_reveal_by(tfog_root_bits(c01, 2, ok), c01, 2, lit_of, &neg) == 0 && neg.asked[0] == 1 && neg.asked[1] == 0);
    lit_ctx none = {{1, 1, 1, 0}, {0}};
    CHECK(tfog_reveal_by(1, c01, 2, lit_of, &none) == 1 && tfog_reveal_by(0, c01, 2, lit_of, &none) == 0 && !none.asked[0] && !none.asked[1]);
    free(rb);
    CHECK(!tfog_table_parse(&t, tb, tn));

    /* shares and shrine reveal */
    static uint8_t grids[3][TFOG_NCELLS];
    double share[1];
    tfog_shares(&t, grids[1], share);
    CHECK(share[0] == 0);
    for (int j = 0; j < 7; j++) for (int i = 0; i < 10; i++) grids[1][(size_t)(5000 / 16 + j) * TFOG_GW + 6000 / 16 + i] = 200;
    tfog_shares(&t, grids[1], share);
    CHECK(fabs(share[0] - 0.7) < 1e-9);
    /* field edge: cell centres x -5000 and 4984, z -4000 and 3984 are in; x -5016 and 5000, z 4000 are out */
    CHECK(tfog_in_field(62, 62) && tfog_in_field(TFOG_GW - 64, TFOG_GH - 64));
    CHECK(!tfog_in_field(61, 100) && !tfog_in_field(TFOG_GW - 63, 100) && !tfog_in_field(100, TFOG_GH - 63));
    uint8_t *reg = tb + (t.region - tb);
    for (int j = 0; j < 10; j++) reg[(size_t)(100 + j) * TFOG_GW + 10] = 0;   /* margin land at x -5832, never reachable */
    tfog_shares(&t, grids[1], share);
    CHECK(fabs(share[0] - 0.7) < 1e-9);
    for (int j = 0; j < 10; j++) reg[(size_t)(100 + j) * TFOG_GW + 10] = 255;
    tfog_shrine near = {1, 2000, 2000, 1, 0, 255, TFOG_KIND_SHRINE};
    CHECK(!tfog_shrine_revealed(&grids[0][0], &near, share, 65));
    *cell(grids[1], 2020, 2000) = 1;                                /* 20 m away, other layer first */
    CHECK(tfog_shrine_revealed(&grids[0][0], &near, share, 65));
    near.layer = 0;
    CHECK(!tfog_shrine_revealed(&grids[0][0], &near, share, 65));
    *cell(grids[1], 2020, 2000) = 0; *cell(grids[1], 2040, 2000) = 255; near.layer = 1;
    CHECK(!tfog_shrine_revealed(&grids[0][0], &near, share, 65));   /* 40 m: too far */
    near.tower = 0;
    CHECK(tfog_shrine_revealed(&grids[0][0], &near, share, 65) && !tfog_shrine_revealed(&grids[0][0], &near, share, 71) && !tfog_shrine_revealed(&grids[0][0], &near, share, 0));
    /* caves and chasms: the region only, never the near rule */
    tfog_shrine cave = {2, 2000, 2000, 1, 0, 255, TFOG_KIND_CAVE};
    *cell(grids[1], 2020, 2000) = 255;                              /* 20 m away: a shrine there shows */
    near.tower = 255;
    CHECK(tfog_shrine_revealed(&grids[0][0], &near, share, 65) && !tfog_shrine_revealed(&grids[0][0], &cave, share, 65));
    cave.tower = 0;
    CHECK(tfog_shrine_revealed(&grids[0][0], &cave, share, 65) && !tfog_shrine_revealed(&grids[0][0], &cave, share, 71) && !tfog_shrine_revealed(&grids[0][0], &cave, share, 0));
    cave.kind = TFOG_KIND_CHASM;
    CHECK(tfog_shrine_revealed(&grids[0][0], &cave, share, 65) && !tfog_shrine_revealed(&grids[0][0], &cave, share, 0));
    *cell(grids[1], 2020, 2000) = 0;

    /* place index: 320 records with falling hashes; a chasm at record 300; record 310 repeats record 5's hash */
    static uint8_t recs[320 * TFOG_SHRINE_REC];
    for (uint32_t i = 0; i < 320; i++) { put32(recs + 16 * i, 0x80000000u - 3 * i); recs[16 * i + 15] = i < 152 ? TFOG_KIND_SHRINE : TFOG_KIND_CAVE; }
    recs[16 * 300 + 15] = TFOG_KIND_CHASM;
    put32(recs + 16 * 310, 0x80000000u - 3 * 5);
    tfog_table pt = {.nshrines = 320, .shrines = recs};
    static tfog_index_ent ix[512];
    uint32_t nix = tfog_index_build(&pt, ix, 512);
    CHECK(nix == 319);
    for (uint32_t i = 1; i < nix; i++) CHECK(ix[i - 1].hash < ix[i].hash);
    CHECK(tfog_index_find(ix, nix, 0x80000000u - 3 * 300) == 300 && tfog_shrine_at(&pt, 300).kind == TFOG_KIND_CHASM);
    CHECK(tfog_index_find(ix, nix, 0x80000000u - 3 * 5) == 5);       /* a repeated hash keeps its first record */
    CHECK(tfog_index_find(ix, nix, 0x80000000u) == 0 && tfog_index_find(ix, nix, 0x80000000u - 3 * 319) == 319);
    CHECK(tfog_index_find(ix, nix, 0x80000000u - 1) == -1 && tfog_index_find(ix, nix, 0) == -1 && tfog_index_find(ix, 0, 0x80000000u) == -1);
    nix = tfog_index_build(&pt, ix, 256);                            /* past the bound: not found */
    CHECK(nix == 256 && tfog_index_find(ix, nix, 0x80000000u - 3 * 300) == -1 && tfog_index_find(ix, nix, 0x80000000u - 3 * 255) == 255);

    /* icon sites: the shrine icons' query takes shrines, the cave icons' queries caves, chasms and wells */
    CHECK(tfog_site_takes(0, TFOG_KIND_SHRINE) && !tfog_site_takes(0, TFOG_KIND_CAVE) && !tfog_site_takes(0, TFOG_KIND_CHASM));
    CHECK(!tfog_site_takes(1, TFOG_KIND_SHRINE) && tfog_site_takes(1, TFOG_KIND_CAVE) && tfog_site_takes(1, TFOG_KIND_CHASM));
    CHECK(!tfog_site_takes(0, TFOG_KIND_WELL) && tfog_site_takes(1, TFOG_KIND_WELL) && !tfog_site_takes(2, TFOG_KIND_WELL));
    CHECK(!tfog_site_takes(0, TFOG_KIND_DEPTHS) && !tfog_site_takes(1, TFOG_KIND_DEPTHS) && tfog_site_takes(2, TFOG_KIND_DEPTHS) && !tfog_site_takes(2, TFOG_KIND_CHASM));

    /* icon alpha: [[[entry + 8] + 0x20] + 0x18] + 0x59; any missing link or another vtable gives NULL */
    static uint64_t entry[5], widget[8], layout[4];
    static uint8_t pane[0x60];
    const uint64_t vt = 0x1000;
    entry[1] = (uint64_t)(uintptr_t)widget; widget[0] = vt; widget[4] = (uint64_t)(uintptr_t)layout; layout[3] = (uint64_t)(uintptr_t)pane;
    const uint64_t e = (uint64_t)(uintptr_t)entry;
    CHECK(tfog_icon_alpha(e, 0) == pane + 0x59 && tfog_icon_alpha(e, vt) == pane + 0x59 && !tfog_icon_alpha(e, vt + 8));
    layout[3] = 0; CHECK(!tfog_icon_alpha(e, 0)); layout[3] = (uint64_t)(uintptr_t)pane;
    widget[4] = 0; CHECK(!tfog_icon_alpha(e, 0)); widget[4] = (uint64_t)(uintptr_t)layout;
    CHECK(tfog_widget_alpha(entry[1], 0) == pane + 0x59 && tfog_widget_alpha(entry[1], vt) == pane + 0x59 && !tfog_widget_alpha(entry[1], vt + 8) && !tfog_widget_alpha(0, 0));
    entry[1] = 0; CHECK(!tfog_icon_alpha(e, 0) && !tfog_icon_alpha(0, 0));

    /* tower text */
    uint16_t name[48], out[48];
    for (int i = 0; i < 48; i++) name[i] = (uint16_t)('A' + i % 26);
    CHECK(tfog_text_suffix(name, 3, 61, out, 42) == 7 && out[3] == ' ' && out[4] == '6' && out[5] == '1' && out[6] == '%' && out[0] == 'A');
    CHECK(tfog_text_suffix(name, 37, 100, out, 42) == 37);           /* " 100%" does not fit */
    CHECK(tfog_text_suffix(name, 37, 99, out, 42) == 41);
    CHECK(tfog_text_suffix(name, 40, 5, out, 42) == 40 && tfog_text_suffix(name, 45, 5, out, 48) == 41);

    /* grid file */
    static uint8_t file[TFOG_FILE_SIZE], back[3][TFOG_NCELLS];
    tfog_grid_pack(file, &grids[0][0]);
    CHECK(tfog_grid_unpack(file, sizeof file, &back[0][0]) && !memcmp(back, grids, sizeof grids));
    CHECK(!tfog_grid_unpack(file, sizeof file - 1, &back[0][0]));
    file[12] = 99; CHECK(!tfog_grid_unpack(file, sizeof file, &back[0][0]));

    /* slot order */
    char dir[] = "/tmp/test_totk_fog.XXXXXX", p1[256], p2[256];
    CHECK(mkdtemp(dir) != NULL);
    snprintf(p1, sizeof p1, "%s/slot_01.grid", dir); snprintf(p2, sizeof p2, "%s/slot_02.grid", dir);
    static tfog_state st;
    tfog_state_init(&st, 60, 32, 400);
    tfog_push(&st, 1, 1000, 1000);                                   /* a new game: no load */
    pthread_mutex_lock(&st.mu); CHECK(tfog_drain_locked(&st) == 1); pthread_mutex_unlock(&st.mu);
    CHECK(*cell(st.grid[1], 1000, 1000) == 255 && st.dirty[1].x0 <= st.dirty[1].x1);
    tfog_push(&st, 0, 1500, 1000);                                   /* queued at the save */
    CHECK(tfog_on_save(&st, 1, p1) && st.slot == 1);
    size_t fn = 0; uint8_t *f = tfog_slurp(p1, TFOG_FILE_SIZE, &fn);
    CHECK(f && tfog_grid_unpack(f, fn, &back[0][0]) && back[0][(size_t)((1000 - TFOG_Z0) / 16) * TFOG_GW + (1500 - TFOG_X0) / 16] == 255);
    free(f);
    tfog_push(&st, 1, -2000, 0);                                     /* recorded before the load of slot 2 */
    words[0] = fp_word(2, 300, 300); words[1] = fp_word(2, 340, 300);
    n = make_fp(fp, 1, 0, 8, words);
    int k = -9;
    CHECK(tfog_on_load(&st, 2, p2, fp, n, &k) == 0 && k == 2);
    CHECK(*cell(st.grid[1], 1000, 1000) == 0 && *cell(st.grid[2], 320, 300) == 255 && !st.have_prev[2]);
    pthread_mutex_lock(&st.mu); CHECK(tfog_drain_locked(&st) == 0 && st.dropped == 1); pthread_mutex_unlock(&st.mu);
    CHECK(*cell(st.grid[1], -2000, 0) == 0);
    tfog_push(&st, 1, -2000, 0);
    CHECK(tfog_on_load(&st, 2, p2, NULL, 0, NULL) == -1);            /* the live slot read again: kept */
    pthread_mutex_lock(&st.mu); CHECK(tfog_drain_locked(&st) == 1); pthread_mutex_unlock(&st.mu);
    CHECK(*cell(st.grid[1], -2000, 0) == 255);
    CHECK(tfog_on_load(&st, 1, p1, NULL, 0, NULL) == 1 && *cell(st.grid[1], 1000, 1000) == 255 && *cell(st.grid[0], 1500, 1000) == 255 && *cell(st.grid[1], -2000, 0) == 0);
    CHECK(st.dirty[0].x0 == 0 && st.dirty[0].x1 == TFOG_GW - 1);
    CHECK(tfog_on_load(&st, 2, p2, fp, n, &k) == 0 && k == 2 && *cell(st.grid[2], 320, 300) == 255);   /* slot 2 has no grid file: from its Hero's Path */
    CHECK(tfog_on_load(&st, 1, p1, fp, n, &k) == 1 && k == 0 && *cell(st.grid[2], 320, 300) == 0 && *cell(st.grid[1], 1000, 1000) == 255);   /* slot 1 has one: a cleared place stays cleared */
    for (int i = 0; i < TFOG_RING + 5; i++) tfog_push(&st, 1, (float)i, 0);
    CHECK(st.ring_n == TFOG_RING && st.ring_lost == 5);
    /* lines: none across a trip to the depths; surface - sky - surface keeps its line */
    static tfog_state ls;
    tfog_state_init(&ls, 60, 32, 400);
    tfog_push(&ls, 1, 0, 2000); tfog_push(&ls, 2, 150, 2000); tfog_push(&ls, 1, 300, 2000);
    tfog_push(&ls, 1, 0, 3000); tfog_push(&ls, 0, 150, 3000); tfog_push(&ls, 1, 300, 3000);
    pthread_mutex_lock(&ls.mu); CHECK(tfog_drain_locked(&ls) == 6); pthread_mutex_unlock(&ls.mu);
    CHECK(*cell(ls.grid[1], 150, 2000) == 0 && *cell(ls.grid[1], 300, 2000) == 255 && *cell(ls.grid[2], 150, 2000) == 255);
    CHECK(*cell(ls.grid[1], 150, 3000) == 255 && *cell(ls.grid[0], 150, 3000) == 255);
    tfog_push(&ls, 1, 0, 4000); tfog_push(&ls, 2, 150, 4000); tfog_push(&ls, 0, 300, 4000); tfog_push(&ls, 1, 300, 4000);   /* out by a warp to the sky */
    tfog_push(&ls, 0, 0, 5000); tfog_push(&ls, 2, 150, 5000); tfog_push(&ls, 1, 300, 5000); tfog_push(&ls, 0, 300, 5000);
    pthread_mutex_lock(&ls.mu); CHECK(tfog_drain_locked(&ls) == 8); pthread_mutex_unlock(&ls.mu);
    CHECK(*cell(ls.grid[1], 150, 4000) == 0 && *cell(ls.grid[0], 150, 5000) == 0 && *cell(ls.grid[1], 300, 4000) == 255);
    unlink(p1); rmdir(dir);
    free(tb);

    if (fails) { fprintf(stderr, "test_totk_fog: %d failure(s)\n", fails); return 1; }
    printf("test_totk_fog: ok\n");
    return 0;
}
