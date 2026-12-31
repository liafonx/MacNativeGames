#ifndef NVN_EVICT_MENU_H
#define NVN_EVICT_MENU_H
#include <stdint.h>

/* Tears of the Kingdom NS2 on the Mac (nvn_mtl.m, mode 3 of pkg_evict_sweep): texture copies stay while a menu is open.
   A menu, the map or a talk draws a few hundred things a picture, so the landscape behind it looks unused: two minutes in
   one dropped 870 MB of copies, and the first picture back outside uploaded 434 MB again, 265 ms (M1 Pro, 2026-12-31).
   While a picture has fewer than NVN_EVICT_WORLD_DRAWS draws, and for one idle age after that, idle copies stay as long as
   the copies that may go are together below a limit (TOTK_TEX_EVICT_MENU_MB). In play every idle copy goes, as without this
   rule. Some menus go above 1,000 draws for a while, at most 50 s in 2.3 hours of play: the idle age of 60 s covers that. */
#define NVN_EVICT_WORLD_DRAWS 1000   // the landscape draws 2,000 to 4,400 things a picture (drop_recorder.c has the same limit)
typedef struct { uint64_t t0, draws, frames, until; } nvn_evict_menu;

/* The bytes of copies that stay in this pass. now: ns; draws, frames: counted since the start; age: how long a copy may
   be idle in play, ns; limit: bytes. */
static inline uint64_t nvn_evict_menu_keep(nvn_evict_menu *m, uint64_t now, uint64_t draws, uint64_t frames, uint64_t age, uint64_t limit) {
    if (!m->t0) *m = (nvn_evict_menu){now, draws, frames, 0};
    else if (now - m->t0 >= 1000000000ull && frames > m->frames) {
        if ((draws - m->draws) / (frames - m->frames) < NVN_EVICT_WORLD_DRAWS) m->until = now + age;
        m->t0 = now; m->draws = draws; m->frames = frames;
    }
    return now < m->until ? limit : 0;
}
#endif
