/* The scheduler lock G of threads.c and the sleep of the game's threads, for Tears of the Kingdom NS2 on the Mac.
   The game's threads take G about 1,400 times a frame, 2,600 times while a new place loads, and wake one another 600 to 1,200
   times. As a pthread mutex with one pthread condition a thread, every fifth thread found G taken and slept about 19 us for
   a hold of one or two: 3 to 11 ms a frame over all threads, and half of the frames that came late (M1 Pro). Here
   - G is an os_unfair_lock; a thread that finds it taken looks again for a moment before it sleeps;
   - a thread sleeps on its own word (thr_t.word), and the wakes of a critical section are sent once G is let go.
   Included by threads.c after G and thr_t; from there on its pthread calls on G and on thr_t.cv come here.
   TOTK_SCHED_LOCK=0: the mutex and the conditions. */
#pragma once
#include <errno.h>
#include <os/lock.h>
#include <os/os_sync_wait_on_address.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>

static int g_sched_fast = 1;
__attribute__((constructor)) static void sched_fast_init(void) { const char *e = getenv("TOTK_SCHED_LOCK"); if (e && !strcmp(e, "0")) g_sched_fast = 0; }

static os_unfair_lock g_sched = OS_UNFAIR_LOCK_INIT;
enum { SCHED_LOOKS = 40, SCHED_WAKES = 16 };
static _Atomic uint32_t *g_sched_wake[SCHED_WAKES];   /* holding G: the words of the threads this critical section wakes */
static unsigned g_sched_nwake;

static void sched_lock(void) {
    if (os_unfair_lock_trylock(&g_sched)) return;
    for (int i = 0; i < SCHED_LOOKS; i++) {   /* a hold lasts about a microsecond, a sleep costs ten and more */
        for (int k = 0; k < 4; k++) __builtin_arm_isb(15);
        if (!__atomic_load_n(&g_sched._os_unfair_lock_opaque, __ATOMIC_RELAXED) && os_unfair_lock_trylock(&g_sched)) return;
    }
    os_unfair_lock_lock_with_flags(&g_sched, OS_UNFAIR_LOCK_FLAG_ADAPTIVE_SPIN);
}
static void sched_send(_Atomic uint32_t *const *word, unsigned n) { for (unsigned i = 0; i < n; i++) os_sync_wake_by_address_any(word[i], sizeof **word, OS_SYNC_WAKE_BY_ADDRESS_NONE); }
static void sched_unlock(void) {
    _Atomic uint32_t *word[SCHED_WAKES]; const unsigned n = g_sched_nwake;
    for (unsigned i = 0; i < n; i++) word[i] = g_sched_wake[i];
    g_sched_nwake = 0; os_unfair_lock_unlock(&g_sched);
    sched_send(word, n);   /* only addresses: a thread that ended meanwhile has no waiter there */
}
/* Holding G: the thread that sleeps on this word wakes when the critical section ends. */
static void sched_signal(_Atomic uint32_t *word) {
    atomic_fetch_add_explicit(word, 1, memory_order_release);
    if (g_sched_nwake == SCHED_WAKES) { sched_send(g_sched_wake, SCHED_WAKES); g_sched_nwake = 0; }
    g_sched_wake[g_sched_nwake++] = word;
}
/* Holding G: lets it go, sleeps until a signal, ns nanoseconds (0: no limit) or a wake without cause, and takes G again. */
static int sched_sleep(_Atomic uint32_t *word, uint64_t ns) {
    const uint32_t seen = atomic_load_explicit(word, memory_order_relaxed);
    sched_unlock();
    const int r = ns ? os_sync_wait_on_address_with_timeout(word, seen, sizeof *word, OS_SYNC_WAIT_ON_ADDRESS_NONE, OS_CLOCK_MACH_ABSOLUTE_TIME, ns)
                     : os_sync_wait_on_address(word, seen, sizeof *word, OS_SYNC_WAIT_ON_ADDRESS_NONE);
    const int late = r < 0 && errno == ETIMEDOUT;
    sched_lock();
    return late ? ETIMEDOUT : 0;
}
static int sched_sleep_until(_Atomic uint32_t *word, const struct timespec *end) {   /* end: CLOCK_REALTIME, as pthread_cond_timedwait */
    struct timespec now; clock_gettime(CLOCK_REALTIME, &now);
    const int64_t ns = (int64_t)(end->tv_sec - now.tv_sec) * 1000000000ll + (end->tv_nsec - now.tv_nsec);
    return ns > 0 ? sched_sleep(word, (uint64_t)ns) : ETIMEDOUT;
}

/* The calls of threads.c. Every mutex other than G is untouched. */
static _Atomic uint32_t *sched_word(pthread_cond_t *cv) { return &((thr_t *)(void *)((char *)cv - offsetof(thr_t, cv)))->word; }
static int g_lock(pthread_mutex_t *m) { if (m != &G || !g_sched_fast) return pthread_mutex_lock(m); sched_lock(); return 0; }
static int g_trylock(pthread_mutex_t *m) { return m != &G || !g_sched_fast ? pthread_mutex_trylock(m) : os_unfair_lock_trylock(&g_sched) ? 0 : EBUSY; }
static int g_unlock(pthread_mutex_t *m) { if (m != &G || !g_sched_fast) return pthread_mutex_unlock(m); sched_unlock(); return 0; }
static int g_signal(pthread_cond_t *cv) { if (!g_sched_fast) return pthread_cond_signal(cv); sched_signal(sched_word(cv)); return 0; }
static int g_wait_on(pthread_cond_t *cv) { return g_sched_fast ? sched_sleep(sched_word(cv), 0) : pthread_cond_wait(cv, &G); }
static int g_wait_until(pthread_cond_t *cv, const struct timespec *end) { return g_sched_fast ? sched_sleep_until(sched_word(cv), end) : pthread_cond_timedwait(cv, &G, end); }
static int g_wait_for(pthread_cond_t *cv, const struct timespec *span) {
    return g_sched_fast ? sched_sleep(sched_word(cv), (uint64_t)span->tv_sec * 1000000000ull + (uint64_t)span->tv_nsec) : pthread_cond_timedwait_relative_np(cv, &G, span);
}
#define pthread_mutex_lock(m) g_lock(m)
#define pthread_mutex_trylock(m) g_trylock(m)
#define pthread_mutex_unlock(m) g_unlock(m)
#define pthread_cond_signal(cv) g_signal(cv)
#define pthread_cond_wait(cv, m) g_wait_on(cv)
#define pthread_cond_timedwait(cv, m, end) g_wait_until(cv, end)
#define pthread_cond_timedwait_relative_np(cv, m, span) g_wait_for(cv, span)
