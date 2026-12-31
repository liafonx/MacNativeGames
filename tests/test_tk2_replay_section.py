"""Tears of the Kingdom NS2: what the game's threads do while the queue-order thread replays a frame (hle_nvn.c, nvn_queue_order.inc).

The replay section is held for a whole frame there. A thread of the game that has it must not wait for a virtual core: the
picture waits with it. And the end of a memory pool must not wait for the section: the game ends 10 to 20 pools in a frame."""
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
HLE = ROOT / 'games/totk/third_party/d2r_gfx/gfx/nvn/hle_nvn.c'
QUEUE = ROOT / 'shared/third_party/d2r_gfx/gfx/nvn/nvn_queue_order.inc'

STUBS = r'''
#include <assert.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#define GAME_TOTK2 1
static pthread_mutex_t g_sync_replay_mu = PTHREAD_RECURSIVE_MUTEX_INITIALIZER;
static _Atomic(uintptr_t) owner; static int depth;          /* who has the section */
static _Thread_local int core = 1; static _Thread_local int aways, backs;
static int async_replay(void) { return 0; }
static void x_drain(void) {}
static void mtl_take_submit_thread(void) {}
static void replay_owner_in(void) { if (!depth++) atomic_store(&owner, (uintptr_t)pthread_self()); }
static void replay_owner_out(void) { if (!--depth) atomic_store(&owner, 0); }
static int mine(void) { return atomic_load(&owner) == (uintptr_t)pthread_self(); }
static int runtime_core_away(void) { int had = core; core = 0; aways += had; return had; }
static void runtime_core_back(int *away) { if (!*away) return; assert(!mine()); core = 1; *away = 0; backs++; }   /* never inside the section */
'''

POOLS = r'''
static void die(const char *s) { fprintf(stderr, "%s\n", s); abort(); }
typedef struct { uintptr_t lo, hi; void *buf; int res; } mtl_pool_gone;
#define SLOTS 64
#define SIZE 0x4000u
static uint8_t memory[SLOTS * SIZE];
static _Atomic int published[SLOTS], leftovers[SLOTS], tracked[SLOTS];   /* of the pool at that place */
static _Atomic int drops;
static int listed(uintptr_t lo), queued_ends;
static int at_once = 1;   /* a pool may leave the lookups in the middle of a frame */
static int slot_of(const uint8_t *mem) { return (int)((size_t)(mem - memory) / SIZE); }
static void nvn_dirty_remove_range(const void *mem) { assert(atomic_exchange(&tracked[slot_of(mem)], 0) == 1); }
static int mtl_pool_unpublish(const void *mem, mtl_pool_gone *g) {
    assert(at_once || mine());
    int s = slot_of(mem); if (!atomic_exchange(&published[s], 0)) return 0;
    *g = (mtl_pool_gone){(uintptr_t)mem, (uintptr_t)mem + SIZE, NULL, 1}; return 1;
}
static void mtl_pool_drop(const mtl_pool_gone *g) {   /* in the section, once for each pool, before the next pool there */
    assert(mine()); int s = slot_of((const uint8_t *)g->lo);
    assert(!queued_ends || listed(g->lo));   /* a new pool there still finds it in the list, and waits */
    assert(atomic_exchange(&leftovers[s], 0) == 1 && !atomic_load(&published[s])); atomic_fetch_add(&drops, 1);
}
static void mtl_pool_del(const void *mem) { mtl_pool_gone g; if (mtl_pool_unpublish(mem, &g)) mtl_pool_drop(&g); }   /* the end as before: both in the section */
static pthread_mutex_t g_qo_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_qo_seq, replayed;      /* under g_qo_mu */
static uint64_t qo_replayed_locked(void) { return replayed; }
static int queued = 1;
static int qo_replay_async(void) { return queued; }
'''

MAIN = r'''
static int listed(uintptr_t lo) {
    pthread_mutex_lock(&g_qo_mu); int n = 0; for (size_t i = 0; i < g_qo_npoolend; i++) n += g_qo_poolend[i].pool.lo == lo; pthread_mutex_unlock(&g_qo_mu); return n;
}
static void pool_new(int s) {
    const uint8_t *mem = memory + (size_t)s * SIZE;
    qo_poolend_settle(mem, SIZE);
    assert(!atomic_exchange(&leftovers[s], 1) && !atomic_exchange(&published[s], 1) && !atomic_exchange(&tracked[s], 1));
}
static void submit(void) { pthread_mutex_lock(&g_qo_mu); g_qo_seq++; pthread_mutex_unlock(&g_qo_mu); }
static int replay_one(void) {   /* the queue-order thread's turn */
    pthread_mutex_lock(&g_qo_mu); int some = replayed < g_qo_seq; pthread_mutex_unlock(&g_qo_mu);
    if (!some) return 0;
    replay_enter(); usleep(200);
    pthread_mutex_lock(&g_qo_mu); replayed++; pthread_mutex_unlock(&g_qo_mu);
    if (g_qo_npoolend) qo_poolend_run(0, 0);
    replay_leave(); return 1;
}
static _Atomic int stop;
static void *worker(void *a) { (void)a; core = 0; while (!stop || g_qo_npoolend) if (!replay_one()) { usleep(50); if (stop) submit(); } return NULL; }
static void *game(void *a) {
    int base = (int)(intptr_t)a; unsigned r = (unsigned)base * 7919u + 1;
    for (int i = 0; i < 4000; i++) {
        int s = base + (int)((r = r * 1103515245u + 12345u) >> 16) % 16;
        if (atomic_load(&published[s])) qo_pool_end(memory + (size_t)s * SIZE); else pool_new(s);
        pthread_mutex_lock(&g_qo_mu); if (g_qo_seq - replayed < 2) g_qo_seq++; pthread_mutex_unlock(&g_qo_mu);   /* one frame is replayed, one waits */
        assert(core == 1);
    }
    assert(aways == backs); return NULL;
}
int main(void) {
    /* the section: the core goes with the outermost entry and comes back after the outermost leave */
    replay_enter(); assert(!core && mine()); replay_enter(); replay_leave(); assert(!core && mine() && aways == 1 && !backs); replay_leave();
    assert(core && !mine() && aways == 1 && backs == 1);
    /* nothing queued: the pool's things go at once */
    pool_new(0); qo_pool_end(memory); assert(drops == 1 && !g_qo_npoolend);
    /* a frame queued: the pool is out of every lookup at once, its things go with the frame */
    pool_new(0); pool_new(1); submit(); int before = aways; qo_pool_end(memory);
    assert(drops == 1 && g_qo_npoolend == 1 && !published[0] && !tracked[0] && leftovers[0] && aways == before);
    submit(); qo_pool_end(memory + SIZE); assert(g_qo_npoolend == 2); queued_ends = 1;
    assert(replay_one() && drops == 2 && !leftovers[0] && leftovers[1]);      /* the second pool ended after the second frame */
    pool_new(2); assert(drops == 2);                                         /* other memory: no wait */
    pool_new(1); assert(drops == 3 && !g_qo_npoolend);                       /* the same memory: the old pool's things go first */
    assert(replay_one() && drops == 3 && leftovers[1] && published[1]);
    /* not queued (one thread replays, or TOTK_POOL_END_QUEUED=0): all of it in the section */
    queued_ends = 0; submit(); queued = 0; at_once = 0; qo_pool_end(memory + SIZE); assert(drops == 4 && !g_qo_npoolend && core); queued = 1; at_once = 1; assert(replay_one());
    pthread_t w, g[3]; pthread_create(&w, NULL, worker, NULL);
    for (int i = 0; i < 3; i++) pthread_create(&g[i], NULL, game, (void *)(intptr_t)(16 * (i + 1)));
    for (int i = 0; i < 3; i++) pthread_join(g[i], NULL);
    stop = 1; pthread_join(w, NULL);
    for (int s = 16; s < SLOTS; s++) assert(leftovers[s] == published[s] && tracked[s] == published[s]);
    printf("%d pools ended\n", drops); return 0;
}
'''


def block(path, start, end):
    text = path.read_text()
    assert text.count(start) == 1, (path.name, start, text.count(start))
    at = text.index(start)
    return text[at:text.index(end, at) + len(end)]


@unittest.skipUnless(sys.platform == 'darwin', 'the runtime is for Apple systems')
class ReplaySection(unittest.TestCase):
    def test_no_core_is_waited_for_inside_and_no_pool_end_waits(self):
        section = block(HLE, '#ifdef GAME_TOTK2\n/* The virtual core comes back only after the section is free again', 'static void replay_leave(void) { if (!async_replay())')
        section = section[:section.rindex('#else')] + '#endif\n'
        pools = block(QUEUE, '#ifdef GAME_TOTK2\n/* The end of a memory pool (nvnMemoryPoolFinalize).', '#endif\n')
        with tempfile.TemporaryDirectory() as tmp:
            source, exe = Path(tmp) / 'section.c', Path(tmp) / 'section'
            source.write_text(STUBS + section + POOLS + pools + MAIN)
            subprocess.run(['xcrun', 'clang', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined', '-fno-sanitize-recover=all',
                            str(source), '-o', str(exe)], check=True)
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_wiring(self):
        hle, queue = HLE.read_text(), QUEUE.read_text()
        # a new pool settles the old ones over its memory before it is registered
        start = hle[hle.index('NVN(nvnMemoryPoolInitialize,'):]
        self.assertLess(start.index('qo_poolend_settle(o->mem, o->size);'), start.index('mtl_pool_add(o->mem, o->size);'))
        # the thread that replays runs the due ends inside the section
        self.assertRegex(queue, re.compile(r'replay_enter\(\); int r = qo_pump_n\(1\);[^}]*?qo_poolend_run\(0, 0\);\n#endif\n\s*replay_leave\(\);'))


if __name__ == '__main__':
    unittest.main()
