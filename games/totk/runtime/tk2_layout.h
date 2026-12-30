/* Tears of the Kingdom NS2 (GAME_TOTK2): where the game patches put their veneers and values. Included by tk2_patches.h.
   A new patch adds its row here and takes its offset from it; the asserts below and tests/test_tk2_patches.py ("layout")
   fail when two rows overlap or the block passes the tail.
   Veneer block: the rewriter's patch-area tail after main, from T = (file_size + 15) & ~15 up to the data page
   D = (file_size + 0x3fff) & ~0x3fff (edition_veneer_block checks it on the module it patches). Data page: D + TK2_PAGE_*. */
#pragma once
#include <stdint.h>
#include "aspect_math.h"

enum {   /* the veneer block, from T: start of each veneer */
    TK2_BOUNCE = 0, TK2_BOUNCE_WORDS = 6,   /* trampoline check (patch_bounce) */
    TK2_FADE = 32, TK2_FADE_WORDS = 20,     /* fade counters (patch_fade) */
    TK2_CANVAS_OWN = 112,                   /* the game's own canvas, at its setter (tk2_canvas.h patch_canvas) */
    TK2_CANVAS_CHECK = 144,                 /* the canvas's "publish?" test */
    TK2_CANVAS_PUBLISH = 208,               /* the canvas's publication */
    TK2_ASPECT = 256, TK2_ASPECT_SITES = 4, /* the aspect ratio's stubs (patch_aspect), ASPECT_STUB bytes a site */
    TK2_ASPECT_VERT = 384,                  /* its Vert+ stubs for the two camera sites (TOTK_ASPECT_VERT=1 only) */
    TK2_TELESCOPE = 992,                    /* telescope vertical aim (patch_telescope) */
    TK2_DRS = 1008,                         /* dynamic resolution GPU time (tk2_drs.h) */
    TK2_DRS_LEVELS = 1040,                  /* dynamic resolution levels (tk2_drs.h; an 8-byte literal at +72) */
    TK2_SUIT = 1120,                        /* suit auto-equip's call (tk2_suit.h; an 8-byte literal at +8) */
    TK2_FOG = 1136,                         /* fog-of-war map's three calls (tk2_fog.h; an 8-byte literal at +8) */
    TK2_SALE = 1152,                        /* for-sale list's null guard (tk2_sale_guard.h; an 8-byte literal at +24) */
    TK2_EFFECTS = 1184,                     /* the effects page's stubs (effects_patch.h, EFFECTS_STUB_BYTES) */
    TK2_PROMPT = 1600,                      /* the button prompts' veneer (prompt_cache.h, 16 bytes) */
    TK2_SUIT_DRESS_STUB = 1616,             /* suit auto-equip: the inventory figure puts the set on (tk2_suit.h; an 8-byte literal at +8) */
    TK2_SUIT_ORDER_STUB = 1632,             /* suit auto-equip: the order of the sets in the "By set" sort (tk2_suit.h; an 8-byte literal at +8) */
    TK2_STEPS = 1648,                       /* at least one physics step a frame (patch_physics_steps, 16 bytes) */
    TK2_RENDER_RES = 1664, TK2_RENDER_RES_WORDS = 16,   /* manual render-resolution canvas sync (patch_render_res, 64 bytes) */
    TK2_MOUSE = 1728, TK2_MOUSE_WORDS = 62,             /* direct mouse camera (tk2_mouse_camera.h, 248 bytes) */
    TK2_AUTO_ATTACH = 1984, TK2_AUTO_ATTACH_BYTES = 288,   /* PR #1632: poll + manual material request */
    TK2_VENEERS = 2272,                     /* the block */
    TK2_BENCH_CAM = 2272,                   /* survey-only benchmark camera stub (108 bytes, TOTK_SURVEY=1), after the block */
};
enum {   /* lengths */
    TK2_LEN_BOUNCE = 4 * TK2_BOUNCE_WORDS, TK2_LEN_FADE = 4 * TK2_FADE_WORDS, TK2_LEN_CANVAS_OWN = 24,
    TK2_LEN_CANVAS_CHECK = 60, TK2_LEN_CANVAS_PUBLISH = 48, TK2_LEN_ASPECT = ASPECT_STUB * TK2_ASPECT_SITES,
    TK2_LEN_ASPECT_VERT = 2 * ASPECT_VSTUB, TK2_LEN_TELESCOPE = 16, TK2_LEN_DRS = 20, TK2_LEN_DRS_LEVELS = 80,
    TK2_LEN_SUIT = 16, TK2_LEN_FOG = 16, TK2_LEN_SALE = 32, TK2_LEN_SUIT_DRESS = 16, TK2_LEN_SUIT_ORDER = 16,
    TK2_LEN_RENDER_RES = 4 * TK2_RENDER_RES_WORDS, TK2_LEN_MOUSE = 4 * TK2_MOUSE_WORDS, TK2_LEN_AUTO_ATTACH = TK2_AUTO_ATTACH_BYTES,
    TK2_LEN_EFFECTS = 404, TK2_LEN_PROMPT = 16, TK2_LEN_STEPS = 16,   /* 404: EFFECTS_STUB_BYTES (tk2_patches.h asserts it) */
};
enum {   /* the data page, from D */
    TK2_PAGE_STEP = 0,       /* the frame step: seconds * 30, seconds, seconds * 60 (patch_realtime) */
    TK2_PAGE_RENDER_RES = 16,   /* two floats {render_w, render_h} (patch_render_res; as 1.4.3's +16) */
    TK2_PAGE_REQUEST = 32,   /* the canvas request (tk2_canvas.h) */
    TK2_PAGE_OWN = 48,       /* the game's own canvas */
    TK2_PAGE_DRS = 128,      /* dynamic resolution: GPU ms / target (tk2_drs.h) */
    TK2_BENCH_CAM_DATA = 0x100,   /* the benchmark camera block, 112 bytes (survey sessions; as 1.4.3's BENCH_CAM_DATA) */
    TK2_PAGE_EFFECTS = 0x180, TK2_LEN_PAGE_EFFECTS = 0x20,   /* the effects page's values (effects_patch.h; tk2_patches.h asserts it) */
};
/* The verified tk2 rewrite: D - T = 0x44bc000 - 0x44b8ba0 (rewritten/tk2/main.patched.bin is 0x44b8b9c bytes). */
#define TK2_TAIL_LEN 0x3460

typedef enum { TK2_TAIL, TK2_DATA } tk2_space;
typedef struct { const char *name; tk2_space space; uint32_t at, len; } tk2_range;
static const tk2_range tk2_layout[] = {
    {"trampoline check", TK2_TAIL, TK2_BOUNCE, TK2_LEN_BOUNCE}, {"fade counters", TK2_TAIL, TK2_FADE, TK2_LEN_FADE},
    {"canvas setter", TK2_TAIL, TK2_CANVAS_OWN, TK2_LEN_CANVAS_OWN}, {"canvas check", TK2_TAIL, TK2_CANVAS_CHECK, TK2_LEN_CANVAS_CHECK},
    {"canvas publication", TK2_TAIL, TK2_CANVAS_PUBLISH, TK2_LEN_CANVAS_PUBLISH}, {"aspect stubs", TK2_TAIL, TK2_ASPECT, TK2_LEN_ASPECT},
    {"Vert+ stubs", TK2_TAIL, TK2_ASPECT_VERT, TK2_LEN_ASPECT_VERT}, {"telescope", TK2_TAIL, TK2_TELESCOPE, TK2_LEN_TELESCOPE},
    {"dynamic resolution GPU time", TK2_TAIL, TK2_DRS, TK2_LEN_DRS}, {"dynamic resolution levels", TK2_TAIL, TK2_DRS_LEVELS, TK2_LEN_DRS_LEVELS},
    {"suit auto-equip", TK2_TAIL, TK2_SUIT, TK2_LEN_SUIT}, {"fog-of-war map", TK2_TAIL, TK2_FOG, TK2_LEN_FOG},
    {"sale-list guard", TK2_TAIL, TK2_SALE, TK2_LEN_SALE}, {"effects page", TK2_TAIL, TK2_EFFECTS, TK2_LEN_EFFECTS},
    {"button prompts", TK2_TAIL, TK2_PROMPT, TK2_LEN_PROMPT}, {"suit on the figure", TK2_TAIL, TK2_SUIT_DRESS_STUB, TK2_LEN_SUIT_DRESS},
    {"suit order", TK2_TAIL, TK2_SUIT_ORDER_STUB, TK2_LEN_SUIT_ORDER}, {"physics steps", TK2_TAIL, TK2_STEPS, TK2_LEN_STEPS},
    {"render resolution", TK2_TAIL, TK2_RENDER_RES, TK2_LEN_RENDER_RES}, {"mouse camera", TK2_TAIL, TK2_MOUSE, TK2_LEN_MOUSE},
    {"auto attach", TK2_TAIL, TK2_AUTO_ATTACH, TK2_LEN_AUTO_ATTACH},
    {"frame step", TK2_DATA, TK2_PAGE_STEP, 12}, {"render resolution values", TK2_DATA, TK2_PAGE_RENDER_RES, 8}, {"canvas request", TK2_DATA, TK2_PAGE_REQUEST, 8},
    {"game's own canvas", TK2_DATA, TK2_PAGE_OWN, 8}, {"aspect ratio", TK2_DATA, ASPECT_DATA_SLOT, 4},
    {"Vert+ factor", TK2_DATA, ASPECT_VERT_SLOT, 4}, {"Vert+ tanf", TK2_DATA, ASPECT_TANF_SLOT, 8},
    {"Vert+ atanf", TK2_DATA, ASPECT_ATANF_SLOT, 8}, {"dynamic resolution input", TK2_DATA, TK2_PAGE_DRS, 4},
    {"effects page values", TK2_DATA, TK2_PAGE_EFFECTS, TK2_LEN_PAGE_EFFECTS}, {"benchmark camera block", TK2_DATA, TK2_BENCH_CAM_DATA, 112},
};

/* Areas of main the owner's play-only exefs mods take (TOTK_PCHTXT; their site maps are local, beside the mods): no
   patch of the runtime may put a site in them. tests/test_tk2_patches.c ("layout") checks every site against them. */
typedef struct { const char *name; uint32_t at, len; } tk2_mod_area;
static const tk2_mod_area tk2_mod_areas[] = {
    {"getdemo_once code caves", 0xf38fd4, 0xf5dfd4 - 0xf38fd4}, {"getdemo_once hook", 0x37a954, 4},
    {"getdemo_once state (.bss)", 0x3c2ffe8, 0x3c30000 - 0x3c2ffe8},
};

/* The tail rows in order, each ending before the next starts; all 16-byte aligned; the block inside the tail. */
_Static_assert(TK2_BOUNCE + TK2_LEN_BOUNCE <= TK2_FADE && TK2_FADE + TK2_LEN_FADE <= TK2_CANVAS_OWN &&
               TK2_CANVAS_OWN + TK2_LEN_CANVAS_OWN <= TK2_CANVAS_CHECK && TK2_CANVAS_CHECK + TK2_LEN_CANVAS_CHECK <= TK2_CANVAS_PUBLISH &&
               TK2_CANVAS_PUBLISH + TK2_LEN_CANVAS_PUBLISH <= TK2_ASPECT && TK2_ASPECT + TK2_LEN_ASPECT <= TK2_ASPECT_VERT &&
               TK2_ASPECT_VERT + TK2_LEN_ASPECT_VERT <= TK2_TELESCOPE && TK2_TELESCOPE + TK2_LEN_TELESCOPE <= TK2_DRS &&
               TK2_DRS + TK2_LEN_DRS <= TK2_DRS_LEVELS && TK2_DRS_LEVELS + TK2_LEN_DRS_LEVELS <= TK2_SUIT &&
               TK2_SUIT + TK2_LEN_SUIT <= TK2_FOG && TK2_FOG + TK2_LEN_FOG <= TK2_SALE && TK2_SALE + TK2_LEN_SALE <= TK2_EFFECTS &&
               TK2_EFFECTS + TK2_LEN_EFFECTS <= TK2_PROMPT && TK2_PROMPT + TK2_LEN_PROMPT <= TK2_SUIT_DRESS_STUB &&
               TK2_SUIT_DRESS_STUB + TK2_LEN_SUIT_DRESS <= TK2_SUIT_ORDER_STUB && TK2_SUIT_ORDER_STUB + TK2_LEN_SUIT_ORDER <= TK2_STEPS &&
               TK2_STEPS + TK2_LEN_STEPS <= TK2_RENDER_RES && TK2_RENDER_RES + TK2_LEN_RENDER_RES <= TK2_MOUSE &&
               TK2_MOUSE + TK2_LEN_MOUSE <= TK2_AUTO_ATTACH && TK2_AUTO_ATTACH + TK2_LEN_AUTO_ATTACH <= TK2_VENEERS,
               "tk2 veneers: two rows overlap");
_Static_assert(TK2_FADE % 16 == 0 && TK2_CANVAS_OWN % 16 == 0 && TK2_CANVAS_CHECK % 16 == 0 && TK2_CANVAS_PUBLISH % 16 == 0 &&
               TK2_ASPECT % 16 == 0 && TK2_ASPECT_VERT % 16 == 0 && TK2_TELESCOPE % 16 == 0 && TK2_DRS % 16 == 0 &&
               TK2_DRS_LEVELS % 16 == 0 && TK2_SUIT % 16 == 0 && TK2_FOG % 16 == 0 && TK2_SALE % 16 == 0 && TK2_EFFECTS % 16 == 0 &&
               TK2_PROMPT % 16 == 0 && TK2_SUIT_DRESS_STUB % 16 == 0 && TK2_SUIT_ORDER_STUB % 16 == 0 &&
               TK2_STEPS % 16 == 0 && TK2_RENDER_RES % 16 == 0 && TK2_MOUSE % 16 == 0 && TK2_AUTO_ATTACH % 16 == 0 &&
               TK2_AUTO_ATTACH_BYTES % 16 == 0 && TK2_VENEERS % 16 == 0, "tk2 veneers: 16-byte aligned");
_Static_assert(TK2_VENEERS <= TK2_TAIL_LEN, "tk2 veneers: the block passes the verified tail");
_Static_assert(TK2_PAGE_STEP + 12 <= TK2_PAGE_RENDER_RES && TK2_PAGE_RENDER_RES + 8 <= TK2_PAGE_REQUEST &&
               TK2_PAGE_REQUEST + 8 <= TK2_PAGE_OWN && TK2_PAGE_OWN + 8 <= ASPECT_DATA_SLOT &&
               ASPECT_ATANF_SLOT + 8 <= TK2_PAGE_DRS, "tk2 data page: two slots overlap");
_Static_assert(TK2_PAGE_DRS + 4 <= TK2_BENCH_CAM_DATA && TK2_BENCH_CAM_DATA + 112 <= TK2_PAGE_EFFECTS, "tk2 data page: the benchmark camera block overlaps");
