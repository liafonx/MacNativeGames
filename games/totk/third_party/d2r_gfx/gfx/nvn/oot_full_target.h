/* Ocarina of Time on the Mac, included by hle_nvn.c and nvn_mtl.m: the description whose storage a texture takes in its
   memory pool. A render target of a 3D picture smaller than the canvas takes the room of the full size, so that every
   target keeps its address at every size (games/oot/runtime/game_patches_ns2.c runtime_oot_full_target). */
#pragma once
extern int runtime_oot_full_target(uint32_t *w, uint32_t *h) __attribute__((weak));
static nvn_texdesc storage_desc(const nvn_texdesc *t) {
    nvn_texdesc d = *t;
    if (runtime_oot_full_target && d.target == NVN_TEXTURE_TARGET_2D && (d.flags & NVN_TEXTURE_FLAGS_COMPRESSIBLE) && d.levels <= 1 && d.depth <= 1) runtime_oot_full_target(&d.width, &d.height);
    return d;
}
