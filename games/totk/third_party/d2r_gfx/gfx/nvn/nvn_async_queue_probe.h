/* probe-gpu-async-queue (included after the production backend): a guest queue that draws and one that only computes, while
   an event holds one Metal queue back. The compute work overlaps the drawing; the orders that an event, an upload and a
   replaced texture give hold on the GPU; work counts as completed only up to the first submission that is not.
   TOTK_PROBE_NEGATIVE=1 drops the waits between the two queues, =2 uses one queue; each must fail. */
static uint32_t *g_aqp_word; static id<MTLBuffer> g_aqp_mem, g_aqp_src; static int g_aqp_negative;
static void aqp_begin(uint64_t guest) {
    op_hdr end = {OP_END, 8}; g_qwait_queue = guest; mtl_sub_begin(); mtl_exec((const uint8_t *)&end);
    if (g_aqp_negative == 1) g_aq.waited[AQ_MAIN] = g_aq.waited[AQ_SECOND] = UINT64_MAX;
}
static void aqp_event(uint32_t op, uint32_t *event, uint32_t value) {   // nvnCommandBufferSignalEvent / WaitEvent as recorded
    struct { op_hdr h; uint64_t event; uint32_t mode, value; op_hdr end; } c = {{op, 24}, (uint64_t)(uintptr_t)event, 0, value, {OP_END, 8}};
    mtl_exec((const uint8_t *)&c);
}
static void aqp_set(int word, uint32_t value) { enc_b_copy_buffer(blit(), g_aqp_src, value * 4, g_aqp_mem, (NSUInteger)word * 4, 4); }
static void aqp_copy(int from, int to) { enc_b_copy_buffer(blit(), g_aqp_mem, (NSUInteger)from * 4, g_aqp_mem, (NSUInteger)to * 4, 4); }
static int aqp_sees(int word, uint32_t value) {
    for (int i = 0; i < 2000; i++) { if (__atomic_load_n(&g_aqp_word[word], __ATOMIC_ACQUIRE) == value) return 1; usleep(1000); }
    return 0;
}
static id<MTLSharedEvent> aqp_hold(id<MTL4CommandQueue> queue) {   // the queue runs nothing committed from now on, for 300 ms
    id<MTLSharedEvent> e = [g_dev newSharedEvent]; [queue waitForEvent:e value:1];
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, 300 * NSEC_PER_MSEC), dispatch_get_global_queue(QOS_CLASS_DEFAULT, 0), ^{ e.signaledValue = 1; });
    return e;
}
int mtl_probe_async_queue(void) {
#define AQP_CHECK(c) do { if (!(c)) MDIE("async queue probe: " #c); checked++; } while (0)
    mtl_init(); int checked = 0; const char *ne = getenv("TOTK_PROBE_NEGATIVE"); g_aqp_negative = ne ? atoi(ne) : 0;
    atomic_store(&g_aq_on, g_aqp_negative != 2);
    const uint64_t DRAW = 0x1000, COMPUTE = 0x2000; uint32_t *event = NULL; const size_t PG = 16384;
    if (posix_memalign((void **)&event, PG, PG) || !event) MDIE("async queue probe memory");
    memset(event, 0, PG); mtl_pool_add(event, PG);
    g_aqp_mem = probe_buf(256); g_aqp_word = g_aqp_mem.contents; memset(g_aqp_word, 0, 256);
    g_aqp_src = probe_buf(256); for (uint32_t i = 0; i < 64; i++) ((uint32_t *)g_aqp_src.contents)[i] = i;
    MTLTextureDescriptor *td = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:16 height:16 mipmapped:NO];
    td.usage = MTLTextureUsageRenderTarget; td.storageMode = MTLStorageModePrivate;
    id<MTLTexture> color = [g_dev newTextureWithDescriptor:td]; if (!color) MDIE("async queue probe texture"); res_add(color);

    /* The compute queue changes sides once the other one has drawn. */
    aqp_begin(COMPUTE); AQP_CHECK(!aq_second()); aqp_set(0, 1); mtl_sub_commit();
    aqp_begin(DRAW);
    MTL4RenderPassDescriptor *rp = [MTL4RenderPassDescriptor new]; rp.colorAttachments[0].texture = color;
    rp.colorAttachments[0].loadAction = MTLLoadActionClear; rp.colorAttachments[0].storeAction = MTLStoreActionStore;
    enc_r_end(enc_r_begin(rp)); mtl_sub_commit();
    aqp_begin(COMPUTE); AQP_CHECK(aq_second() || g_aqp_negative == 2); mtl_sub_commit(); mtl_finish();

    /* No order between them: the compute work completes while the drawing queue is held back. */
    aqp_begin(DRAW); aqp_set(1, 2); id<MTLSharedEvent> hold = aqp_hold(g_q4); uint64_t held = mtl_sub_commit();
    aqp_begin(COMPUTE); aqp_set(2, 3); uint64_t after = mtl_sub_commit();
    AQP_CHECK(aqp_sees(2, 3) && !hold.signaledValue && !g_aqp_word[1]);
    AQP_CHECK(gpu_done() < held && !gpu_wait(after, 20) && __atomic_load_n(&g_done, __ATOMIC_ACQUIRE) < held && !hold.signaledValue);
    mtl_finish(); AQP_CHECK(g_done == after && gpu_done() == after && gpu_wait(after, 0) && g_aqp_word[1] == 2);

    /* The compute queue waits for an event of the drawing queue. */
    aqp_begin(DRAW); aqp_set(3, 4); aqp_event(OP_SIGNAL_EVENT, event, 1); aqp_hold(g_q4); mtl_sub_commit();
    aqp_begin(COMPUTE); aqp_event(OP_WAIT_EVENT, event, 1); aqp_copy(3, 4); mtl_sub_commit(); mtl_finish();
    AQP_CHECK(g_aqp_word[4] == 4);

    /* The drawing queue waits for an event of the compute queue; what it does before the wait does not. */
    aqp_begin(COMPUTE); aqp_set(5, 5); aqp_event(OP_SIGNAL_EVENT, event + 1, 1); hold = aqp_hold(g_aq_queue); mtl_sub_commit();
    aqp_begin(DRAW); aqp_set(6, 6); aqp_event(OP_WAIT_EVENT, event + 1, 1); aqp_copy(5, 7); mtl_sub_commit();
    AQP_CHECK(aqp_sees(6, 6) && !hold.signaledValue && !g_aqp_word[7]);
    mtl_finish(); AQP_CHECK(g_aqp_word[7] == 5);

    /* An upload is committed on the main queue, also for a submission of the compute queue. */
    aqp_begin(COMPUTE); up_begin(); [g_up_ce copyFromBuffer:g_aqp_src sourceOffset:28 toBuffer:g_aqp_mem destinationOffset:32 size:4];
    aqp_hold(g_q4); aqp_copy(8, 9); mtl_sub_commit(); mtl_finish();
    AQP_CHECK(g_aqp_word[9] == 7);

    /* A texture replaced by a copy on one queue and used on the other. */
    aqp_begin(DRAW); aqp_set(10, 8); aq_replaced(); aqp_hold(g_q4); mtl_sub_commit();
    aqp_begin(COMPUTE); aqp_copy(10, 11); mtl_sub_commit(); mtl_finish();
    AQP_CHECK(g_aqp_word[11] == 8);
    aqp_begin(COMPUTE); aqp_set(12, 9); aq_replaced(); aqp_hold(g_aq_queue); mtl_sub_commit();
    aqp_begin(DRAW); aqp_copy(12, 13); mtl_sub_commit(); mtl_finish();
    AQP_CHECK(g_aqp_word[13] == 9);

    /* Switched off: the compute queue goes on behind its own work. */
    aqp_begin(COMPUTE); aqp_set(14, 10); aqp_hold(g_aq_queue); mtl_sub_commit(); atomic_store(&g_aq_on, 0);
    aqp_begin(COMPUTE); AQP_CHECK(!aq_second()); aqp_copy(14, 15); mtl_sub_commit(); mtl_finish();
    AQP_CHECK(g_aqp_word[15] == 10);
    g_qwait_queue = 0; return checked;
#undef AQP_CHECK
}
