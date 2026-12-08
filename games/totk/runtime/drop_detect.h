/* Fps-drop detector of the drop recorder (drop_recorder.c): one call per finished wall second, pure C so that
   tests/test_drop_detect.c runs it.

   A second is eligible when the game draws a world (median draws per frame >= draws_min) and is not held (the port holds
   it to a set rate, the window is not active, or the recorder missed the second). A second without frames (a stall)
   takes the draw test of the second before.
   The base is the median fps of the last DD_BASE_N eligible seconds that were neither low nor in a drop (none before
   DD_BASE_MIN such seconds). A low second is eligible, below low_frac x base and below cap; a stall second is low.
   A drop starts at the first of DD_LOW_RUN low seconds in a row and ends after DD_END_RUN seconds that are not low. */
#pragma once
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

enum { DD_BASE_N = 60, DD_BASE_MIN = 20, DD_LOW_RUN = 3, DD_END_RUN = 3 };
enum { DD_NONE, DD_START, DD_GROW, DD_END };

typedef struct {
    double fps;     /* frames presented in the second; 0 = stall */
    double draws;   /* median draws per frame (not read for a stall second) */
    int held;       /* not judged: a set rate, an inactive window or a missed second */
} dd_sec;

typedef struct {
    double low_frac, cap, draws_min;
    double base[DD_BASE_N]; int base_n, base_i;
    int prev_drawn, low_run, ok_run, in_drop;
    int64_t first, last, grow_from;   /* the drop's first and last low second; DD_GROW: the first second it added */
    double drop_base;                 /* the base when the drop started */
} dd_state;

static inline void dd_init(dd_state *s, double low_frac, double cap, double draws_min) {
    memset(s, 0, sizeof *s); s->low_frac = low_frac; s->cap = cap; s->draws_min = draws_min;
}

static inline int dd_cmp_(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return (x > y) - (x < y); }

static inline double dd_base(const dd_state *s) {   /* 0 = no base yet */
    if (s->base_n < DD_BASE_MIN) return 0;
    double v[DD_BASE_N]; memcpy(v, s->base, sizeof(double) * (size_t)s->base_n);
    qsort(v, (size_t)s->base_n, sizeof *v, dd_cmp_);
    return s->base_n % 2 ? v[s->base_n / 2] : (v[s->base_n / 2 - 1] + v[s->base_n / 2]) / 2;
}

/* Second t (t increases by one each call). DD_START: a drop began; its seconds are first..t. DD_GROW: seconds
   grow_from..t joined the drop (non-low seconds between low ones included). DD_END: the drop first..last ended. */
static inline int dd_step(dd_state *s, int64_t t, const dd_sec *x, int *eligible, int *low) {
    int stall = !(x->fps > 0);
    int drawn = stall ? s->prev_drawn : x->draws >= s->draws_min;
    if (!stall) s->prev_drawn = drawn;
    int elig = drawn && !x->held;
    double base = dd_base(s);
    int lo = elig && base > 0 && (stall || (x->fps < s->low_frac * base && x->fps < s->cap));
    if (eligible) *eligible = elig;
    if (low) *low = lo;
    if (s->in_drop) {
        if (lo) { s->ok_run = 0; s->grow_from = s->last + 1; s->last = t; return DD_GROW; }
        if (++s->ok_run < DD_END_RUN) return DD_NONE;
        s->in_drop = 0; s->ok_run = 0; s->low_run = 0; return DD_END;
    }
    if (lo) {
        if (++s->low_run < DD_LOW_RUN) return DD_NONE;
        s->in_drop = 1; s->low_run = 0; s->ok_run = 0; s->first = t - (DD_LOW_RUN - 1); s->last = t; s->drop_base = base;
        return DD_START;
    }
    s->low_run = 0;
    if (elig) { s->base[s->base_i] = x->fps; s->base_i = (s->base_i + 1) % DD_BASE_N; if (s->base_n < DD_BASE_N) s->base_n++; }
    return DD_NONE;
}
