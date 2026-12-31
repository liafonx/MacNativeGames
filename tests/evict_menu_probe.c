/* nvn_evict_menu.h: idle texture copies stay while a menu is open and for one idle age after it, never longer. */
#include <assert.h>
#include <stdio.h>
#include "../games/totk/third_party/d2r_gfx/gfx/nvn/nvn_evict_menu.h"

#define S 1000000000ull
static nvn_evict_menu m; static uint64_t now = 5 * S, draws, frames;
/* `secs` seconds of 60 pictures a second with `per` draws each, one pass every quarter of a second; how many passes kept copies */
static int play(int secs, int per) {
    int kept = 0;
    for (int i = 0; i < secs * 4; i++) { now += S / 4; frames += 15; draws += 15ull * (uint64_t)per; kept += nvn_evict_menu_keep(&m, now, draws, frames, 60 * S, 1500) == 1500; }
    return kept;
}
int main(void) {
    assert(play(600, 2000) == 0);            /* play: nothing stays */
    int k = play(120, 300);                  /* a menu: at the latest after two seconds everything stays */
    assert(k >= 118 * 4 && k <= 120 * 4);
    k = play(300, 4400);                     /* outside again: one idle age (60 s), then the copies go again */
    assert(k >= 58 * 4 && k <= 62 * 4);
    assert(play(60, 1000) == 0);             /* the limit itself counts as play */
    for (int i = 0; i < 400; i++) { now += S / 4; assert(!nvn_evict_menu_keep(&m, now, draws, frames, 60 * S, 1500)); }   /* no picture at all (loading): no answer, nothing kept */
    puts("ok"); return 0;
}
