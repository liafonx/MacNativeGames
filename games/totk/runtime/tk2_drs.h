/* Tears of the Kingdom NS2 (GAME_TOTK2): the game's dynamic resolution on the Mac, as on 1.4.3 (game_patches_v143.c
   patch_drs, patch_drs_sensor, drs_levels_install). Included once, by tk2_patches.h.

   The controller is 1.4.3's (main+0x6b8580, 1.4.3's 0x584300; its only call main+0x6b7140, the renderer's per-frame
   update): it predicts the next frame's cost from a GPU-time input and steps through the levels of its list. The NS2
   Edition sets the budget it compares against at +0xc itself, per mode, from a table of three (89, 80, 76; main+0x6b8684),
   before it reads the input. The input is a begin/end pair of NVN timestamp reports, which the port stamps when a whole
   submit completes: it reads about 0.03 ms and the controller never steps (no level change in the baseline runs).
   - TOTK_FIXED_RES unset or 1: the level's scale is held at 1.0, as on 1.4.3: the one move of the scale into the result
     (main+0x6b8b8c, mov w9, w23) becomes a move of 1.0f.
   - TOTK_FIXED_RES=0: the input load (main+0x6b8714, ldr s1, [x9, #0xc]) branches to a veneer that loads budget * r, r =
     the newest finished frame's GPU cost / TOTK_DRS_TARGET_MS as tk2_drs_read gives it (hle_nvn.c calls dm_drs_gpu_note
     every present; 0 until the first frame, which keeps full size). The cost counts the idle between the commits of a frame the GPU had queued
     (nvn_mtl.m mtl_gpu_cost_ms): the busy time leaves out about 2 ms a frame at the play picture, and the controller then
     took levels whose frames ran 17-18 ms. x9 and s2 are free there: the next two words set them again.
     When its up hold runs out, the controller commits the picker's level, however many levels up (main+0x6b8d24, mov
     w24, w20); with 5 % levels a fall in cost can then jump several levels, overshoot and fall back. That word becomes
     sub w24, w24, #1: one level up at a time (w24 holds the current level there); down moves stay the game's.
     drs_levels_install then puts 95 to 70 % levels with FSR in place of the game's (drs_levels_v143.h, TOTK_DRS_STEPS).
   The level builder (main+0x6bbc00, 1.4.3's 0x5868c4: pacibsp first) is called from the renderer's mode setup
   (main+0x6bb450, bl) and tail-called by the controller's constructor path (main+0xb72afc, b, after its autibsp); its
   list, pool and node layout are 1.4.3's (the constructor's 8-node pool at +0x178 and the picker's walk at
   main+0x6b8a50..0x6b8a8c are the same words). */
#pragma once
#include "tk2_drs_levels.h"

enum {
    TK2_DRS_FIXED = 0x6b8b8c, TK2_DRS_INPUT = 0x6b8714, TK2_DRS_UP = 0x6b8d24,
    TK2_DRS_BUILDER = 0x6bbc00, TK2_DRS_SETUP = 0x6bb450, TK2_DRS_START = 0xb72afc,
};
static _Atomic uint32_t *tk2_drs_input;
static double tk2_drs_target_ms = 16.7;
void dm_drs_gpu_note(double gpu_ms);
static int tk2_drs_calm(void) { static int v = -1; if (v < 0) { const char *e = getenv("TOTK_DRS_CALM"); v = !(e && !strcmp(e, "0")); } return v; }   /* TOTK_DRS_CALM=0: the game's own steps */
int dm_drs_level(void);   /* the controller's current level id (ctl+0x134; drs_levels_v143.h), for the frame table */
static uint8_t *tk2_drs_ctl;
void dm_drs_gpu_note(double gpu_ms) {   /* the game's presenting thread */
    _Atomic uint32_t *slot = tk2_drs_input;
    if (!slot) return;
    static tk2_drs_rest rest; double cost = gpu_ms / tk2_drs_target_ms;
    if (tk2_drs_calm()) cost = tk2_drs_read(&rest, cost, dm_drs_level(), clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9);
    float r = (float)cost; uint32_t bits; memcpy(&bits, &r, 4);
    atomic_store(slot, bits);
}

static uint8_t tk2_drs_steps[DL_MAX_STEPS];
static unsigned tk2_drs_step_count;
static void tk2_drs_steps_describe(char *out, size_t size) {
    size_t used = 0; out[0] = 0;
    for (unsigned i = 0; i < tk2_drs_step_count && used < size; i++) {
        int k = snprintf(out + used, size - used, "%s%u", i ? ", " : "", tk2_drs_steps[i]);
        if (k < 0) break;
        used += (size_t)k;
    }
}
int dm_drs_level(void) { const uint8_t *c = tk2_drs_ctl; int32_t v; if (!c) return -1; memcpy(&v, c + 0x134, 4); return v; }
/* The host side of the levels veneer: after the game's builder, on the game's thread (runtime_hle_wrap_named). */
static void tk2_drs_levels_built(uint8_t *ctl, uint32_t site) {
    tk2_drs_ctl = ctl;
    const char *from = site ? "controller start" : "mode setup", *why = "";
    DlNode *list[DL_POOL]; unsigned n; char game[128], now[48];
    if (!dl_walk(ctl, list, &n, &why)) {
        fprintf(stderr, "[totk] Tears of the Kingdom NS2 dynamic resolution levels (%s): the game's list stays (%s)\n", from, why);
        return;
    }
    size_t used = 0; game[0] = 0;
    for (unsigned i = 0; i < n && used < sizeof game; i++) {
        int k = snprintf(game + used, sizeof game - used, "%s%.1f%s", i ? " " : "", list[i]->scale * 100.0, list[i]->fsr ? "+FSR" : "");
        if (k < 0) break;
        used += (size_t)k;
    }
    if (!tk2_dl_is_shipped(list, n)) {
        fprintf(stderr, "[totk] Tears of the Kingdom NS2 dynamic resolution levels (%s): the game's list %s stays (not the NS2 console list)\n", from, game);
        return;
    }
    dl_rebuild(ctl, list, tk2_drs_steps, tk2_drs_step_count);
    if (tk2_drs_calm() && dl_i32(ctl, DL_CTL_DOWN_WAIT) == TK2_DRS_DOWN_GAME) dl_set_i32(ctl, DL_CTL_DOWN_WAIT, TK2_DRS_DOWN_FRAMES);
    tk2_drs_steps_describe(now, sizeof now);
    fprintf(stderr, "[totk] Tears of the Kingdom NS2 dynamic resolution levels (%s): %s -> %s %% with FSR, FSR charge %u; a step down after %d frames, up after %d\n",
            from, game, now, ctl[DL_CTL_FSR_CHARGE], dl_i32(ctl, DL_CTL_DOWN_WAIT), dl_i32(ctl, 0x188));
}
static void tk2_drs_levels_install(Module *m, uint64_t block) {
    const char *e = getenv("TOTK_DRS_STEPS");
    const int mode = dl_steps_parse(e, tk2_drs_steps, &tk2_drs_step_count);
    if (mode == DL_OFF) { fprintf(stderr, "[totk] Tears of the Kingdom NS2 dynamic resolution levels: the game's own (TOTK_DRS_STEPS=0)\n"); return; }
    if (mode == DL_BAD) fprintf(stderr, "[totk] TOTK_DRS_STEPS=%s ignored (0, 95, 90, 85, 80, 75 or 70): levels 95 to 70 %%\n", e);
    const uint64_t stub = block + TK2_DRS_LEVELS;
    const EditionWord words[] = {
        {TK2_DRS_SETUP, 0x940001ec /* bl main+0x6bbc00: the builder, from the mode setup */, dl_branch(TK2_DRS_SETUP, stub, 1)},
        {TK2_DRS_START, 0x17ed2441 /* b main+0x6bbc00: the constructor path's tail call */, dl_branch(TK2_DRS_START, stub + DL_STUB_ENTRY_START, 0)},
        {0xb72af8, 0xd50323ff /* autibsp: the tail call's return address is the caller's, unsigned */, 0xd50323ff},
        {0x6bbc00, 0xd503237f /* the builder: pacibsp */, 0xd503237f}, {0x6bbc04, 0xd101c3ff /* sub sp, sp, #0x70 */, 0xd101c3ff},
        {0xb72a24, 0x52800117 /* mov w23, #8 */, 0x52800117}, {0xb72a74, 0xb9017a97 /* str w23, [x20, #0x178]: 8 nodes */, 0xb9017a97},
        {0x6b8a50, 0xf940ae68 /* the picker's walk: head */, 0xf940ae68}, {0x6b8a68, 0xb940114b /* id +0x10 */, 0xb940114b},
        {0x6b8a8c, 0xb9400557 /* scale +0x4 */, 0xb9400557},
    };
    edition_check(m, words, sizeof words / sizeof *words, "Tears of the Kingdom NS2: dynamic resolution level code differs from verified 1.4.3");
    uint32_t code[DL_STUB_WORDS];
    if (!dl_stub(code, stub, TK2_DRS_BUILDER, 0) || !words[0].patched || !words[1].patched)
        runtime_fail("Tears of the Kingdom NS2: dynamic resolution levels veneer out of range");
    dl_stub(code, stub, TK2_DRS_BUILDER, (uint64_t)(uintptr_t)runtime_hle_wrap_named((void *)tk2_drs_levels_built, "dynamic resolution levels"));
    edition_place(m, stub, code, sizeof code, "Tears of the Kingdom NS2: dynamic resolution levels veneer space in use");
    edition_write(m, words, 2);
    char steps[48]; tk2_drs_steps_describe(steps, sizeof steps);
    fprintf(stderr, "[totk] Tears of the Kingdom NS2 dynamic resolution levels %s %% with FSR in place of the game's (main+%#x, main+%#x -> veneer main+%#llx)\n",
            steps, TK2_DRS_SETUP, TK2_DRS_START, (unsigned long long)stub);
}
_Static_assert(4 * DL_STUB_WORDS == TK2_LEN_DRS_LEVELS && TK2_DRS_LEVELS % 8 == 0, "tk2 dynamic resolution levels veneer: size or literal alignment");

static void patch_drs(Module *m, uint64_t block) {
    const char *e = getenv("TOTK_FIXED_RES");
    if (!e || strcmp(e, "0")) {   /* default: the game's scale held at 100 % */
        const EditionWord words[] = {
            {TK2_DRS_FIXED, 0x2a1703e9 /* mov w9, w23: the level's scale into the result */, 0x52a7f009 /* mov w9, #0x3f800000 */},
            {0x6b8b90, 0xa94a4ff4 /* ldp x20, x19, [sp, #0xa0] */, 0xa94a4ff4}, {0x6b8b94, 0xaa090100 /* orr x0, x8, x9 */, 0xaa090100},
        };
        edition_check(m, words, sizeof words / sizeof *words, "Tears of the Kingdom NS2: dynamic resolution code differs from verified 1.4.3");
        edition_write(m, words, 1);
        fprintf(stderr, "[totk] Tears of the Kingdom NS2 fixed resolution: the dynamic resolution scale is held at 100 %% (main+%#x; TOTK_FIXED_RES=0 lets it step)\n",
                TK2_DRS_FIXED);
        return;
    }
    const char *t = getenv("TOTK_DRS_TARGET_MS");
    if (t && *t) {
        char *end; double v = strtod(t, &end);
        if (*end || !(v >= 5 && v <= 100)) fprintf(stderr, "[totk] TOTK_DRS_TARGET_MS=%s ignored (5 to 100 ms): target 16.7 ms\n", t);
        else tk2_drs_target_ms = v;
    }
    const uint64_t data = (m->file_size + 0x3fff) & ~0x3fffULL, stub = block + TK2_DRS;
    if (data + 0x4000 != m->size) runtime_fail("Tears of the Kingdom NS2: dynamic resolution data page layout");
    const uintptr_t base = (uintptr_t)m->base;
    const EditionWord words[] = {
        {TK2_DRS_INPUT, 0xbd400d21 /* ldr s1, [x9, #0xc]: the GPU-time input */, edition_branch(TK2_DRS_INPUT, stub)},
        {TK2_DRS_UP, 0x2a1403f8 /* mov w24, w20: an up move commits the picker's level */, 0x51000718 /* sub w24, w24, #1: one level up */},
        {0x6b8718, 0x52a88f49 /* mov w9, #1000.0: sets x9 again */, 0x52a88f49},
        {0x6b871c, 0x1e270122 /* fmov s2, w9: sets s2 again */, 0x1e270122},
        {0x6b8720, 0x1e222020 /* fcmp s1, s2 */, 0x1e222020},
        {0x6b8728, 0xbd000a61 /* str s1, [x19, #8]: x19 is the controller */, 0xbd000a61},
        {0x6b8684, 0xbd000e61 /* str s1, [x19, #0xc]: its budget, set before */, 0xbd000e61},
    };
    edition_check(m, words, sizeof words / sizeof *words, "Tears of the Kingdom NS2: dynamic resolution code differs from verified 1.4.3");
    const uint32_t code[TK2_LEN_DRS / 4] = {
        edition_adrp(9, base + stub, base + data),
        0xbd400121u | ((TK2_PAGE_DRS / 4) << 10),   /* ldr s1, [x9, #TK2_PAGE_DRS]: GPU ms / target */
        0xbd400e62,                                 /* ldr s2, [x19, #0xc]: the budget */
        0x1e220821,                                 /* fmul s1, s1, s2 */
        edition_branch(stub + 16, TK2_DRS_INPUT + 4),
    };
    edition_place(m, stub, code, sizeof code, "Tears of the Kingdom NS2: dynamic resolution veneer space in use");
    atomic_store((_Atomic uint32_t *)(void *)(m->base + data + TK2_PAGE_DRS), 0);
    edition_write(m, words, 2);
    tk2_drs_input = (_Atomic uint32_t *)(void *)(m->base + data + TK2_PAGE_DRS);
    fprintf(stderr, "[totk] Tears of the Kingdom NS2 dynamic resolution steers on the GPU time, target %.1f ms, one level up at a time (main+%#x -> veneer main+%#llx)\n",
            tk2_drs_target_ms, TK2_DRS_INPUT, (unsigned long long)stub);
    tk2_drs_levels_install(m, block);
}
