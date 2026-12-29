/* Ocarina of Time: the wait for the end of a frame. Included by nvn_mtl.m; hle_nvn.c calls it from nvnSyncWait.

   Once a frame the game's main thread waits until the GPU has finished the submission that ends the drawing (the picture
   effects and the interface, about 3 ms of GPU time). Then it submits the next frame, and the GPU has no work until the
   first of it arrives. So that wait ends when all work before this last submission is done, and the next frame is prepared
   while the GPU finishes the last one. Whatever the game does from then on cannot reach the submission:
   - Guest memory that the GPU reads in it is marked with its fence, page by page. A write to such a page waits until the
     submission is done (nvn_dirty_read_mark).
   - Memory that its uniform updates write is marked the same way.
   - Its timestamps are written when the wait ends, with the time of that moment.
   - The second Metal queue waits for it (mtl_aq_sync), and so does the end of a memory pool (mtl_frame_settle).
   The wait covers the whole submission when that does anything else that the CPU could notice, or reads memory that is
   not known here (FW_*).

   OOT_FRAME_WAIT=0 or "flag frame_wait 0": the wait as the game has it. */
enum { FW_READS = 512, FW_SUBS = 64, FW_STAMPS = 32 };
enum { FW_NONE, FW_MANY, FW_WRITE, FW_POINTER, FW_INDIRECT, FW_BUFFER_TEXTURE, FW_VERTEX, FW_EVENT, FW_COUNT, FW_READBACK, FW_UNTRACKED, FW_DONE, FW_REASONS };
static const char *const g_fw_why[FW_REASONS] = {"", "too many ranges", "a shader or a copy writes memory", "addresses from memory", "an indirect draw",
    "a buffer texture", "a vertex buffer of unknown size", "an event", "a sample count", "a target that is read back", "memory without write tracking", "done meanwhile"};
typedef struct {
    _Atomic uint64_t fence;   // the submission that the rest describes; 0 while it is recorded
    int whole, n, stamps;
    struct { uint64_t a, n; } r[FW_READS];
    uint64_t stamp[FW_STAMPS];
    _Atomic int stamped;      // the timestamps are written, or somebody is about to
} fw_sub;
static fw_sub g_fw[FW_SUBS], *g_fw_cur;   // by fence; the submission that is being recorded
static _Atomic int g_fw_on = -1;
static _Atomic uint64_t g_fw_left;        // the last submission that a wait did not cover
static uint64_t g_fw_early, g_fw_not[FW_REASONS], g_fw_mark_ns[2], g_fw_marks[2];
static int g_fw_update;                   // the next write is that of a uniform update

static int fw_enabled(void) {
    int v = atomic_load_explicit(&g_fw_on, memory_order_relaxed);
    if (v < 0) { const char *e = getenv("OOT_FRAME_WAIT"); v = !(e && !strcmp(e, "0")); atomic_store(&g_fw_on, v); MLOG("[frame-wait] %s", v ? "ends before the frame's last submission is done" : "off (OOT_FRAME_WAIT=0)"); }
    return v;
}
static inline int fw_on(void) { return g_fw_cur && !g_fw_cur->whole; }   // the submission being encoded may still qualify
static void fw_whole(int why) { if (fw_on()) g_fw_cur->whole = why; }
static void fw_begin(uint64_t fence) {
    if (!fw_enabled()) { g_fw_cur = NULL; return; }
    fw_sub *s = g_fw_cur = &g_fw[fence % FW_SUBS];
    atomic_store(&s->fence, 0); s->whole = s->n = s->stamps = 0; atomic_store(&s->stamped, 0);
}
/* The GPU reads guest memory [a, a+n) in this submission, or writes it in a uniform update. */
static void fw_read(uint64_t a, uint64_t n) {
    if (!fw_on() || !a || !n) return;
    fw_sub *s = g_fw_cur;
    for (int i = s->n - 1; i >= 0 && i >= s->n - 16; i--) if (s->r[i].a == a) { if (n > s->r[i].n) s->r[i].n = n; return; }
    if (s->n == FW_READS) { s->whole = FW_MANY; return; }
    s->r[s->n].a = a; s->r[s->n++].n = n;
}
/* The GPU writes guest memory [a, a+n) in this submission (usnap_drop has them all). */
static void fw_write(uint64_t a, uint64_t n) {
    if (g_fw_update) { g_fw_update = 0; fw_read(a, n); } else fw_whole(FW_WRITE);
}
/* The submission is complete: what its completion handler will write to guest memory. */
static void fw_commit(uint64_t fence, const post_op *ops, int n) {
    if (!g_fw_cur) return;
    fw_sub *s = g_fw_cur; g_fw_cur = NULL;
    for (int i = 0; i < n && !s->whole; i++) {
        if (ops[i].kind == 1) s->whole = FW_EVENT;
        else if (ops[i].kind == 3) s->whole = FW_COUNT;
        else if (s->stamps == FW_STAMPS) s->whole = FW_MANY;
        else s->stamp[s->stamps++] = ops[i].addr;
    }
    atomic_store_explicit(&s->fence, fence, memory_order_release);
}
/* 1: the caller writes the timestamps of this submission; the others leave them. */
static int fw_stamp_turn(uint64_t fence) {
    fw_sub *s = &g_fw[fence % FW_SUBS];
    return atomic_load_explicit(&s->fence, memory_order_acquire) != fence || !atomic_exchange(&s->stamped, 1);
}
static int fw_mark(const fw_sub *s, uint64_t fence, int last) {   // last: with the fence; before that only the protection, which takes most of the time
    uint64_t t0 = clock_gettime_nsec_np(CLOCK_UPTIME_RAW); int ok = 1;
    for (int i = 0; i < s->n && ok; i++) {
        const void *a = (const void *)(uintptr_t)s->r[i].a; size_t n = (size_t)s->r[i].n;
        if (last) ok = nvn_dirty_read_mark_span(a, n, fence); else if ((ok = nvn_dirty_tracked(a, n))) nvn_dirty_protect(a, n);
    }
    g_fw_mark_ns[last] += clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - t0;
    g_fw_marks[last]++;
    return ok;
}
/* The game's frame wait: 1 when all but the last submission, `fence`, is done and that one is out of the game's reach; 0: wait for it. */
int mtl_frame_wait(uint64_t fence, uint64_t timeout_ns) {
    fw_sub *s = &g_fw[fence % FW_SUBS];
    if (!fw_enabled() || __atomic_load_n(&g_done, __ATOMIC_ACQUIRE) >= fence || atomic_load_explicit(&s->fence, memory_order_acquire) != fence) return 0;
    static int ready; if (!ready) { ready = 1; nvn_dirty_read_fence_setup(&g_done, &g_fence); }
    if (!s->whole && !fw_mark(s, fence, 0)) s->whole = FW_UNTRACKED;
    if (s->whole) { g_fw_not[s->whole]++; return 0; }
    if (!mtl_wait(fence - 1, timeout_ns)) return 0;
    if (!fw_mark(s, fence, 1)) { g_fw_not[FW_UNTRACKED]++; return 0; }
    if (!fw_stamp_turn(fence)) { g_fw_not[FW_DONE]++; return 0; }   // done meanwhile
    uint64_t rec[2] = {0, gpu_ticks()};
    for (int i = 0; i < s->stamps; i++) memcpy((void *)(uintptr_t)s->stamp[i], rec, sizeof rec);
    mtl_aq_sync(fence);
    atomic_store(&g_fw_left, fence); g_fw_early++;
    return 1;
}
/* Before a memory pool goes away or gets other pages: the submission that the game believes done is done. */
void mtl_frame_settle(void) {
    uint64_t f = atomic_load(&g_fw_left);
    if (f && __atomic_load_n(&g_done, __ATOMIC_ACQUIRE) < f) mtl_wait(f, UINT64_MAX);
}
static void fw_report(void) {
    uint64_t marks, pages, waits, ns, max, late; nvn_dirty_read_wait_stats(&marks, &pages, &waits, &ns, &max, &late);
    MLOG("[frame-wait] %llu ended early; writes that waited %llu, %.2f ms in all, longest %.2f ms, %llu given up; marking %.1f + %.1f us each", (unsigned long long)g_fw_early, (unsigned long long)waits, ns / 1e6, max / 1e6, (unsigned long long)late,
         g_fw_marks[0] ? g_fw_mark_ns[0] / 1e3 / g_fw_marks[0] : 0, g_fw_marks[1] ? g_fw_mark_ns[1] / 1e3 / g_fw_marks[1] : 0);
    for (int i = 1; i < FW_REASONS; i++) if (g_fw_not[i]) MLOG("[frame-wait]   to the end %llu times: %s", (unsigned long long)g_fw_not[i], g_fw_why[i]);
}
