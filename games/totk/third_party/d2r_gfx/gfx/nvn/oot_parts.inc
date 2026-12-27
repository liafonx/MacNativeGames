/* A long pixel shader drawn in parts (Ocarina of Time on the Mac).

   A pixel holds the registers of the longest part of its shader all the time, and a core of the GPU runs fewer pixels at once
   the more registers they hold. shader_opt/fission.py cuts the water shaders in front of and behind their loops. Each part is
   a draw of the same triangles; the parts hand their numbers on in the tile memory (an explicit imageblock in raster order).

   The picture is that of the whole shader for an opaque draw that keeps the nearest depth, or that draws at equal depth: after
   the first part the depth buffer holds the pixel's last fragment, and every later part shades only that one.

   The larger tile memory costs time in every pass that has it (0.2 to 0.4 ms a frame in all passes of the main picture). So a
   pass gets it when the same pass of one of the last frames had a draw with parts. In the first frame the whole shader draws. */
static NSMapTable<id<MTLRenderPipelineState>, NSValue *> *g_parts_by;   // pipeline -> its oot_parts, or a null pointer without them
static os_unfair_lock g_parts_lock = OS_UNFAIR_LOCK_INIT;

#define OOT_PARTS_PASSES 16
static struct { __unsafe_unretained id<MTLTexture> color, depth; unsigned nth; uint64_t frame; } g_parts_passes[OOT_PARTS_PASSES], g_parts_open;   // passes that had a draw with parts, and the open one; the textures are only compared
/* Begins a pass: 1 when it gets the memory for draws in parts. It must have the main picture as its one colour target. */
static int oot_parts_pass(MTL4RenderPassDescriptor *pd) {
    static uint64_t frame; static unsigned nth;   // the pass is the nth of the frame with one target of the main picture's format
    uint64_t now = (uint64_t)atomic_load(&g_cur_frame); if (now != frame) { frame = now; nth = 0; }
    id<MTLTexture> c = pd.colorAttachments[0].texture, d = pd.depthAttachment.texture;
    g_parts_open.color = nil;
    if (!oot_parts_on() || c.pixelFormat != MTLPixelFormatRG11B10Float || pd.colorAttachments[1].texture || !d) return 0;
    g_parts_open.color = c; g_parts_open.depth = d; g_parts_open.nth = nth++; g_parts_open.frame = now;
    for (int i = 0; i < OOT_PARTS_PASSES; i++)
        if (g_parts_passes[i].color == c && g_parts_passes[i].depth == d && g_parts_passes[i].nth == g_parts_open.nth && now - g_parts_passes[i].frame <= 4) return 1;
    return 0;
}
static void oot_parts_pass_wants(void) {   // a draw of the open pass has parts
    int at = 0;
    for (int i = 0; i < OOT_PARTS_PASSES; i++) {
        if (g_parts_passes[i].color == g_parts_open.color && g_parts_passes[i].depth == g_parts_open.depth && g_parts_passes[i].nth == g_parts_open.nth) { at = i; break; }
        if (g_parts_passes[i].frame < g_parts_passes[at].frame) at = i;
    }
    g_parts_passes[at] = g_parts_open;
}
/* The functions of the parts of a translated pixel shader, or nil. Their libraries have the names that fission.py gives them. */
static NSArray<id<MTLFunction>> *oot_parts_load(NSData *text) {
    unsigned char md[CC_SHA256_DIGEST_LENGTH]; CC_SHA256(text.bytes, (CC_LONG)text.length, md);
    char hex[2 * sizeof md + 1]; for (size_t i = 0; i < sizeof md; i++) snprintf(hex + 2 * i, 3, "%02x", md[i]);
    for (int n = 2; n <= OOT_PARTS_MOST; n++) {
        NSMutableArray *fn = [NSMutableArray array];
        for (int i = 1; i <= n; i++) {
            id<MTLLibrary> lib = shader_lib_prebuilt([[NSString stringWithFormat:@"%s.part%dof%d", hex, i, n] dataUsingEncoding:NSUTF8StringEncoding]);
            id<MTLFunction> f = [lib newFunctionWithName:@"main0"]; if (!f) break;
            [fn addObject:f];
        }
        if ((int)fn.count == n) {
            return fn;
        }
    }
    return nil;
}
/* Can a pipeline with this key be drawn in parts? One opaque colour target of the main picture's format, and no variant of the shader. */
static int oot_parts_key(const pso_key *k, NvShader *fs) {
    for (int i = 1; i < 8; i++) if (k->cfmt[i]) return 0;
    return fs && fs->parts && k->cfmt[0] == MTLPixelFormatRG11B10Float && k->dfmt && k->samples <= 1 && !k->blend_en && !k->fsfn && !k->a2c;
}
static void oot_parts_free(oot_parts *p) { for (int i = 0; p && i < p->n; i++) if (p->ps[i]) CFRelease(p->ps[i]); free(p); }
static oot_parts *oot_parts_build(const pso_key *k, NvShader *vs, NvShader *fs) {
    oot_parts *p = calloc(1, sizeof *p); if (!p) return NULL;
    p->n = (int)fs->parts.count;
    for (int i = 0; i < p->n; i++) {
        MTLRenderPipelineDescriptor *d = pso_desc(k, vs, fs, fs->parts[i], 0); NSError *e = nil;
        if (i + 1 < p->n) d.colorAttachments[0].writeMask = MTLColorWriteMaskNone;
        id<MTLRenderPipelineState> ps = pso_new(d, pso_archive_key(k, vs, fs, 0, [NSString stringWithFormat:@"part%dof%d", i + 1, p->n]), &e);
        if (!ps || ps.imageblockSampleLength > OOT_PARTS_BYTES) {
            MLOG("【红】[parts] %s part %d of %d: %s", fs->key, i + 1, p->n, ps ? "more bytes than the tile gives" : e.localizedDescription.UTF8String);
            oot_parts_free(p); return NULL;
        }
        p->ps[i] = CFBridgingRetain(ps);
    }
    return p;
}
static void oot_parts_set(id<MTLRenderPipelineState> ps, oot_parts *p) {   // for the rest of the run
    os_unfair_lock_lock(&g_parts_lock);
    if (!g_parts_by) g_parts_by = [NSMapTable mapTableWithKeyOptions:NSPointerFunctionsStrongMemory | NSPointerFunctionsObjectPointerPersonality valueOptions:NSPointerFunctionsStrongMemory];
    [g_parts_by setObject:[NSValue valueWithPointer:p] forKey:ps];
    os_unfair_lock_unlock(&g_parts_lock);
}
/* The parts of the draw at hand, or NULL: the whole shader draws, also while the pipelines of the parts are still being built. */
static const oot_parts *oot_parts_of(NvProg *pr, id<MTLRenderPipelineState> ps) {
    __unsafe_unretained NvShader *fs = pr->sh[1];
    if (!g_parts_open.color || !fs || !fs->parts || !S.ds.dt || S.ds.st || !(S.ds.dw ? S.ds.df == 4 || S.ds.df == 7 : S.ds.df == 3)) return NULL;
    os_unfair_lock_lock(&g_parts_lock); NSValue *v = [g_parts_by objectForKey:ps]; os_unfair_lock_unlock(&g_parts_lock);
    if (v) {
        if (v.pointerValue) oot_parts_pass_wants();
        return g_parts_pass ? v.pointerValue : NULL;
    }
    oot_parts_set(ps, NULL);
    pso_key k; NvShader *vs = pr->sh[0], *f = fs; pso_key_fill(&k, vs, fs, g_pass.cfmt, g_pass.dfmt, g_pass.sfmt, g_pass.samples, 0);
    if (!oot_parts_key(&k, fs) || pso_lookup((__bridge const void *)pr, &k) != (__bridge void *)ps) return NULL;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{ @autoreleasepool { oot_parts *p = oot_parts_build(&k, vs, f); if (p) oot_parts_set(ps, p); } });
    return NULL;
}
