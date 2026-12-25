/* The per-frame GPU cost of games/totk/third_party/d2r_gfx/gfx/nvn/gpu_cost.h, which Tears of the Kingdom NS2's dynamic
   resolution steers on. Run from the repository root (make check-c). */
#include "../games/totk/third_party/d2r_gfx/gfx/nvn/gpu_cost.h"
#include <stdio.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__); fprintf(stderr, __VA_ARGS__); fputc('\n', stderr); } } while (0)

/* commit and end times of one frame's commits, in commit order; e0 = the end of the previous frame */
static uint64_t cost(uint64_t e0, const uint64_t (*c)[2], unsigned n) {
    uint64_t e = e0, ns = 0;
    for (unsigned i = 0; i < n; i++) gpu_cost_step(&e, &ns, c[i][0], c[i][1]);
    return ns;
}

int main(void) {
    /* GPU-bound: every commit is queued before the previous frame ends; idle between the commits (100 -> 101, 105 -> 107,
       110 -> 112) counts, so the cost is the whole period from the previous frame's end */
    const uint64_t queued[][2] = {{10, 105}, {20, 110}, {30, 118}};
    CHECK(cost(100, queued, 3) == 18, "queued frame: %llu", (unsigned long long)cost(100, queued, 3));

    /* CPU-bound: the GPU waits for each commit (100 -> 120, 125 -> 140); the waits stay out */
    const uint64_t waited[][2] = {{120, 125}, {140, 146}};
    CHECK(cost(100, waited, 2) == 11, "waited frame: %llu", (unsigned long long)cost(100, waited, 2));

    /* a commit stamped at the Metal submit, after a CPU wait while the GPU was idle (previous end 100, submit 103): the wait
       stays out */
    const uint64_t late[][2] = {{103, 117}};
    CHECK(cost(100, late, 1) == 14, "submitted after a wait: %llu", (unsigned long long)cost(100, late, 1));

    /* overlapping commits count once: the second ends inside the first */
    const uint64_t overlap[][2] = {{90, 110}, {95, 108}, {96, 115}};
    CHECK(cost(100, overlap, 3) == 15, "overlap: %llu", (unsigned long long)cost(100, overlap, 3));

    /* a frame whose only commit ended within the previous frame's GPU work costs nothing */
    const uint64_t inside[][2] = {{50, 90}};
    CHECK(cost(100, inside, 1) == 0, "inside the previous frame: %llu", (unsigned long long)cost(100, inside, 1));

    /* a commit without GPU work has no time span; it is finished and costs nothing, and the commits around it still count */
    const uint64_t none = gpu_cost_end(0, 0);
    CHECK(none && gpu_cost_end(2, 2) == none && gpu_cost_end(1, 2) == 2000000000ull, "ends: %llu", (unsigned long long)none);
    CHECK(gpu_cost_end(0, 2) == 2000000000ull, "a missing start keeps the end");
    const uint64_t empty[][2] = {{10, 105}, {106, none}, {107, 118}};
    CHECK(cost(100, empty, 3) == 16, "an empty commit: %llu", (unsigned long long)cost(100, empty, 3));

    if (fails) return 1;
    puts("test_gpu_cost: ok");
    return 0;
}
