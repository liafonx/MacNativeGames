"""The bytes of dirty and paged-out pages by bucket (games/totk/runtime/heap_fill.h), which the drop recorder's heap
row of the NS2 Edition writes every 5 minutes. The probe (tests/heap_fill_probe.c) feeds it mincore flags."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUNTIME = ROOT / 'games/totk/runtime'


class HeapFill(unittest.TestCase):
    def test_buckets(self):
        with tempfile.TemporaryDirectory() as d:
            exe = Path(d) / 'probe'
            subprocess.run(['xcrun', 'clang', '-std=c11', '-Wall', '-Wextra', '-Werror',
                            '-fsanitize=undefined', '-fno-sanitize-recover=all', '-I', str(RUNTIME),
                            str(ROOT / 'tests/heap_fill_probe.c'), '-o', str(exe)], check=True)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertNotIn('FAILED', run.stdout)
            self.assertEqual(run.stdout.count('ok: '), 8, run.stdout)


if __name__ == '__main__':
    unittest.main()
