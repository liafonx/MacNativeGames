"""Memory of Tears of the Kingdom NS2 Edition (GAME_TOTK2).

- Application pool: the Switch 2's 9 GiB game budget; the other Switch 2 games keep 10 GiB and the Switch 1 games their
  own pool (games/totk/runtime/services.c, APP_POOL_DEFAULT). The game asks for the whole pool as its heap, so the pool
  caps how much of it the game can touch in long play. The heap size is stored atomically: the drop recorder's heap row
  reads it on its own thread (runtime_guest_regions).
- Pipeline archives: the start-up warm-up keeps every archive file it opens; when it ends, par_close_all closes them all
  and starts the open-file limit (totk_pipeline_archive.h). The packaging tool keeps its files.
- Memory governor (totk_mem_gov.h, nvn_mtl.m, GAME_TOTK2 on the Mac only): the level controller runs in tests/test_mem_gov.c;
  the source checks below pin where each cache trim takes its level.
- Storage budget (totk_stor_budget.h, nvn_mtl.m stor_budget_pass, GAME_TOTK2 on the Mac only): render-target storage nobody
  holds over TOTK_STOR_IDLE_MB goes early when newer held layouts cover its guest range; the picker runs in
  tests/test_stor_budget.c, and the age rule of every build stays as it was."""
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SERVICES = ROOT / 'games/totk/runtime/services.c'
NVN = ROOT / 'games/totk/third_party/d2r_gfx/gfx/nvn'


def pool_block():
    text = SERVICES.read_text()
    start = text.index('#ifdef GAME_NS2\n/* The Switch 2 leaves a game')
    end = text.index('#define APP_POOL_DEFAULT (dram_8gb()', start)
    end = text.index('#endif', end) + len('#endif')
    return text[start:end]


def pool_for(*defines):
    src = pool_block() + '\npool = APP_POOL_DEFAULT;\n'
    run = subprocess.run(['xcrun', 'clang', '-E', '-P', '-x', 'c', *[f'-D{d}' for d in defines], '-'],
                         input=src, capture_output=True, text=True, check=True)
    return re.search(r'pool = (.*);', run.stdout).group(1)


def body(text, head):
    start = text.index(head)
    return text[start:text.index('\n}\n', start)]


class Tk2Pool(unittest.TestCase):
    def test_each_game_family_gets_its_pool(self):
        self.assertEqual(pool_for('GAME_NS2', 'GAME_TOTK2'), '0x240000000ULL')
        self.assertEqual(pool_for('GAME_NS2'), '0x280000000ULL')
        self.assertEqual(pool_for(), '(dram_8gb()?0x1b3400000ULL:0xcd500000ULL)')

    def test_the_heap_size_is_published_atomically(self):
        text = SERVICES.read_text()
        self.assertIn('__atomic_store_n(&heap_size,size,__ATOMIC_RELAXED);', text)
        self.assertNotIn(';heap_size=size;', text)
        self.assertIn('size[0]=heap?__atomic_load_n(&heap_size,__ATOMIC_RELAXED):0;', text)


class Tk2ArchiveClose(unittest.TestCase):
    def test_the_limit_starts_when_the_warm_up_files_close(self):
        par = (NVN / 'totk_pipeline_archive.h').read_text()
        note = body(par, 'static void par_open_note(NSString *name) {')
        self.assertTrue(note.split('\n', 1)[1].startswith('#if defined(GAME_TOTK2) || defined(GAME_BOTW2)\n    if (!g_par_lru_live) return;\n#endif\n'), note)
        close = body(par, 'static void par_close_all(const char *why) {')
        self.assertIn('if (par_close_off()) return;', close)
        # only the first call closes the files; later ones find the limit running
        self.assertIn('if (g_par_lru_live) { pthread_mutex_unlock(&g_par_mu); return; }', close)
        locked = close[close.index('pthread_mutex_lock(&g_par_mu);'):close.rindex('pthread_mutex_unlock(&g_par_mu);')]
        self.assertIn('g_par_open = [NSMutableDictionary dictionary];', locked)
        self.assertIn('g_par_lru_live = 1;', locked)
        # the old archives are released after the unlock
        self.assertGreater(close.index('old = nil;'), close.rindex('pthread_mutex_unlock(&g_par_mu);'))
        before = par[:par.index('static void par_close_all(')]
        last_directive = [l for l in before.splitlines() if l.startswith('#')][-1]
        self.assertEqual(last_directive, '#if defined(GAME_TOTK2) || defined(GAME_BOTW2)')

    def test_the_warm_up_and_the_start_up_fill_close_their_files(self):
        mtl = (NVN / 'nvn_mtl.m').read_text()
        for why in ('预热结束', '填充完成', '没有预热'):
            self.assertEqual(mtl.count(f'par_close_all("{why}")'), 1, why)
            before = mtl[:mtl.index(f'par_close_all("{why}")')]
            self.assertEqual([l for l in before.splitlines() if l.startswith('#')][-1], '#if defined(GAME_TOTK2) || defined(GAME_BOTW2)', why)
            self.assertIn(f'if (!g_compute_archive_tool) par_close_all("{why}");', mtl)
        start = body(mtl, 'static void warm_start(void) {')
        self.assertLess(start.index('par_close_all("没有预热")'), start.index('warm_light();'))
        worker = body(mtl, 'static void warm_worker(')
        self.assertLess(worker.index('par_close_all("预热结束")'), worker.index('atomic_store(&g_warm_running, 0);'))


class StorageAge(unittest.TestCase):
    def test_the_storage_memory_row_ends_with_the_acquisition_age(self):
        report = body((NVN / 'nvn_mtl.m').read_text(), 'static void stor_memory_report(uint64_t frame) {')
        row_end = report[report.index('id<MTLHeap> heap = texture.heap;'):]
        self.assertIn('"\\t%llu\\t%llu\\t%llu\\t%llu\\n"', row_end)
        self.assertIn('(unsigned long long)(g_stor_acq_seq - e->acq));', row_end)


class StorageBudget(unittest.TestCase):
    src = (NVN / 'nvn_mtl.m').read_text()
    age = '!e->nser && fence > e->idle_fence + STOR_IDLE_SUBMITS'

    def test_the_picker(self):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 'stor_budget'
            subprocess.run(['xcrun', 'clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined',
                            '-fno-sanitize-recover=all', str(ROOT / 'tests/test_stor_budget.c'), '-o', str(exe)], check=True)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn('stor_budget: ok', run.stdout)

    def test_only_the_tk2_mac_build_has_the_budget(self):
        self.assertIn('#define STOR_IDLE_SUBMITS 600\n#if defined(GAME_TOTK2) && !TARGET_OS_IPHONE\n#define STOR_BUDGET 1', self.src)
        self.assertIn('#else\n#define STOR_BUDGET 0\n#endif\n', self.src)
        sweep = body(self.src, 'static void stor_sweep(uint64_t fence) {')
        other = sweep[sweep.index('#else\n'):sweep.index('#endif\n')]   # every other build: the age rule only, as before
        self.assertIn('stor_collect_drop(^int(const stor_ent *e) { return ' + self.age + '; }, &g_stor_swept);', other)
        self.assertEqual(sweep.count(self.age), 3)   # both age passes keep their predicate
        self.assertTrue(sweep.rstrip().endswith('#if STOR_BUDGET\n    stor_budget_pass(fence, idle);\n#endif'))
        for head in ('static void stor_budget_pass(', 'static void stor_gone_note(', 'static void stor_gone_remade(', 'static void stor_gone_drop_range('):
            start = self.src.index(head)
            self.assertEqual(self.src.rindex('#if STOR_BUDGET\n', 0, start) > self.src.rindex('#endif', 0, start), True, head)

    def test_the_pass_drops_through_the_age_rules_drop(self):
        p = body(self.src, 'static void stor_budget_pass(uint64_t fence, uint64_t idle) {')
        self.assertIn('fence < last + 8) return;', p)
        self.assertLess(p.index('pthread_mutex_lock(&g_smu);'), p.index('storb_pick('))
        self.assertIn('stor_gone_note(e, fence); stor_drop_locked(e);', p)
        self.assertLess(p.index('stor_drop_locked(e);'), p.rindex('pthread_mutex_unlock(&g_smu);'))
        self.assertIn('int keep = e->resv > 0;', p)
        self.assertIn('{ pthread_mutex_unlock(&g_smu); free(a); free(picks); return; }', p)   # no memory: no stop, the next pass tries again
        self.assertIn('keep = !memcmp(&g_stor_det[d]->k, &e->k, sizeof e->k);', p)   # its detached twin is taken back from it
        self.assertIn('.held = e->nser > 0', p)
        note = body(self.src, 'static void stor_gone_note(const stor_ent *e, uint64_t fence) {')
        self.assertIn('return stor_gone_total(p, fence) > STOR_IDLE_SUBMITS;', note)   # a full key list drops keys past the age window first

    def test_the_entry_size_and_the_hand_out_window(self):
        publish = body(self.src, 'static void stor_publish(const tex_t *t, id<MTLTexture> mt) {')
        self.assertIn('e->bytes = bytes; e->resv = STOR_BUDGET;', publish)
        recreate = body(self.src, 'static id<MTLTexture> stor_recreate(const stor_key *k, id<MTLTexture> expected, MTLTextureUsage usage) {')
        self.assertIn('if (STOR_BUDGET) e->bytes = nt_bytes;', recreate)
        acquire = body(self.src, 'static id<MTLTexture> stor_acquire(const tex_t *t, MTLTextureDescriptor *d) {')
        self.assertLess(acquire.index('stor_det_take_locked(&k, pf)'), acquire.index('if (STOR_BUDGET) e->resv++;'))   # after the take-back
        # every hand-out is counted; each exit that returns nil after it gives it back
        tail = acquire[acquire.index('e->resv++;'):]
        self.assertEqual(tail.count('return nil;'), 3)
        self.assertIn('if (!base) { stor_unreserve(was); return nil; }', tail)
        self.assertIn('stor_unreserve(base); return nil; }', tail)
        self.assertIn('{ stor_unreserve_locked(base); pthread_mutex_unlock(&g_smu); return nil; }', tail)
        ref = body(self.src, 'static void stor_ref_locked(id o, uint64_t serial) {')
        self.assertIn('if (STOR_BUDGET && e->resv > 0) e->resv--;', ref)
        self.assertLess(ref.index('e->resv--;'), ref.index('if (e->ser[i] == serial) return;'))
        self.assertIn('if (e && e->resv > 0) e->resv--;', body(self.src, 'static void stor_unreserve_locked(id o) {'))
        drop = body(self.src, 'static void stor_drop_range(uintptr_t lo, uintptr_t hi) {')
        self.assertIn('stor_gone_drop_range(lo, hi);', drop)


class MemoryGovernor(unittest.TestCase):
    src = (NVN / 'nvn_mtl.m').read_text()

    def test_the_level_controller(self):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 'mem_gov'
            subprocess.run(['xcrun', 'clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined',
                            '-fno-sanitize-recover=all', str(ROOT / 'tests/test_mem_gov.c'), '-o', str(exe)], check=True)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn('mem_gov: ok', run.stdout)

    def test_only_the_tk2_mac_build_has_the_governor(self):
        guard = '#if defined(GAME_TOTK2) && !TARGET_OS_IPHONE\n'
        self.assertIn(guard + '/* Memory governor (Tears of the Kingdom NS2, Mac).', self.src)
        self.assertTrue(self.src.index(guard + '/* Memory governor') < self.src.index('#include "totk_mem_gov.h"'))
        # every other build keeps the old thresholds and has no hook
        other = self.src[self.src.index('#define MG_ALLOC_IDLE() memgov_alloc_idle(g_mg.level)'):]
        other = other[other.index('#else\n'):other.index('#endif\n')]
        self.assertIn('#define MG_ALLOC_IDLE() ALLOC_IDLE_SUBS', other)
        self.assertIn('#define MG_ARENA_IDLE() STOR_IDLE_SUBMITS', other)
        self.assertIn('#define memgov_submit_end() ((void)0)', other)
        start = self.src.index(guard + '/* Memory governor (see g_mg): the recycle pool')
        end = self.src.index('static void memgov_submit_end(void) {')
        for tail in ('static void reup_trim(', 'static uint64_t up_pool_trim(', 'static uint64_t up_alloc_trim('):
            self.assertTrue(start < self.src.index(tail) < end)
        self.assertTrue(self.src[end:].split('\n}\n', 1)[1].startswith('#endif\n'))
        self.assertEqual(self.src.count('DISPATCH_SOURCE_TYPE_MEMORYPRESSURE'), 1)
        self.assertIn('dispatch_queue_create("dm.nvn.memgov"', self.src)   # its own queue, not the Metal feedback queue
        self.assertIn('if (!strcmp(name, "memgov")) {', self.src)

    def test_the_hook_follows_the_copy_sweep(self):
        commit = body(self.src, 'uint64_t mtl_sub_commit(void) {')
        self.assertRegex(commit, r'\n    pkg_evict_sweep\(\);[^\n]*\n    memgov_submit_end\(\);')

    def test_the_pressure_pass_is_decided_before_the_early_return(self):
        sweep = body(self.src, 'static void pkg_evict_sweep(void) {')
        due = sweep.index('memgov_copy_pass(&press_idle)')
        ret = sweep.index('if (!normal_scan && !press_due) return;')
        self.assertLess(due, ret)
        self.assertLess(ret, sweep.index('treg_merge_used_locked();'))
        self.assertNotIn('if (!mode || (g_sub_serial & (every - 1))) return;', sweep)
        # the pressure age applies at candidate selection, after the merge; the restore back-off lengthens both ages
        pick = sweep[sweep.index('treg_merge_used_locked();'):]
        self.assertIn('pk->used + (mode == 3 && evict_backoff_on() ? idle << MIN(pk->restores, 4) : idle) <= g_sub_serial;', pick)
        self.assertIn('press_idle && pk->used + (press_idle << MIN(pk->restores, 4)) <= g_sub_serial;', pick)
        self.assertIn('if (!pk->tex || pk->owned || pk->hashed) continue;', pick)
        self.assertIn('if (!normal_ok && !press_ok) continue;', pick)
        # TOTK_TEX_EVICT=0 also stops the pressure pass
        copy = body(self.src, 'static int memgov_copy_pass(uint64_t *idle) {')
        self.assertIn('memgov_copy_off()', copy)
        self.assertIn('getenv("TOTK_TEX_EVICT")', body(self.src, 'static int memgov_copy_off(void) {'))

    def test_the_trims_pop_only_the_idle_tail_and_keep_their_floors(self):
        pool = body(self.src, 'static uint64_t up_pool_trim(')
        self.assertIn('while (*npool > floor) {', pool)
        self.assertIn('if (atomic_load(&busy[i]) || (mask >> i & 1)) break;', pool)
        self.assertLess(pool.index('res_remove(pool[i])'), pool.index('pool[i] = nil'))
        alloc = body(self.src, 'static uint64_t up_alloc_trim(')
        self.assertIn('while (g_up_alloc_n > 3 && !atomic_load(&g_up_alloc_busy[g_up_alloc_n - 1]))', alloc)
        self.assertNotIn('res_remove', alloc)   # upload allocators are not in the residency set
        end = body(self.src, 'static void memgov_submit_end(void) {')
        self.assertIn('if (!g_up_cb) {', end)
        self.assertIn('up_pool_trim(g_up_pool, g_up_pool_busy, &g_up_pool_n, 2, g_up_batch_pool, &pe)', end)
        self.assertIn('up_pool_trim(g_up_spool, g_up_spool_busy, &g_up_spool_n, 2, g_up_batch_spool, &se)', end)
        self.assertEqual(end.count('res_commit();'), 1)
        self.assertLess(end.index('reup_trim(level, &re, &rq);'), end.index('res_commit();'))   # none inside the pool's locks

    def test_the_recycle_pool_takes_its_locks_in_order(self):
        reup = body(self.src, 'static void reup_trim(')
        self.assertLess(reup.index('pthread_mutex_lock(&g_smu);'), reup.index('os_unfair_lock_lock(&g_reup_lk);'))
        self.assertIn('if (g_reup[i].fence > done || (!level && g_reup[i].fence + REUP_IDLE >= done)) continue;', reup)
        self.assertIn('defer_obj_release(CFBridgingRelease(g_reup[i].tex));', reup)
        self.assertNotIn('g_mu', reup)
        self.assertNotIn('if (!g_nreup) return;', reup)   # the count is read under the locks
        # committed submission: the entries retire at its fence, and the cut is restored
        self.assertLess(reup.index('t_retire_cut = g_fence + 1;'), reup.index('pthread_mutex_lock(&g_smu);'))
        self.assertLess(reup.index('pthread_mutex_unlock(&g_smu);'), reup.index('t_retire_cut = saved_cut;'))
        copy = body(self.src, 'static int memgov_copy_pass(uint64_t *idle) {')
        self.assertIn('(g_mg_rate < 30 ? 30 : g_mg_rate) * memgov_copy_age_s(g_mg.level)', copy)   # no near-zero age after slow frames
        self.assertIn('|| !g_mg_rate) return 0;', copy)   # no copy pass before the first rate sample
        tick = body(self.src, 'static void memgov_tick(void) {')
        self.assertIn('if (now - t0 <= 4000000000ull) g_mg_rate =', tick)   # a window across a pause keeps the old rate
        end = body(self.src, 'static void memgov_submit_end(void) {')
        self.assertIn('g_sub_serial - last < REUP_IDLE', end)   # normal level: every REUP_IDLE submissions

    def test_the_other_trims_keep_their_predicates_and_take_the_level(self):
        begin = body(self.src, 'void mtl_sub_begin(void) {')
        self.assertIn('g_alloc_fence[g_alloc_n - 1] <= done && g_alloc_subs - g_alloc_used[g_alloc_n - 1] > MG_ALLOC_IDLE())', begin)
        arena = body(self.src, 'static void arena_trim(uint64_t fence) {')
        self.assertIn('if (!it->fence || it->fence > done || it->fence + MG_ARENA_IDLE() >= fence) continue;', arena)
        self.assertIn('if (it->fence > g_pend_reuse_done) continue;', arena)
        self.assertIn('#define STOR_IDLE_SUBMITS 600\n', self.src)

    def test_the_tk2_mac_build_keeps_its_main_allocators(self):
        # a release can abort the game inside Metal (alloc_trim_on); TOTK_ALLOC_TRIM still picks either
        self.assertIn('#if defined(GAME_TOTK2) && !TARGET_OS_IPHONE\n#define ALLOC_TRIM_DEFAULT 0\n#else\n#define ALLOC_TRIM_DEFAULT 1\n#endif\n', self.src)
        self.assertIn('v = e ? atoi(e) != 0 : ALLOC_TRIM_DEFAULT;', self.src)
        self.assertIn('while (g_alloc_n > 3 && alloc_trim_on() && ', body(self.src, 'void mtl_sub_begin(void) {'))
        self.assertEqual(self.src.count('g_alloc4[--g_alloc_n] = nil'), 1)   # the only release


if __name__ == '__main__':
    unittest.main()
