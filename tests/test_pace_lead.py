"""Tears of the Kingdom NS2: a frame starts when its picture's turn on the display is near, so the game catches up after a late frame."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
NVN = ROOT / 'games/totk/third_party/d2r_gfx/gfx/nvn'


class PaceLead(unittest.TestCase):
    def test_simulated_games(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = Path(tmp) / 'probe'
            subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-I', str(NVN), str(ROOT / 'tests/pace_lead_probe.c'), '-lm', '-o', str(exe)], check=True)
            run = subprocess.run([str(exe)], capture_output=True, text=True)
            self.assertEqual(run.returncode, 0, run.stdout)
            self.assertNotIn('FAIL', run.stdout)

    def test_wiring(self):
        mtl, hle = (NVN / 'nvn_mtl.m').read_text(), (NVN / 'hle_nvn.c').read_text()
        self.assertIn('#if defined(GAME_TOTK2) && !TARGET_OS_IPHONE\n#define PACE_LEAD 1', mtl, 'the other games keep their pace')
        wait = mtl[mtl.index('int mtl_link_wait_tick('):]
        wait = wait[:wait.index('\n}\n')]
        self.assertIn('nvn_lead_due(g_link_tick_n, took, before, (unsigned)step, lead)', wait)
        self.assertIn('return mfx_enabled() ? 0 : nvn_lead_ticks(', mtl, 'interpolated pictures keep their own pace')
        self.assertIn('before = nvn_lead_before(g_lead_called, g_lead_ran, g_lead_in, g_pq_read); *took = g_link_took;', mtl, 'one look at the display and the queue')
        # every present the game calls is counted once more when its picture is queued or left out, or `before` would drift
        self.assertEqual(hle.count('mtl_lead_called();'), 1)
        self.assertEqual(hle.count('mtl_lead_ran();'), 1)
        run = hle[hle.index('static void present_exec(win_t *o, int idx, double period, const int crop[4], uint64_t frame) {'):]
        self.assertIn('mtl_lead_ran();', run[:run.index('\n}\n')])

    def test_a_late_picture_is_waited_for(self):
        mtl = (NVN / 'nvn_mtl.m').read_text()
        take = mtl[mtl.index('static void late_take(CAMetalDisplayLinkUpdate *update) {'):]
        take = take[:take.index('\n}\n')]
        self.assertIn('left = update.targetTimestamp - NVN_LATE_TAKE_MARGIN - CACurrentMediaTime()', take, 'never past the deadline of the display link')
        self.assertIn('!lead_ticks(1)', take, 'only with the pace that starts frames ahead')
        self.assertIn('    if (g_pq_read == g_pq_in) late_take(update);\n', mtl)
        # a callback that waited over a refresh gets the next one late: the refreshes are counted by their target times
        self.assertIn('g_link_tick_n += nvn_link_refreshes(g_link_tts, update.targetPresentationTimestamp, mtl_link_hz());', mtl)


class FinishWaitsForTheGpu(unittest.TestCase):
    def test_a_copied_picture_is_not_waited_for(self):
        mtl = (NVN / 'nvn_mtl.m').read_text()
        self.assertIn('void mtl_finish(void) { present_flush_uncopied(); mtl_finish_gpu(); }\n#else\nvoid mtl_finish(void) { mtl_present_flush(); mtl_finish_gpu(); }', mtl)
        self.assertIn('if (ring < 0 || hdr_on()) g_pq_uncopied = tk;', mtl, 'a picture that is still the game\'s own texture is waited for')
        drain = mtl[mtl.index('void mtl_drain('):]
        self.assertIn('mtl_present_flush();', drain[:drain.index('}')], 'before the app sleeps every picture is taken')


class CopyIntoTheDrawable(unittest.TestCase):
    """The last copy of a picture runs on a Metal queue of its own: it waits for its picture, not for the game's next frame."""
    def test_what_the_copy_waits_for(self):
        mtl = (NVN / 'nvn_mtl.m').read_text()
        body = mtl[mtl.index('static int present_now(const tex_t *t, double period'):]
        body = body[:body.index('\n}\n')]
        steps = [body.index(x) for x in ('[q waitForEvent:g_ev value:g_pring_fence[ring]];', '[q waitForDrawable:dr];', 'q4_commit_on(q, cb, o);')]
        self.assertEqual(steps, sorted(steps))
        self.assertNotIn('[g_q4 waitForDrawable:dr]', body, 'a drawable the display holds back must not stop the game\'s drawing')
        self.assertGreater(body.rindex('[q signalDrawable:dr];'), steps[-1])
        self.assertIn('g_pring_fence[ring] = mtl_sub_commit();', mtl, 'the submission that fills the slot')

    def test_what_the_copy_reads_is_resident(self):
        mtl = (NVN / 'nvn_mtl.m').read_text()
        self.assertIn('[g_present_res addAllocation:(id<MTLAllocation>)r]; [g_present_res commit];', mtl)
        self.assertIn('[g_present_res removeAllocation:(id<MTLAllocation>)r];', mtl)
        self.assertIn('if (g_present_q4) [g_present_q4 addResidencySet:layer.residencySet];', mtl)
        for name in ('g_present_uv', 'g_fps_uv', 'g_shd_uv', 'g_load_uv', 'g_fps_tex', 'g_shd_tex', 'g_load_tex'):
            self.assertIn(f'[g_present_res addAllocation:{name}[i]];', mtl)
        # pictures that need more than that stay on the game's queue
        self.assertIn('ring >= 0 && !mfx_target() && !(mfxup_enabled() && mfxup_output_enabled()) && !vr_enabled() ? g_present_q4 : g_q4', mtl)


if __name__ == '__main__':
    unittest.main()
