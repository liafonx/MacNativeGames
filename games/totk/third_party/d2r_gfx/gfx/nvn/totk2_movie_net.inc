/* Tears of the Kingdom NS2: the pre-rendered cutscenes (Event/Movie/*_PreRender.webm, decoded on the host by
   runtime/movie_host.c) go through the NS2 movie renderer: buffer -> texture copies fill the decoded planes, one dispatch
   converts them to T, a chain of network dispatches works on T, and the last dispatch writes O, the canvas, larger than T.
   On the M1 Pro that chain took 180-200 ms of GPU time per movie frame (the blood moon, 1920x1080 to a 2560x1440 or
   3840x2160 canvas) and drew rows of broken pixels: the game ran at about 5 fps during the movie, and the decoder dropped
   424 of its 520 frames to keep time. Here MetalFX upscales T to O and the chain is skipped, as for Ocarina of Time's
   movies (the same recognition by data flow, oot_movie_bypass.h; games/oot/tests/movie_bypass_test.c), with two guards
   for gameplay frames: a conversion samples two textures that buffer copies filled in this frame (the decoded picture's
   Y and UV planes), and an upscale is replaced only in a frame that skipped network dispatches. TOTK_MOVIE_NET=1
   keeps the game's chain (comparisons only); TOTK_MOVIE_NET_LOG=1 logs the first movie dispatches as recognised. Called
   on the replay thread only. */
#include "oot_movie_bypass.h"
enum { MVNET_DIRECT_TRIES = 30, MVNET_WAIT_POLLS = 100 };   // MVNET_WAIT_POLLS: 2 ms each
static mvbp g_mv; static int g_mv_init, g_mv_own, g_mv_tries, g_mv_gave_up, g_mv_wait, g_mv_o_tid; static uint64_t g_mv_done, g_mv_fail;
static mvbp *netbp_mv(void) { if (!g_mv_init) { mvbp_init(&g_mv); g_mv_init = 1; } return &g_mv; }
static int netbp_tid(int slot, int image) { return image ? (slot < 32 ? (int)(S.img[5][slot] & 0xfffff) : 0) : (slot < 128 ? (int)(S.tex[5][slot] & 0xfffff) : 0); }
/* The texture table (g_treg) is reallocated when a game thread registers a texture past its end: every read takes the lock. */
static id<MTLTexture> netbp_tex(int tid, int image) {
    void *tv = NULL;
    if (tid) { if (image) { registry_lock(); (void)image_fast_rid(tid, &tv); registry_unlock(); } else (void)tex_fast_rid_lk(tid, &tv); }
    return (__bridge id<MTLTexture>)tv;
}
static uint64_t netbp_serial(int tid) { registry_lock(); uint64_t s = tid > 0 && tid < g_ntreg ? g_treg[tid].t.serial : 0; registry_unlock(); return s; }
static void netbp_size(int tid, uint32_t *w, uint32_t *h) {
    registry_lock(); if (tid > 0 && tid < g_ntreg) { *w = g_treg[tid].t.d.width; *h = g_treg[tid].t.d.height; } else *w = *h = 0; registry_unlock();
}
static int mvnet_log(void) { static int on = -1; if (on < 0) on = getenv("TOTK_MOVIE_NET_LOG") != NULL; return on; }
static inline void netbp_note_draw(void) {}
/* copy_b2t: a buffer copy filled this texture in this frame (the decoded planes of a movie picture). */
static void netbp_note_upload(uint64_t serial) {
    if (!serial) return;
    mvbp_note_upload(netbp_mv(), atomic_load(&g_cur_frame), serial);
    { static int left = 12; if (mvnet_log() && left > 0) { left--; MLOG("[movie-net] f%llu buffer copy into texture serial %llu", (unsigned long long)atomic_load(&g_cur_frame), (unsigned long long)serial); } }
}
/* A scaler is ready for the chain the last movie frame ran: skip that chain from now on. */
static void netbp_learn(mvbp *m, id<MTLTexture> t, id<MTLTexture> o, const char *from) {
    mvbp_learned(m);
    if (!mvbp_ready(m)) { static int said; if (!said++) MLOG("【红】[movie-net] more than %d dispatches between the conversion and the upscale: the movie's network stays", MV_CHAIN); return; }
    g_mv_tries = 0;
    MLOG("[movie-net] a network of %d dispatches before the upscale; T %lux%lu fmt %lu -> O %lux%lu fmt %lu usage %#lx (%s): MetalFX from %s",
         m->nchain, (unsigned long)t.width, (unsigned long)t.height, (unsigned long)t.pixelFormat, (unsigned long)o.width, (unsigned long)o.height,
         (unsigned long)o.pixelFormat, (unsigned long)o.usage, g_mv_own ? "own texture + copy" : "direct", from);
    for (int i = 0; i < m->nchain; i++) MLOG("[movie-net] network dispatch %d: %s", i, m->chain[i]);
}
/* The last movie frame ran the network and started a scaler build (about 80 ms, on a background queue) while the GPU runs
   that network (about 190 ms): waiting for the build at this frame's conversion is hidden behind the GPU, and this frame
   skips the network, so only the first movie frame runs it. */
static void netbp_wait_scaler(mvbp *m, int t_tid) {
    id<MTLTexture> t = netbp_tex(t_tid, 0), o = netbp_tex(g_mv_o_tid, 1);
    if (!t || !o || mvbp_ready(m)) return;
    uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW); int ok = 0;
    for (int i = 0; i < MVNET_WAIT_POLLS && !(ok = mfxup_prepare(MFXUP_DOCKED, t, g_mv_own ? nil : o, o.width, o.height, MFXUP_PERCEPTUAL)); i++) usleep(2000);
    char from[80]; snprintf(from, sizeof from, "this movie frame (waited %llu ms for the scaler)", (unsigned long long)((clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0) / 1000000));
    if (ok) netbp_learn(m, t, o, from);
}
static int netbp_movie_upscale(NvShader *cs, mvbp *m, int o_slot, uint64_t f) {
    int t_tid = mvbp_t_tid(m);   // T: the conversion's image, read here as a texture (the same descriptor id)
    prepare_shader_images(cs, 5);   // O as the game's image binding would have it (created / given write usage)
    id<MTLTexture> t = netbp_tex(t_tid, 0), o = netbp_tex(netbp_tid(o_slot, 1), 1);
    const char *bad = !t ? "no T" : !o ? "no O" : t.textureType != MTLTextureType2D || o.textureType != MTLTextureType2D ? "not 2D" : NULL;
    if (!mvbp_ready(m)) {   // this frame ran the network: get a scaler ready, then skip its chain from the next movie frame
        if (bad || g_mv_gave_up) { static int said; if (bad && !said++) MLOG("[movie-net] upscale %.16s: not replaced: %s", cs->key, bad); return 0; }
        int ok = mfxup_prepare(MFXUP_DOCKED, t, g_mv_own ? nil : o, o.width, o.height, MFXUP_PERCEPTUAL);
        if (!ok && ++g_mv_tries > MVNET_DIRECT_TRIES) {
            g_mv_tries = 0;
            if (!g_mv_own) { g_mv_own = 1; MLOG("[movie-net] MetalFX cannot write O directly; trying its own texture and a copy"); }
            else { g_mv_gave_up = 1; MLOG("【红】[movie-net] no MetalFX scaler for T fmt %lu -> O fmt %lu: the movie's network stays", (unsigned long)t.pixelFormat, (unsigned long)o.pixelFormat); }
        }
        if (ok) netbp_learn(m, t, o, "the next movie frame");
        else if (g_mv_tries == 1) { g_mv_wait = 1; g_mv_o_tid = netbp_tid(o_slot, 1); }   // a new build: wait for it once, at the next conversion
        return 0;
    }
    if (!m->idx) {   // no network dispatch skipped in this frame: not the recorded chain; the game's upscale runs, and the next movie frame records the chain again
        mvbp_failed(m); { static int said; if (!said++) MLOG("[movie-net] upscale %.16s in frame %llu with no network dispatch skipped: left to the game", cs->key, (unsigned long long)f); }
        return 0;
    }
    if (bad) { mvbp_failed(m); g_mv_fail++; MLOG("【红】[movie-net] movie frame %llu: %s after skipping the network; the game's upscale ran on its previous output", (unsigned long long)f, bad); return 0; }
    rp_end(); blit_close(); rs_sync();   // MetalFX encodes on the command buffer itself
    pt_mark(g_cb, 'X', nil);
    id<MTLTexture> w = mfxup_encode_ex(MFXUP_DOCKED, g_cb, t, t.width, t.height, g_mv_own ? nil : o, o.width, o.height, MFXUP_PERCEPTUAL);
    if (w && g_mv_own) {
        if (w.pixelFormat != o.pixelFormat) { MLOG("【红】[movie-net] MetalFX's own texture is format %lu, O is %lu: no copy; the movie's network stays", (unsigned long)w.pixelFormat, (unsigned long)o.pixelFormat); g_mv_gave_up = 1; w = nil; }
        else enc_b_copy_texture(blit(), w, 0, 0, MTLOriginMake(0, 0, 0), MTLSizeMake(o.width, o.height, 1), o, 0, 0, MTLOriginMake(0, 0, 0));
    }
    mfxup_queue_residency();
    if (!w) { mvbp_failed(m); g_mv_fail++; MLOG("【红】[movie-net] MetalFX encode failed in frame %llu: the game's upscale ran on the network's previous output", (unsigned long long)f); return 0; }
    if (++g_mv_done == 1 || g_mv_done % 300 == 0)
        MLOG("[movie-net] replaced %llu frames; network dispatches skipped %llu, frames whose chain differed %llu, failed %llu", (unsigned long long)g_mv_done,
             (unsigned long long)m->skipped, (unsigned long long)m->mismatched, (unsigned long long)g_mv_fail);
    return 1;
}
static int netbp_movie_on(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("TOTK_MOVIE_NET"); v = !(e && strcmp(e, "0")); if (!v) MLOG("[movie-net] TOTK_MOVIE_NET=%s: the movies keep the game's own network", e); }
    return v;
}
/* 1: this dispatch is skipped or replaced; 0: it runs as usual. */
static int netbp_dispatch(NvShader *cs) {
    mvbp *m = netbp_mv(); uint64_t f = atomic_load(&g_cur_frame);
    if (!netbp_movie_on()) { mvbp_off(m); return 0; }
    if (m->up_frame != f && m->frame != f) return 0;   // no movie picture in this frame
    int img_slot = -1; uint64_t up0 = 0;
    mv_disp d = {cs->key, 0, 0, 0, 0, 0};
    for (int i = 0; i < cs->rf.nb; i++) { const nvn_rbind *b = &cs->rf.b[i];
        if (b->kind == NVN_RB_TEX) { int tid = netbp_tid(b->reg, 0); uint64_t s = tid ? netbp_serial(tid) : 0;
            if (mvbp_uploaded(m, f, s)) { if (!up0) up0 = s; else if (s != up0) d.reads_upload = 1; } }   // two textures buffer copies filled in this frame: the picture's Y and UV planes
        else if (b->kind == NVN_RB_IMG && img_slot < 0) img_slot = b->reg; }
    int o_tid = img_slot >= 0 ? netbp_tid(img_slot, 1) : 0;
    if (o_tid) { d.image_serial = netbp_serial(o_tid); d.image_tid = o_tid; netbp_size(o_tid, &d.img_w, &d.img_h); }
    if (g_mv_wait && d.reads_upload && d.image_serial) { g_mv_wait = 0; netbp_wait_scaler(m, d.image_tid); }   // a conversion: before mvbp_step starts a new candidate chain
    int r = mvbp_step(m, f, &d);
    { static int left = 120; if (mvnet_log() && left > 0) { left--; char tex[160] = ""; size_t n = 0;
          for (int i = 0; i < cs->rf.nb && n + 24 < sizeof tex; i++) { const nvn_rbind *b = &cs->rf.b[i];
              if (b->kind == NVN_RB_TEX || b->kind == NVN_RB_IMG) { int tid = netbp_tid(b->reg, b->kind == NVN_RB_IMG);
                  n += (size_t)snprintf(tex + n, sizeof tex - n, " %s%d=%llu", b->kind == NVN_RB_IMG ? "i" : "t", b->reg, (unsigned long long)(tid ? netbp_serial(tid) : 0)); }
              else if (b->kind == NVN_RB_TEXP) n += (size_t)snprintf(tex + n, sizeof tex - n, " p%d", b->reg); }
          MLOG("[movie-net] f%llu %.16s ->%d uploads %d T %llu ready %d idx %d img %llu %ux%u%s", (unsigned long long)f, cs->key, r, m->nup,
               (unsigned long long)m->t, m->ready, m->idx, (unsigned long long)d.image_serial, d.img_w, d.img_h, tex); } }
    if (r == MV_NONE || r == MV_RUN) return 0;
    return r == MV_UPSCALE ? netbp_movie_upscale(cs, m, img_slot, f) : 1;
}
