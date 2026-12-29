"""Of a large memory pool only the parts the GPU uses enter Metal's residency set in Ocarina of Time (nvn_pool_parts.inc).

The set wires every page of what it holds. The game binds 3 MiB of a 686 MiB render-target pool to one compute shader and
keeps 6 MiB of small buffers in a pool of 88 MiB: with whole pools 740 MiB of a 16 GB Mac were wired for nothing.

tests/oot_pool_parts.m runs the lookups with stand-ins for Metal and the set, also with another thread that changes the
pools while Metal makes a buffer."""
import platform
import shutil
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
NVN = ROOT / 'games/totk/third_party/d2r_gfx/gfx/nvn'


class PoolParts(unittest.TestCase):
    @unittest.skipUnless(platform.system() == 'Darwin' and shutil.which('xcrun'), 'macOS with clang')
    def test_what_enters_the_set_and_what_a_lookup_answers(self):
        for game, checks in (['-DGAME_OOT=1'], 10000), ([], 5):   # any other game keeps whole pools
            with self.subTest(game=game), tempfile.TemporaryDirectory() as out:
                subprocess.run(['xcrun', 'clang', '-std=gnu11', '-fobjc-arc', '-Wall', '-Wextra', '-Wno-unused-function', '-Werror', '-O1', *game, f'-I{NVN}',
                                '-framework', 'Foundation', str(ROOT / 'tests/oot_pool_parts.m'), '-o', f'{out}/parts'], check=True)
                ran = subprocess.run([f'{out}/parts'], capture_output=True, text=True, timeout=60)
                self.assertEqual(ran.returncode, 0, ran.stdout + ran.stderr)
                self.assertRegex(ran.stdout, r'^ok: \d+ checks, 0 wrong$')
                self.assertGreater(int(ran.stdout.split()[1]), checks)


if __name__ == '__main__':
    unittest.main()
