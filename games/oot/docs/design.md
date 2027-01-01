# How the Mac build saves GPU time

The Mac build targets an M1 Pro: a picture of 3456x1944 at a steady 30 fps. The parts below exist only in this game
(`GAME_OOT`, not on iOS). `N` is `games/totk/third_party/d2r_gfx/gfx/nvn`, which `games/oot/third_party/d2r_gfx` links to.
Tears of the Kingdom builds from the same files, so guard each edit there and test both games.

## Parts

Each part has a switch for a comparison run: a variable read at the start, or a `flag` line in the input file while the game
runs.

| Part | Code | Off switch | What it does |
|---|---|---|---|
| Shorter shader texts | `scripts/shader_opt/`, `scripts/build_shader_libs.py` | other libraries through `TOTK_SHADER_LIBS_DIR` | Rewrites the translated Metal text before the offline compile: fewer registers, so more pixels run at once. |
| Water in parts | `N/oot_parts.inc`, `shader_opt/fission.py` | `OOT_PARTS=0`, `flag oot_parts 0` | Draws a long water shader as 3 or 4 draws of the same triangles. The parts hand numbers on in tile memory. |
| Mesh shaders as compute | `N/oot_mesh_draw.inc`, `shader_opt/mesh.py`, `shader_opt/meshdraw.py` | `OOT_MESH_DRAW=0`, `flag oot_mesh_draw 0` | Compute kernels run the task and mesh shaders. Ordinary indexed draws draw their triangles. |
| Second queue | `N/oot_async_queue.h`, `N/oot_async_queue.inc` | `OOT_ASYNC_QUEUE=0`, `flag async_queue 0` | The game's compute queue runs beside the drawing while a frame needs more than 90 % of its time; this comes before a smaller 3D size. When the driver, short of memory, fetches its shader stacks again between the command buffers, all work runs on one queue for 3 minutes or longer (`aq_watch_frame`). The 3D size follows neither kind of frame (`aq_holds_size`). |
| Early end of the frame wait | `N/oot_frame_wait.inc`, `N/nvn_dirty.c` | `OOT_FRAME_WAIT=0`, `flag frame_wait 0` | The game prepares the next frame while the GPU ends the last submission. |
| Occlusion in time | `N/nvn_mtl.m` | `OOT_OCCL_NOW=0`, `flag occl_now 0` | The depth pre-pass hides an object in the same frame. |
| Proved write ranges | `N/nvn_raw_write_auto.inc`, `tools/totk_xlate/RawWriteProof.cs` | `OOT_RAW_WRITE_AUTO=0`, `flag raw_write_auto 0` | A compute shader with a proved write range needs no wait and no full invalidation. A proof holds for ranges of uniform words and for every smaller dispatch. The game uses two sets of buffers in turn, so the search goes on to the proof whose exact bytes fit. |
| Direct upload | `N/nvn_mtl.m` (`up_direct`, `up_job`) | `OOT_DIRECT_UPLOAD=0` | Four threads write new textures into shared storage while the frame is encoded. No upload batch cuts the frame. |
| Pipelines made ahead | `p` rows of `assets/shader_list.tsv`, `N/nvn_warm_resident.h` | an app without `build/pso_play.tsv` | The start makes the pipelines that most places draw, so a new place makes few in play. |
| Memory | `N/nvn_pool_parts.inc`, `runtime/oot_texture_heap.h` | `OOT_POOL_PARTS=0`, `OOT_TEXTURE_HEAP=0` | Only the used parts of a large pool stay in GPU memory. The game compacts its texture heap only when the largest hole is small. |
| 3D size by GPU time | `runtime/oot_drs.h`, `N/oot_full_target.h` | `OOT_DRS_MIN=100`, `flag oot_scale 10000` | The 3D goes from 100 to 80 percent per axis in steps of 5 while a frame does not fit. Menus and the picture keep their size. Each size has a MetalFX scaler of its own (`mfxup_build_ahead`): the 3D keeps 100 percent until all are built. |
| Start of a frame | `N/nvn_pace_lead.h`, `N/nvn_mtl.m` (`mtl_link_wait_tick`) | `TOTK_PACE_LEAD_MS=0` | A frame starts when the turn of its picture on the display is its own period and 25 ms away, not by the start of the frame before it. After a late frame the next ones start early until a picture is in hand again. At a 30 fps lock on a 120 Hz display the turn is 100 ms after the start (M1 Pro). The game's step is the time between the turns of two pictures ([time-step.md](time-step.md)). |
| Queue for the copy to the screen | `N/nvn_mtl.m` (`PRESENT_QUEUE`) | `TOTK_PRESENT_QUEUE=0` | The copy must end 17 ms before the picture goes up. On a Metal queue of its own it does not wait behind the next frame's work. |

## Rules that a change must keep

- Shader texts: a text with safe math gives the same bits. A text with relaxed math differs by no more than rounding. A memory
  read runs only where the original runs it, because a read at an unmapped address costs a page walk in every pixel. The
  sums of the lamp lists wrap at 30 bits on purpose.
- Water in parts: only opaque draws that keep the nearest depth or draw at equal depth, without discard. A pixel holds at
  most 32 bytes in the tile.
- Mesh shaders: every task and mesh group runs once, because some write memory. All kernels of a pass run before the pass.
  A shader that has outputs for each triangle, or that draws points, keeps Metal's mesh stages.
- Barriers: a pass ends with a barrier before later fragment work. Compute, copies and vertex reads of GPU results wait by a
  barrier at their own start. Metal barriers and fences do not reach across two queues: use the second queue's own points.
- Frame wait: memory that the last submission still reads is marked page by page, so a CPU write waits. A submission that the
  code does not fully understand keeps the whole wait.
- 3D size: a target is as large in the game's memory as at 100 percent, so a new size moves no other texture.
- Write ranges: a proof may be too wide, never too narrow. After a change in `RawWriteProof.cs` run `tests/raw_write_proof.py`, then a route
  with `OOT_RAW_WRITE_DOMAIN_CHECK=1`: the GPU checks each write against the proof in use.
- Copy to the screen: a frame lock leaves no ring of pictures, so the copy reads the game's window image. The game gets that image back only when
  the copy has ended.
- Game Mode (`LSSupportsGameMode` in `build.py`) stays off. With it the display asks for a picture 25 ms before it goes up, without it
  42 ms. That leaves the copy 8 ms, and in a heavy place the copy takes up to 19 ms. On an M1 Pro, over a route of 170 s, 3 to 61 pictures
  a minute were late in play with it (seven runs), 9 to 16 without it (six runs).
- Libraries: a change in `shader_opt/` rewrites all texts at the next build. The pipeline archive takes a pipeline only with
  the library it was made from.

## Compare and measure

- `scripts/dev/shader_difftest.py` runs an original text and its rewrite on the CPU with random inputs. `--parts` compares a
  shader drawn in parts, `--noise` tells rounding from a fault. `scripts/dev/mesh_difftest.py --draw` does it for mesh shaders.
- `scripts/dev/shader_parts_gpu.m` draws both forms on the GPU (`tests/test_oot_shader_opt.py`, `MNG_OOT_PROBE=<game binary>`).
- `frames.tsv`: `@gpu_cost_ms` is the GPU time of a frame, `@presented_ms` the time between two pictures on the screen,
  `@drs_level` the 3D size in percent. Judge a locked frame rate by `@presented_ms`.
- `@gpu_cost_ms` above `@gpu_ms` (the sum of the command buffers) for many frames: the driver is in the slow state above. The log
  has an `[async-queue]` line when the second queue starts to rest and when it may work again.
- Compare two settings in one run, in turns, at the same place. A frame that also makes pipelines or loads textures does not count.

## Limits of this GPU

- Apple7 has no mesh hardware: the driver emulates mesh stages with large buffers and one long wait in each pass.
- Fewer registers count only at a step: 1,024 threads of a core up to 52 registers, 832 at 60, 576 at 92, 448 at 116, 384 at 128.
- An encoder with an indirect dispatch and a shader stack makes the driver reserve up to 200 MB. It gives them back when idle,
  and the next such encoder stalls.
- These do not gain time here: geometry ahead of the pixel work, fewer or merged passes, lossless compression of the main
  targets, ordinary ground shaders in two parts, shadow gathers in place of single samples.
