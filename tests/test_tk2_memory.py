"""Memory of Tears of the Kingdom NS2 Edition (GAME_TOTK2).

- Application pool: the Switch 2's 9 GiB game budget; the other Switch 2 games keep 10 GiB and the Switch 1 games their
  own pool (games/totk/runtime/services.c, APP_POOL_DEFAULT). The game asks for the whole pool as its heap, so the pool
  caps how much of it the game can touch in long play. The heap size is stored atomically: the drop recorder's heap row
  reads it on its own thread (runtime_guest_regions).
- Pipeline archives: the start-up warm-up keeps every archive file it opens; when it ends, par_close_all closes them all
  and starts the open-file limit (totk_pipeline_archive.h). The packaging tool keeps its files."""
import re
import subprocess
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
        self.assertTrue(note.split('\n', 1)[1].startswith('#ifdef GAME_TOTK2\n    if (!g_par_lru_live) return;\n#endif\n'), note)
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
        self.assertEqual(last_directive, '#ifdef GAME_TOTK2')

    def test_the_warm_up_and_the_start_up_fill_close_their_files(self):
        mtl = (NVN / 'nvn_mtl.m').read_text()
        for why in ('预热结束', '填充完成', '没有预热'):
            self.assertEqual(mtl.count(f'par_close_all("{why}")'), 1, why)
            before = mtl[:mtl.index(f'par_close_all("{why}")')]
            self.assertEqual([l for l in before.splitlines() if l.startswith('#')][-1], '#ifdef GAME_TOTK2', why)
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


if __name__ == '__main__':
    unittest.main()
