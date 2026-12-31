/* The MetalFX scaler cache (gfx/nvn/totk_mfx_up.m) with a real Metal device: two configurations that take turns every
   present must both become usable, even when the cache is already full of older ones and the scaler in use is one of
   those. That is the window stage with frame interpolation on: the game's frames and the interpolated ones reach it from
   two textures of different sizes, every other present. A full cache whose newest entry was always the next one to be
   replaced built a scaler at every present and used none (Breath of the Wild, 2026-11-23: 1080p + MetalFX to 2560x1440
   with 60+60 after several picks; "built in the background" about once a frame, no "switched to").
   usage: mfx_up_cache_probe; exit 77 (skip) on a Mac without a Metal 4 MetalFX scaler, such as a CI runner's virtual GPU */
#import <Metal/Metal.h>
#import <MetalFX/MetalFX.h>
#include <assert.h>
#include <stdio.h>
#include <time.h>
#include "totk_mfx_up.h"

static id<MTLDevice> dev;
static id<MTLTexture> texture(NSUInteger w, NSUInteger h) {
    MTLTextureDescriptor *d = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:w height:h mipmapped:NO];
    d.usage = MTLTextureUsageShaderRead | MTLTextureUsageRenderTarget | MTLTextureUsageShaderWrite; d.storageMode = MTLStorageModePrivate;
    id<MTLTexture> t = [dev newTextureWithDescriptor:d]; assert(t); return t;
}
static void pause_ms(int ms) { struct timespec t = {0, ms * 1000000L}; nanosleep(&t, NULL); }
/* Asks until the scaler for src -> 256x256 is the current one (it is built in the background meanwhile). */
static void make_current(id<MTLTexture> src) {
    for (int i = 0; i < 2000; i++) { if (mfxup_prepare(MFXUP_OUTPUT, src, nil, 256, 256, 0)) return; pause_ms(2); }
    assert(!"a scaler was never built");
}

#if defined(GAME_OOT)
static void make_current_into(id<MTLTexture> src, id<MTLTexture> dst) {
    for (int i = 0; i < 2000; i++) { if (mfxup_prepare(MFXUP_DOCKED, src, dst, 0, 0, 0)) return; pause_ms(2); }
    assert(!"a scaler was never built");
}
#endif

int main(void) {
    @autoreleasepool {
        dev = MTLCreateSystemDefaultDevice();
        /* The same requirements as the scaler cache itself (shared_objects): without them it never builds a scaler. */
        if (!dev || ![dev newResidencySetWithDescriptor:[MTLResidencySetDescriptor new] error:nil] ||
            ![MTLFXSpatialScalerDescriptor supportsMetal4FX:dev]) { printf("skip: no Metal 4 MetalFX scaler on this Mac\n"); return 77; }
        /* Three older configurations fill the cache; the last one stays current and is not asked for again. */
        id<MTLTexture> old[3] = {texture(64, 64), texture(80, 80), texture(96, 96)};
        for (int i = 0; i < 3; i++) make_current(old[i]);
        /* Two new ones in turn, a present apart (a frame at 60 fps is about 16 ms; the builds take a few ms). */
        id<MTLTexture> game = texture(112, 112), interpolated = texture(128, 128);
        int ready[2] = {0, 0};
        for (int i = 0; i < 200; i++) {
            ready[i & 1] += mfxup_prepare(MFXUP_OUTPUT, i & 1 ? interpolated : game, nil, 256, 256, 0);
            pause_ms(4);
        }
        printf("game frames ready %d / 100, interpolated frames ready %d / 100\n", ready[0], ready[1]);
        /* Both are built once and then kept: only the presents before their builds finish fall back. */
        assert(ready[0] >= 90 && ready[1] >= 90);
        printf("pass: two configurations in turn are kept\n");
#if defined(GAME_OOT)
        /* Ocarina of Time builds the scalers of its smaller 3D sizes ahead: the size in use stays, and a change finds its scaler. */
        id<MTLTexture> canvas = texture(320, 180), full = texture(320, 180);
        static const NSUInteger smaller[4][2] = {{305, 172}, {291, 164}, {273, 154}, {256, 144}};
        make_current_into(full, canvas);
        const uint64_t switches = mfxup_switches(MFXUP_DOCKED);
        for (int k = 0; k < 4; k++) {
            int done = 0;
            for (int i = 0; i < 2000 && !(done = mfxup_build_ahead(MFXUP_DOCKED, full, smaller[k][0], smaller[k][1], canvas, 0)); i++) pause_ms(2);
            assert(done);
        }
        assert(mfxup_switches(MFXUP_DOCKED) == switches && mfxup_prepare(MFXUP_DOCKED, full, canvas, 0, 0, 0));
        assert(mfxup_switches(MFXUP_DOCKED) == switches);   /* the scaler in use was never put aside */
        for (int k = 3; k >= 0; k--) assert(mfxup_prepare(MFXUP_DOCKED, texture(smaller[k][0], smaller[k][1]), canvas, 0, 0, 0));
        assert(mfxup_prepare(MFXUP_DOCKED, full, canvas, 0, 0, 0));   /* and the cache holds all five */
        /* Three other resolutions push some of them out: a second round over the sizes brings them back. */
        for (int i = 0; i < 3; i++) make_current_into(texture(160 + 16 * (NSUInteger)i, 90 + 9 * (NSUInteger)i), canvas);
        for (int k = 0; k < 4; k++) {
            int done = 0;
            for (int i = 0; i < 2000 && !(done = mfxup_build_ahead(MFXUP_DOCKED, full, smaller[k][0], smaller[k][1], canvas, 0)); i++) pause_ms(2);
            assert(done);
        }
        for (int k = 0; k < 4; k++) assert(mfxup_prepare(MFXUP_DOCKED, texture(smaller[k][0], smaller[k][1]), canvas, 0, 0, 0));
        printf("pass: the scalers of the smaller sizes are there before their first frame\n");
#endif
    }
    return 0;
}
