/* The translation chain each game's shader caches belong to (shader-cache/rt-<chain>): the shared graphics layer is built
   for several games with their own translators, so the chain is the game's. Build scripts read the line tagged with their
   game ("game: <id>"). TOTK's is a separate experimental cache identity; D2R shader caches are rejected. */
#if defined(GAME_OOT)
#define DMSH_CHAIN "oot-native-v32-live-registers"   /* game: oot */   /* v32: a register value that no later read can reach is not carried through merges and loops (patch 0035), and the pool lookup of v31 no longer reads as a store to its buffers (RawBase.cs); v31: a read through a guest pointer looks up its base pointer's pool, once (RawBase.cs, nvn_gmem_pages.h); v30: VOTEU writes its result to a uniform predicate (patch 0034, eye whites), and compute, task and mesh shaders have the local memory their control section or SPH names (Program.cs QueryComputeLocalMemorySize); v29: a mesh shader with no task shader launches its workgroups 1024 at a time through its own object function main0_o, and scalar spvMulExtended calls reach inline overloads (MeshStage.cs, Service.cs MulExtended; nxnative 09dcb627, 37f076a5); v28: mesh outputs read as every vertex block, then every primitive block (MeshStage.cs); v27: pixel shaders zero a non-finite colour under a zero blend weight (nvn_blend_zero.h) */
#else
#define DMSH_CHAIN "totk-native-v9-unverified"   /* game: totk (also BotW and the Switch 2 games built with games/totk) */
#endif
