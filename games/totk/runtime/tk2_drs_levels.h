/* Tears of the Kingdom NS2 (GAME_TOTK2): the console list of dynamic resolution levels that tk2_drs.h replaces with
   TOTK_DRS_STEPS. Its own header, so tests/test_tk2_patches.c can check it. */
#pragma once
#include "drs_levels_v143.h"

/* The NS2 Edition's console list as its builder makes it: 5 levels at 90, 80, 75, 62.5 and 58 %, all with FSR, ids 0 to
   4. The scales come from the game's data, so they are compared to half a thousandth. dl_rebuild takes its stress values
   from list[1] and list[3], here the 80 % and 62.5 % FSR levels. */
static const float tk2_dl_shipped[DL_SHIPPED] = {0.9f, 0.8f, 0.75f, 0.625f, 0.58f};
static inline int tk2_dl_is_shipped(DlNode *const list[], unsigned n) {
    if (n != DL_SHIPPED) return 0;
    for (unsigned i = 0; i < n; i++) {
        const float d = list[i]->scale - tk2_dl_shipped[i];
        if (d > 0.0005f || d < -0.0005f || list[i]->fsr != 1 || list[i]->id != (int32_t)i) return 0;
    }
    return 1;
}

/* Fewer steps. Every new picture size needs 200 to 320 MB of new picture buffers, and making GPU memory ready stops the
   thread that draws for 0.2 ms a megabyte. In a play of 7.8 hours the game renewed 460 GB of them (December 2026).

   The controller keeps a size only while its input lies between 0.83 (from there down it takes a larger one, after 90 frames)
   and 0.91 (from there up a smaller one). One step changes the GPU time by about 5 % (60 % of it does not follow the pixels), so
   a band of 9 % is less than the noise of two frames. The port therefore gives it these two limits at TK2_DRS_LARGER and
   TK2_DRS_SMALLER of the target, a neutral value between them, and no reason to grow for TK2_DRS_REST_S after a step.
   The builder also sets the frames that must ask for a smaller size, [ctl+0x184], to 1 (main+0x6bbcfc): one long frame made a
   step, and the 2 to 3 frames that were still measured at the old size the next ones (0 to 5 in 4 frames).
   Six flights of 3 minutes replayed through the controller's code: 91 steps for 212, 0.14 s of stalls for 1.8 s, the same mean size. */
enum { DL_CTL_DOWN_WAIT = 0x184, TK2_DRS_DOWN_GAME = 1, TK2_DRS_DOWN_FRAMES = 4 };
#define TK2_DRS_LARGER 0.80
#define TK2_DRS_SMALLER 0.97
#define TK2_DRS_REST_S 4.0
#define TK2_DRS_STAY 0.87
typedef struct { int level; double since; } tk2_drs_rest;
/* cost: GPU time / target of the newest finished frame; level: the controller's level now; returns what the controller reads. */
static inline double tk2_drs_read(tk2_drs_rest *r, double cost, int level, double now_s) {
    if (level != r->level) { r->level = level; r->since = now_s; }
    if (cost >= TK2_DRS_SMALLER) return cost * (0.91 / TK2_DRS_SMALLER);
    if (cost > TK2_DRS_LARGER || now_s - r->since < TK2_DRS_REST_S) return TK2_DRS_STAY;
    return cost * (0.83 / TK2_DRS_LARGER);
}
