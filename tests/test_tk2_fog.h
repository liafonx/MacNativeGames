/* The fog map's cave icon hooks (games/totk/runtime/tk2_fog.h: C, D and F) run here on one map icon. The caller gives a
   table with a cave, a well and a chasm of no tower, a well of tower 0, and a region map on which tower 0 has the 3 x 3
   cells around x = z = 1000. A jump in the image leads each game function the hooks call to a stand-in. Link passes
   through the region by the Hero's Path hook, and the mod's own thread counts its share. Included by test_tk2_patches.c. */
#include <libkern/OSCacheControl.h>
#include <unistd.h>
uint64_t tk2_fog_hook(uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3, uint64_t x19, uint64_t x20, uint64_t x22, uint64_t ra);
enum { ICON_CAVE = 0x1111, ICON_WELL = 0x2222, ICON_CHASM = 0x3333, ICON_WELL_OF_0 = 0x4444, ICON_UNKNOWN = 0x5555 };
static const uint32_t icon_visits = 0x59eb9ab3, icon_frogs = 0xf456034b;   /* the game data's structs: IsVisitLocation, Bubbulfrog found */
static int icon_visited, icon_frog;   /* their values for the icon's place */

static uint32_t icon_layer(const float *pos, uint32_t force) { (void)pos; (void)force; return 1; }   /* the surface */
static uint32_t icon_struct(void *mgr, uint32_t *ref, uint32_t structure) { (void)mgr; *ref = structure; return 1; }
static uint32_t icon_flag(void *mgr, uint8_t *out, const uint32_t *ref, uint32_t hash) {
    (void)mgr; (void)hash;
    *out = (uint8_t)(*ref == icon_frogs ? icon_frog : icon_visited);
    return 1;
}
static uint32_t icon_area(void *mgr, uint8_t *out, const uint32_t *ref, uint32_t hash) { (void)mgr; (void)ref; (void)hash; *out = (uint8_t)icon_visited; return 0; }
static void icon_jump(uint64_t at, uintptr_t to) {
    const uint32_t code[2] = {0x58000050, 0xd61f0200};   /* ldr x16, #8; br x16 */
    memcpy(m.base + at, code, 8); memcpy(m.base + at + 8, &to, 8);
    CHECK(!mprotect(m.base + (at & ~0x3fffULL), 0x4000, PROT_READ | PROT_EXEC), "main+%#llx: the page does not turn executable", (unsigned long long)at);
    sys_icache_invalidate(m.base + at, 16);
}

/* One frame of the icon: 0 when the game hides it, else alpha << 12 | check mark (F) << 8 | entrance visited (D) << 4 |
   place visited (C). The alpha stays from frame to frame, as on the game's widget. */
static uint32_t icon_frame(uint32_t place, float x, float z) {
    static uint8_t pane[0x60] = {[0x59] = 0xff};
    uint8_t entry[48] = {0}, visited = 0, entrance = 1, mark = 0;
    const uint64_t part[4] = {[3] = (uintptr_t)pane}, widget[5] = {[4] = (uintptr_t)part}, w = (uintptr_t)widget, b = (uintptr_t)m.base, e = (uintptr_t)entry;
    const float at[2] = {x, -z};
    memcpy(entry + 8, &w, 8); memcpy(entry + 0x10, at, 8); memcpy(entry + 0x1c, &place, 4);
    tk2_fog_hook(0, (uintptr_t)&visited, (uintptr_t)&icon_visits, place, 0, e, 0, b + 0x8f3270 + 4);
    tk2_fog_hook(0, (uintptr_t)&entrance, (uintptr_t)&icon_visits, 0x9999, 0, e, 0, b + 0x8f32c4 + 4);
    tk2_fog_hook(0, (uintptr_t)&mark, (uintptr_t)&icon_frogs, place, 0, 0, 0, b + 0x2197a00 + 4);
    return visited || entrance || mark ? (uint32_t)pane[0x59] << 12 | (uint32_t)mark << 8 | (uint32_t)entrance << 4 | visited : 0;
}

static void check_fog_icons(void) {
    enum { HIDDEN = 0, CLEAR = 0xff011, DONE = 0x70111 };
    static const struct { uint32_t place; float x; int visited, frog; uint32_t want; const char *what; } rows[] = {
        {ICON_CAVE, 1000, 0, 0, CLEAR, "an unvisited cave"},
        {ICON_CAVE, 1000, 1, 0, CLEAR, "a visited cave with its Bubbulfrog left"},
        {ICON_CAVE, 1000, 1, 1, DONE, "a finished cave"},
        {ICON_WELL, 1000, 0, 0, CLEAR, "an unvisited well"},
        {ICON_WELL, 1000, 1, 0, DONE, "a visited well"},
        {ICON_CHASM, 1000, 1, 0, DONE, "a visited chasm"},
        {ICON_CHASM, 1000, 0, 0, CLEAR, "the chasm in a save without the visit"},
        {ICON_UNKNOWN, 1000, 1, 0, CLEAR, "a visited place that the table lacks"},
        {ICON_UNKNOWN, 1000, 0, 0, HIDDEN, "a place that the table lacks"},
        {ICON_WELL, 3000, 0, 0, HIDDEN, "a well of no region and no tower"},
        {ICON_WELL_OF_0, 3000, 0, 0, CLEAR, "a well of no region, by its tower"},
    };
    icon_jump(0xfbe0, (uintptr_t)icon_layer);
    icon_jump(0x3b7234, (uintptr_t)icon_flag);
    icon_jump(0x4fabd8, (uintptr_t)icon_area);
    icon_jump(0x688bf0, (uintptr_t)icon_struct);
    if (failures) return;
    CHECK(icon_frame(ICON_WELL, 1000, 1000) == HIDDEN, "fog icons: a well shows before its region is visited");
    const float link[3] = {1000, 50, 1000};
    tk2_fog_hook((uintptr_t)link, 1, 0, 0, 0, 0, 0, (uintptr_t)m.base + 0xc8ca04 + 4);
    for (int i = 0; i < 100 && icon_frame(ICON_WELL, 1000, 1000) == HIDDEN; i++) usleep(100000);   /* the thread counts the shares every 2 s */
    for (unsigned i = 0; i < sizeof rows / sizeof *rows; i++) {
        icon_visited = rows[i].visited; icon_frog = rows[i].frog;
        const uint32_t got = icon_frame(rows[i].place, rows[i].x, 1000);
        CHECK(got == rows[i].want, "fog icons: %s reads %#x, not %#x (alpha, check mark, entrance, place)", rows[i].what, got, rows[i].want);
    }
}
