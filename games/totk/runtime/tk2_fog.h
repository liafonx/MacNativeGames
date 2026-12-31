/* Tears of the Kingdom NS2 (GAME_TOTK2): the fog-of-war map and sensor shrines, as 1.4.3's play-only mod (fog_map_v143.h).
   Places Link has been are clear on the map, the rest is darker (the Metal side darkens the map tiles and draws the
   lines between unlocked tower regions, which the game drops); a shrine shows on the map once Link passed near it or its
   tower region is visited to TOTK_FOG_SHRINE_PCT, and that region share also shows the region's caves, wells and chasms;
   the big map shows a tower region's visited share after the tower's name. In the Depths a lit Lightroot acts as a
   tower: its area is the disc of TOTK_FOG_ROOT_RADIUS around it, and once that area is visited to TOTK_FOG_SHRINE_PCT the
   Bargainer Statues, forge constructs and chasms in it show. A cave icon is clear while there is something left to do
   and dim with the game's check mark when it is done: a cave once its Bubbulfrog is found, a well or chasm once Link
   was there. Not on iOS, not in the iOS export. Included once, by tk2_patches.h.

   - Table: TOTK_FOG_TABLE=<file>, else <TOTK_PROFILE_DIR or user-data>/fog-map/totk_fog.bin, else Resources/totk_fog.bin
     in a folder above the working one. No table: the mod is off and nothing is patched.
   - Hooks, the code of 1.4.3's at the NS2 Edition's own addresses: one 16-byte veneer branches to a host-stack wrapper
     of tk2_fog_hook_entry, which passes x19, x20, x22 and the guest return address (x30 when it is in main's text, else
     [x29 + 8]: the frame record of _runtime_hle_switch, hle_stack.S) to tk2_fog_hook. Each of the seven calls is a BL
     to the veneer, and the hook calls the original function first.
     L main+0xc8ca04 `bl 0xfbe0` (Hero's Path writer: x0 = the point at x29-0x20, w1 = 1): the point goes to the fog.
     A main+0x2194c68 `bl 0x3b7234` (map icon query: IsVisitLocation bool of hash w3 at the slot x1 = x29+0x1c): a
     revealed shrine reads as visited (gated shrines only once DungeonState is not Hidden); x20 is the icon's entry and
     its root pane alpha +0x59 is 0x70 until it is visited. 1.4.3 keeps that slot at sp+0xc: the hook writes through x1.
     E main+0x219c9cc `bl 0xf2390` (the Depths icons' query main+0x219c92c, mini and big map: the Pa_ImportantShop list
     of Bargainer Statues and shops; x19 is the icon's entry, which is its own widget): the icon shows only when its
     gate flag (w2 = [x19 + 0x100]: HaveKnownDemonStatue_NN, a forge construct's override icon flag) reads true into
     the slot x1 = x29-4; 0xf2390 is (mgr, out, hash) and returns 1 when the flag exists. A revealed Depths icon reads
     as true and is dimmed through [[x19 + 0x20] + 0x18] + 0x59.
     B main+0x21f90e8 `bl 0x2193db8` (big-map hover name at sp+0x170 in x1, type [x19 + 0x308] == 5 and the tower
     vtable at [x22]): the name gets " NN%" (the tower region's visited share); the text id changes with the share so
     the game sets it again. x19 is reloaded from [sp+0x10] at main+0x21f8ffc and x22 is the tower pane (mov x1, x22 at
     main+0x21f90b8) at the site, as in 1.4.3.
     C main+0x8f3270 `bl 0x3b7234` and D main+0x8f32c4 `bl 0x4fabd8`: the cave icon query of the mini and big map
     (main+0x8f30d4; x20 is the icon's 48-byte entry). After its layer check, C asks IsVisitLocation of the location
     hash w3 = [x20 + 0x1c] into the slot x1 = x29+0x1c; then, for an entry with an entrance hash [x20 + 0x20], D asks
     IsVisitLocationArea_CaveEntrance of it into x1 = x29+0x18, which the game presets to 1 and reads without D's
     result. A revealed cave, well or chasm (by [x20 + 0x1c]) reads as visited at both. An entry is one entrance; the
     tower region under it (x [x20 + 0x10], -z [x20 + 0x14]) decides, the place's own tower only where the region map
     has none. C also sets a shown icon's alpha (through the entry's own icon chain): 0x70 when it is done, else 0xff.
     F main+0x2197a00 `bl 0x3b7234`: the check mark of a cave icon, asked every frame by the icon's update
     (main+0x2197848): "Bubbulfrog found" (struct 0xf456034b, false for every well and chasm) of the location hash w3 into
     the slot x1 = x29-4. A well or chasm Link has been to reads true, and the game draws the check mark on it.
     C, D and F are patched only when the table holds caves, wells or chasms, shrines are on, TOTK_FOG_SHRINE_PCT > 0
     and TOTK_FOG_CAVES is not 0; E only when the table holds Depths icons and Lightroots, shrines are on,
     TOTK_FOG_SHRINE_PCT > 0 and TOTK_FOG_DEPTHS is not 0. A forces shrines only, C and D caves, wells and chasms only,
     E the Depths icons only (tfog_site_takes). The location names (main+0x2197fb8) stay as shipped.
   - Lightroot areas: a chasm or Depths icon belongs to its nearest Lightroot and to the others within the radius (at
     most 7, tfog_root_cover). The fog thread marks the Lightroots whose area is visited enough (tfog_disc_share of the
     Depths grid); a hook shows the place when one of those is lit: the enum game data ArrivalPointState (0x2372e7b4)
     of the Lightroot's name hash reads Open, as the game's own map pins read it (main+0x2194e9c); the game data manager
     is [[main+0x3aa31a8]], where query E's function and hook A load it from.
   - Fog thread (1 Hz): drains the Hero's Path points into the grids (totk_fog_core.h tfog_state), pushes the changed
     boxes to the Metal side, every 2 s counts the region shares, the Lightroot areas' shares and the reveal bytes of the
     shrines, chasms and Depths icons; every 30 s it logs the hook calls and the answers they turned to true (forced).
   - Slots (fs_host.c open_file): reading save:/slot_NN/progress.sav loads <profile>/fog-map/<user>/slot_NN.grid, or
     paints that slot's footprint.sav when it has none yet; writing it saves the grids as slot NN. Known limit: a new
     game started after a load in the same run keeps the loaded slot's grid (restart the app before a new game).
   - The Metal side (totk_fog_gfx_start and totk_fog_gfx_grid) and the file system's runtime_fs_profile_dir and
     runtime_fs_save_root are looked up by name when the mod starts: a build that lacks one has the mod off.
   - TOTK_FOG=0 off; TOTK_FOG_RADIUS (60 m, plus a 32 m soft edge); TOTK_FOG_DARK (0.3: what is left of unvisited colour);
     TOTK_FOG_BORDERS=0 draws no line between unlocked regions; TOTK_FOG_LOG=1 logs every point; TOTK_FOG_SHRINES=0 leaves
     the shrines, caves, wells, chasms and tower names alone; TOTK_FOG_SHRINE_PCT (65; 0 = no region reveal);
     TOTK_FOG_SHRINE_DIM=0 keeps every icon at full alpha; TOTK_FOG_CAVES=0 leaves the caves, wells and chasms alone;
     TOTK_FOG_DEPTHS=0 leaves the Depths icons and the Lightroot areas alone; TOTK_FOG_ROOT_RADIUS (300 m) is a Lightroot
     area's radius. */
#include "totk_fog_core.h"
#include <dlfcn.h>
#include <sys/stat.h>

enum {
    TK2_FOG_L = 0xc8ca04, TK2_FOG_FN_L = 0xfbe0, TK2_FOG_A = 0x2194c68, TK2_FOG_FN_A = 0x3b7234, TK2_FOG_B = 0x21f90e8,
    TK2_FOG_FN_B = 0x2193db8, TK2_FOG_GATE_REF = 0x688bf0, TK2_FOG_GATE_GET = 0x7e1894, TK2_FOG_ICON_VT = 0x3862700,
    TK2_FOG_TOWER_VT = 0x3861e68, TK2_FOG_HIDDEN = 0x04a35d72, TK2_FOG_DUNGEON_STATE = (int)0xee7517dc, TK2_FOG_MAX_SHRINES = 512,
    TK2_FOG_C = 0x8f3270, TK2_FOG_D = 0x8f32c4, TK2_FOG_FN_D = 0x4fabd8, TK2_FOG_E = 0x219c9cc, TK2_FOG_FN_E = 0xf2390,
    TK2_FOG_MGR = 0x3aa31a8, TK2_FOG_ARRIVAL = 0x2372e7b4, TK2_FOG_OPEN = 0x1818ec02,
    TK2_FOG_F = 0x2197a00,   /* calls TK2_FOG_FN_A */
    TK2_FOG_FROG_FOUND = (int)0xf456034b, TK2_FOG_VISITED = 0x59eb9ab3,   /* Bool structs by location hash; VISITED is IsVisitLocation */
};
typedef struct { uint16_t *str; int32_t len; uint32_t pad; uint64_t id; } Tk2FogText;   /* the game's text object */
typedef struct { uint64_t a; uint32_t b; uint8_t c; uint8_t pad[3]; } Tk2FogRef;   /* game data handle, zeroed */

uint64_t g_tk2_fog_text[2] = {0, 0};   /* main's text [lo, hi): read by tk2_fog_hook_entry */
static struct {
    uint8_t *base;
    uintptr_t ret[7];                   /* guest return addresses of L, A, B, C, D, E, F: the hooks' slots 0-6 */
    int on, shrines, caves, depths, chasm_roots, dim, log, pct;   /* depths: hook E; chasm_roots: chasms by Lightroot area too */
    float root_r;
    uint32_t (*layer_fn)(const float *pos, uint32_t force);
    uint32_t (*visit_fn)(void *mgr, uint8_t *out, void *ref, uint32_t hash);
    uint32_t (*area_fn)(void *mgr, uint8_t *out, void *ref, uint32_t hash);
    uint32_t (*flag_fn)(void *mgr, uint8_t *out, uint32_t hash);
    void (*name_fn)(void *info, Tk2FogText *text);
    uint32_t (*gate_ref)(void *mgr, Tk2FogRef *ref, uint32_t hash);
    uint32_t (*gate_get)(void *mgr, uint32_t *out, Tk2FogRef *ref, uint32_t hash);
    int (*gfx_start)(const void *table, size_t n, float dark, int log);
    int (*gfx_grid)(int layer, const uint8_t *grid, int x0, int z0, int x1, int z1);
    const char *(*profile_dir)(void);
    const char *(*save_root)(void);
    tfog_table tab;
    tfog_state st;
    _Atomic uint8_t reveal[TK2_FOG_MAX_SHRINES], pct_of[256];   /* reveal: bit 0 region or near, bits 1-7 cover roots (tfog_root_bits) */
    _Atomic uint8_t seen[TK2_FOG_MAX_SHRINES];   /* TOTK_FOG_LOG: 1 a Depths icon's query was logged, 2 its first forced answer */
    uint8_t cover[TK2_FOG_MAX_SHRINES][TFOG_ROOT_COVER], ncover[TK2_FOG_MAX_SHRINES];
    tfog_index_ent index[TK2_FOG_MAX_SHRINES];
    uint32_t nindex, nplaces;           /* places: the table's first min(count, TK2_FOG_MAX_SHRINES) records */
    uint64_t hits[7], forced[7];        /* by slot: calls, and answers turned to true (A, C, D, E, F) */
} tk2_fog;

/* ---------- hooks (guest threads) ---------- */
static int tk2_fog_tower_index(uint32_t hash) {
    for (uint32_t k = 0; k < tk2_fog.tab.ntowers; k++) if (tfog_tower_at(&tk2_fog.tab, k).hash == hash) return (int)k;
    return -1;
}
static uint64_t tk2_fog_rd64(uint64_t a) { uint64_t v = 0; if (a) memcpy(&v, (const void *)a, 8); return v; }
static const char *const tk2_fog_kind[TFOG_KINDS] = {"shrine", "cave", "chasm", "Depths icon", "well"};
/* hash's value in a Bool struct of the game data */
static int tk2_fog_flag(uint64_t mgr, uint32_t structure, uint32_t hash) {
    Tk2FogRef h = {0};
    uint8_t v = 0;
    return (tk2_fog.gate_ref((void *)mgr, &h, structure) & 1) && (tk2_fog.visit_fn((void *)mgr, &v, &h, hash) & 1) && v;
}
/* 1 when the tower region under a cave icon's entry (else the place's own tower) is visited enough */
static int tk2_fog_entry_region(uint64_t entry, int tower) {
    float p[2];   /* x, -z */
    memcpy(p, (const void *)(entry + 0x10), sizeof p);
    int t = tfog_region_at(&tk2_fog.tab, p[0], -p[1]);
    if (t == TFOG_NO_TOWER) t = tower;
    return t != TFOG_NO_TOWER && atomic_load_explicit(&tk2_fog.pct_of[t], memory_order_relaxed) >= tk2_fog.pct;
}
/* tfog_reveal_by's lit test, on the game thread: the Lightroot's ArrivalPointState reads Open */
static int tk2_fog_root_lit(void *ctx, uint32_t root) {
    (void)ctx;
    uint64_t mgr = tk2_fog_rd64(tk2_fog_rd64((uint64_t)(tk2_fog.base + TK2_FOG_MGR)));
    Tk2FogRef h = {0};
    uint32_t v = 0;
    return mgr && (tk2_fog.gate_ref((void *)mgr, &h, (uint32_t)TK2_FOG_ARRIVAL) & 1) &&
           (tk2_fog.gate_get((void *)mgr, &v, &h, tfog_root_at(&tk2_fog.tab, root).hash) & 1) && v == (uint32_t)TK2_FOG_OPEN;
}
static uint64_t tk2_fog_layer_hook(uint64_t pos, uint64_t force) {
    uint32_t layer = tk2_fog.layer_fn((const float *)pos, (uint32_t)force);
    float p[3];
    memcpy(p, (const void *)pos, sizeof p);
    tfog_push(&tk2_fog.st, (int)layer, p[0], p[2]);
    tk2_fog.hits[0]++;
    if (tk2_fog.log) fprintf(stderr, "[totk-mod] fog: point %.0f %.0f %.0f layer %u\n", p[0], p[1], p[2], layer);
    return layer;
}
/* h: the hook's slot, 1 A (the shrine icons' query) or 5 E (the Depths icons' flag query: hash is the gate flag, entry
   the icon's widget x19, no ref) */
static uint64_t tk2_fog_visit_hook(int h, uint64_t mgr, uint64_t out, uint64_t ref, uint64_t hash, uint64_t entry) {
    uint32_t r = h == 5 ? tk2_fog.flag_fn((void *)mgr, (uint8_t *)out, (uint32_t)hash)
                        : tk2_fog.visit_fn((void *)mgr, (uint8_t *)out, (void *)ref, (uint32_t)hash);
    tk2_fog.hits[h]++;
    if (!(r & 1) || !out) return r;
    int k = tfog_index_find(tk2_fog.index, tk2_fog.nindex, (uint32_t)hash);
    if (k < 0) return r;
    tfog_shrine s = tfog_shrine_at(&tk2_fog.tab, (uint32_t)k);
    if (!tfog_site_takes(h == 5 ? 2 : 0, s.kind)) return r;
    if (h == 5 && tk2_fog.log && !(atomic_fetch_or(&tk2_fog.seen[k], 1) & 1))
        fprintf(stderr, "[totk-mod] fog: Depths icon %u (%.0f %.0f) reaches its flag query: %s\n", k, s.x, s.z, *(uint8_t *)out ? "known" : "not known");
    uint8_t *alpha = !tk2_fog.dim ? NULL : h == 5 ? tfog_widget_alpha(entry, 0) : tfog_icon_alpha(entry, (uint64_t)(tk2_fog.base + TK2_FOG_ICON_VT));
    if (*(uint8_t *)out) { if (alpha && *alpha == 0x70) *alpha = 0xff; return r; }   /* visited: full alpha again */
    uint8_t b = atomic_load_explicit(&tk2_fog.reveal[k], memory_order_relaxed);
    if (!b || !tfog_reveal_by(b, tk2_fog.cover[k], tk2_fog.ncover[k], tk2_fog_root_lit, NULL)) return r;
    if (s.gated) {   /* a hidden entrance shows once its quest made it appear */
        Tk2FogRef h = {0};
        uint32_t v = 0;
        if (!(tk2_fog.gate_ref((void *)mgr, &h, (uint32_t)TK2_FOG_DUNGEON_STATE) & 1) || !(tk2_fog.gate_get((void *)mgr, &v, &h, (uint32_t)hash) & 1) ||
            v == TK2_FOG_HIDDEN) return r;
    }
    *(uint8_t *)out = 1;
    tk2_fog.forced[h]++;
    if (h == 5 && tk2_fog.log && !(atomic_fetch_or(&tk2_fog.seen[k], 2) & 2))
        fprintf(stderr, "[totk-mod] fog: Depths icon %u (%.0f %.0f) shown by %s\n", k, s.x, s.z, b & 1 ? "its region" : "a lit Lightroot area");
    if (alpha && *alpha == 0xff) *alpha = 0x70;
    return r;
}
/* h: 3 C (a cave icon's location query) or 4 D (its entrance query: the game reads only the slot, preset to 1) */
static uint64_t tk2_fog_cave_hook(int h, uint64_t mgr, uint64_t out, uint64_t ref, uint64_t hash, uint64_t entry) {
    uint32_t r = (h == 4 ? tk2_fog.area_fn : tk2_fog.visit_fn)((void *)mgr, (uint8_t *)out, (void *)ref, (uint32_t)hash), place;
    tk2_fog.hits[h]++;
    if ((h == 3 && !(r & 1)) || !out || !entry) return r;
    memcpy(&place, (const void *)(entry + 0x1c), 4);
    int k = tfog_index_find(tk2_fog.index, tk2_fog.nindex, place);
    if (k < 0) return r;
    tfog_shrine s = tfog_shrine_at(&tk2_fog.tab, (uint32_t)k);
    if (!tfog_site_takes(1, s.kind)) return r;
    const int been = *(uint8_t *)out;
    if (!been) {
        uint8_t b = (uint8_t)(atomic_load_explicit(&tk2_fog.reveal[k], memory_order_relaxed) | tk2_fog_entry_region(entry, s.tower));
        if (!tfog_reveal_by(b, tk2_fog.cover[k], tk2_fog.ncover[k], tk2_fog_root_lit, NULL)) return r;
        *(uint8_t *)out = 1;
        tk2_fog.forced[h]++;
    }
    uint8_t *alpha = h == 3 && tk2_fog.dim ? tfog_icon_alpha(entry, 0) : NULL;   /* NULL until the shown icon has its widget */
    if (alpha && (*alpha == 0xff || *alpha == 0x70))
        *alpha = (s.kind == TFOG_KIND_CAVE ? tk2_fog_flag(mgr, (uint32_t)TK2_FOG_FROG_FOUND, place) : been) ? 0x70 : 0xff;
    return r;
}
/* F, a cave icon's check mark */
static uint64_t tk2_fog_mark_hook(uint64_t mgr, uint64_t out, uint64_t ref, uint64_t hash) {
    uint32_t r = tk2_fog.visit_fn((void *)mgr, (uint8_t *)out, (void *)ref, (uint32_t)hash);
    tk2_fog.hits[6]++;
    int k = out ? tfog_index_find(tk2_fog.index, tk2_fog.nindex, (uint32_t)hash) : -1, kind = k < 0 ? -1 : tfog_shrine_at(&tk2_fog.tab, (uint32_t)k).kind;
    if ((kind != TFOG_KIND_WELL && kind != TFOG_KIND_CHASM) || !tk2_fog_flag(mgr, TK2_FOG_VISITED, (uint32_t)hash)) return r;
    *(uint8_t *)out = 1;
    tk2_fog.forced[6]++;
    return r | 1;
}
static uint64_t tk2_fog_name_hook(uint64_t info, uint64_t text, uint64_t x19, uint64_t x22) {
    tk2_fog.hits[2]++;
    if (x19 && x22 && text) {
        uint32_t type, th;
        memcpy(&type, (const void *)(x19 + 0x308), 4);
        if (type == 5 && tk2_fog_rd64(x22) == (uint64_t)(tk2_fog.base + TK2_FOG_TOWER_VT)) {
            memcpy(&th, (const void *)(x22 + 0x88), 4);
            int t = tk2_fog_tower_index(th);
            const Tk2FogText *src = (const Tk2FogText *)text;
            if (t >= 0 && src->str) {
                static uint16_t buf[48];   /* the game's UI thread only; setText copies it */
                static Tk2FogText tx;
                int pct = atomic_load_explicit(&tk2_fog.pct_of[t], memory_order_relaxed);
                int n = tfog_text_suffix(src->str, src->len, pct, buf, TFOG_TEXT_CAP);
                buf[n] = 0;
                tx = (Tk2FogText){buf, n, 0, src->id ^ (0x5f0f000000000000ull + (uint64_t)pct)};
                tk2_fog.name_fn((void *)info, &tx);
                return 0;
            }
        }
    }
    tk2_fog.name_fn((void *)info, (Tk2FogText *)text);
    return 0;
}
/* tk2_fog_hook_entry: x0-x3 as at the call, x4 = x19, x5 = x20, x6 = x22, x7 = the guest return address */
__attribute__((used)) uint64_t tk2_fog_hook(uint64_t x0, uint64_t x1, uint64_t x2, uint64_t x3, uint64_t x19, uint64_t x20, uint64_t x22, uint64_t ra) {
    if (ra == tk2_fog.ret[0]) return tk2_fog_layer_hook(x0, x1);
    if (ra == tk2_fog.ret[1]) return tk2_fog_visit_hook(1, x0, x1, x2, x3, x20);
    if (ra == tk2_fog.ret[2]) return tk2_fog_name_hook(x0, x1, x19, x22);
    if (ra == tk2_fog.ret[3]) return tk2_fog_cave_hook(3, x0, x1, x2, x3, x20);
    if (ra == tk2_fog.ret[4]) return tk2_fog_cave_hook(4, x0, x1, x2, x3, x20);
    if (ra == tk2_fog.ret[5]) return tk2_fog_visit_hook(5, x0, x1, 0, x2, x19);
    if (ra == tk2_fog.ret[6]) return tk2_fog_mark_hook(x0, x1, x2, x3);
    runtime_fail("Tears of the Kingdom NS2: fog map hook called from an unknown site");
}
void tk2_fog_hook_entry(void);
__asm__(".text\n.p2align 2\n.globl _tk2_fog_hook_entry\n_tk2_fog_hook_entry:\n"
        "    mov x4, x19\n    mov x5, x20\n    mov x6, x22\n    mov x7, x30\n"
        "    adrp x9, _g_tk2_fog_text@PAGE\n    add x9, x9, _g_tk2_fog_text@PAGEOFF\n    ldp x10, x11, [x9]\n"
        "    cmp x30, x10\n    b.lo 1f\n    cmp x30, x11\n    b.lo 2f\n"
        "1:  ldr x7, [x29, #8]\n"   /* switched to the host stack: the guest's x30 is in _runtime_hle_switch's frame record */
        "2:  b _tk2_fog_hook\n");

/* ---------- slots (fs_host.c open_file, guest threads) ---------- */
static int tk2_fog_slot_of(const char *path) {
    static const char pre[] = "save:/slot_";
    if (!path || strncmp(path, pre, sizeof pre - 1)) return -1;
    const char *s = path + sizeof pre - 1;
    if (s[0] < '0' || s[0] > '9' || s[1] < '0' || s[1] > '9' || strcmp(s + 2, "/progress.sav")) return -1;
    return (s[0] - '0') * 10 + s[1] - '0';
}
static int tk2_fog_grid_path(int slot, char *out, size_t cap, int make) {
    const char *prof = tk2_fog.profile_dir(), *root = tk2_fog.save_root(), *user = root ? strrchr(root, '/') : NULL;
    if (!prof || !*prof || !user) return 0;
    char dir[1100];
    snprintf(dir, sizeof dir, "%s/fog-map", prof); if (make) mkdir(dir, 0700);
    snprintf(dir, sizeof dir, "%s/fog-map%s", prof, user); if (make) mkdir(dir, 0700);
    return snprintf(out, cap, "%s/slot_%02d.grid", dir, slot) < (int)cap;
}
void totk_fog_save_opened(const char *path, int write) {
    int slot = tk2_fog.on ? tk2_fog_slot_of(path) : -1;
    if (slot < 0) return;
    char grid[1200];
    if (!tk2_fog_grid_path(slot, grid, sizeof grid, write)) return;
    __attribute__((cleanup(runtime_core_back))) int off_core = runtime_core_away();   /* painting and files: not on the core of a game thread */
    if (write) {
        if (!tfog_on_save(&tk2_fog.st, slot, grid)) fprintf(stderr, "【红】[totk-mod] fog: cannot write %s\n", grid);
        else if (tk2_fog.log) fprintf(stderr, "[totk-mod] fog: slot %02d grid saved\n", slot);
        return;
    }
    char fpp[1200];
    size_t n = 0;
    snprintf(fpp, sizeof fpp, "%s/slot_%02d/footprint.sav", tk2_fog.save_root(), slot);
    uint8_t *fp = tfog_slurp(fpp, 16 << 20, &n);
    int points = 0, had = tfog_on_load(&tk2_fog.st, slot, grid, fp, n, &points);
    free(fp);
    if (had >= 0) fprintf(stderr, "[totk-mod] fog: slot %02d loaded: %s, %d Hero's Path point(s)\n", slot, had ? "its fog grid" : "new grid", points);
}

/* ---------- fog thread ---------- */
static void *tk2_fog_loop(void *arg) {
    (void)arg;
    pthread_setname_np("totk.fog");
    static uint8_t copy[TFOG_NCELLS];
    static double share[256];
    tfog_box pend[TFOG_LAYERS] = {tfog_box_empty, tfog_box_empty, tfog_box_empty};
    uint8_t region_on[256] = {0}, root_ok[256] = {0};
    for (uint64_t tick = 0;; tick++) {
        sleep(1);
        for (int l = 0; l < TFOG_LAYERS; l++) {
            pthread_mutex_lock(&tk2_fog.st.mu);
            if (l == 0) tfog_drain_locked(&tk2_fog.st);
            tfog_box_add(&pend[l], tk2_fog.st.dirty[l]);
            tk2_fog.st.dirty[l] = tfog_box_empty;
            tfog_box b = pend[l];
            if (b.x0 <= b.x1) memcpy(copy, tk2_fog.st.grid[l], sizeof copy);
            pthread_mutex_unlock(&tk2_fog.st.mu);
            if (b.x0 > b.x1) continue;
            int all = b.x0 == 0 && b.z0 == 0 && b.x1 == TFOG_GW - 1 && b.z1 == TFOG_GH - 1;
            if (tk2_fog.gfx_grid(l, copy, all ? 1 : b.x0, b.z0, all ? 0 : b.x1, b.z1)) pend[l] = tfog_box_empty;   /* else Metal is not ready: again next tick */
        }
        if (!tk2_fog.shrines) continue;
        if (tick % 2) continue;
        pthread_mutex_lock(&tk2_fog.st.mu);
        tfog_shares(&tk2_fog.tab, tk2_fog.st.grid[1], share);
        for (uint32_t l = 0; (tk2_fog.depths || tk2_fog.chasm_roots) && l < tk2_fog.tab.nroots; l++) {
            tfog_root rt = tfog_root_at(&tk2_fog.tab, l);
            int pct = (int)floor(tfog_disc_share(tk2_fog.st.grid[2], rt.x, rt.z, tk2_fog.root_r) * 100);
            uint8_t ok = pct >= tk2_fog.pct;
            if (ok != root_ok[l])
                fprintf(stderr, "[totk-mod] fog: Lightroot area %u (%.0f %.0f) at %d%%: its Depths icons and chasms %s\n", l, rt.x, rt.z, pct, ok ? "show once it is lit" : "follow the fog");
            root_ok[l] = ok;
        }
        for (uint32_t k = 0; k < tk2_fog.nplaces; k++) {
            tfog_shrine s = tfog_shrine_at(&tk2_fog.tab, k);
            if (s.kind != TFOG_KIND_SHRINE && !tk2_fog.ncover[k]) continue;   /* a cave or well: its hook asks for the region of each entrance */
            uint8_t on = (uint8_t)((s.kind == TFOG_KIND_SHRINE && tfog_shrine_revealed(&tk2_fog.st.grid[0][0], &s, share, tk2_fog.pct)) |
                                   tfog_root_bits(tk2_fog.cover[k], tk2_fog.ncover[k], root_ok));
            if (on != atomic_load_explicit(&tk2_fog.reveal[k], memory_order_relaxed) && tk2_fog.log)
                fprintf(stderr, "[totk-mod] fog: %s %u (%.0f %.0f) %s\n", tk2_fog_kind[s.kind], k, s.x, s.z,
                        on & 1 ? "revealed by its region" : on ? "revealed by a Lightroot area once it is lit" : "hidden");
            atomic_store_explicit(&tk2_fog.reveal[k], on, memory_order_relaxed);
        }
        pthread_mutex_unlock(&tk2_fog.st.mu);
        for (uint32_t t = 0; t < tk2_fog.tab.ntowers; t++) {
            int pct = (int)floor(share[t] * 100);
            atomic_store_explicit(&tk2_fog.pct_of[t], (uint8_t)pct, memory_order_relaxed);
            uint8_t on = tk2_fog.pct > 0 && pct >= tk2_fog.pct;
            if (on != region_on[t])
                fprintf(stderr, "[totk-mod] fog: tower region %02u at %d%%: its shrines%s %s\n", t + 1, pct, tk2_fog.caves ? ", caves, wells and chasms" : "", on ? "show" : "follow the fog");
            region_on[t] = on;
        }
        if (tick % 30 == 0) {
            const uint64_t *c = tk2_fog.hits, *f = tk2_fog.forced;
            fprintf(stderr, "[totk-mod] fog: %llu points (%llu dropped, %u lost), hook calls L %llu A %llu B %llu C %llu D %llu E %llu F %llu, forced A %llu C %llu D %llu E %llu F %llu\n",
                    (unsigned long long)tk2_fog.st.points, (unsigned long long)tk2_fog.st.dropped, tk2_fog.st.ring_lost, (unsigned long long)c[0], (unsigned long long)c[1], (unsigned long long)c[2],
                    (unsigned long long)c[3], (unsigned long long)c[4], (unsigned long long)c[5], (unsigned long long)c[6], (unsigned long long)f[1],
                    (unsigned long long)f[3], (unsigned long long)f[4], (unsigned long long)f[5], (unsigned long long)f[6]);
        }
    }
    return NULL;
}

/* ---------- install ---------- */
static float tk2_fog_envf(const char *name, float def, float lo, float hi) {
    const char *e = getenv(name);
    if (!e || !*e) return def;
    char *end; float v = strtof(e, &end);
    if (*end || !(v >= lo && v <= hi)) { fprintf(stderr, "【红】[totk-mod] fog: %s=%s is not %g..%g: using %g\n", name, e, lo, hi, def); return def; }
    return v;
}
static uint8_t *tk2_fog_find_table(size_t *n, char *path, size_t cap) {
    const char *e = getenv("TOTK_FOG_TABLE"), *prof = getenv("TOTK_PROFILE_DIR");
    if (e && *e) { snprintf(path, cap, "%s", e); return tfog_slurp(path, 64 << 20, n); }
    snprintf(path, cap, "%s/fog-map/totk_fog.bin", prof && *prof ? prof : "user-data");
    uint8_t *d = tfog_slurp(path, 64 << 20, n);
    char dir[1024];
    if (d || !getcwd(dir, sizeof dir)) return d;
    for (char *slash; (slash = strrchr(dir, '/')) && slash != dir; *slash = 0) {   /* <app>/Contents/Resources/totk/... */
        if (strcmp(slash, "/Resources")) continue;
        snprintf(path, cap, "%s/totk_fog.bin", dir);
        return tfog_slurp(path, 64 << 20, n);
    }
    return NULL;
}
static void patch_fog(Module *m, uint64_t block) {
    const char *e = getenv("TOTK_FOG");
    if (getenv("TOTK_EXPORT_IOS")) return;
    if (e && !strcmp(e, "0")) { fprintf(stderr, "[totk-mod] fog map off (TOTK_FOG=0)\n"); return; }
    char path[1200];
    size_t n = 0;
    uint8_t *d = tk2_fog_find_table(&n, path, sizeof path);
    const char *why = d ? tfog_table_parse(&tk2_fog.tab, d, n) : "missing";
    if (why) { fprintf(stderr, "[totk-mod] fog map off: table %s: %s\n", path, why); free(d); return; }
    const uint64_t stub = block + TK2_FOG;
    /* the seven calls, then the words the hook relies on (L: x0 = the point, w1 = 1; A and C: w3 = the hash from the
       entry x20; D: w3 = the entrance hash from x20; B: x19 reloaded, its type word, x22 the tower pane; E: w2 = the
       gate flag from x19, x1 = x29-4, and the game data manager's slot main+0x3aa31a8 the Lightroot test reads; F:
       w3 = the location hash of the icon's entry, x1 = x29-4), then the first word of every function the hook calls */
    const EditionWord words[] = {
        {TK2_FOG_L, dl_branch(TK2_FOG_L, TK2_FOG_FN_L, 1), dl_branch(TK2_FOG_L, stub, 1)},
        {TK2_FOG_A, dl_branch(TK2_FOG_A, TK2_FOG_FN_A, 1), dl_branch(TK2_FOG_A, stub, 1)},
        {TK2_FOG_B, dl_branch(TK2_FOG_B, TK2_FOG_FN_B, 1), dl_branch(TK2_FOG_B, stub, 1)},
        {TK2_FOG_C, dl_branch(TK2_FOG_C, TK2_FOG_FN_A, 1), dl_branch(TK2_FOG_C, stub, 1)},
        {TK2_FOG_D, dl_branch(TK2_FOG_D, TK2_FOG_FN_D, 1), dl_branch(TK2_FOG_D, stub, 1)},
        {TK2_FOG_F, dl_branch(TK2_FOG_F, TK2_FOG_FN_A, 1), dl_branch(TK2_FOG_F, stub, 1)},
        {TK2_FOG_E, dl_branch(TK2_FOG_E, TK2_FOG_FN_E, 1), dl_branch(TK2_FOG_E, stub, 1)},
        {TK2_FOG_L - 8, 0xd10083a0, 0}, {TK2_FOG_L - 4, 0x52800021, 0}, {TK2_FOG_A - 4, 0xb9401e83, 0}, {TK2_FOG_C - 12, 0xb9401e83, 0},
        {TK2_FOG_D - 4, 0xb9402283, 0}, {0x21f8ffc, 0xf9400bf3, 0}, {0x21f9010, 0xb9430a68, 0}, {0x21f90b8, 0xaa1603e1, 0},
        {TK2_FOG_FN_L, 0xd503237f, 0}, {TK2_FOG_FN_A, 0xd503237f, 0}, {TK2_FOG_FN_B, 0xf9400828, 0},
        {TK2_FOG_GATE_REF, 0x34000262, 0}, {TK2_FOG_GATE_GET, 0xd503237f, 0}, {TK2_FOG_FN_D, 0xd503237f, 0},
        {TK2_FOG_E - 0x2c, 0xb9410262, 0}, {TK2_FOG_E - 0x24, 0xf000c829, 0}, {TK2_FOG_E - 0x1c, 0xd10013a1, 0}, {TK2_FOG_E - 0x18, 0xf940d529, 0},
        {TK2_FOG_FN_E, 0x340007c2, 0},
        {TK2_FOG_F - 4, 0xb9401d03, 0}, {TK2_FOG_F - 16, 0xd10013a1, 0},
    };
    edition_check(m, words, sizeof words / sizeof *words, "Tears of the Kingdom NS2: fog map code differs from verified 1.4.3");
    const char *sh = getenv("TOTK_FOG_SHRINES"), *dim = getenv("TOTK_FOG_SHRINE_DIM"), *log = getenv("TOTK_FOG_LOG"), *cv = getenv("TOTK_FOG_CAVES"), *dp = getenv("TOTK_FOG_DEPTHS");
    tk2_fog.shrines = !(sh && !strcmp(sh, "0"));
    tk2_fog.dim = !(dim && !strcmp(dim, "0"));
    tk2_fog.log = log && atoi(log);
    tk2_fog.pct = (int)tk2_fog_envf("TOTK_FOG_SHRINE_PCT", 65, 0, 100);
    float radius = tk2_fog_envf("TOTK_FOG_RADIUS", 60, 10, 2000), dark = tk2_fog_envf("TOTK_FOG_DARK", 0.3f, 0, 1);
    tk2_fog.root_r = tk2_fog_envf("TOTK_FOG_ROOT_RADIUS", 300, 50, 2000);
    unsigned nkind[TFOG_KINDS] = {0};
    tk2_fog.nplaces = tk2_fog.tab.nshrines < TK2_FOG_MAX_SHRINES ? tk2_fog.tab.nshrines : TK2_FOG_MAX_SHRINES;
    tk2_fog.nindex = tfog_index_build(&tk2_fog.tab, tk2_fog.index, TK2_FOG_MAX_SHRINES);
    for (uint32_t k = 0; k < tk2_fog.nplaces; k++) nkind[tfog_shrine_at(&tk2_fog.tab, k).kind]++;
    tk2_fog.caves = tk2_fog.shrines && tk2_fog.pct > 0 && !(cv && !strcmp(cv, "0")) && nkind[TFOG_KIND_CAVE] + nkind[TFOG_KIND_CHASM] + nkind[TFOG_KIND_WELL] > 0;
    int roots = tk2_fog.shrines && tk2_fog.pct > 0 && !(dp && !strcmp(dp, "0")) && tk2_fog.tab.nroots > 0;
    tk2_fog.depths = roots && nkind[TFOG_KIND_DEPTHS] > 0;
    tk2_fog.chasm_roots = roots && tk2_fog.caves && nkind[TFOG_KIND_CHASM] > 0;
    for (uint32_t k = 0; k < tk2_fog.nplaces; k++) {
        tfog_shrine s = tfog_shrine_at(&tk2_fog.tab, k);
        if ((s.kind == TFOG_KIND_DEPTHS && tk2_fog.depths) || (s.kind == TFOG_KIND_CHASM && tk2_fog.chasm_roots))
            tk2_fog.ncover[k] = (uint8_t)tfog_root_cover(&tk2_fog.tab, s.x, s.z, tk2_fog.root_r, tk2_fog.cover[k], TFOG_ROOT_COVER);
    }
    *(void **)&tk2_fog.gfx_start = dlsym(RTLD_DEFAULT, "totk_fog_gfx_start");
    *(void **)&tk2_fog.gfx_grid = dlsym(RTLD_DEFAULT, "totk_fog_gfx_grid");
    *(void **)&tk2_fog.profile_dir = dlsym(RTLD_DEFAULT, "runtime_fs_profile_dir");
    *(void **)&tk2_fog.save_root = dlsym(RTLD_DEFAULT, "runtime_fs_save_root");
    if (!tk2_fog.gfx_start || !tk2_fog.gfx_grid || !tk2_fog.profile_dir || !tk2_fog.save_root) why = "this build has no map side";
    else if (!tk2_fog.gfx_start(d, n, dark, tk2_fog.log)) why = "the map side did not start";
    if (why) {
        fprintf(stderr, "【红】[totk-mod] fog map off: %s\n", why);
        free(d); memset(&tk2_fog.tab, 0, sizeof tk2_fog.tab);
        return;
    }
    uint8_t *b = m->base;
    tk2_fog.base = b;
    tk2_fog.ret[0] = (uintptr_t)(b + TK2_FOG_L + 4); tk2_fog.ret[1] = (uintptr_t)(b + TK2_FOG_A + 4); tk2_fog.ret[2] = (uintptr_t)(b + TK2_FOG_B + 4);
    tk2_fog.ret[3] = (uintptr_t)(b + TK2_FOG_C + 4); tk2_fog.ret[4] = (uintptr_t)(b + TK2_FOG_D + 4); tk2_fog.ret[5] = (uintptr_t)(b + TK2_FOG_E + 4);
    tk2_fog.ret[6] = (uintptr_t)(b + TK2_FOG_F + 4);
    tk2_fog.layer_fn = (void *)(b + TK2_FOG_FN_L); tk2_fog.visit_fn = (void *)(b + TK2_FOG_FN_A); tk2_fog.name_fn = (void *)(b + TK2_FOG_FN_B);
    tk2_fog.area_fn = (void *)(b + TK2_FOG_FN_D); tk2_fog.flag_fn = (void *)(b + TK2_FOG_FN_E);
    tk2_fog.gate_ref = (void *)(b + TK2_FOG_GATE_REF); tk2_fog.gate_get = (void *)(b + TK2_FOG_GATE_GET);
    g_tk2_fog_text[0] = (uint64_t)b; g_tk2_fog_text[1] = (uint64_t)(b + m->text_end);
    tfog_state_init(&tk2_fog.st, radius, 2 * TFOG_CELL, 400);
    uint32_t code[4] = {0x58000050, 0xd61f0200, 0, 0};   /* ldr x16, #8; br x16; .quad the hook */
    void *hook = runtime_hle_wrap_named((void *)tk2_fog_hook_entry, "fog map hooks");
    memcpy(code + 2, &hook, sizeof hook);
    edition_place(m, stub, code, sizeof code, "Tears of the Kingdom NS2: fog map veneer space in use");
    edition_write(m, words, tk2_fog.caves ? 6 : tk2_fog.shrines ? 3 : 1);
    if (tk2_fog.depths) edition_write(m, words + 6, 1);
    tk2_fog.on = 1;
    pthread_t th;
    if (!pthread_create(&th, NULL, tk2_fog_loop, NULL)) pthread_detach(th);
    char area[48] = "off";
    if (tk2_fog.depths || tk2_fog.chasm_roots) snprintf(area, sizeof area, "with their %.0f m Lightroot area", tk2_fog.root_r);
    fprintf(stderr, "[totk-mod] fog map on (NS2 1.4.3, table %s): reveal radius %.0f m, unvisited keeps %.0f%%; shrines %s at %d%% of a region%s; "
            "%u caves, %u wells and %u chasms %s; %u Depths icons and %u Lightroots %s (TOTK_FOG=0 off); veneer main+%#llx\n", path, radius, dark * 100,
            tk2_fog.shrines ? "on" : "off", tk2_fog.pct, tk2_fog.shrines ? ", tower shares on the big map" : "", nkind[TFOG_KIND_CAVE], nkind[TFOG_KIND_WELL], nkind[TFOG_KIND_CHASM],
            tk2_fog.caves ? "with their region" : "off", nkind[TFOG_KIND_DEPTHS], tk2_fog.tab.nroots, area, (unsigned long long)stub);
}
_Static_assert(TK2_LEN_FOG == 16 && TK2_FOG % 8 == 0, "tk2 fog veneer: size or literal alignment");
