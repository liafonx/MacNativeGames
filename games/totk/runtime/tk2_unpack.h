/* Tears of the Kingdom NS2 (GAME_TOTK2): the loop that unpacks the game's files, without its detours for x18.
   TOTK_UNPACK_FAST=0 leaves it as the rewriter made it. Included once, by tk2_patches.h.

   main+0x38aea0..0x38b3ec is zstd's sequence loop, written in assembly. It keeps two values in x18, one after the other.
   macOS does not keep x18 for a program, so the rewriter (patch_nso.py) turned each use into a branch to a window: ten
   instructions that run the original one on the thread's x18 slot. While the game loaded new places, the windows took two
   thirds of the loop's time, and the game's threads need the cores then.
   - The table entry of the literal length (main+0x38af28 to 0x38b068) goes into v31: the function uses no vector
     register, and no caller expects v16-v31 to be kept.
   - The end of the literals, where the match goes (main+0x38b0dc to 0x38b2c0), goes into x20: the loop's own value is dead
     there, and the next sequence loads it anew (main+0x38af58).
   A match that begins in the dictionary (main+0x38b194 to 0x38b274) needs x20 itself and keeps its windows. On its way in
   the first window, free now, stores x20 in the slot; the window of cmp x6, x18 (main+0x38b250, where that path is done
   with x20) gives it back before the path may join the loop (main+0x38b25c). The path with the call (main+0x38b2d0) only
   saves and restores the slot. Nothing outside the function jumps into it.
   The words are checked first; a loop that differs (a code mod) stays as it is. */
typedef struct { uint32_t site, op, patched; } UnpackWord;   /* op: the original instruction as its window runs it, x18 in x0 */
static const UnpackWord TK2_UNPACK[] = {
    {0x38af28, 0xf86c79e0, 0xfc6c79ff /* ldr d31, [x15, x12, lsl #3] */},
    {0x38af50, 0xd3505c20, 0x0e053fe0 /* umov w0, v31.b[2]: was ubfx x0, x18, #16, #8 */},
    {0x38af6c, 0xd360fc15, 0x0e0c3ff5 /* umov w21, v31.s[1]: lsr x21, x18, #32 */},
    {0x38b064, 0xd3587c1b, 0x0e073ffb /* umov w27, v31.b[3]: ubfx x27, x18, #24, #8 */},
    {0x38b068, 0xd3403c0c, 0x0e023fec /* umov w12, v31.h[0]: ubfx x12, x18, #0, #16 */},
    {0x38b0dc, 0x8b150080, 0x8b150094 /* add x20, x4, x21 */},
    {0x38b0e8, 0xfa469002, 0xfa469282 /* ccmp x20, x6, #2, ls */},
    {0x38b104, 0xcb170004, 0xcb170284 /* sub x4, x20, x23 */},
    {0x38b124, 0xf800841b, 0xf800869b /* str x27, [x20], #8 */},
    {0x38b138, 0xf800841b, 0xf800869b /* str x27, [x20], #8 */},
    {0x38b148, 0xf900001b, 0xf900029b /* str x27, [x20] */},
    {0x38b154, 0xeb0000db, 0xeb1400db /* subs x27, x6, x20 */},
    {0x38b16c, 0xf800841d, 0xf800869d /* str x29, [x20], #8 */},
    {0x38b174, 0xaa0603e0, 0xaa0603f4 /* mov x20, x6 */},
    {0x38b178, 0xeb0000fb, 0xeb1400fb /* subs x27, x7, x20 */},
    {0x38b188, 0x3800141c, 0x3800169c /* strb w28, [x20], #1 */},
    {0x38b290, 0x3800841b, 0x3800869b /* strb w27, [x20], #8 */},
    {0x38b29c, 0x381f901b, 0x381f929b /* sturb w27, [x20, #-7] */},
    {0x38b2a8, 0x381fa01b, 0x381fa29b /* sturb w27, [x20, #-6] */},
    {0x38b2b4, 0x381fb01b, 0x381fb29b /* sturb w27, [x20, #-5] */},
    {0x38b2c0, 0xb81fc01d, 0xb81fc29d /* stur w29, [x20, #-4] */},
};
enum { TK2_UNPACK_DICT = 0x38b194 /* ldr x20, [sp, #0x60]: the dictionary path's first word */, TK2_UNPACK_REJOIN = 0x38b250 /* cmp x6, x18 */ };

/* The window that <site> branches to, or 0 when it does not run <op> on the x18 slot and go on after <site>. */
static uint64_t tk2_unpack_window(const Module *m, uint32_t site, uint32_t op) {
    uint32_t b, w[10];
    memcpy(&b, m->base + site, 4);
    const uint64_t at = (uint64_t)((int64_t)site + ((int32_t)(b << 6) >> 4));
    if (b >> 26 != 5 || at < m->patch_off || at + sizeof w > m->file_size) return 0;
    memcpy(w, m->base + at, sizeof w);
    const int up = w[0] == 0xa93f0be1;   /* x1 and x2 in place of x0 and x1, where the instruction itself uses x0 */
    const uint32_t want[10] = {
        up ? 0xa93f0be1 : 0xa93f07e0,    /* stp x0, x1, [sp, #-16] */
        up ? 0xd53bd062 : 0xd53bd061,    /* mrs x1, tpidrro_el0 */
        edition_adrp(up ? 1 : 0, at + 8, m->key_off), up ? 0xf9400021 : 0xf9400000,   /* the slot's offset */
        up ? 0x8b010042 : 0x8b000021, up ? 0xf9400041 : 0xf9400020,                   /* its value in x0 */
        op, up ? 0xf9000041 : 0xf9000020 /* str x0, [x1] */, up ? 0xa97f0be1 : 0xa97f07e0, edition_branch(at + 36, site + 4),
    };
    return memcmp(w, want, sizeof w) ? 0 : at;
}
static void patch_unpack(Module *m) {
    const char *e = getenv("TOTK_UNPACK_FAST");
    if (e && !strcmp(e, "0")) { fprintf(stderr, "[totk] unpacking loop as rewritten (TOTK_UNPACK_FAST=0)\n"); return; }
    const unsigned n = sizeof TK2_UNPACK / sizeof *TK2_UNPACK;
    uint32_t dict, site = TK2_UNPACK_DICT;
    memcpy(&dict, m->base + TK2_UNPACK_DICT, 4);
    int same = dict == 0xf94033f4;
    for (unsigned i = 0; same && i < n; i++) if (!tk2_unpack_window(m, site = TK2_UNPACK[i].site, TK2_UNPACK[i].op)) same = 0;
    const uint64_t stub = tk2_unpack_window(m, TK2_UNPACK[0].site, TK2_UNPACK[0].op);
    const uint64_t rejoin = tk2_unpack_window(m, TK2_UNPACK_REJOIN, 0xeb0000df /* cmp x6, x0 */);
    if (same && !rejoin) { same = 0; site = TK2_UNPACK_REJOIN; }
    if (!same) {
        fprintf(stderr, "[totk] unpacking loop left as it is: main+%#x differs from the verified program\n", site);
        return;
    }
    const uint32_t in[] = {   /* after the window's first five words: x1 = the slot */
        0xf9000034,                              /* str x20, [x1] */
        0xa97f07e0,                              /* ldp x0, x1, [sp, #-16] */
        0xf94033f4,                              /* ldr x20, [sp, #0x60]: the word replaced */
        edition_branch(stub + 32, TK2_UNPACK_DICT + 4),
    };
    const uint32_t out = 0xaa0003f4 /* mov x20, x0, in place of the store of the same value */, to = edition_branch(TK2_UNPACK_DICT, stub);
    for (unsigned i = 0; i < n; i++) memcpy(m->base + TK2_UNPACK[i].site, &TK2_UNPACK[i].patched, 4);
    memcpy(m->base + stub + 20, in, sizeof in);
    memcpy(m->base + rejoin + 28, &out, 4);
    memcpy(m->base + TK2_UNPACK_DICT, &to, 4);
    fprintf(stderr, "[totk] unpacking loop without the x18 windows (TOTK_UNPACK_FAST=0: as rewritten)\n");
}
