/* TOTK 1.4.3: where the game patches put their stubs and values in the page range after main's code (game_patches_v143.c,
   font_raster_v143.h). tests/test_totk_patch_layout.c fails when two entries of the table overlap, so a new patch adds its
   entry here and takes its offset from it.
   Tail: the rewriter's patch area after main, at T = (file_size + 15) & ~15; stubs fill it from the bottom (PL_T_*, from T) and the
   VR head look's branches sit at its top end (PL_TOP_*, bytes below the data page D = (file_size + 0x3fff) & ~0x3fff), and the
   1024-byte veneer block right under them has its own table (text_padding_v143.h). Data page: D + PL_D_*. */
#pragma once
#include <stdint.h>
#include "aspect_math.h"
#include "font_raster_v143.h"
#include "text_padding_v143.h"

enum {   /* tail, from T: start of each stub */
    PL_T_BENCH = 0, PL_T_LOD = 128, PL_T_FAR = 368, PL_T_FOV = 392, PL_T_SHADOW = 416, PL_T_DOF = 448,
    PL_T_SUN = 496, PL_T_TELESCOPE = 1072, PL_T_CAPTURE = 1088, PL_T_UI_HEAP = 1280, PL_T_DRS_LEVELS = 1368, PL_T_DRS = 1448,
    /* tail, below D: the VR branches; the veneer block (text_padding_v143.h) under them */
    PL_TOP_VR = 64, PL_TOP_BLOCK = PAD_V143_VR_TOP + PAD_V143_SIZE,
    /* data page, from D */
    PL_D_FRAME_STEP = 0, PL_D_FRAME_INTERVAL = 8, PL_D_RENDER = 16, PL_D_OUTPUT_SIZE = 32, PL_D_OUTPUT_CONFIG = 40,
    PL_D_BENCH = 0x100, PL_D_LOD = 0x180, PL_D_FAR = 0x184, PL_D_FOV = 0x190, PL_D_SHADOW = 0x198, PL_D_DOF = 0x19c,
    PL_D_FONT_K = FR_K_SLOT, PL_D_DRS = 0x1c0, PL_D_FONT_T = FR_T_SLOT,
    /* the rewritten 1.4.3 main: D - T = 0x44f4000 - 0x44f26c0 */
    PL_TAIL_LEN = 0x1940
};
enum { PL_LEN_BENCH = 128, PL_LEN_LOD = 12 * 5 * 4, PL_LEN_FAR = 24, PL_LEN_FOV = 24, PL_LEN_SHADOW = 32, PL_LEN_DOF = 48,
       PL_LEN_SUN = 36, PL_LEN_FONT = 4 * FR_WORDS, PL_LEN_TELESCOPE = 16, PL_LEN_CAPTURE = 4 * 48, PL_LEN_UI_HEAP = 88, PL_LEN_DRS_LEVELS = 80,
       PL_LEN_VR = 56, PL_LEN_DRS = 20, PL_LEN_BENCH_DATA = 112, PL_LEN_FAR_DATA = 8, PL_LEN_FOV_DATA = 8,
       PL_LEN_FONT_T = 4 * FR_T_COUNT };

_Static_assert(PL_T_DRS + PL_LEN_DRS <= PAD_V143_TAIL_USED, "1.4.3 layout: the tail stubs pass PAD_V143_TAIL_USED (text_padding_v143.h)");
_Static_assert(PAD_V143_TAIL_USED + PL_TOP_BLOCK <= PL_TAIL_LEN, "1.4.3 layout: the tail stubs reach the veneer block");
typedef enum { PL_TAIL, PL_TOP, PL_DATA } pl_space;   /* from T, below D, from D */
typedef struct { const char *name; pl_space space; uint32_t at, len; } pl_range;
static const pl_range patch_layout_v143[] = {
    {"benchmark camera stub", PL_TAIL, PL_T_BENCH, PL_LEN_BENCH}, {"LOD stubs", PL_TAIL, PL_T_LOD, PL_LEN_LOD},
    {"render distance stub", PL_TAIL, PL_T_FAR, PL_LEN_FAR}, {"field of view stub", PL_TAIL, PL_T_FOV, PL_LEN_FOV},
    {"shadow resolution stubs", PL_TAIL, PL_T_SHADOW, PL_LEN_SHADOW}, {"depth of field stubs", PL_TAIL, PL_T_DOF, PL_LEN_DOF},
    {"shadow sun stub", PL_TAIL, PL_T_SUN, PL_LEN_SUN}, {"font raster stubs", PL_TAIL, FR_STUB_OFF, PL_LEN_FONT},
    {"telescope stub", PL_TAIL, PL_T_TELESCOPE, PL_LEN_TELESCOPE}, {"UI capture stubs", PL_TAIL, PL_T_CAPTURE, PL_LEN_CAPTURE},
    {"UI heap stub", PL_TAIL, PL_T_UI_HEAP, PL_LEN_UI_HEAP}, {"dynamic resolution levels stub", PL_TAIL, PL_T_DRS_LEVELS, PL_LEN_DRS_LEVELS},
    {"dynamic resolution stub", PL_TAIL, PL_T_DRS, PL_LEN_DRS},
    {"VR branches", PL_TOP, PL_TOP_VR, PL_LEN_VR}, {"veneer block", PL_TOP, PL_TOP_BLOCK, PAD_V143_SIZE},
    {"frame step", PL_DATA, PL_D_FRAME_STEP, 8}, {"frame interval", PL_DATA, PL_D_FRAME_INTERVAL, 4},
    {"render size", PL_DATA, PL_D_RENDER, 8}, {"output size", PL_DATA, PL_D_OUTPUT_SIZE, 8}, {"output config", PL_DATA, PL_D_OUTPUT_CONFIG, 8},
    {"aspect ratio", PL_DATA, ASPECT_DATA_SLOT, 4}, {"Vert+ factor", PL_DATA, ASPECT_VERT_SLOT, 4},
    {"Vert+ tanf", PL_DATA, ASPECT_TANF_SLOT, 8}, {"Vert+ atanf", PL_DATA, ASPECT_ATANF_SLOT, 8},
    {"benchmark camera block", PL_DATA, PL_D_BENCH, PL_LEN_BENCH_DATA}, {"LOD factor", PL_DATA, PL_D_LOD, 4},
    {"render distance factor and game value", PL_DATA, PL_D_FAR, PL_LEN_FAR_DATA}, {"field of view factor and game value", PL_DATA, PL_D_FOV, PL_LEN_FOV_DATA},
    {"shadow factor", PL_DATA, PL_D_SHADOW, 4}, {"depth of field flag", PL_DATA, PL_D_DOF, 4},
    {"font raster k", PL_DATA, PL_D_FONT_K, 4}, {"dynamic resolution input", PL_DATA, PL_D_DRS, 4},
    {"font raster table", PL_DATA, PL_D_FONT_T, PL_LEN_FONT_T},
};
