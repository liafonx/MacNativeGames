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
