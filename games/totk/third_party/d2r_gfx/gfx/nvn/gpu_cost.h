/* A frame's GPU cost for a dynamic-resolution controller (nvn_mtl.m mtl_gpu_cost_ms; tests/test_gpu_cost.c).
   Take the frame's commits in commit order. Each one counts from the later of its commit (CPU clock) and the end of the GPU
   work before it (*e: at the frame's first commit, the end of the previous frame), to its own end; all times are mach-clock
   ns. While the GPU has the frame queued, the sum is the frame's whole GPU period, with the idle between commits that a sum
   of command-buffer spans leaves out; while the GPU waits for the CPU, the wait stays out. Overlapping commits count once. */
#pragma once
#include <stdint.h>

static inline void gpu_cost_step(uint64_t *e, uint64_t *ns, uint64_t commit, uint64_t end) {
    uint64_t from = commit > *e ? commit : *e;
    if (end > from) { *ns += end - from; *e = end; }
}
