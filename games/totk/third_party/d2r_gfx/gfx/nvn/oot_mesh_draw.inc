/* Task and mesh shader draws as compute work and ordinary draws (Ocarina of Time on the Mac).

   The GPU of an M1 or M2 has no object and mesh stages. The Metal driver runs them as hidden compute work and keeps up to
   2.5 GB of locked memory for it, which it never gives back: after a dozen places the Mac moved the game's own memory to disk
   and frames of 28 ms took 50 to 80. Mesh draws and ordinary draws also needed render passes of their own there.

   shader_opt/meshdraw.py makes three texts from a pair of a task and a mesh shader: a kernel with the task shader's body, a
   kernel with the mesh shader's body that writes indices (and in the form 'store' vertices), and a vertex function. Here one
   compute encoder in front of a render pass runs the kernels of all mesh draws of the pass, and each mesh draw becomes an
   indexed draw at its own place in the pass:

     room      where the payloads of each draw go, when only the GPU has its number of task workgroups
     cull      the task workgroups of each draw: a payload and a number of mesh workgroups each
     sum       their running sums, so that the mesh workgroups keep the order of the task workgroups
     place     where the indices and vertices of each draw go, and the arguments of the next step and of the draw
     mesh      the mesh workgroups of each draw

   The replay thread fills a record while it replays the pass. The encode thread (nvn_render_stream.h) waits at the start of
   the pass until the record is closed, encodes the compute work, then the pass. All passes use the same areas: the compute work
   of a pass waits for the vertex stage of the passes before it. Draws whose texts are missing, and passes that the replay
   thread encodes itself, keep Metal's mesh stages. OOT_MESH_DRAW=0 or `flag oot_mesh_draw 0` turns this off. */
#define MW_DRAWS 48      // in one pass; one more begins a new pass
#define MW_RECORDS 64
#define MW_PACKETS 512   // more than the state and the draw of one mesh draw need
#define MW_VARIANT (1ull << 40)   // of a pipeline key: this file's vertex function instead of the mesh stage
enum { MW_PLACE = 20, MW_PAYLOAD = 22, MW_AREA = 23, MW_INDEX = 24 };   // buffers of the generated texts (meshdraw.py)
enum { MW_WORDS = 4 << 20, MW_INDICES = 8 << 20, MW_FLOATS = 6 << 20 };   // the areas: words of counts and payloads, indices, float4s of vertices; for one pass

typedef struct { uint64_t grid; uint32_t groups, task, words, triangles, floats, pad; } mw_in;   // a draw: its workgroups, in the game's record (grid) or as a number; payload words of a task workgroup, triangles and float4s of a mesh workgroup
typedef struct { uint32_t groups, first_index, first_float, base, payload, meshes, cull[3], dispatch[3], draw[5], pad[3]; } mw_out;   // starts like meshdraw.py's dm_place_t
typedef struct { uint32_t draws, first_word, words, indices, floats, pad[3]; } mw_head;   // first_word: up to here the payload area belongs to draws whose number of workgroups was known
typedef struct { uint32_t words, indices, floats, lost; } mw_seen;   // the most that one pass asked for, draws that did not fit
typedef struct { __strong id<MTLComputePipelineState> cull, mesh; __strong id<MTLFunction> vertex, fragment; __strong NSString *name; int vertices, triangles, floats, words, again; const void *owners[3]; } oot_mesh;
typedef struct { const oot_mesh *m; uint64_t task_args, mesh_args, first; uint32_t groups, task_threads, mesh_threads; int known; } mw_draw;
typedef struct { int n, tasks, rooms; uint32_t words; uint64_t start, gpu, payload, index, area; uint8_t *cpu; mw_draw d[MW_DRAWS]; } mw_record;
static mw_record g_mw_rec[MW_RECORDS], *g_mw_open; static uint64_t g_mw_opened; static _Atomic uint64_t g_mw_done;
static dispatch_semaphore_t g_mw_closed;
static id<MTLBuffer> g_mw_payload, g_mw_index, g_mw_area, g_mw_seen;
static id<MTLComputePipelineState> g_mw_room, g_mw_sum, g_mw_place; static id<MTL4ArgumentTable> g_mw_table;
static uint64_t g_mw_draws, g_mw_native; _Atomic int g_mw_log;

static int mw_wanted(void) {
    int v = atomic_load_explicit(&g_mesh_draw, memory_order_relaxed);
    if (v < 0) { const char *e = getenv("OOT_MESH_DRAW"); v = !(e && !strcmp(e, "0")); atomic_store(&g_mesh_draw, v);
        MLOG("[mesh] task / mesh draws %s (OOT_MESH_DRAW=%d)", v ? "as compute work and ordinary draws" : "with Metal's mesh stages", v); }
    return v && !g_mtk_geometry && !mtk_empty_export_on() && !mtk_translation_mode();
}
static int mw_on(void) { return mw_wanted() && rs_stream_pass(); }
static id<MTLBuffer> mw_buffer(size_t bytes, NSString *name, int shared) {
    id<MTLBuffer> b = [g_dev newBufferWithLength:bytes options:shared ? MTLResourceStorageModeShared : MTLResourceStorageModePrivate];
    if (!b) MDIE("mesh draws: no buffer of %zu bytes", bytes);
    b.label = name; res_add(b); return b;
}
static void mw_setup(void) {
    if (g_mw_table) return;
    static const char text[] =
        "#include <metal_stdlib>\nusing namespace metal;\n"
        "struct mw_in { const device uint* grid; uint groups, task, words, triangles, floats, pad; };\n"
        "struct mw_out { uint groups, first_index, first_float, base, payload, meshes, cull[3], dispatch[3], draw[5], pad[3]; };\n"
        "struct mw_head { uint draws, first_word, words, indices, floats, pad[3]; };\n"
        "struct mw_seen { atomic_uint words, indices, floats, lost; };\n"
        "kernel void mw_room(constant mw_head& h [[buffer(0)]], const device mw_in* in [[buffer(1)]], device mw_out* out [[buffer(2)]], device mw_seen& seen [[buffer(4)]]) {\n"
        "    uint at = h.first_word, lost = 0u;\n"
        "    for (uint i = 0u; i < h.draws; i++) {\n"
        "        if (!in[i].task || !in[i].grid) continue;\n"
        "        uint n = in[i].grid[0], need = min(n, 32768u) * (in[i].words + 1u) + 1u;\n"
        "        if (n > 32768u || at + need > h.words) { lost++; n = 0u; need = 1u; }\n"
        "        out[i].groups = out[i].cull[0] = n; out[i].cull[1] = out[i].cull[2] = 1u; out[i].base = at; out[i].payload = at + n + 1u; at += need;\n"
        "    }\n"
        "    atomic_fetch_max_explicit(&seen.words, at, memory_order_relaxed); if (lost) atomic_fetch_add_explicit(&seen.lost, lost, memory_order_relaxed);\n"
        "}\n"
        "kernel void mw_sum(const device mw_in* in [[buffer(1)]], device mw_out* out [[buffer(2)]], device uint* words [[buffer(3)]],\n"
        "                   uint draw [[threadgroup_position_in_grid]], uint lane [[thread_index_in_simdgroup]]) {\n"
        "    if (!in[draw].task) return;\n"
        "    uint n = out[draw].groups, sum = 0u; device uint* base = words + out[draw].base;\n"
        "    for (uint i = 0u; i < n; i += 32u) {\n"
        "        uint at = i + lane, c = at < n ? base[at] : 0u, before = simd_prefix_exclusive_sum(c), all = simd_sum(c);\n"
        "        if (at < n) base[at] = sum + before;\n"
        "        sum += all;\n"
        "    }\n"
        "    if (lane == 0u) { base[n] = sum; out[draw].meshes = sum; }\n"
        "}\n"
        "kernel void mw_place(constant mw_head& h [[buffer(0)]], const device mw_in* in [[buffer(1)]], device mw_out* out [[buffer(2)]], device mw_seen& seen [[buffer(4)]]) {\n"
        "    uint index = 0u, floats = 0u, lost = 0u;\n"
        "    for (uint i = 0u; i < h.draws; i++) {\n"
        "        uint n = in[i].task ? out[i].meshes : in[i].grid ? in[i].grid[0] : in[i].groups, a = min(n, 65536u) * in[i].triangles * 3u, b = min(n, 65536u) * in[i].floats;\n"
        "        if (n > 65536u || index + a > h.indices || floats + b > h.floats) { lost++; n = a = b = 0u; }\n"
        "        out[i].first_index = index; out[i].first_float = floats;\n"
        "        out[i].dispatch[0] = n; out[i].dispatch[1] = out[i].dispatch[2] = 1u;\n"
        "        out[i].draw[0] = a; out[i].draw[1] = 1u; out[i].draw[2] = index; out[i].draw[3] = out[i].draw[4] = 0u;\n"
        "        index += a; floats += b;\n"
        "    }\n"
        "    atomic_fetch_max_explicit(&seen.indices, index, memory_order_relaxed); atomic_fetch_max_explicit(&seen.floats, floats, memory_order_relaxed);\n"
        "    if (lost) atomic_fetch_add_explicit(&seen.lost, lost, memory_order_relaxed);\n"
        "}\n";
    NSError *e = nil; id<MTLLibrary> lib = totk_msl_library(@(text), &e); if (!lib) MDIE("mesh draws: %s", e.localizedDescription.UTF8String);
    g_mw_room = mtl_counted_compute(g_dev, [lib newFunctionWithName:@"mw_room"], &e); g_mw_sum = mtl_counted_compute(g_dev, [lib newFunctionWithName:@"mw_sum"], &e); g_mw_place = mtl_counted_compute(g_dev, [lib newFunctionWithName:@"mw_place"], &e);
    MTL4ArgumentTableDescriptor *d = [MTL4ArgumentTableDescriptor new]; d.maxBufferBindCount = 31;
    g_mw_payload = mw_buffer(MW_WORDS * 4ul, @"OOT mesh payloads", 0); g_mw_index = mw_buffer(MW_INDICES * 4ul, @"OOT mesh indices", 0);
    g_mw_area = mw_buffer(MW_FLOATS * 16ul, @"OOT mesh vertices", 0); g_mw_seen = mw_buffer(sizeof(mw_seen), @"OOT mesh use", 1);
    memset(g_mw_seen.contents, 0, sizeof(mw_seen));
    g_mw_closed = dispatch_semaphore_create(0);
    g_mw_table = [g_dev newArgumentTableWithDescriptor:d error:&e];
    if (!g_mw_room || !g_mw_sum || !g_mw_place || !g_mw_table) MDIE("mesh draws: %s", e.localizedDescription.UTF8String);
}

// ---- the pass -----------------------------------------------------------------------------------------------------
#define MW_TARGETS 64
static struct { __unsafe_unretained id<MTLTexture> color, depth; uint64_t frame; } g_mw_targets[MW_TARGETS], g_mw_target;   // targets of passes with mesh draws; the textures are only compared
static int g_mw_want, g_mw_next;   // a mesh draw is about to open a pass; the pass at hand gets a record
/* A pass gets a record when a mesh draw opens it, or when a pass on the same targets had a mesh draw in the last frames. */
static void mw_pass(MTL4RenderPassDescriptor *pd) {
    uint64_t now = (uint64_t)atomic_load(&g_cur_frame);
    g_mw_target.color = pd.colorAttachments[0].texture; g_mw_target.depth = pd.depthAttachment.texture; g_mw_target.frame = now; g_mw_next = g_mw_want;
    for (int i = 0; i < MW_TARGETS && !g_mw_next; i++)
        g_mw_next = g_mw_targets[i].frame && now - g_mw_targets[i].frame <= 8 && g_mw_targets[i].color == g_mw_target.color && g_mw_targets[i].depth == g_mw_target.depth;
    if (g_mw_next && !mw_on()) g_mw_next = 0;
}
static void mw_pass_wants(void) {   // the open pass has a mesh draw
    int at = 0;
    for (int i = 0; i < MW_TARGETS; i++) {
        if (g_mw_targets[i].color == g_mw_target.color && g_mw_targets[i].depth == g_mw_target.depth) { at = i; break; }
        if (g_mw_targets[i].frame < g_mw_targets[at].frame) at = i;
    }
    g_mw_targets[at].color = g_mw_target.color; g_mw_targets[at].depth = g_mw_target.depth; g_mw_targets[at].frame = g_mw_target.frame;
}
static void mw_open(id<MTL4CommandBuffer> cb, int bar) {   // in front of the pass's own packet
    if (!g_mw_next) return;
    g_mw_next = 0; mw_setup();
    while (g_mw_opened - atomic_load_explicit(&g_mw_done, memory_order_acquire) >= MW_RECORDS) { rs_publish(); __builtin_arm_wfe(); }
    mw_record *r = &g_mw_rec[g_mw_opened++ % MW_RECORDS];
    r->n = r->tasks = r->rooms = 0; r->words = 0; r->gpu = 0; r->payload = g_mw_payload.gpuAddress; r->index = g_mw_index.gpuAddress; r->area = g_mw_area.gpuAddress;
    rs_put((nvn_encode_packet){.op = RS_PASS_WORK, .u = {(uint64_t)(uintptr_t)r, (uint64_t)(uintptr_t)(__bridge void *)cb, (uint64_t)bar}}, 0);
    r->start = g_rs_fifo.produced; g_mw_open = r;
}
static void mw_close(void) { if (g_mw_open) { g_mw_open = NULL; dispatch_semaphore_signal(g_mw_closed); } }
static void mw_ring_full(void) { if (!g_mtk.draw) mw_close(); }   // the encode thread waits for this record, so the queue would never drain (a mesh draw checks its room first: mw_fits)
static int mw_fits_ever(const oot_mesh *m, uint32_t groups) { return !m->cull || (uint64_t)groups * (uint64_t)(m->words + 1) + 1 <= MW_WORDS / 2; }
/* Can the open pass take one more mesh draw? */
static int mw_fits(const oot_mesh *m, uint32_t groups, int known) {
    const mw_record *r = g_mw_open;
    return r && r->n < MW_DRAWS && g_rs_fifo.produced - r->start < NVN_ENCODE_FIFO_CAP - MW_PACKETS &&
           (!m->cull || !known || r->words + (uint64_t)groups * (uint64_t)(m->words + 1) + 1 <= MW_WORDS / 2);
}
static void mw_order(id<MTL4ComputeCommandEncoder> c) { [c barrierAfterEncoderStages:MTLStageDispatch beforeEncoderStages:MTLStageDispatch visibilityOptions:MTL4VisibilityOptionDevice]; }
/* On the encode thread, in front of the render encoder of the record's pass. */
static void mw_work(const uint64_t *u) {
    mw_record *r = (mw_record *)(uintptr_t)u[0]; id<MTL4CommandBuffer> cb = (__bridge id<MTL4CommandBuffer>)(void *)(uintptr_t)u[1];
    dispatch_semaphore_wait(g_mw_closed, DISPATCH_TIME_FOREVER);
    if (r->n) {
        const uint64_t in = r->gpu + sizeof(mw_head), out = in + MW_DRAWS * sizeof(mw_in); const MTLSize one = MTLSizeMake(1, 1, 1);
        id<MTL4ArgumentTable> t = g_mw_table; id<MTL4ComputeCommandEncoder> c = [cb computeCommandEncoder]; if (!c) MDIE("mesh draws: no compute encoder");
        [c barrierAfterQueueStages:u[2] == 1 ? MTLStageAll : MTLStageVertex | MTLStageDispatch | MTLStageBlit beforeStages:MTLStageDispatch visibilityOptions:MTL4VisibilityOptionDevice];
        [c setArgumentTable:t]; [t setAddress:in atIndex:1]; [t setAddress:out atIndex:2]; [t setAddress:r->payload atIndex:3]; [t setAddress:g_mw_seen.gpuAddress atIndex:4];
        [t setAddress:r->payload atIndex:MW_PAYLOAD]; [t setAddress:r->index atIndex:MW_INDEX]; [t setAddress:r->area atIndex:MW_AREA];
        if (r->rooms) { [t setAddress:r->gpu atIndex:0]; [c setComputePipelineState:g_mw_room]; [c dispatchThreadgroups:one threadsPerThreadgroup:one]; mw_order(c); }
        for (int i = 0; i < r->n; i++) { const mw_draw *d = &r->d[i]; if (!d->m->cull) continue;
            const uint64_t place = out + (uint64_t)i * sizeof(mw_out); const MTLSize threads = MTLSizeMake(d->task_threads, 1, 1);
            [c setComputePipelineState:d->m->cull]; [t setAddress:d->task_args atIndex:0]; [t setAddress:d->first atIndex:29]; [t setAddress:place atIndex:MW_PLACE];
            if (d->known) [c dispatchThreadgroups:MTLSizeMake(d->groups, 1, 1) threadsPerThreadgroup:threads];
            else [c dispatchThreadgroupsWithIndirectBuffer:place + offsetof(mw_out, cull) threadsPerThreadgroup:threads];
        }
        if (r->tasks) { mw_order(c); [c setComputePipelineState:g_mw_sum]; [c dispatchThreadgroups:MTLSizeMake((NSUInteger)r->n, 1, 1) threadsPerThreadgroup:MTLSizeMake(32, 1, 1)]; mw_order(c); }
        [t setAddress:r->gpu atIndex:0]; [c setComputePipelineState:g_mw_place]; [c dispatchThreadgroups:one threadsPerThreadgroup:one]; mw_order(c);
        for (int i = 0; i < r->n; i++) { const mw_draw *d = &r->d[i]; const uint64_t place = out + (uint64_t)i * sizeof(mw_out);
            [c setComputePipelineState:d->m->mesh]; [t setAddress:d->mesh_args atIndex:0]; [t setAddress:place atIndex:MW_PLACE]; if (!d->m->cull) [t setAddress:d->first atIndex:29];
            [c dispatchThreadgroupsWithIndirectBuffer:place + offsetof(mw_out, dispatch) threadsPerThreadgroup:MTLSizeMake(d->mesh_threads, 1, 1)];
        }
        [c barrierAfterStages:MTLStageDispatch beforeQueueStages:MTLStageAll visibilityOptions:MTL4VisibilityOptionDevice];
        [c endEncoding];
    }
    atomic_fetch_add_explicit(&g_mw_done, 1, memory_order_release);
}

// ---- the texts and pipelines of a pair ------------------------------------------------------------------------------
static id<MTLLibrary> mw_library(NSString *text, const char *part, NSString **name) {
    NSData *raw = [text dataUsingEncoding:NSUTF8StringEncoding]; unsigned char md[CC_SHA256_DIGEST_LENGTH]; if (!raw) return nil;
    CC_SHA256(raw.bytes, (CC_LONG)raw.length, md);
    NSMutableString *n = [NSMutableString string]; for (size_t i = 0; i < sizeof md; i++) [n appendFormat:@"%02x", md[i]];
    [n appendFormat:@".%s", part]; if (name) *name = n;
    return shader_lib_prebuilt([n dataUsingEncoding:NSUTF8StringEncoding]);
}
static int mw_sizes(id<MTLLibrary> lib, int *v, int n) {   // from the name of the library's empty function
    for (NSString *f in lib.functionNames) if ([f hasPrefix:@"dm_sizes_"]) {
        NSArray<NSString *> *p = [[f substringFromIndex:9] componentsSeparatedByString:@"_"]; if ((int)p.count != n) return 0;
        for (int i = 0; i < n; i++) v[i] = p[(NSUInteger)i].intValue;
        return 1;
    }
    return 0;
}
static id<MTLComputePipelineState> mw_kernel(id<MTLLibrary> lib, NSString *entry, NSString *name) {
    id<MTLFunction> fn = [lib newFunctionWithName:entry]; if (!fn) return nil;
    MTLComputePipelineDescriptor *d = [MTLComputePipelineDescriptor new]; d.computeFunction = fn; NSError *e = nil;
    NSString *id_ = [name stringByAppendingFormat:@" %@", entry]; const char *s = id_.UTF8String;
    uint64_t t0 = bp_now(); id<MTLComputePipelineState> ps = cs_new_keyed([@"w" stringByAppendingString:par_hash(s, strlen(s))], id_, d, &e);
    __atomic_fetch_add(&g_bp_pso_n, 1, __ATOMIC_RELAXED); atomic_fetch_add_explicit(&g_bp_pso_ns, bp_now() - t0, memory_order_relaxed);   // also on a warm-up thread
    if (!ps) MLOG("【红】[mesh] %s: %s", s, e.localizedDescription.UTF8String);
    else if (ps.threadExecutionWidth != 32 || ps.maxTotalThreadsPerThreadgroup < 32) { MLOG("【红】[mesh] %s: %lu threads a SIMD group, %lu a threadgroup", s, (unsigned long)ps.threadExecutionWidth, (unsigned long)ps.maxTotalThreadsPerThreadgroup); ps = nil; }
    return ps;
}
static nvn_hmap g_mw_sets = {.klen = 3 * sizeof(void *)}; static pthread_mutex_t g_mw_sets_lock = PTHREAD_MUTEX_INITIALIZER;
/* The kernels and the vertex function of a pair with its fragment shader (it decides which outputs the mesh shader writes,
   and how they are packed). NULL: the texts are not there, so the pair keeps Metal's mesh stages. On any thread. */
static const oot_mesh *mw_set(NvShader *ts, NvShader *ms, NvShader *fs) {
    const void *k[3] = {(__bridge void *)ts, (__bridge void *)ms, (__bridge void *)fs}; static oot_mesh none;
    pthread_mutex_lock(&g_mw_sets_lock); const oot_mesh *had = nvn_hm_get(&g_mw_sets, k); pthread_mutex_unlock(&g_mw_sets_lock);
    if (had) return had == &none ? NULL : had;
    oot_mesh *m = calloc(1, sizeof *m); int v[5], w = 0; id<MTLFunction> packed = nil; NSString *name = nil, *task = nil;
    id<MTLFunction> mesh = mtk_mesh_fn_base(ms, fs, ms->fn); if (mtk_pack_on()) mesh = mtk_pack_varyings(ms, fs, mesh, 0, &packed);
    NSString *text = fn_src(mesh) ?: sh_src(ms); id<MTLLibrary> kernels = text ? mw_library(text, "mesh", &name) : nil, vertex = text ? mw_library(text, "vertex", NULL) : nil;
    int ok = m && kernels && vertex && !(fs && (fs->writes_depth || fs->hdr_fn)) && mw_sizes(kernels, v, 5);
    if (ok) {
        m->vertices = v[0]; m->triangles = v[1]; m->floats = v[2]; m->words = v[3]; m->again = v[4]; m->fragment = packed; m->name = [name substringToIndex:64];
        m->mesh = mw_kernel(kernels, mesh.name, name); m->vertex = [vertex newFunctionWithName:mesh.name]; ok = m->mesh && m->vertex && !ts == !m->words;
    }
    if (ok && ts) { id<MTLLibrary> cull = mw_library(sh_src(ts), "cull", &task); m->cull = cull ? mw_kernel(cull, @"main0", task) : nil; ok = m->cull && mw_sizes(cull, &w, 1) && w == m->words; }
    if (!ok) MLOG("[mesh] task %.16s mesh %.16s fragment %.16s: no compute form (%s), Metal's mesh stages draw it", ts ? ts->key : "-", ms->key, fs ? fs->key : "-", !kernels || !vertex ? "no library" : ts && !m->cull ? "no task kernel" : "refused");
    pthread_mutex_lock(&g_mw_sets_lock);
    if (!(had = nvn_hm_get(&g_mw_sets, k))) {
        had = ok ? m : &none; nvn_hm_put(&g_mw_sets, k, (void *)had);
        for (int i = 0; i < 3; i++) if (k[i]) CFRetain(k[i]);   // the key's shaders stay
    }
    pthread_mutex_unlock(&g_mw_sets_lock);
    if (m && had != m) { m->cull = m->mesh = nil; m->vertex = m->fragment = nil; m->name = nil; free(m); }   // refused, or another thread was first
    return had == &none ? NULL : had;
}
/* The render pipeline of a set for a filled key, on any thread, through the pipeline archive. */
static id<MTLRenderPipelineState> mw_build(const oot_mesh *m, NvShader *ts, NvShader *ms, NvShader *fs, const mtk_pso_key *key, NSError **e) {
    MTLRenderPipelineDescriptor *d = pso_desc(&key->p, ms, fs, m->fragment, 0);
    d.vertexFunction = m->vertex; d.vertexDescriptor = nil; d.label = [NSString stringWithFormat:@"task=%s mesh=%s fs=%s", ts ? ts->key : "none", ms->key, fs ? fs->key : "none"];
    return pso_new(d, mtk_archive_key(ts, ms, fs, key), e);
}
static id<MTLRenderPipelineState> mw_pso(NvProg *raster) {
    const oot_mesh *m = g_mtk.draw; NvShader *ts = g_mtk.ts, *ms = g_mtk.ms, *fs = raster->sh[1];
    mtk_pso_key key; memset(&key, 0, sizeof key);
    pso_key_fill(&key.p, ms, fs, g_pass.cfmt, g_pass.dfmt, g_pass.sfmt, g_pass.samples, 0);
    memset(key.p.attr, 0, sizeof key.p.attr); memset(key.p.stream, 0, sizeof key.p.stream);
    key.task = (__bridge void *)(ts ? ts->fn : nil); key.variant = MW_VARIANT | (mtk_pack_on() ? 4u : 0u);
    id<MTLRenderPipelineState> ps = hm_get_id(&g_mtk_cache, &key); if (ps) return ps;
    if (nvn_hm_get(&g_mtk_failed, &key)) return nil;
    uint64_t t0 = bp_now(); NSError *e = nil; ps = mw_build(m, ts, ms, fs, &key, &e);
    g_bp_pso_n++; atomic_fetch_add_explicit(&g_bp_pso_ns, bp_now() - t0, memory_order_relaxed);
    if (!ps) { nvn_hm_put(&g_mtk_failed, &key, (void *)1); g_mtk_failed_n++; MLOG("【红】[mesh] no pipeline for task %s mesh %s fragment %s: %s", ts ? ts->key : "-", ms->key, fs ? fs->key : "-", e.localizedDescription.UTF8String); return nil; }
    hm_put_id(&g_mtk_cache, &key, ps); MLOG("[mesh] task %s mesh %s fragment %s in %.1f ms at the draw", ts ? ts->key : "-", ms->key, fs ? fs->key : "-", (bp_now() - t0) / 1e6);
    pso_skey sk; char hex[sizeof sk * 2 + 1]; pso_skey_from(&key.p, ms, fs, 0, NULL, &sk); pso_skey_hex(&sk, hex);   // the next start builds it ahead (mtk_warm_row)
    pso_user_record("M\t%s\t%s\n", ts ? ts->key : "-", hex); pso_contribute_mesh(ts ? ts->key : NULL, &sk);
    return ps;
}

// ---- the draw -------------------------------------------------------------------------------------------------------
static const oot_mesh *mw_draw_set(NvShader *ts, NvShader *ms, NvShader *fs) {   // the compute form of the draw at hand, or NULL
    const oot_mesh *m = mw_on() ? mw_set(ts, ms, fs) : NULL; if (!m) g_mw_native++;
    return m;
}
static void mw_encode(id<MTL4RenderCommandEncoder> en) {
    const oot_mesh *m = g_mtk.draw; NvShader *ts = g_mtk.ts, *ms = g_mtk.ms; mw_record *r = g_mw_open; if (!r || r->n >= MW_DRAWS) MDIE("mesh draw without a record");
    uint64_t first = g_mtk.first_gpu;
    if (!first) { id<MTLBuffer> b; size_t o = arena_alloc(16, &b); memcpy((uint8_t *)b.contents + o, &g_mtk.first, 4); first = b.gpuAddress + o; }
    g_mw_task_args = g_mw_mesh_args = zero_bank_gpu(); g_mw_capture = 1;
    if (ts) { g_args_dirty[3] = 1; encode_args((id<MTLCommandEncoder>)en, ts, 3, 0); }
    g_args_dirty[4] = 1; encode_args((id<MTLCommandEncoder>)en, ms, 4, 1); g_mw_capture = 0;
    if (!r->n) { id<MTLBuffer> b; size_t o = arena_alloc(sizeof(mw_head) + MW_DRAWS * (sizeof(mw_in) + sizeof(mw_out)), &b); r->cpu = (uint8_t *)b.contents + o; r->gpu = b.gpuAddress + o; }
    const int i = r->n, known = g_mtk.known; const uint32_t groups = g_mtk.groups; const uint64_t outs = sizeof(mw_head) + MW_DRAWS * sizeof(mw_in) + (uint64_t)i * sizeof(mw_out);
    mw_in w = {.grid = known ? 0 : g_mtk.indirect_gpu, .groups = groups, .task = ts != nil, .words = (uint32_t)m->words, .triangles = (uint32_t)m->triangles, .floats = m->again ? 0 : (uint32_t)(m->vertices * m->floats)};
    mw_out o = {0};
    if (ts) { r->tasks = 1; if (known) { o.groups = groups; o.base = r->words; o.payload = r->words + groups + 1; r->words = o.payload + groups * w.words; } else r->rooms = 1; }
    memcpy(r->cpu + sizeof(mw_head) + (size_t)i * sizeof w, &w, sizeof w); memcpy(r->cpu + outs, &o, sizeof o);
    r->d[i] = (mw_draw){m, g_mw_task_args, g_mw_mesh_args, first, groups, ts ? (uint32_t)ts->mesh_threads : 0, (uint32_t)ms->mesh_threads, known};
    r->n = i + 1; memcpy(r->cpu, &(mw_head){.draws = (uint32_t)r->n, .first_word = r->words, .words = MW_WORDS - MW_DRAWS, .indices = MW_INDICES, .floats = MW_FLOATS}, sizeof(mw_head));
    if (!m->again) enc_r_vbuf(en, MW_AREA, r->area);
    else if (ts) { enc_r_vbuf(en, MW_PLACE, r->gpu + outs); enc_r_vbuf(en, MW_PAYLOAD, r->payload); }
    else enc_r_vbuf(en, 29, first);
    enc_r_draw_indexed_indirect(en, MTLPrimitiveTypeTriangle, MTLIndexTypeUInt32, r->index, g_mw_index.length,
                                r->gpu + outs + offsetof(mw_out, draw));
    g_mw_draws++; mw_pass_wants();
    if (atomic_load(&g_mw_log) > 0) {   // `flag oot_mesh_log n`: the use of the areas, a line a draw, for n frames
        const mw_out *p = (const mw_out *)(r->cpu + outs); const char *tk = ts ? ts->key : "-", *mk = ms->key; uint64_t f = atomic_load(&g_cur_frame), pass = g_stat_pass;
        [g_commit_blocks addObject:^{ MLOG("[mesh-draw] F%llu pass %llu.%d task %.8s mesh %.8s %s: workgroups %u%s, mesh workgroups %u, indices %u, float4s %u", (unsigned long long)f, (unsigned long long)pass, i, tk, mk, m->again ? "again" : "store",
                                           p->groups, known ? "" : " (GPU)", p->dispatch[0], p->draw[0], p->dispatch[0] * (m->again ? 0 : (unsigned)(m->vertices * m->floats))); }];
    }
}
static void mw_frame(void) {   // once a frame: did everything fit?
    static uint32_t lost; if (!g_mw_seen) return;
    mw_seen now = *(const mw_seen *)g_mw_seen.contents;
    if (now.lost != lost) { static int said; if (said++ < 20) MLOG("【红】[mesh] %u mesh draws lost for want of room; the most in a pass: %u of %u payload words, %u of %u indices, %u of %u float4s", now.lost, now.words, MW_WORDS, now.indices, MW_INDICES, now.floats, MW_FLOATS); }
    lost = now.lost;
    if (atomic_load(&g_mw_log) > 0) { atomic_fetch_sub(&g_mw_log, 1); MLOG("[mesh-draw] F%llu: %llu draws as ordinary draws and %llu with mesh stages so far, %u lost; the most in a pass: %u of %u payload words, %u of %u indices, %u of %u float4s", (unsigned long long)atomic_load(&g_cur_frame),
        (unsigned long long)g_mw_draws, (unsigned long long)g_mw_native, now.lost, now.words, MW_WORDS, now.indices, MW_INDICES, now.floats, MW_FLOATS); }
}
