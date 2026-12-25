#ifndef OOT_MESH_SIZE_H
#define OOT_MESH_SIZE_H
#include <string.h>

/* One unmodified OOT mesh MSL unit crashes M1 Max's MeshProgramKey backend
 * (Metal 32023.921, llvm::MachineOperand::setReg). Identical MSL with -Os
 * builds the pipeline. Match the complete source, not a shader-name prefix:
 * untested translations and patched variants keep their normal options.
 * build_shader_libs.py reads this same constant for offline compilation.
 * See games/oot/docs/mesh-compiler-investigation.md. */
#define OOT_MESH_SIZE_SOURCE_SHA256 "6e0e9e6f1fe97825fba77b0c4187256c6015c02845a3ff1c543bd0a1d090766d"
#define OOT_MESH_SIZE_MACOS_MAJOR 27
/* The same shader's text from the translator of chain oot-native-v30 (local memory of its own size, other signed products):
 * there -Os does not help. Built without -fwrapv its pipeline is made, on an M1 Pro with macOS 27.2.1. The runtime's own
 * compile has no such option and makes it as it is, so only build_shader_libs.py reads this one. */
#define OOT_MESH_NOWRAP_SOURCE_SHA256 "de323692efbcf7466b2d0537a66afd824ca4f4df616b3e071e81f21d2c2a1552"
static inline int oot_mesh_size_source(const char *sha256) {
    return sha256 && !strcmp(sha256, OOT_MESH_SIZE_SOURCE_SHA256);
}
#endif
