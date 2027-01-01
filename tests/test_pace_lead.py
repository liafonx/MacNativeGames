"""Tears of the Kingdom NS2 and Ocarina of Time: a frame starts when its picture's turn on the display is near, so the game catches up after a late frame."""
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
NVN = ROOT / 'games/totk/third_party/d2r_gfx/gfx/nvn'


STEP_PROBE = r"""
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
%s
static _Atomic uint32_t pin;
static float now(void) { const uint32_t b = pin; float f; memcpy(&f, &b, sizeof f); return f; }
int main(void) {
    runtime_frame_turn_step(4 / 120.); runtime_frame_step_pin(10);   /* before the game's page is there: nothing */
    oot_step_pin = &pin;
    runtime_frame_turn_step(4 / 120.); if (now() != (float)(4 / 120.)) return 1;
    runtime_frame_step_pin(10); if (now() != 0.01f) return 2;
    pin = 0;                                                         /* a present that had read the old state writes last */
    runtime_frame_turn_step(4 / 120.); if (now() != 0.01f) return 3; /* framestep <ms> stays in force */
    runtime_frame_step_pin(0); runtime_frame_turn_step(5 / 120.); if (now() != (float)(5 / 120.)) return 4;
    runtime_frame_turn_step(0); return now() != 0 ? 5 : 0;           /* no turn: the measured length */
}
"""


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
        self.assertIn('#if (defined(GAME_TOTK2) || defined(GAME_OOT)) && !TARGET_OS_IPHONE\n#define PACE_LEAD 1', (NVN / 'nvn_obj.h').read_text(), 'the other games keep their pace')
        wait = mtl[mtl.index('int mtl_link_wait_tick('):]
        wait = wait[:wait.index('\n}\n')]
        self.assertIn('nvn_lead_due(g_link_tick_n, took, before, (unsigned)step, lead)', wait)
        self.assertIn('return mfx_enabled() ? 0 : nvn_lead_ticks(', mtl, 'interpolated pictures keep their own pace')
        self.assertIn('mtl_link_paced_ticks(0);', wait, 'a frame that starts while the display link is silent does not queue behind the older ones')
        self.assertIn('lead = atomic_load(&g_present_hold) ? 0 : lead_ticks((unsigned)step);', wait, 'pictures that are held back have no turn: the game would run without a pace')
        self.assertIn('before = nvn_lead_before(g_lead_called, g_lead_ran, g_lead_in, g_pq_read); *took = g_link_took;', mtl, 'one look at the display and the queue')
        # every present the game calls is counted once more when its picture is queued or left out, or `before` would drift
        self.assertEqual(hle.count('mtl_lead_called();'), 1)
        self.assertEqual(hle.count('mtl_lead_ran();'), 1)
        run = hle[hle.index('static void present_exec(win_t *o, int idx, double period, const int crop[4], uint64_t frame) {'):]
        self.assertIn('mtl_lead_ran();', run[:run.index('\n}\n')])

    def test_the_step_of_ocarina_of_time(self):
        """A frame that starts early to make up for a late one is short, but the game moves on by the time from picture to picture."""
        present = (NVN / 'hle_nvn.c').read_text()
        present = present[present.index('NVN(nvnQueuePresentTexture, void,'):]
        self.assertIn('runtime_frame_turn_step(nvn_lead_step(last, turn, mtl_link_hz())); last = turn;', present[:present.index('\n}\n')])
        step = (ROOT / 'games/oot/runtime/oot_timestep.h').read_text()
        step = step[step.index('static _Atomic uint32_t *oot_step_pin;'):step.index('static uint32_t oot_step_branch(')]
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = Path(tmp) / 'step.c', Path(tmp) / 'step'
            src.write_text(STEP_PROBE.replace('%s', step, 1))
            subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-missing-prototypes', str(src), '-o', str(exe)], check=True)
            self.assertEqual(subprocess.run([str(exe)], capture_output=True).returncode, 0)

    def test_a_late_picture_is_waited_for(self):
        mtl = (NVN / 'nvn_mtl.m').read_text()
        take = mtl[mtl.index('static void late_take(CAMetalDisplayLinkUpdate *update) {'):]
        take = take[:take.index('\n}\n')]
        self.assertIn('left = update.targetTimestamp - NVN_LATE_TAKE_MARGIN - CACurrentMediaTime()', take, 'never past the deadline of the display link')
        self.assertIn('!lead_ticks(1)', take, 'only with the pace that starts frames ahead')
        self.assertIn('    if (g_pq_read == g_pq_in) late_take(update);\n', mtl)
        # a callback that waited over a refresh gets the next one late: the refreshes are counted by their target times, and one a callback without a lead
        self.assertIn('g_link_tick_n += lead_ticks(1) ? nvn_link_refreshes(g_link_tts, update.targetPresentationTimestamp, mtl_link_hz()) : 1;', mtl)


FINISH_PROBE = r'''
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <unistd.h>
static pthread_mutex_t g_pq_mu = PTHREAD_MUTEX_INITIALIZER; static pthread_cond_t g_pq_cv = PTHREAD_COND_INITIALIZER;
static uint64_t g_pq_done, g_pq_uncopied; static int g_pq_inflight; static _Atomic int returned;
static void mtl_present_wait(uint64_t tk) { pthread_mutex_lock(&g_pq_mu); while (g_pq_done < tk) pthread_cond_wait(&g_pq_cv, &g_pq_mu); pthread_mutex_unlock(&g_pq_mu); }
%s
static void *finish(void *arg) { (void)arg; present_flush_uncopied(); returned = 1; return 0; }
static void display(uint64_t done, int inflight) { pthread_mutex_lock(&g_pq_mu); g_pq_done = done; g_pq_inflight = inflight; pthread_cond_broadcast(&g_pq_cv); pthread_mutex_unlock(&g_pq_mu); usleep(50000); }
int main(void) {
    display(3, 1); present_flush_uncopied();   /* every picture has its copy in the present ring: no wait, although one is on its way to the display */
    g_pq_uncopied = 5; pthread_t t; pthread_create(&t, 0, finish, 0);
    display(4, 1); if (returned) return 1;     /* picture 5 has none and waits for the display */
    display(5, 2); if (returned) return 2;     /* the display takes picture 6 while the copy of 5 into its drawable still runs */
    display(6, 0); pthread_join(t, 0);
    display(6, 1); present_flush_uncopied();   /* picture 5 is waited for once */
    return 0;
}
'''


class FinishWaitsForTheGpu(unittest.TestCase):
    def test_which_pictures_are_waited_for(self):
        mtl = (NVN / 'nvn_mtl.m').read_text()
        self.assertIn('void mtl_finish(void) { present_flush_uncopied(); mtl_finish_gpu(); }\n#else\nvoid mtl_finish(void) { mtl_present_flush(); mtl_finish_gpu(); }', mtl)
        self.assertIn('if (ring < 0 || hdr_on()) g_pq_uncopied = tk;', mtl, 'a picture that is still the game\'s own texture is waited for')
        drain = mtl[mtl.index('void mtl_drain('):]
        self.assertIn('mtl_present_flush();', drain[:drain.index('}')], 'before the app sleeps every picture is taken')
        body = mtl[mtl.index('static void present_flush_uncopied(void) {'):]
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = Path(tmp) / 'finish.c', Path(tmp) / 'finish'
            src.write_text(FINISH_PROBE % body[:body.index('\n}\n') + 2])
            subprocess.run(['clang', '-std=gnu11', '-Wall', '-Wextra', '-Werror', str(src), '-o', str(exe)], check=True)
            self.assertEqual(subprocess.run([str(exe)], timeout=30).returncode, 0)


READS_PROBE = r'''
#include <stdint.h>
%s
int main(void) {
    g_present_reads[1] = 7;                      /* picture 7 is on its way to the display; 8 has ended before it */
    if (!present_copy_runs(7)) return 1;
    if (!present_copy_runs(8)) return 2;         /* everything up to 8 */
    if (present_copy_runs(6)) return 3;
    g_present_reads[1] = 0;
    if (present_copy_runs(8)) return 4;
    g_present_taken = 9;                         /* the display link has picture 9 and makes its copy */
    return !present_copy_runs(9) ? 5 : present_copy_runs(8) ? 6 : 0;
}
'''


class CopyIntoTheDrawable(unittest.TestCase):
    """The last copy of a picture runs on a Metal queue of its own: it waits for its picture, not for the game's next frame."""
    def test_what_the_copy_waits_for(self):
        mtl = (NVN / 'nvn_mtl.m').read_text()
        body = mtl[mtl.index('static int present_now(const tex_t *t, double period'):]
        body = body[:body.index('\n}\n')]
        steps = [body.index(x) for x in ('if (t_present_plain) present_queue_waits(q, ring);', '[q waitForDrawable:dr];', 'q4_commit_on(q, cb, o);')]
        self.assertEqual(steps, sorted(steps))
        self.assertNotIn('[g_q4 waitForDrawable:dr]', body, 'a drawable the display holds back must not stop the game\'s drawing')
        self.assertGreater(body.rindex('[q signalDrawable:dr];'), steps[-1])
        waits = mtl[mtl.index('static void present_queue_waits('):]
        self.assertIn('[q waitForEvent:g_ev value:g_pring_fence[ring]];', waits[:waits.index('\n}\n')])
        self.assertIn('g_pring_fence[ring] = mtl_sub_commit();', mtl, 'the submission that fills the slot')

    def test_the_window_image_of_ocarina_of_time(self):
        """Its copy reads the game's window image: it waits for both queues, and the game gets the image back once it was read."""
        mtl = (NVN / 'nvn_mtl.m').read_text()
        waits = mtl[mtl.index('static void present_queue_waits('):]
        self.assertIn('for (int i = 0; i < 2; i++) if (t_pn_after && t_pn_after[i]) [q waitForEvent:g_aq_event[i] value:t_pn_after[i]];', waits[:waits.index('\n}\n')])
        # the points are read where the picture is queued, after the last submission that could draw into it
        queued = mtl.index('for (int i = 0; i < 2; i++) it->after[i] = g_aq.last[i];')
        self.assertLess(mtl.rindex('mtl_sub_commit();', 0, queued), queued)
        self.assertLess(mtl.index('if (g_present_q4 && t && ring < 0) present_reads(tex_mtl(t));'), queued)
        # a newer picture on the game's queue (one with a screenshot) can end first: the image stays with the copy that reads it
        reads = mtl[mtl.index('static uint64_t g_present_reads[3];'):]
        with tempfile.TemporaryDirectory() as tmp:
            src, exe = Path(tmp) / 'reads.c', Path(tmp) / 'reads'
            src.write_text(READS_PROBE % reads[:reads.index('#else')])
            subprocess.run(['clang', '-std=c11', '-Wall', '-Wextra', '-Werror', str(src), '-o', str(exe)], check=True)
            self.assertEqual(subprocess.run([str(exe)]).returncode, 0)
        self.assertIn('while ((g_pq_done < tk || present_copy_runs(tk)) && !atomic_load(&g_present_discard)) {', mtl)
        now = mtl[mtl.index('static int present_now(const tex_t *t, double period'):]
        now = now[:now.index('\n}\n')]
        steps = [now.index(x) for x in ('g_present_reads[alloc_i] = 0;', 'g_present_reads[alloc_i] = q != g_q4 && ring < 0 ? ticket : 0;', 'q4_commit_on(q, cb, o);')]
        self.assertEqual(steps, sorted(steps))
        # a wait can end while the display link still makes the copy (QueueFinish with a display that stands still)
        link = mtl[mtl.index('- (void)metalDisplayLink:'):]
        link = link[:link.index('\n}\n@end')]
        steps = [link.index(x) for x in ('if (interp < 0) g_present_taken = ticket;', 'submitted = present_now(', 'g_present_taken = 0; pthread_cond_broadcast(&g_pq_cv);')]
        self.assertEqual(steps, sorted(steps))

    def test_a_picture_is_shown_again_over_the_queue_of_its_first_copy(self):
        mtl = (NVN / 'nvn_mtl.m').read_text()
        now = mtl[mtl.index('static int present_now(const tex_t *t, double period'):]
        self.assertIn('q4_commit_on(q, cb, o);\n    if (interp < 0) g_pring_last_q = q;\n', now[:now.index('\n}\n')], 'a picture whose copy failed is not tried again at every refresh')
        again = mtl[mtl.index('static void present_again('):]
        again = again[:again.index('\n}\n')]
        self.assertIn('id<MTL4CommandQueue> q = g_pring_last_q;', again)
        self.assertNotIn('q = present_queue()', again)
        self.assertIn('g_pring_last = ring; g_pring_last_q = nil;', mtl, 'a picture that never went up is not shown again')

    def test_what_the_copy_reads_is_resident(self):
        mtl = (NVN / 'nvn_mtl.m').read_text()
        self.assertIn('[g_present_res addAllocation:(id<MTLAllocation>)r]; [g_present_res commit];', mtl)
        self.assertIn('[g_present_res removeAllocation:(id<MTLAllocation>)r];', mtl)
        self.assertIn('if (g_present_q4) [g_present_q4 addResidencySet:layer.residencySet];', mtl)
        for name in ('g_present_uv', 'g_fps_uv', 'g_shd_uv', 'g_load_uv', 'g_fps_tex', 'g_shd_tex', 'g_load_tex'):
            self.assertIn(f'[g_present_res addAllocation:{name}[i]];', mtl)
        # pictures that need more than that stay on the game's queue
        self.assertIn('!mfx_target() && !(mfxup_enabled() && mfxup_output_enabled()) && !vr_enabled() ? g_present_q4 : g_q4', mtl)
        self.assertIn('if (!grab && !grab_game && (ring >= 0 ? src == g_pring[ring] : t_pn_after && interp < 0 && !hdrFrame)) q = present_queue();', mtl)


if __name__ == '__main__':
    unittest.main()
