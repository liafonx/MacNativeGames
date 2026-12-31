"""Tears of the Kingdom NS2 on the Mac: idle texture copies stay while a menu is open, so the way back uploads nothing."""
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
NVN = ROOT / 'games/totk/third_party/d2r_gfx/gfx/nvn'
MAC = '#if defined(GAME_TOTK2) && !TARGET_OS_IPHONE\n'


class EvictMenu(unittest.TestCase):
    def run_c(self, code):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'probe'
            subprocess.run(['clang', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined', '-fno-sanitize-recover=all',
                            '-I', str(ROOT / 'tests'), '-x', 'c', '-', '-o', str(exe)], input=code, text=True, check=True)
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_rule(self):
        self.run_c((ROOT / 'tests/evict_menu_probe.c').read_text())

    def test_how_much_goes(self):
        """The two lines of the sweep that decide it, run as they stand in the source."""
        lines = re.search(r'\n( +if \(mode == 3\) want = .*\n +if \(press_idle\) want = .*\n)', (NVN / 'nvn_mtl.m').read_text())[1]
        self.run_c('''#include <assert.h>
#include <stdint.h>
static uint64_t go(uint64_t total, uint64_t keep, int press_idle) { const int mode = 3; uint64_t want = 0;
''' + lines + '''return want; }
int main(void) {
    assert(go(900, 0, 0) == UINT64_MAX);      /* play: every idle copy */
    assert(go(900, 1500, 0) == 0);            /* a menu: none while they are below the limit */
    assert(go(1700, 1500, 0) == 200);         /* above it: only the rest */
    assert(go(900, 1500, 1) == UINT64_MAX);   /* memory pressure: every one, in a menu too */
}''')

    def test_wiring(self):
        mtl = (NVN / 'nvn_mtl.m').read_text()
        sweep = mtl[mtl.index('static void pkg_evict_sweep(void) {'):]
        sweep = sweep[:sweep.index('\n}\n')]
        self.assertEqual(mtl.count('#include "nvn_evict_menu.h"'), 1)   # the other games and the iPhone build have none of it
        self.assertIn(MAC + '#include "nvn_evict_menu.h"\n#endif\n', mtl)
        self.assertEqual(sweep.count('nvn_evict_menu_keep('), 1)
        self.assertEqual(sweep[:sweep.index('nvn_evict_menu_keep(')].rsplit('#if ', 1)[1].split('\n', 1)[0], 'defined(GAME_TOTK2) && !TARGET_OS_IPHONE')


if __name__ == '__main__':
    unittest.main()
