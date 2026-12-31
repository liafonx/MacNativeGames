"""Tears of the Kingdom NS2 on the Mac: picture buffers lie in GPU memory that another thread made ready."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
NVN = ROOT / 'games/totk/third_party/d2r_gfx/gfx/nvn'
MAC = '#if defined(GAME_TOTK2) && !TARGET_OS_IPHONE\n'


class TargetPool(unittest.TestCase):
    def test_room(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'probe'
            subprocess.run(['clang', '-std=c11', '-O1', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined', '-fno-sanitize-recover=all',
                            str(ROOT / 'tests/target_pool_probe.c'), '-o', str(exe)], check=True)
            run = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)

    def test_wiring(self):
        mtl, pool = (NVN / 'nvn_mtl.m').read_text(), (NVN / 'nvn_target_pool.h').read_text()
        # the other games and the iPhone build have none of it
        self.assertEqual(mtl.count('#include "nvn_target_pool.h"'), 1)
        self.assertIn(MAC + '#include "nvn_target_pool.h"\n#endif\n', mtl)
        for call in ('    target_pool_start();\n', '        if (!mt) mt = target_pool_texture(d);\n', '    id<MTLTexture> nt = target_pool_texture(d);\n', '    target_pool_report();\n'):
            self.assertEqual(mtl.count(call), 1, call)
            self.assertIn(MAC + call, mtl)
        # a texture without a place gets memory of its own
        after = mtl[mtl.index('mt = target_pool_texture(d);'):]
        self.assertIn('if (!mt) mt = [g_dev newTextureWithDescriptor:d];', after[:400])
        # a block takes textures only once it is resident
        start = pool[pool.index('static void target_pool_start(void) {'):]
        self.assertLess(start.index('[g_tpool_res requestResidency]'), start.index('tpool_add(&g_tpool, hd.size)'))


if __name__ == '__main__':
    unittest.main()
