"""Tears of the Kingdom NS2: a thread can lose its core inside a rewritten window (the game's own instruction, with x18 in a
thread slot), and never inside a block that goes into the host (loader.c runtime_guest_window_pc, threads.c AP_GAME_PC)."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

PROBE = r'''
#include <stdint.h>
#include <stdio.h>
typedef struct { uint64_t ret, original; unsigned timer, arg; } Gate;
typedef struct { uint64_t patch_off, file_size; const Gate *gates; unsigned ngate; uint8_t *base; } Module;
/* The rewriter's block (patch_nso.py site_gate): 8 words, the return address, 2 words. Blocks at 0x1040, 0x1068 (one after the
   other) and 0x1100 of the first module; the second module has none; the third is not loaded. */
static const Gate GATES[] = {{0x1060, 0, 0, 0}, {0x1088, 0, 0, 0}, {0x1120, 0, 0, 0}};
static uint8_t MEM[2][0x2000];
static Module modules[] = {{0x1000, 0x1800, GATES, 3, MEM[0]}, {0x1000, 0x1800, 0, 0, MEM[1]}, {0x1000, 0x1800, 0, 0, 0}};
enum { NM = 3 };
@FUNCTION@
int main(void) {
    int bad = 0;
    for (uint64_t off = 0; off < 0x2000; off += 4) {
        const int area = off >= 0x1000 && off < 0x1800;
        const int block = (off >= 0x1040 && off < 0x1090) || (off >= 0x1100 && off < 0x1128);
        const int near_block = (off >= 0x1020 && off < 0x1090) || (off >= 0x10e0 && off < 0x1128);   /* 64 bytes before a return address */
        const int a = runtime_guest_window_pc((uintptr_t)MEM[0] + off), b = runtime_guest_window_pc((uintptr_t)MEM[1] + off);
        if (block && a) { printf("+%#llx is in a host block\n", (unsigned long long)off); bad++; }
        if (area && !near_block && !a) { printf("+%#llx is a window\n", (unsigned long long)off); bad++; }
        if (!area && a) { printf("+%#llx is outside the patch area\n", (unsigned long long)off); bad++; }
        if (b != area) { printf("second module +%#llx: %d\n", (unsigned long long)off, b); bad++; }
    }
    if (runtime_guest_window_pc(0x1200)) { printf("a module that is not loaded\n"); bad++; }
    return bad != 0;
}
'''


class PreemptInWindows(unittest.TestCase):
    def test_windows_and_host_blocks(self):
        src = (ROOT / 'games/totk/runtime/loader.c').read_text()
        head = 'int runtime_guest_window_pc(uint64_t pc){'
        start = src.index(head)
        with tempfile.TemporaryDirectory() as folder:
            probe = Path(folder) / 'probe'
            source = probe.with_suffix('.c')
            source.write_text(PROBE.replace('@FUNCTION@', src[start:src.index('\n}\n', start) + 3] if '\n}\n' in src[start:start + 900]
                                            else src[start:src.index('#endif', start)]))
            build = subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined', '-fno-sanitize-recover=all',
                                    source, '-o', probe], capture_output=True, text=True)
            self.assertEqual(build.returncode, 0, build.stderr)
            run = subprocess.run([probe], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_the_rewriter_makes_blocks_of_that_size(self):
        """The bound of 64 bytes before the return address holds the rewriter's block: what site_gate and emit_gate_call write."""
        src = (ROOT / 'games/totk/third_party/d2r/patch_nso.py').read_text()
        gate = src[src.index('def site_gate('):src.index('def site_obs(')]
        self.assertLess(gate.index('emit(BLR(30))'), gate.index('ret = here()'))
        after = gate[gate.index('ret = here()'):]
        self.assertEqual(after.count('emit('), 2)   # ldp x29, x30 and the branch back: the block ends 8 bytes after its return address

    def test_the_preemption_uses_it(self):
        src = (ROOT / 'shared/runtime/threads.c').read_text()
        self.assertIn('runtime_guest_window_pc(pc))', src)
        self.assertEqual(src.count('!AP_GAME_PC(pc)'), 1)


if __name__ == '__main__':
    unittest.main()
