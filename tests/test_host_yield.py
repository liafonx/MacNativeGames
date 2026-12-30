"""host_yield (shared/runtime/host_yield.h) gives the CPU to threads of the same or a higher priority and keeps the caller's
own: macOS's sched_yield drops the caller to the lowest priority for up to 10 ms as soon as anything else wants a CPU.

- it makes one thread_switch with no depression, and one sched_yield with TOTK_YIELD_PRI=0;
- Tears of the Kingdom NS2 has no other yield in its scheduler, its page tracker and its command replay."""
import platform
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from game_build import game_text  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
HARNESS = r'''
#include <mach/mach.h>
#include <sched.h>
#include <stdio.h>
static int switches, yields, option = -1;
static kern_return_t t_switch(mach_port_name_t t, int o, mach_msg_timeout_t ms) { (void)t; (void)ms; switches++; option = o; return 0; }
static int t_yield(void) { yields++; return 0; }
#define thread_switch t_switch
#define sched_yield t_yield
#include "host_yield.h"
int main(void) { host_yield(); printf("%d %d %d\n", switches, yields, option == SWITCH_OPTION_NONE); return 0; }
'''


class HostYield(unittest.TestCase):
    @unittest.skipUnless(platform.system() == 'Darwin' and shutil.which('xcrun'), 'macOS with clang')
    def test_which_call(self):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d, 'y')
            subprocess.run(['xcrun', 'clang', '-std=c11', '-Wall', '-Wextra', '-Werror', f'-I{ROOT}/shared/runtime', '-x', 'c', '-',
                            '-o', str(exe)], input=HARNESS, text=True, check=True)
            for value, want in ((None, '1 0 1'), ('1', '1 0 1'), ('0', '0 1 0')):
                env = {} if value is None else {'TOTK_YIELD_PRI': value}
                self.assertEqual(subprocess.run([str(exe)], env=env, capture_output=True, text=True, check=True).stdout.strip(), want, value)

    def test_no_other_yield(self):
        gfx = ROOT / 'games/totk/third_party/d2r_gfx/gfx/nvn'
        for path in (ROOT / 'games/totk/runtime/threads.c', gfx / 'nvn_dirty.c', gfx / 'nvn_mtl.m'):
            text = subprocess.run(['unifdef', '-DGAME_TOTK2=1', '-DGAME_NS2=1'], input=game_text(path), capture_output=True, text=True).stdout
            text = re.sub(r'//[^\n]*|/\*.*?\*/', '', text, flags=re.S)
            self.assertIn('host_yield();', text, path)
            self.assertNotRegex(text, r'\bsched_yield\(\)', path)


if __name__ == '__main__':
    unittest.main()
