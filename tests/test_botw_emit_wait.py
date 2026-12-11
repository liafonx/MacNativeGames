"""Breath of the Wild's particle emitters at any frame rate (#2506): the wait veneer of patch_emit_wait runs on the native
CPU against a replay of the emitter's by-time emission, and the source keeps it installed for both game versions."""
import json
from pathlib import Path
import platform
import re
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'games/totk/runtime/game_patches_botw.c'


def function(text, head):
    start = text.index(head)
    return text[start:text.index('\n}\n', start)]


@unittest.skipUnless(platform.system() == 'Darwin' and platform.machine() == 'arm64', 'native Apple silicon probe')
class EmitterWaitVeneer(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        script = ROOT / 'games/botw/scripts/verify_emit_wait_patch.py'
        result = subprocess.run([sys.executable, str(script)], capture_output=True, text=True)
        if result.returncode:
            raise AssertionError(result.stdout + result.stderr)
        cls.report = json.loads(result.stdout)

    def test_the_particles_a_second_are_the_consoles_at_every_frame_rate(self):
        report = self.report
        self.assertEqual(report['status'], 'pass')
        self.assertGreater(report['veneer_checks'], 3000)
        self.assertGreater(report['scenarios'], 1500)
        self.assertLess(report['worst_difference'], 0.01)
        self.assertLess(report['worst_difference_slow_motion'], 0.025)

    def test_the_shrines_mist_keeps_the_consoles_particle_count(self):
        report = self.report
        console = report['mist_alive_console']
        self.assertAlmostEqual(console, 23.0, delta=0.2)     # 7, 7, 7, 5 frames between births at 30 fps
        for fps, alive in report['mist_alive_cured'].items():
            self.assertAlmostEqual(alive, console, delta=0.25, msg=fps)

    def test_the_shipped_clear_is_what_changed_the_count(self):
        report = self.report                                  # measured in game: 18.2 / 25.0 / 33.2 alive
        self.assertGreater(report['shipped_165_excess'], 1.3)
        self.assertGreater(report['shipped_60_excess'], 1.05)
        self.assertLess(report['shipped_locked_30'], 0.92)


class EmitterWaitSource(unittest.TestCase):
    def setUp(self):
        self.text = SOURCE.read_text()

    def test_both_versions_install_it_with_the_real_time_step(self):
        calls = ('patch_emit_wait(m, page, ((m->text_end + 15) & ~15ULL) + 0x260);',   # 1.6.0: the text padding
                 'patch_emit_wait(m, page, ((m->file_size + 15) & ~15ULL) + 512);')     # 1.9.0: the patch area's tail
        first, second = self.text.split('\n#else\n/* Breath of the Wild 1.9.0', 1)
        self.assertEqual(self.text.count('patch_emit_wait(m, page, '), 2)
        for part, call in zip((first + '\n', second), calls):
            body = function(part, 'static void patch_realtime(Module *m) {')
            self.assertIn(call, body)

    def test_the_padding_it_uses_is_nobody_elses(self):
        text = self.text
        # 1.9.0: the text padding is full, so the physics veneers take the tail's +256..+512 and the emitter veneer +512,
        # after the font typing (+0, 23 words) and UI capture (+96, 33 words) stubs; 1.6.0 uses +0 and +16 only
        self.assertIn('patch_phys_tick(m, page, ((m->file_size + 15) & ~15ULL) + 256);', text)
        self.assertIn('const uint64_t total = 0x100u;', function(text, 'static void patch_phys_tick('))
        self.assertIn('no free %zu bytes at main+%#llx in the patch area: as shipped', function(text, 'static void patch_emit_wait('))
        body = function(text, 'static void patch_emit_wait(')
        veneer = body.split('veneer[] = {', 1)[1].split('};', 1)[0]
        words = [line for line in (re.sub(r'/\*.*?\*/', '', l).strip() for l in veneer.splitlines()) if line]
        self.assertEqual(len(words), 10)                      # 40 bytes
        self.assertIn('veneer padding not empty', body)

    def test_it_is_a_mac_fix_with_a_switch_and_guards(self):
        body = function(self.text, 'static void patch_emit_wait(')
        lines = body.split('\n')
        self.assertIn('getenv("TOTK_EMIT_WAIT")', lines[1])
        self.assertTrue(lines[2].strip().startswith('if (ios_code()) {'), lines[2])
        self.assertIn('return; }', lines[2])
        self.assertIn('!strcmp(e, "0")', lines[3])
        self.assertEqual(body.count('runtime_fail('), 2)      # the original words; the padding (its size or content) outside the tail
        self.assertLess(body.index('check[i].original'), body.index('put_words('))
        self.assertLess(body.index('put_words('), body.index('put_word(m, SITE,'))   # the veneer first, then the branch to it


if __name__ == '__main__':
    unittest.main()
