/* Per-frame hooks of the TOTK 1.4.3 drop recorder (runtime/drop_recorder.c). hle_nvn.c calls them with weak no-op
   defaults, so other games and the graphics unit tests link without the recorder. */
#pragma once
#include <stdint.h>

typedef struct {
    uint64_t frame;
    double t_s;        /* game seconds, as in the [长帧] lines */
    double frame_ms;   /* whole frame (present to present) */
    double sub_ms;     /* submit + present */
    double up_mb, up_ms, make_ms;   /* texture uploads; new pipelines and shader libraries */
    double work_ms;    /* the game's own frame work (system object +0x118); -1 = not known */
    unsigned draws, up_n, reup_n, pso_n;
    int game_iv;       /* the present interval the game's frame controller set */
    int ticks;         /* display ticks per game frame */
    int hold;          /* the rate the port holds the game to (cutscene, 30 fps limit); 0 = none */
} dm_drop_frame_rec;

void dm_drop_frame(const dm_drop_frame_rec *r);   /* at each present, after the frame's record */
void dm_drop_gpu(uint64_t frame, double gpu_ms);   /* the frame's GPU time, 8 frames later */
