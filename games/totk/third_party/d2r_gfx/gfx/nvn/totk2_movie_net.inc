/* Tears of the Kingdom NS2: the pre-rendered cutscenes (Event/Movie/*_PreRender.webm, decoded on the host by
   runtime/movie_host.c) go through the NS2 movie renderer: buffer -> texture copies fill the decoded planes, one dispatch
   converts them to T, a network of twelve dispatches works on T, and the upscale writes O, the canvas, larger than T.
   On the M1 Pro that network takes about 23 ms of GPU time per movie frame (the blood moon, 1920x1080 to a 2560x1440 or
   3840x2160 canvas) and draws a clean picture: TOTK_MOVIE_NET=1 keeps it. Without that setting MetalFX draws the movies
   (about 4 ms, rougher outlines), for a Mac that drops frames with the network. The renderer's shader keys are known
   (mvnet_*): its conversion starts a movie frame, netbp_skip_prog skips the network's dispatches before the program lookup
   that would compile them, and MetalFX upscales T to O in place of its upscale, as for Ocarina of Time's movies
   (oot_movie_bypass.h; games/oot/tests/movie_bypass_test.c). Each boundary needs its key and its data flow: the conversion
   samples two textures that buffer copies filled in this frame (the picture's Y and UV planes), and the upscale writes an
   image larger than T in a frame that skipped network dispatches. If MetalFX cannot write O itself, it writes its own
   texture and a copy fills O; if that fails too, or the renderer's upscale writes no image larger than T, the game's
   network and upscale run from the next movie frame. While MetalFX draws a movie the game is held at 30 fps, the movie's
   rate (runtime_cutscene_fps), so every movie frame stays on screen for the same time. TOTK_MOVIE_NET_LOG=1 logs the first
   movie dispatches as recognised. Called on the replay thread only, except runtime_cutscene_fps. */
#include "oot_movie_bypass.h"
enum { MVNET_WAIT_POLLS = 100, MVNET_TRIES = 30 };   // 2 ms polls: the first movie frame at a canvas size waits for its scaler (about 80 ms cold); movie frames a scaler may take before the next fallback
/* The movie renderer of TOTK NS2 1.4.3: its conversion, its network in dispatch order, and its upscale. */
static const char mvnet_convert[] = "0725426369eff871", mvnet_upscale[] = "a9078618c5968357";
static const char *const mvnet_chain[] = {"2f6f90d37b0af553", "1197323ae5442f85", "ec2189db6661dec3", "2d7a7fec4f2e1852",
    "c863977d3b5c5b80", "ad000c022319a5be", "ad000c022319a5be", "8530ab41e26367ce", "2d7a7fec4f2e1852", "f8fe7a847526cf39",
    "1197323ae5442f85", "a672ea3c85bfdf25"};
/* The network stores through addresses it loads itself, which the renderer takes as a write to any address. Every store
   address of its eight raw-writing shaders comes from storage slot 0 (row 49 of the driver's table), and the GPU's page
   log of 80 dispatches names no page outside that buffer, so only that buffer is recorded as written. A write to any
   address would throw away the copies that hold a submission's data while the game refills its buffers (TOTK_SYNC_LAG):
   the network would then read constants of a later frame, and the text over a cutscene would show black and white blobs
   for a frame. 1: the write is recorded; 0: not a shader of the network, or nothing is bound to the slot. */
static int mvnet_raw_write_drop(NvShader *sh, int stage) {
    const p_bind_buf *o = &S.ssbo[5][0];
    if (stage != 5 || !o->addr || !o->size) return 0;
    for (size_t i = 0; i < sizeof mvnet_chain / sizeof *mvnet_chain; i++)
        if (!strncmp(sh->key, mvnet_chain[i], 16)) { usnap_drop(o->addr, o->size); return 1; }
    return 0;
}
static mvbp g_mv; static int g_mv_init, g_mv_own, g_mv_tries, g_mv_gave_up; static NSUInteger g_mv_wait_w, g_mv_wait_h;
static uint64_t g_mv_done; static _Atomic uint64_t g_mv_last_ns;
static mvbp *netbp_mv(void) {
    if (!g_mv_init) {
        mvbp_init(&g_mv); g_mv_init = 1;
        g_mv.nchain = (int)(sizeof mvnet_chain / sizeof *mvnet_chain);
        for (int i = 0; i < g_mv.nchain; i++) { memcpy(g_mv.chain[i], mvnet_chain[i], 16); g_mv.chain[i][16] = 0; }
        g_mv.ready = 1;
    }
    return &g_mv;
}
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
static int netbp_movie_on(void) {
    static int v = -1;
    if (v < 0) { const char *e = getenv("TOTK_MOVIE_NET"); v = !(e && strcmp(e, "0")); if (!v) MLOG("[movie-net] TOTK_MOVIE_NET=%s: the movies keep the game's own network", e); }
    return v && !g_mv_gave_up;
}
static void mvnet_give_up(const char *why, uint64_t f) {
    g_mv_gave_up = 1; atomic_store(&g_mv_last_ns, 0);   // the 30 fps hold ends with the replacement
    MLOG("【红】[movie-net] movie frame %llu: %s; the game's own network and upscale run from the next movie frame", (unsigned long long)f, why);
}
static inline void netbp_note_draw(void) {}
/* copy_b2t: a buffer copy filled this texture in this frame (the decoded planes of a movie picture). */
static void netbp_note_upload(uint64_t serial) {
    if (!serial) return;
    mvbp_note_upload(netbp_mv(), atomic_load(&g_cur_frame), serial);
    { static int left = 12; if (mvnet_log() && left > 0) { left--; MLOG("[movie-net] f%llu buffer copy into texture serial %llu", (unsigned long long)atomic_load(&g_cur_frame), (unsigned long long)serial); } }
}
/* The key of a program's compute shader as prog_get names it (its first 16 hex digits). Hashed at each call: about
   0.2 ms for the network of one movie frame (15-47 KB of guest code a shader). */
static int mvnet_prog_key(const prog_t *p, char out[17]) {
    for (unsigned i = 0; i < p->nstage && i < 6; i++) {
        const uint8_t *c = p->sd[i].control, *d = (const uint8_t *)(uintptr_t)p->sd[i].data;
        if (!c || !d || ctl_stage(c, d) != 5) continue;
        uint32_t len = ctl_code_len(c); if (!len || len > 16u * 1024 * 1024) return 0;
        char key[65]; shader_key_of(c, d, len, key); memcpy(out, key, 16); out[16] = 0;
        return 1;
    }
    return 0;
}
/* 1: skip this dispatch before its program is looked up. Inside a movie frame (after its conversion), the next dispatch
   of the network is skipped here, so its shader is never compiled. */
static int netbp_skip_prog(const prog_t *cp) {
    mvbp *m = netbp_mv();
    if (!cp || m->frame != atomic_load(&g_cur_frame) || m->idx >= m->nchain || !netbp_movie_on()) return 0;
    char key[17]; if (!mvnet_prog_key(cp, key) || strncmp(key, m->chain[m->idx], 16)) return 0;
    m->idx++; m->skipped++;
    return 1;
}
static int netbp_movie_upscale(NvShader *cs, mvbp *m, int o_slot, uint64_t f) {
    if (!m->idx) {   // no network dispatch skipped in this frame: the network ran, and the game's upscale reads its output
        static int said; if (!said++) MLOG("[movie-net] upscale %.16s in frame %llu with no network dispatch skipped: left to the game", cs->key, (unsigned long long)f);
        return 0;
    }
    prepare_shader_images(cs, 5);   // O as the game's image binding would have it (created / given write usage)
    id<MTLTexture> t = netbp_tex(mvbp_t_tid(m), 0), o = netbp_tex(netbp_tid(o_slot, 1), 1);   // T: the conversion's image, read as a texture
    const char *bad = !t ? "no T" : !o ? "no O" : t.textureType != MTLTextureType2D || o.textureType != MTLTextureType2D ? "not 2D" : NULL;
    // From here the network has been skipped, so the game's upscale would read a picture it never made: it does not run,
    // and a frame MetalFX does not write keeps O's last picture.
    if (bad) { mvnet_give_up(bad, f); return 1; }
    id<MTLTexture> dst = g_mv_own ? nil : o;   // nil: MetalFX's own texture, copied to O
    int ok = mfxup_prepare(MFXUP_DOCKED, t, dst, o.width, o.height, MFXUP_PERCEPTUAL);
    if (!ok && (o.width != g_mv_wait_w || o.height != g_mv_wait_h)) {   // the first movie frame at this canvas size: wait for its scaler once
        g_mv_wait_w = o.width; g_mv_wait_h = o.height;
        uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
        for (int i = 0; i < MVNET_WAIT_POLLS && !(ok = mfxup_prepare(MFXUP_DOCKED, t, dst, o.width, o.height, MFXUP_PERCEPTUAL)); i++) usleep(2000);
        MLOG("[movie-net] T %lux%lu fmt %lu -> O %lux%lu fmt %lu usage %#lx (%s): %s after %llu ms", (unsigned long)t.width, (unsigned long)t.height,
             (unsigned long)t.pixelFormat, (unsigned long)o.width, (unsigned long)o.height, (unsigned long)o.pixelFormat, (unsigned long)o.usage,
             g_mv_own ? "own texture + copy" : "direct", ok ? "MetalFX scaler ready" : "no MetalFX scaler yet, the canvas keeps its last picture",
             (unsigned long long)((clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0) / 1000000));
    }
    if (!ok) {
        if (++g_mv_tries > MVNET_TRIES) {
            g_mv_tries = 0;
            if (!g_mv_own) { g_mv_own = 1; g_mv_wait_w = g_mv_wait_h = 0; MLOG("[movie-net] MetalFX cannot write O directly; trying its own texture and a copy"); }
            else mvnet_give_up("no MetalFX scaler for this canvas", f);
        }
        return 1;
    }
    g_mv_tries = 0;
    rp_end(); blit_close(); rs_sync();   // MetalFX encodes on the command buffer itself
    pt_mark(g_cb, 'X', nil);
    id<MTLTexture> w = mfxup_encode_ex(MFXUP_DOCKED, g_cb, t, t.width, t.height, dst, o.width, o.height, MFXUP_PERCEPTUAL);
    if (w && g_mv_own) {
        if (w.pixelFormat != o.pixelFormat) w = nil;
        else enc_b_copy_texture(blit(), w, 0, 0, MTLOriginMake(0, 0, 0), MTLSizeMake(o.width, o.height, 1), o, 0, 0, MTLOriginMake(0, 0, 0));
    }
    mfxup_queue_residency();
    if (!w) { mvnet_give_up(g_mv_own ? "MetalFX's own texture could not be encoded or copied to O" : "MetalFX encode failed", f); return 1; }
    atomic_store(&g_mv_last_ns, clock_gettime_nsec_np(CLOCK_UPTIME_RAW));
    if (++g_mv_done == 1 || g_mv_done % 300 == 0)
        MLOG("[movie-net] replaced %llu frames; network dispatches skipped %llu, frames with an incomplete chain %llu",
             (unsigned long long)g_mv_done, (unsigned long long)m->skipped, (unsigned long long)m->mismatched);
    return 1;
}
/* 1: this dispatch is skipped or replaced; 0: it runs as usual. */
static int netbp_dispatch(NvShader *cs) {
    mvbp *m = netbp_mv(); uint64_t f = atomic_load(&g_cur_frame);
    if (!netbp_movie_on()) return 0;
    if (m->up_frame != f && m->frame != f) return 0;   // no movie picture in this frame
    int img_slot = -1; uint64_t up0 = 0;
    mv_disp d = {cs->key, 0, 0, 0, 0, 0};
    for (int i = 0; i < cs->rf.nb; i++) { const nvn_rbind *b = &cs->rf.b[i];
        if (b->kind == NVN_RB_TEX) { int tid = netbp_tid(b->reg, 0); uint64_t s = tid ? netbp_serial(tid) : 0;
            if (mvbp_uploaded(m, f, s)) { if (!up0) up0 = s; else if (s != up0) d.reads_upload = 1; } }   // two textures buffer copies filled in this frame: the picture's Y and UV planes
        else if (b->kind == NVN_RB_IMG && img_slot < 0) img_slot = b->reg; }
    if (d.reads_upload && strncmp(cs->key, mvnet_convert, 16)) d.reads_upload = 0;   // only the renderer's conversion starts a movie frame
    int o_tid = img_slot >= 0 ? netbp_tid(img_slot, 1) : 0;
    if (o_tid) { d.image_serial = netbp_serial(o_tid); d.image_tid = o_tid; netbp_size(o_tid, &d.img_w, &d.img_h); }
    if (m->frame == f && !d.reads_upload) {
        int larger = d.image_serial && d.image_serial != m->t && d.img_w > m->t_w && d.img_h > m->t_h, up = !strncmp(cs->key, mvnet_upscale, 16);
        if (larger && !up) return 0;   // another shader writes an image larger than T inside a movie frame: not the movie's upscale; it runs
        if (up && !larger && m->idx) {   // the renderer's upscale writes no image larger than T (a canvas at the movie's size): MetalFX cannot replace it
            m->frame = UINT64_MAX;   // the movie frame ends; the network was skipped, so this upscale would read a picture it never made
            mvnet_give_up("the renderer's upscale writes no image larger than T", f);
            return 1;
        }
    }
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
/* hle_nvn.c game_hold_fps: 30 while a movie plays (a movie frame replaced in the last 200 ms). At the game's present
   interval 2 a 120 Hz display gave 16.7 and 8.3 ms presents, so the movie's frames stayed on screen for uneven times. */
int runtime_cutscene_fps(void) {
    uint64_t t = atomic_load(&g_mv_last_ns);
    return t && clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t < 200000000ull ? 30 : 0;
}
