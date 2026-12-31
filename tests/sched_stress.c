/* sched_stress.c: the scheduler of threads.c under load, on virtual cores with preemption. Threads take random mutexes, wait on
   conditions with and without a time limit, on addresses, events and one another, sleep, yield, change their priority and
   run long enough to be preempted. Checked: one owner a mutex, no lost wake (two pairs of threads hand tokens through a ring
   and wait without a time limit), the scheduler's own lists at any moment, and that every thread keeps going and ends.
   sched_stress <seconds> <threads>. tests/test_sched_lock.py builds it on Tears of the Kingdom NS2's scheduler. */
#include THREADS
#include <mach/mach_time.h>
#include <sys/mman.h>
#define GUEST __attribute__((section("__TEXT,__guest,regular,pure_instructions"), noinline))
extern const char guest_a __asm("section$start$__TEXT$__guest"), guest_b __asm("section$end$__TEXT$__guest");
int runtime_guest_code_pc(uint64_t pc) { return pc >= (uintptr_t)&guest_a && pc < (uintptr_t)&guest_b; }
uint64_t runtime_hle_tsd_off; pthread_key_t runtime_keys[8]; static pthread_key_t slot_key;
void guest_thread_init(void) { pthread_setspecific(runtime_keys[2], calloc(1, 0x200)); }
_Noreturn void runtime_fail(const char *m) { fprintf(stderr, "FAIL %s\n", m); abort(); }
int runtime_npdm_main_priority(void) { return 44; }
int runtime_npdm_default_core(void) { return 0; }
static uint64_t now(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW); }
uint64_t runtime_now_ns(void) { return now(); }
static void need(int ok, const char *what) { if (!ok) runtime_fail(what); }

/* A system call from game code: the host slot is 0 meanwhile, as at the real gates. */
static __attribute__((noinline)) void kernel(int id, uint64_t *r) {
    pthread_setspecific(slot_key, NULL); runtime_core_checkpoint();
    need(svc_thread(id, r) == 1, "a service");
    runtime_core_checkpoint(); pthread_setspecific(slot_key, (void *)1);
}
enum { START = 9, EXIT = 0x0A, SLEEP = 0x0B, PRIORITY = 0x0D, CORE = 0x0F, SIGNAL_EVENT = 0x11, CLOSE = 0x16, RESET = 0x17, WAIT = 0x18,
       LOCK = 0x1A, UNLOCK = 0x1B, WAIT_KEY = 0x1C, SIGNAL_KEY = 0x1D, WAIT_ADDRESS = 0x34, SIGNAL_ADDRESS = 0x35, NEW_EVENT = 0x45 };
static const uint64_t FOREVER = (uint64_t)-1ll;

/* The SDK's mutex and condition. */
#define HAS_WAITERS 0x40000000u
GUEST static void lock(_Atomic uint32_t *m, uint32_t me) {
    for (;;) {
        uint32_t v = 0;
        if (atomic_compare_exchange_strong(m, &v, me) || (v & ~HAS_WAITERS) == me) return;
        if (!(v & HAS_WAITERS) && !atomic_compare_exchange_strong(m, &v, v | HAS_WAITERS)) continue;
        uint64_t r[31] = {v & ~HAS_WAITERS, (uintptr_t)m, me}; kernel(LOCK, r);
        if ((atomic_load(m) & ~HAS_WAITERS) == me) return;
    }
}
GUEST static void unlock(_Atomic uint32_t *m, uint32_t me) {
    uint32_t v = me;
    if (!atomic_compare_exchange_strong(m, &v, 0)) { uint64_t r[31] = {(uintptr_t)m}; kernel(UNLOCK, r); }
}
GUEST static void cv_wait(_Atomic uint32_t *key, _Atomic uint32_t *m, uint32_t me, uint64_t ns) {
    uint64_t r[31] = {(uintptr_t)m, (uintptr_t)key, me, ns}; kernel(WAIT_KEY, r);
    if (r[0] || (atomic_load(m) & ~HAS_WAITERS) != me) lock(m, me);
}
GUEST static void cv_signal(_Atomic uint32_t *key, int64_t n) { if (atomic_load(key)) { uint64_t r[31] = {(uintptr_t)key, (uint64_t)n}; kernel(SIGNAL_KEY, r); } }
GUEST static void spin(uint64_t ns) { const uint64_t t = mach_absolute_time(), n = ns * 24 / 1000; while (mach_absolute_time() - t < n) __builtin_arm_isb(15); }
static uint32_t rnd(uint32_t *s) { *s ^= *s << 13; *s ^= *s >> 17; *s ^= *s << 5; return *s; }

static _Atomic uint64_t g_ops; static _Atomic int g_stop, g_live;
static uint32_t make_thread(void (*fn)(uint64_t), uint64_t arg, int prio, int core) {
    uint8_t *stack = mmap(NULL, 1 << 20, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    uint64_t r[31] = {0, (uintptr_t)fn, arg, (uintptr_t)stack + (1 << 20), (uint64_t)prio, (uint64_t)(int64_t)core};
    kernel(8, r); need(!r[0], "a new thread");
    const uint32_t h = (uint32_t)r[1]; r[0] = h; kernel(START, r); need(!r[0], "a thread's start");
    return h;
}
static void leave(void) { atomic_fetch_sub(&g_live, 1); uint64_t r[31] = {0}; kernel(EXIT, r); }

enum { MUTEXES = 5, RING = 8 };
static _Atomic uint32_t mtx[MUTEXES], cnd[MUTEXES], owner[MUTEXES], gate, ring_m, ring_put, ring_get;
static uint32_t ring_n, event_w[4], event_r[4]; static uint64_t ring_out; static _Atomic int64_t tokens; static _Atomic int producers_left;
GUEST static void owned(int i, uint32_t me, uint32_t *s) {
    need(!atomic_exchange(&owner[i], me), "two owners of a mutex");
    if (rnd(s) % 4 == 0) spin(rnd(s) % 3000);
    need(atomic_exchange(&owner[i], 0) == me, "the owner of a mutex changed");
}
GUEST static void anything(uint64_t arg) {
    uint32_t s = (uint32_t)arg * 2654435761u | 1; const uint32_t me = runtime_thread_current_handle();
    pthread_setspecific(slot_key, (void *)1);
    if (arg % 3 == 0) { uint64_t r[31] = {me, FOREVER, rnd(&s) % 63 + 1}; kernel(CORE, r); }
    while (!atomic_load(&g_stop)) {
        const uint32_t k = rnd(&s) % 100; const int i = (int)(rnd(&s) % MUTEXES);
        if (k < 40) { lock(&mtx[i], me); owned(i, me, &s); unlock(&mtx[i], me); }
        else if (k < 50) { lock(&mtx[i], me); owned(i, me, &s); cv_wait(&cnd[i], &mtx[i], me, 1000 + rnd(&s) % 1500000); owned(i, me, &s); unlock(&mtx[i], me); }
        else if (k < 58) cv_signal(&cnd[i], rnd(&s) % 2 ? 1 : -1);
        else if (k < 66) {   /* a gate: wait while it stands at the value read, 2 ms at most; or move it on and wake everyone */
            const uint32_t v = atomic_load(&gate);
            if (rnd(&s) % 2) { uint64_t r[31] = {(uintptr_t)&gate, 2, v, 2000000}; kernel(WAIT_ADDRESS, r); }
            else { uint64_t r[31] = {(uintptr_t)&gate, 1, v, FOREVER}; kernel(SIGNAL_ADDRESS, r); }
        }
        else if (k < 72) { uint64_t r[31] = {event_w[i % 4]}; kernel(SIGNAL_EVENT, r); }
        else if (k < 78) {
            uint32_t h[2] = {event_r[i % 4], event_r[(i + 1) % 4]}; uint64_t r[31] = {0, (uintptr_t)h, 2, 300000}; kernel(WAIT, r);
            if (!r[0]) { uint64_t q[31] = {h[r[1]]}; kernel(RESET, q); }
        }
        else if (k < 84) { uint64_t r[31] = {rnd(&s) % 3 ? 0 : FOREVER}; kernel(SLEEP, r); }   /* the two yields */
        else if (k < 88) { uint64_t r[31] = {1000 + rnd(&s) % 60000}; kernel(SLEEP, r); }
        else if (k < 94) spin(20000 + rnd(&s) % 400000);   /* long enough to be preempted */
        else { uint64_t r[31] = {me, 30 + rnd(&s) % 28}; kernel(PRIORITY, r); }
        atomic_fetch_add(&g_ops, 1);
    }
    leave();
}
/* No time limit in these two: one lost wake stops them. */
GUEST static void producer(uint64_t n) {
    const uint32_t me = runtime_thread_current_handle(); pthread_setspecific(slot_key, (void *)1);
    for (uint64_t i = 1; !atomic_load(&g_stop); i++) {
        lock(&ring_m, me); while (ring_n == RING) cv_wait(&ring_put, &ring_m, me, FOREVER);
        ring_n++; tokens++; cv_signal(&ring_get, 1); unlock(&ring_m, me);
        atomic_fetch_add(&g_ops, 1); if (i % 64 == n) spin(30000);
    }
    lock(&ring_m, me); if (atomic_fetch_sub(&producers_left, 1) == 1) cv_signal(&ring_get, -1); unlock(&ring_m, me);
    leave();
}
GUEST static void consumer(uint64_t n) {
    const uint32_t me = runtime_thread_current_handle(); pthread_setspecific(slot_key, (void *)1);
    for (uint64_t i = 0;; i++) {
        lock(&ring_m, me); while (!ring_n && atomic_load(&producers_left)) cv_wait(&ring_get, &ring_m, me, FOREVER);
        if (!ring_n) { unlock(&ring_m, me); break; }
        ring_n--; ring_out++; tokens--; cv_signal(&ring_put, 1); unlock(&ring_m, me);
        atomic_fetch_add(&g_ops, 1); if (i % 48 == n) spin(20000);
    }
    leave();
}
GUEST static void short_life(uint64_t a) { pthread_setspecific(slot_key, (void *)1); spin(1000 + a % 7000); atomic_fetch_add(&g_ops, 1); leave(); }

static uint64_t g_checks;
static void lists_right(void) {   /* the scheduler's own state, at any moment */
    pthread_mutex_lock(&G); g_checks++;
    int on_mutex = 0;
    for (thr_t *t = g_wait; t; t = t->next) { on_mutex += t->wkind == 1; need(t->wkind != 0, "a thread in the wait list without a reason"); }
    for (int c = 0; c < NCORE; c++) if (g_core_owner[c]) need(g_core_owner[c]->cur_core == c, "a core and its owner disagree");
    for (thr_t *t = g_all; t; t = t->all) if (t->cur_core >= 0) need(g_core_owner[t->cur_core] == t, "a thread holds a core it does not own");
    for (thr_t *w = g_core_wait; w; w = w->cnext) need(w->cur_core < 0, "a thread waits for a core and has one");
#ifdef SCHED_FAST
    need((int)g_mutex_waits == on_mutex, "the count of the threads blocked on a mutex");
#endif
    pthread_mutex_unlock(&G);
}
static void *watch(void *seconds) {
    const uint64_t end = now() + (uint64_t)(uintptr_t)seconds * 1000000000ull; uint64_t last = 0, since = now();
    while (now() < end) {
        lists_right(); usleep(700);
        const uint64_t n = atomic_load(&g_ops); if (n - last > 200) { last = n; since = now(); }
        need(now() - since < 10000000000ull, "no thread gets on");
    }
    atomic_store(&g_stop, 1);
    for (const uint64_t t = now(); atomic_load(&g_live); usleep(1000)) need(now() - t < 10000000000ull, "a thread never ended");
    return NULL;
}
GUEST static void stress(int seconds, int threads) {
    pthread_t w; uint32_t h[64]; int n = 0; uint64_t r[31] = {0};
    for (int i = 0; i < 4; i++) { kernel(NEW_EVENT, r); need(!r[0], "an event"); event_w[i] = (uint32_t)r[1]; event_r[i] = (uint32_t)r[2]; }
    atomic_store(&g_live, threads + 4); atomic_store(&producers_left, 2);
    for (int i = 0; i < threads; i++) h[n++] = make_thread(anything, (uint64_t)i + 1, 30 + i * 7 % 28, i % 4 == 1 ? i % 6 : -2);
    for (int i = 0; i < 2; i++) { h[n++] = make_thread(producer, (uint64_t)i, 44, -2); h[n++] = make_thread(consumer, (uint64_t)i, 43 + i, -2); }
    pthread_create(&w, NULL, watch, (void *)(uintptr_t)seconds);
    for (uint32_t i = 0; !atomic_load(&g_stop); i++) {
        atomic_fetch_add(&g_live, 1); uint32_t t = make_thread(short_life, i, 40, -2);
        uint64_t q[31] = {0, (uintptr_t)&t, 1, FOREVER}; kernel(WAIT, q); need(!q[0], "the end of a short thread");
        q[0] = t; kernel(CLOSE, q); uint64_t z[31] = {500000}; kernel(SLEEP, z);
    }
    for (int i = 0; i < n; i++) { uint64_t q[31] = {0, (uintptr_t)&h[i], 1, FOREVER}; kernel(WAIT, q); need(!q[0], "the end of a thread"); }
    pthread_setspecific(slot_key, NULL); pthread_join(w, NULL); lists_right();
    need(tokens == (int64_t)ring_n, "tokens of the ring");
    printf("scheduler ok: %llu operations, %llu checks of its lists, %llu tokens through the ring\n", atomic_load(&g_ops), g_checks, ring_out);
}
int main(int n, char **v) {
    if (n < 3 || atoi(v[2]) > 56) return 2;
    for (int i = 0; i < 8; i++) pthread_key_create(&runtime_keys[i], NULL);
    pthread_key_create(&slot_key, NULL); runtime_hle_tsd_off = slot_key * 8;
    svc_thread_main_init(); guest_thread_init(); pthread_setspecific(slot_key, (void *)1);
    stress(atoi(v[1]), atoi(v[2]));
    return 0;
}
