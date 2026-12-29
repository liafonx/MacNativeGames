/* Draws one set of triangles with a pixel shader and with its parts (shader_opt/fission.py) on the GPU of this Mac and compares
   the two pictures.
     clang -fobjc-arc -framework Metal -framework Foundation shader_parts_gpu.m -o parts_gpu
     parts_gpu <whole.metal> <part 1.metal> ... <last part.metal>
   The triangles of the one draw lie over each other at random depths, and every fourth one is there twice at the same depth
   with other inputs, as the parts must agree on which of the two is seen. The shaders read their inputs m_0 and m_1 only.
   Output: pixels drawn, pixels that differ by more than the rounding of a half, and the largest relative difference. */
#import <Metal/Metal.h>
enum { SIZE = 512, TRIANGLES = 600 };
static NSString *const VERTEX = @"#include <metal_stdlib>\nusing namespace metal;\n"
    "struct V { float4 p [[position]]; float4 m_0 [[user(locn0)]]; float4 m_1 [[user(locn1)]]; };\n"
    "vertex V v0(uint i [[vertex_id]], constant float4* d [[buffer(0)]]) { return V{d[i * 3], d[i * 3 + 1], d[i * 3 + 2]}; }\n";
static id<MTLDevice> dev;

static id<MTLFunction> function(NSString *text, NSString *name) {
    MTLCompileOptions *o = [MTLCompileOptions new]; o.mathMode = MTLMathModeSafe; NSError *e = nil;
    id<MTLLibrary> lib = [dev newLibraryWithSource:text options:o error:&e];
    if (!lib) { fprintf(stderr, "%s\n", e.localizedDescription.UTF8String); exit(2); }
    return [lib newFunctionWithName:name];
}
static id<MTLTexture> target(MTLPixelFormat f, MTLStorageMode mode) {
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:f width:SIZE height:SIZE mipmapped:NO];
    d.usage = MTLTextureUsageRenderTarget; d.storageMode = mode; return [dev newTextureWithDescriptor:d];
}
static id<MTLTexture> draw(id<MTLCommandQueue> q, NSArray<id<MTLFunction>> *fs, id<MTLFunction> vs, id<MTLBuffer> data) {
    MTLRenderPassDescriptor *pd = [MTLRenderPassDescriptor renderPassDescriptor]; id<MTLTexture> out = target(MTLPixelFormatRGBA32Float, MTLStorageModeShared);
    pd.colorAttachments[0].texture = out; pd.colorAttachments[0].loadAction = MTLLoadActionClear; pd.colorAttachments[0].storeAction = MTLStoreActionStore;
    pd.depthAttachment.texture = target(MTLPixelFormatDepth32Float, MTLStorageModePrivate); pd.depthAttachment.loadAction = MTLLoadActionClear; pd.depthAttachment.clearDepth = 1;
    pd.imageblockSampleLength = 64;
    id<MTLCommandBuffer> cb = [q commandBuffer]; id<MTLRenderCommandEncoder> en = [cb renderCommandEncoderWithDescriptor:pd];
    MTLDepthStencilDescriptor *ds = [MTLDepthStencilDescriptor new]; ds.depthCompareFunction = MTLCompareFunctionLessEqual; ds.depthWriteEnabled = YES;
    [en setDepthStencilState:[dev newDepthStencilStateWithDescriptor:ds]]; [en setVertexBuffer:data offset:0 atIndex:0];
    for (NSUInteger i = 0; i < fs.count; i++) {
        MTLRenderPipelineDescriptor *d = [MTLRenderPipelineDescriptor new]; d.vertexFunction = vs; d.fragmentFunction = fs[i]; NSError *e = nil;
        d.colorAttachments[0].pixelFormat = out.pixelFormat; d.depthAttachmentPixelFormat = MTLPixelFormatDepth32Float;
        if (i + 1 < fs.count) d.colorAttachments[0].writeMask = MTLColorWriteMaskNone;
        id<MTLRenderPipelineState> ps = [dev newRenderPipelineStateWithDescriptor:d error:&e];
        if (!ps) { fprintf(stderr, "%s\n", e.localizedDescription.UTF8String); exit(2); }
        [en setRenderPipelineState:ps]; [en drawPrimitives:MTLPrimitiveTypeTriangle vertexStart:0 vertexCount:TRIANGLES * 3];
    }
    [en endEncoding]; [cb commit]; [cb waitUntilCompleted];
    if (cb.error) { fprintf(stderr, "%s\n", cb.error.localizedDescription.UTF8String); exit(2); }
    return out;
}
static float rnd(float lo, float hi) { return lo + (hi - lo) * (float)(random() % 100000) / 100000; }

int main(int argc, const char **argv) { @autoreleasepool {
    dev = MTLCreateSystemDefaultDevice(); if (argc < 4 || !dev) return 2;
    NSMutableArray<id<MTLFunction>> *fs = [NSMutableArray array];
    for (int i = 1; i < argc; i++) [fs addObject:function([NSString stringWithContentsOfFile:@(argv[i]) encoding:NSUTF8StringEncoding error:NULL], @"main0")];
    id<MTLBuffer> data = [dev newBufferWithLength:TRIANGLES * 9 * 16 options:0]; float (*v)[4] = data.contents; srandom(7);
    for (int t = 0; t < TRIANGLES; t++) for (int c = 0; c < 3; c++) {
        float *p = v[(t * 3 + c) * 3], *twin = v[((t - 1) * 3 + c) * 3];
        if (t % 4 == 3) memcpy(p, twin, 16); else { p[0] = rnd(-1.2f, 1.2f); p[1] = rnd(-1.2f, 1.2f); p[2] = rnd(0, 1); p[3] = 1; }
        for (int k = 4; k < 12; k++) p[k] = rnd(-1, 2);
    }
    id<MTLFunction> vs = function(VERTEX, @"v0"); id<MTLCommandQueue> q = [dev newCommandQueue];
    id<MTLTexture> a = draw(q, @[fs[0]], vs, data), b = draw(q, [fs subarrayWithRange:NSMakeRange(1, fs.count - 1)], vs, data);
    static float x[SIZE * SIZE][4], y[SIZE * SIZE][4]; MTLRegion all = MTLRegionMake2D(0, 0, SIZE, SIZE);
    [a getBytes:x bytesPerRow:SIZE * 16 fromRegion:all mipmapLevel:0]; [b getBytes:y bytesPerRow:SIZE * 16 fromRegion:all mipmapLevel:0];
    int drawn = 0, bad = 0; float most = 0;
    for (int i = 0; i < SIZE * SIZE; i++) {
        float d = 0; int any = 0;
        for (int k = 0; k < 4; k++) { any |= x[i][k] != 0 || y[i][k] != 0; d = fmaxf(d, fabsf(x[i][k] - y[i][k]) / fmaxf(1, fabsf(x[i][k]))); }
        drawn += any; bad += !(d <= 0.004f); if (d > most) most = d;
    }
    printf("%d %d %g\n", drawn, bad, most); return bad != 0;
} }
