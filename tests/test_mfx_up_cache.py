"""MetalFX's scaler cache keeps two configurations that take turns every present (frame interpolation on), even when it is
already full: before, each new build replaced the other one and a scaler was built at every present."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
GFX = ROOT / 'games/totk/third_party/d2r_gfx/gfx/nvn'


@unittest.skipUnless(sys.platform == 'darwin', 'MetalFX runs on macOS')
class MetalFXScalerCache(unittest.TestCase):
    def probe(self, *flags):
        compiler = shutil.which('clang')
        if not compiler:
            self.skipTest('clang is required')
        with tempfile.TemporaryDirectory() as directory:
            executable = Path(directory) / 'mfx-up-cache'
            build = subprocess.run(
                [compiler, '-fobjc-arc', '-Wall', '-Wextra', '-Werror', *flags, '-I' + str(GFX),
                 str(ROOT / 'tests/mfx_up_cache_probe.m'), str(GFX / 'totk_mfx_up.m'),
                 '-framework', 'Foundation', '-framework', 'Metal', '-framework', 'MetalFX', '-o', str(executable)],
                capture_output=True, text=True, timeout=120)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            run = subprocess.run([str(executable)], capture_output=True, text=True, timeout=60)
            if run.returncode == 77:
                self.skipTest('no Metal 4 MetalFX scaler on this Mac (virtual GPU)')
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            return run.stdout

    def test_two_configurations_in_turn_are_kept(self):
        self.assertIn('pass: two configurations in turn are kept', self.probe())

    def test_ocarina_of_time_has_the_scalers_of_its_smaller_sizes_ahead(self):
        self.assertIn('pass: the scalers of the smaller sizes are there before their first frame', self.probe('-DGAME_OOT=1'))

    def test_the_3d_keeps_the_canvas_size_while_they_are_built(self):
        """A change to a size without its scaler would stop the picture until it is there."""
        note = (ROOT / 'games/oot/runtime/game_patches_ns2.c').read_text()
        note = note[note.index('void dm_drs_gpu_note(double gpu_ms) {'):]
        self.assertLess(note.index('if (d.size == OOT_DRS_FULL && !netbp_sizes_ready()) return;'), note.index('int size = oot_drs_frame('))
        ahead = (GFX / 'oot_net_bypass.inc').read_text()
        ahead = ahead[ahead.index('static void netbp_scalers_ahead('):]
        ahead = ahead[:ahead.index('\n}\n')]
        self.assertIn('atomic_store(&g_nb_sizes_wait, more);', ahead, 'the wait ends with the last scaler, or when none is needed')
        self.assertIn('f != last + 1) { w = o.width; h = o.height; next = 0; }', ahead, 'after frames of another resolution the sizes are looked through again')


if __name__ == '__main__':
    unittest.main()
