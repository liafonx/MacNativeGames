/* nvn_pace_lead.h on simulated timelines: a game held to 60 pictures a second, with late frames, on a 120 Hz display (and
   at 30 a second, and on a 60 Hz one). The same frames run at the old pace too (a frame starts a whole frame period after
   the last start). Prints one line a case; exits 1 when a late frame that fits the lead is seen, a picture is left out, a
   frame starts earlier than the lead allows, a slow game gets slower, or the game's clock leaves the display's. */
#include <stdio.h>
#include <stdlib.h>
#include "nvn_pace_lead.h"

typedef struct { int longer, left_out, pictures, most; double lead_most, wait, clock_step_min, clock_step_max, clock_off, steps_off; } result;
static double u(void) { return rand() / (double)RAND_MAX - 0.5; }
/* work, draw: ms a frame on the game's and the drawing side; every, late: each every-th frame takes late ms more; lead: refreshes, 0: the old pace */
static result run(int hz, unsigned step, double work, double draw, int every, double late, unsigned lead) {
    enum { N = 6000 }; static double ready[N + 1], start[N + 1]; const double T = 1000.0 / hz; srand(5);
    result r = {.clock_step_min = 1e9}; int called = 0, in = 0, read = 0, f = 0, running = 0; double end = 0, drawn = 0, turn_first = 0, turn_last = 0, steps = 0; uint64_t took = 0, started = 0, clock_first = 0, clock_last = 0; nvn_lead_clock c = {0};
    for (uint64_t t = 1; f < N || read < N; t++) {
        const double now = t * T;
        while (f < N || running) {   /* the game, up to this refresh */
            if (running) {
                if (end > now) break;
                running = 0; drawn = fmax(end, drawn) + draw; ready[called++] = drawn;
            }
            if (f >= N) break;
            double at = fmax(end, (t - 1) * T); uint64_t tick = t - 1; int go = 0; double turn = 0;   /* since the last refresh, or at this one */
            for (int k = 0; k < 2 && !go; k++, tick = t, at = now) {
                if (k && end > now) break;
                const uint64_t before = (uint64_t)(called - read);
                go = lead ? nvn_lead_due(tick, took, before, step, lead) : tick >= started + step;
                if (go) { started = tick; turn = lead ? nvn_lead_turn(tick, took, before, step) * T : 0; if (called - read + 1 > r.most) r.most = called - read + 1; break; }
            }
            if (!go) break;
            start[f] = at; end = at + work + u() * 1.5 + (every && f % every == every - 1 ? late : 0); running = 1;
            const uint64_t clock = nvn_lead_clock_at(&c, (uint64_t)(end * 1e6) + 1, turn / 1000);   /* at the present call */
            if (f > 20) { const double s = (clock - clock_last) / 1e6; if (s < r.clock_step_min) r.clock_step_min = s; if (s > r.clock_step_max) r.clock_step_max = s; }
            if (f == 20) { clock_first = clock; turn_first = turn; }
            if (f > 20) steps += nvn_lead_step(turn_last / 1000, turn / 1000, hz) * 1000;   /* a game that takes its step a frame */
            clock_last = clock; turn_last = turn; f++;
        }
        while (in < called && ready[in] <= now) in++;
        if (in == read || t < took + step) continue;
        const int pick = lead ? (int)nvn_lead_ticket((uint64_t)read, (uint64_t)in) : in;
        r.left_out += pick - read - 1; if (read > 20) { r.longer += t > took + step; r.pictures++; r.wait += now - ready[pick - 1]; if (now - start[pick - 1] > r.lead_most) r.lead_most = now - start[pick - 1]; }
        read = pick; took = t;
    }
    r.wait /= r.pictures; r.clock_off = lead ? (clock_last - clock_first) / 1e6 - (turn_last - turn_first) : 0; r.steps_off = lead ? steps - (turn_last - turn_first) : 0;
    return r;
}
int main(void) {
    int bad = 0;
    const unsigned lead = nvn_lead_ticks(33, 120, 2);
    if (lead != 6 || nvn_lead_ticks(0, 120, 2) || nvn_lead_ticks(33, 0, 2) || nvn_lead_ticks(33, 60, 1) != 3) { printf("FAIL lead in refreshes: %u\n", lead); bad = 1; }
    static const struct { const char *name; int hz; unsigned step; double work, draw; int every; double late; int hides; double ms; } C[] = {
        {"60 at 120 Hz, even",                     120, 2, 13.0, 8, 0,  0,  1, 33},
        {"60 at 120 Hz, every 60th 15 ms late",    120, 2, 13.0, 8, 60, 15, 1, 33},
        {"60 at 120 Hz, every 60th 24 ms late",    120, 2, 13.0, 8, 60, 24, 1, 33},
        {"60 at 120 Hz, every 60th 60 ms late",    120, 2, 13.0, 8, 60, 60, 0, 33},
        {"60 at 120 Hz, little spare time",        120, 2, 15.4, 8, 40, 15, 1, 33},
        {"60 at 120 Hz, a light scene",            120, 2,  4.0, 3, 60, 24, 1, 33},
        {"too heavy for 60",                       120, 2, 19.0, 8, 0,  0,  0, 33},
        {"30 at 120 Hz, every 60th 24 ms late",    120, 4, 20.0, 8, 60, 24, 1, 33},
        {"60 at 60 Hz, every 60th 15 ms late",      60, 1, 13.0, 8, 60, 15, 1, 33},
        {"30 at 120 Hz, 25 ms, 15 ms late",        120, 4, 29.0, 8, 30, 15, 1, 25},   /* Ocarina of Time: the graphics chip is busy for most of a frame */
        {"30 at 60 Hz, 25 ms, 15 ms late",          60, 2, 29.0, 8, 30, 15, 1, 25},
        {"too heavy for 30",                       120, 4, 36.0, 8, 0,  0,  0, 25},
    };
    for (unsigned i = 0; i < sizeof C / sizeof *C; i++) {
        const unsigned l = nvn_lead_ticks(C[i].ms, C[i].hz, C[i].step); const double T = 1000.0 / C[i].hz;
        const result o = run(C[i].hz, C[i].step, C[i].work, C[i].draw, C[i].every, C[i].late, 0), n = run(C[i].hz, C[i].step, C[i].work, C[i].draw, C[i].every, C[i].late, l);
        printf("%-38s seen: old %4d, lead %4d of %d; start to turn at most %.1f ms (%.1f waiting), clock step %.2f to %.2f ms\n", C[i].name, o.longer, n.longer, n.pictures, n.lead_most, n.wait, n.clock_step_min, n.clock_step_max);
        if (n.left_out || n.most > NVN_LEAD_QUEUE + 1) { printf("FAIL pictures left out %d, under way %d\n", n.left_out, n.most); bad = 1; }
        if (C[i].hides && n.longer) { puts("FAIL a late frame that fits the lead was seen"); bad = 1; }
        if (C[i].hides && C[i].every && C[i].late > 12 && C[i].work > 8 && !o.longer) { puts("FAIL the old pace shows none of them: the case proves nothing"); bad = 1; }
        if (n.longer > o.longer + 2) { puts("FAIL more pictures stay up too long than at the old pace"); bad = 1; }
        if (n.lead_most > l * T + fmax(C[i].late, 0) + 2 * T + 0.01) { puts("FAIL a frame started earlier than the lead allows"); bad = 1; }
        if (C[i].hides && (fabs(n.clock_step_min - C[i].step * T) > 0.01 || fabs(n.clock_step_max - C[i].step * T) > 0.01)) { puts("FAIL the clock steps unevenly although every picture stayed up equally long"); bad = 1; }
        if (fabs(n.clock_off) > 0.01) { printf("FAIL the game's clock left the display's by %.2f ms\n", n.clock_off); bad = 1; }
        if (fabs(n.steps_off) > 0.01) { printf("FAIL the game's steps left the display's time by %.2f ms\n", n.steps_off); bad = 1; }
    }
    /* the clock without a lead: from call to call; a change between the two makes no jump */
    nvn_lead_clock c = {0}; uint64_t a = nvn_lead_clock_at(&c, 1000000000, 0), b = nvn_lead_clock_at(&c, 1017000000, 0);
    uint64_t d = nvn_lead_clock_at(&c, 1034000000, 1.080), e = nvn_lead_clock_at(&c, 1040000000, 1.097), g = nvn_lead_clock_at(&c, 1060000000, 0);
    if (b - a != 17000000 || d - b != 17000000 || e - d < 16999990 || e - d > 17000010 || g - e != 20000000) { puts("FAIL the clock jumps where the pace changes"); bad = 1; }
    /* the step from turn to turn: whole refreshes, and none where one of the two frames was not paced, or for a turn that did not move */
    if (nvn_lead_step(7, 7 + 4 / 120., 120) != 4 / 120. || nvn_lead_step(7, 7 + 3.7 / 120, 120) != 4 / 120. || nvn_lead_step(7, 7 + 2 / 60., 60) != 2 / 60. ||
        nvn_lead_step(0, 7, 120) != 0 || nvn_lead_step(7, 0, 120) != 0 || nvn_lead_step(7, 7, 120) != 0 || nvn_lead_step(7, 6.9, 120) != 0 || nvn_lead_step(7, 8, 0) != 0) { puts("FAIL the step from turn to turn"); bad = 1; }
    /* the display link found no picture: wait only when one is due at this target, and not for a game that has brought none for long */
    const double T = 1.0 / 120, shown = 50;
    if (nvn_late_take_due(shown + T, shown, 2, T) || !nvn_late_take_due(shown + 2 * T, shown, 2, T) || !nvn_late_take_due(shown + 2 * T - 1e-5, shown, 2, T) ||
        !nvn_late_take_due(shown + 5 * T, shown, 2, T) || nvn_late_take_due(shown + 1, shown, 2, T) || nvn_late_take_due(shown + 2 * T, shown, 0, T)) { puts("FAIL the wait for a late picture"); bad = 1; }
    /* the refreshes a callback counts: one, or those that went by while the last callback waited; a pause is not made up for */
    if (nvn_link_refreshes(0, 50, 120) != 1 || nvn_link_refreshes(50, 50 + T, 120) != 1 || nvn_link_refreshes(50, 50 + 1.2 * T, 120) != 1 || nvn_link_refreshes(50, 50 + 2 * T, 120) != 2 ||
        nvn_link_refreshes(50, 50 + 3.02 * T, 120) != 3 || nvn_link_refreshes(50, 51, 120) != 1 || nvn_link_refreshes(50, 50 - T, 120) != 1 || nvn_link_refreshes(50, 50 + T, 0) != 1) { puts("FAIL the refreshes of a callback"); bad = 1; }
    /* the pictures before a frame: each counts once, from its present call until the display takes it or its present left it out,
       in whichever order the game, the presenting thread and the display get there */
    enum { M = 20000 }; static char gone[M]; uint64_t called = 0, ran = 0, queued = 0, in = 0, read = 0, taken = 0, low = 0, now_in = 0; int half = 0, left = 0; srand(7);
    static uint64_t order[M];   /* the pictures in the display's queue */
    while (called < M) {
        switch (rand() % 4) {
        case 0: if (called - ran < 4) called++; break;
        case 1: if (called > ran && !half) { half = 1; left = rand() % 8 == 0; if (!left) order[queued++] = ran; } break;   /* a present queues its picture or leaves it out ... */
        case 2: if (half) { if (left) gone[ran] = 1; ran++; in = queued; half = 0; } break;                                  /* ... and is counted a moment later */
        default: if (read < queued) { gone[order[read++]] = 1; taken++; } break;
        }
        while (low < called && gone[low]) low++;
        uint64_t want = 0; for (uint64_t p = low; p < called; p++) want += !gone[p];
        if (nvn_lead_before(called, ran, in, read) != want) { printf("FAIL %llu pictures before a frame, counted %llu\n", (unsigned long long)want, (unsigned long long)nvn_lead_before(called, ran, in, read)); bad = 1; break; }
        now_in += nvn_lead_before(called, ran, queued, read) != want;
    }
    if (!bad && (!now_in || !taken)) { puts("FAIL the queue as it is now counts right too: the case proves nothing"); bad = 1; }
    return bad;
}
