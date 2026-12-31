/* Ocarina of Time: the game's compute queues on a second Metal queue, so that their work overlaps with the drawing.
   oot_async_queue.h says which guest queue runs where and keeps the order; here are the two queues and their events.

   The game's own events (aq_guest_wait) and syncs (mtl_aq_sync) order the two queues. Two things that the host does itself
   have neither, so the other queue waits for them: a texture upload, which is committed on the main queue (aq_uploaded),
   and a texture that a copy replaces (aq_replaced). The CPU asks for "completed up to" only: aq_done gives it what both
   queues have completed. Metal can report a command buffer only after later work; gpu_done and gpu_wait look at the events.

   The driver keeps a stack for every shader thread that an encoder can run at once, as large as its largest shader needs,
   and shares it only between encoders that cannot overlap. So on the second queue all pipelines of an encoder have one
   thread count (aq_encoder_class; 190 MB of stacks in place of 690 in Kokiri Forest), and no other event is signalled there.

   OOT_ASYNC_QUEUE=0 or `flag async_queue 0`: everything on the main queue. */
#include "oot_async_queue.h"
static id<MTL4CommandQueue> g_aq_queue; static id<MTLSharedEvent> g_aq_event[2]; static aq_state g_aq; static aq_prefix g_aq_fences;
static _Atomic int g_aq_on = -1; static int g_aq_encoded;   // the command buffer holds work
static _Atomic uint64_t g_aq_sync;   // the newest fence of a sync that a guest queue waited for
static uint64_t g_aq_n[4];   // submissions on the second queue, waits, command buffers split before a wait, upload batches
static uint64_t g_aq_subs;   // submissions on the second queue since the start
static uint64_t g_done; static id<MTL4ComputeCommandEncoder> g_blit; static _Atomic uint64_t g_cur_frame;
extern uint64_t g_qwait_queue;   // the guest queue of the submission being replayed
static int race_on(void); static int rdf_on(void); int mtl_stereo_replay(void);
static void rp_end_from(const char *file, int line); static void upd_flush(void); static void blit_close(void); static void mtl_sub_split_done(dispatch_semaphore_t completed);

static int aq_on(void) {
    int v = atomic_load_explicit(&g_aq_on, memory_order_relaxed);
    if (v < 0) { const char *e = getenv("OOT_ASYNC_QUEUE"); v = !(e && !strcmp(e, "0")); atomic_store(&g_aq_on, v); }
    return v;
}
static int aq_second(void) { return g_aq.side == AQ_SECOND; }   // the submission being encoded runs on the second queue
static void aq_init(MTL4CommandQueueDescriptor *d) {
    NSError *e = nil; g_aq_queue = [g_dev newMTL4CommandQueueWithDescriptor:d error:&e];
    if (!g_aq_queue) MDIE("second MTL4CommandQueue: %s", e.localizedDescription.UTF8String);
    [g_aq_queue addResidencySet:g_res];
    for (int i = 0; i < 2; i++) g_aq_event[i] = [g_dev newSharedEvent];
}
/* Once a frame: the newest finished one tells whether the second queue is to be used (aq_watch_frame). */
static aq_watch g_aq_watch; static os_unfair_lock g_aq_watch_lock = OS_UNFAIR_LOCK_INIT;   // the replay writes it, the present reads it
int nvn_fps_lock(void);   // hle_nvn.c
static double aq_target(void) { int lock = nvn_fps_lock(); return 1000.0 / (lock > 0 ? lock : 60); }
int mtl_aq_holds_size(double cost, uint64_t frame) {   // hle_nvn.c, before the 3D's size takes the cost of a finished frame
    if (!aq_on()) return 0;
    os_unfair_lock_lock(&g_aq_watch_lock); int holds = aq_holds_size(&g_aq_watch, cost, mtl_gpu_ms(frame), aq_target()); os_unfair_lock_unlock(&g_aq_watch_lock);
    return holds;
}
static int aq_wanted(void) {
#if !GPU_COST_RECORDS
    return 1;   // the iPhone keeps no records of a frame's GPU cost (nvn_obj.h)
#else
    static uint64_t frame, seen, subs; static int ok; uint64_t f = atomic_load(&g_cur_frame), n = 0;
    if (f == frame) return ok;
    frame = f; double cost = mtl_gpu_cost_ms_newest(&n), sum = mtl_gpu_ms(n); if (!(cost > 0) || n == seen) return ok;
    os_unfair_lock_lock(&g_aq_watch_lock); int before = g_aq_watch.rest; ok = aq_watch_frame(&g_aq_watch, cost, sum, g_aq_subs != subs, aq_target()); int rest = g_aq_watch.rest; os_unfair_lock_unlock(&g_aq_watch_lock);
    seen = n; subs = g_aq_subs;
    if (rest > before) MLOG("[async-queue] the driver fetches its memory again for every commit (a frame costs %.1f ms with %.1f ms of GPU work): one queue for %d frames", cost, sum, rest);
    if (before && !rest) MLOG("[async-queue] the second queue may be used again");
    return ok;
#endif
}
static void aq_sub_begin(void) {
    /* One replay for each eye is one submission of the game, and the two diagnostics count command buffers of one queue. */
    int second = aq_begin(&g_aq, g_qwait_queue, aq_on() && aq_wanted() && !nogpu() && !vr_wants_camera() && !mtl_stereo_replay() && !race_on() && !rdf_on());
    g_aq_n[0] += (uint64_t)second; g_aq_subs += (uint64_t)second;
    aq_sync(&g_aq, atomic_load(&g_aq_sync), __atomic_load_n(&g_done, __ATOMIC_ACQUIRE));
    static uint64_t from; uint64_t f = atomic_load(&g_cur_frame);
    if (f >= from + 1200) { double k = (double)(f - from);
        if (g_aq_n[0]) MLOG("[async-queue] frames %llu-%llu, a frame: %.1f submissions on the second queue, %.1f waits between the queues, %.1f splits, %.2f upload batches", (unsigned long long)from, (unsigned long long)f, g_aq_n[0] / k, g_aq_n[1] / k, g_aq_n[2] / k, g_aq_n[3] / k);
        from = f; memset(g_aq_n, 0, sizeof g_aq_n); }
}
static void aq_encoder(char kind) { if (kind != 'E') g_aq_encoded = 1; if (kind == 'R') aq_draws(&g_aq, g_qwait_queue); }   // pt_mark: an encoder of the submission opens
/* Before a dispatch: on the second queue an encoder holds pipelines of one thread count. */
static void aq_encoder_class(NSUInteger threads) { static NSUInteger last; if (aq_second() && g_blit && threads != last) blit_close(); last = threads; }
static void aq_cb_commit(id<MTL4CommandBuffer> cb, TotkCommitOptions *o) {   // a command buffer of the submission
    int side = g_aq.side; id<MTL4CommandQueue> q = side ? g_aq_queue : g_q4; uint64_t p = aq_take(&g_aq, side);
    if (p) { [q waitForEvent:g_aq_event[!side] value:p]; g_aq_n[1]++; }
    q4_commit_on(q, cb, o); g_aq_encoded = 0;
}
static void aq_committed(uint64_t fence) {   // that was its last one
    uint64_t p = aq_commit(&g_aq, g_qwait_queue, fence);
    if (!nogpu()) [g_aq.side ? g_aq_queue : g_q4 signalEvent:g_aq_event[g_aq.side] value:p];
}
/* The submission waits for an event that submission `fence` signalled. What the main queue has encoded so far need not wait. */
static void aq_guest_wait(uint64_t fence) {
    uint64_t p = aq_wait_point(&g_aq, fence, g_fence, __atomic_load_n(&g_done, __ATOMIC_ACQUIRE)); if (!p) return;
    if (!aq_second() && g_aq_encoded) { rp_end_from(__FILE__, __LINE__); upd_flush(); blit_close(); mtl_sub_split_done(nil); g_aq_n[2]++; }
    aq_need(&g_aq, g_aq.side, p);
}
static void aq_upload_reads(uint64_t writer) {   // before that commit: submission `writer` writes memory that the batch reads
    uint64_t p = nogpu() ? 0 : aq_reads(&g_aq, AQ_MAIN, writer, g_fence, __atomic_load_n(&g_done, __ATOMIC_ACQUIRE));
    if (p) { [g_q4 waitForEvent:g_aq_event[AQ_SECOND] value:p]; g_aq_n[1]++; }
}
static void aq_uploaded(void) {   // up_flush committed a batch on the main queue
    if (nogpu()) return;
    uint64_t p = aq_part(&g_aq, AQ_MAIN, g_fence); [g_q4 signalEvent:g_aq_event[AQ_MAIN] value:p]; aq_need(&g_aq, AQ_SECOND, p); g_aq_n[3]++;
}
static void aq_replaced(void) { aq_need(&g_aq, !g_aq.side, aq_point(g_fence + 1)); }   // the submission copies a texture into the one that takes its place
static void aq_done(uint64_t fence) { g_done = aq_complete(&g_aq_fences, fence); }   // on the feedback queue, which both Metal queues share; g_mu held
static uint64_t gpu_done(void) {   // submissions completed on the GPU, on the replay thread
    const uint64_t reached[2] = {g_aq_event[0].signaledValue, g_aq_event[1].signaledValue};
    return aq_done_at(&g_aq, reached, g_fence, __atomic_load_n(&g_done, __ATOMIC_ACQUIRE));
}
static int gpu_wait(uint64_t fence, uint64_t ms) {   // on the replay thread; 0: not completed within `ms`
    uint64_t done = __atomic_load_n(&g_done, __ATOMIC_ACQUIRE);
    for (int i = 0; i < 2; i++) { uint64_t p = aq_up_to(&g_aq, i, fence, done); if (p && ![g_aq_event[i] waitUntilSignaledValue:p timeoutMS:ms]) return 0; }
    return 1;
}
void mtl_aq_sync(uint64_t fence) {   // nvnQueueWaitSync, any thread: what is replayed from now on comes after all work up to `fence`
    uint64_t v = atomic_load(&g_aq_sync); while (fence > v && !atomic_compare_exchange_weak(&g_aq_sync, &v, fence)) {}
}
/* nvnCommandBufferWaitSync is not replayed (the game does not use it); one queue needs no wait. */
void mtl_aq_sync_recorded(void) { if (atomic_exchange(&g_aq_on, 0)) MLOG("【红】[async-queue] a recorded wait for a sync: everything runs on the main queue from now on"); }
