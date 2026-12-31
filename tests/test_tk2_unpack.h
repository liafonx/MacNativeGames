/* The unpacking loop (tk2_unpack.h), for tests/test_tk2_patches.c. The game's own instructions at the 30 uses of x18, the
   windows the rewriter (patch_nso.py) makes of them, and what the patch must leave: x20 in place of x18, the table entry
   in v31, the dictionary path's way in and out, and every other window as it was. */
enum { UNPACK_WINDOWS = PATCH_OFF + 0x2000, UNPACK_DICT = 0x38b194, UNPACK_REJOIN = 0x38b250, UNPACK_ENTRY = 5 };
static const struct { uint32_t site, original; unsigned fields, now; } UNPACK[] = {
    /* fields: where x18 stands (1 Rd / Rt, 2 Rn, 4 Rm); now: the register that takes its place, 18 = the window stays */
    {0x38af28, 0xf86c79f2, 1, 31}, {0x38af50, 0xd3505e40, 2, 31}, {0x38af6c, 0xd360fe55, 2, 31}, {0x38b064, 0xd3587e5b, 2, 31},
    {0x38b068, 0xd3403e4c, 2, 31},   /* the first UNPACK_ENTRY rows: the table entry */
    {0x38b0dc, 0x8b150092, 1, 20}, {0x38b0e8, 0xfa469242, 2, 20}, {0x38b104, 0xcb170244, 2, 20}, {0x38b124, 0xf800865b, 2, 20},
    {0x38b138, 0xf800865b, 2, 20}, {0x38b148, 0xf900025b, 2, 20}, {0x38b154, 0xeb1200db, 4, 20}, {0x38b16c, 0xf800865d, 2, 20},
    {0x38b174, 0xaa0603f2, 1, 20}, {0x38b178, 0xeb1200fb, 4, 20}, {0x38b188, 0x3800165c, 2, 20}, {0x38b198, 0xcb13025c, 2, 18},
    {0x38b1c0, 0xeb04025f, 2, 18}, {0x38b1cc, 0xaa1203fc, 4, 18}, {0x38b22c, 0x383d6a5b, 2, 18}, {0x38b248, 0x8b140252, 3, 18},
    {0x38b250, 0xeb1200df, 4, 18}, {0x38b26c, 0x3800165b, 2, 18}, {0x38b290, 0x3800865b, 2, 20}, {0x38b29c, 0x381f925b, 2, 20},
    {0x38b2a8, 0x381fa25b, 2, 20}, {0x38b2b4, 0x381fb25b, 2, 20}, {0x38b2c0, 0xb81fc25d, 2, 20}, {0x38b318, 0xf90087f2, 1, 18},
    {0x38b35c, 0xf94087f2, 1, 18},
};
enum { UNPACK_USES = sizeof UNPACK / sizeof *UNPACK };
/* ldr d31, [x15, x12, lsl #3]; umov w0, v31.b[2]; umov w21, v31.s[1]; umov w27, v31.b[3]; umov w12, v31.h[0] */
#define UNPACK_ENTRY_WORDS 0xfc6c79ff, 0x0e053fe0, 0x0e0c3ff5, 0x0e073ffb, 0x0e023fec
static uint32_t unpack_with(uint32_t w, unsigned fields, uint32_t reg) {
    static const unsigned at[3] = {0, 5, 16};
    for (unsigned i = 0; i < 3; i++) if (fields & 1u << i) w = (w & ~(31u << at[i])) | reg << at[i];
    return w;
}
static uint32_t unpack_b(uint64_t from, uint64_t to) { return 0x14000000u | ((uint32_t)((int64_t)(to - from) / 4) & 0x3ffffff); }
static void unpack_window(unsigned i, uint32_t w[10]) {
    const uint64_t at = UNPACK_WINDOWS + 40 * i;
    const uint32_t r = UNPACK[i].site == 0x38af50, s = r + 1;   /* ubfx x0, x18, ... writes x0: its window works in x1 and x2 */
    const uint32_t pages = (uint32_t)((KEY_OFF >> 12) - (int64_t)((at + 8) >> 12)) & 0x1fffff;
    const uint32_t all[10] = {
        0xa93f03e0 | s << 10 | r, 0xd53bd060 | s,                 /* stp x<r>, x<s>, [sp, #-16]; mrs x<s>, tpidrro_el0 */
        0x90000000 | (pages & 3) << 29 | (pages >> 2) << 5 | r,   /* adrp x<r>, the slot's offset */
        0xf9400000 | r << 5 | r, 0x8b000000 | r << 16 | s << 5 | s, 0xf9400000 | s << 5 | r,   /* x<r> = the slot's value */
        unpack_with(UNPACK[i].original, UNPACK[i].fields, r), 0xf9000000 | s << 5 | r, 0xa97f03e0 | s << 10 | r,
        unpack_b(at + 36, UNPACK[i].site + 4),
    };
    memcpy(w, all, sizeof all);
}
static void place_unpack_words(void) {
    const uint32_t dict = 0xf94033f4;   /* ldr x20, [sp, #0x60] */
    memcpy(m.base + UNPACK_DICT, &dict, 4);
    for (unsigned i = 0; i < UNPACK_USES; i++) {
        uint32_t w[10], b = unpack_b(UNPACK[i].site, UNPACK_WINDOWS + 40 * i);
        unpack_window(i, w);
        memcpy(m.base + UNPACK_WINDOWS + 40 * i, w, sizeof w); memcpy(m.base + UNPACK[i].site, &b, 4);
    }
}
static void check_unpack(int on, unsigned odd_window, uint32_t odd_word) {   /* odd_window: a row whose window differs in its op, UNPACK_USES = none */
    static const uint32_t entry[UNPACK_ENTRY] = {UNPACK_ENTRY_WORDS};
    const uint64_t first = UNPACK_WINDOWS;
    CHECK(word_at(UNPACK_DICT) == (on ? unpack_b(UNPACK_DICT, first) : 0xf94033f4u), "unpacking loop: the dictionary path starts with %#x", word_at(UNPACK_DICT));
    for (unsigned i = 0; i < UNPACK_USES; i++) {
        const uint64_t site = UNPACK[i].site, at = UNPACK_WINDOWS + 40 * i;
        uint32_t w[10], want = !on || UNPACK[i].now == 18 ? unpack_b(site, at) : i < UNPACK_ENTRY ? entry[i] : unpack_with(UNPACK[i].original, UNPACK[i].fields, UNPACK[i].now);
        CHECK(word_at(site) == want, "unpacking loop: main+%#llx is %#x, want %#x", (unsigned long long)site, word_at(site), want);
        unpack_window(i, w);
        if (i == odd_window) w[6] = odd_word;
        if (on && !i) {   /* the first window: x20 to the slot, then the word it replaces */
            w[5] = 0xf9000034; w[6] = 0xa97f07e0; w[7] = 0xf94033f4; w[8] = unpack_b(at + 32, UNPACK_DICT + 4);
        }
        if (on && site == UNPACK_REJOIN) w[7] = 0xaa0003f4;   /* mov x20, x0: the slot's value, which the store would only write again */
        for (unsigned k = 0; k < 10; k++) CHECK(word_at(at + 4 * k) == w[k], "unpacking loop: word %u of the window of main+%#llx is %#x, want %#x", k, (unsigned long long)site, word_at(at + 4 * k), w[k]);
    }
#if defined(__aarch64__)
    static const uint64_t table[] = {0x0123456789abcdefull, 0xfedcba9876543210ull, ~0ull, 0, 0x00000003c0050012ull};
    for (uint64_t i = 0; i < sizeof table / sizeof *table; i++) {   /* run: the same fields as the shifts give */
        register const uint64_t *x15 __asm__("x15") = table;
        register uint64_t x12 __asm__("x12") = i, x0 __asm__("x0"), x21 __asm__("x21"), x27 __asm__("x27");
#define UNPACK_INST_(a, b, c, d, e) ".inst " #a "\n.inst " #b "\n.inst " #c "\n.inst " #d "\n.inst " #e
#define UNPACK_INST(...) UNPACK_INST_(__VA_ARGS__)
        __asm__ volatile(UNPACK_INST(UNPACK_ENTRY_WORDS) : "=r"(x0), "=r"(x21), "=r"(x27), "+r"(x12) : "r"(x15) : "v31", "memory");
        const uint64_t e = table[i], got[4] = {x0, x21, x27, x12};
        CHECK(got[0] == (e >> 16 & 255) && got[1] == e >> 32 && got[2] == (e >> 24 & 255) && got[3] == (e & 0xffff), "table entry %#llx: %#llx %#llx %#llx %#llx",
              (unsigned long long)e, (unsigned long long)got[0], (unsigned long long)got[1], (unsigned long long)got[2], (unsigned long long)got[3]);
    }
#endif
}
