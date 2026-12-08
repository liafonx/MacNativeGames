"""Read the TOTK drop recorder's TSV fixture: causes, contributors, filters, summary and the CLI."""
import contextlib
import importlib.util
import io
import tempfile
import unittest
from datetime import datetime
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
FIXTURE = ROOT / 'tests' / 'drops_report_fixture.tsv'
spec = importlib.util.spec_from_file_location('drops_report', ROOT / 'games' / 'totk' / 'scripts' / 'drops_report.py')
dr = importlib.util.module_from_spec(spec)
spec.loader.exec_module(dr)

LOG = dr.parse(FIXTURE.read_text(encoding='utf-8'))
ALL = [(d, s) for s in LOG.sessions for d in s.drops]
BY_ID = {(i, d.id): (d, s) for i, s in enumerate(LOG.sessions) for d in s.drops}


def cls(session, drop_id):
    d, s = BY_ID[(session, drop_id)]
    return dr.classify(d, s)


def run_main(*args):
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        code = dr.main([str(a) for a in args])
    return code, out.getvalue(), err.getvalue()


def drop_ids(text):
    """The drop ids a report covers, found by their start times (t=... s)."""
    return [d.id for d, _ in ALL if f't={d.row["t"]:.0f} s' in text]


class Parse(unittest.TestCase):
    def test_sessions_and_pairing(self):
        self.assertEqual(len(LOG.sessions), 2)
        self.assertEqual([d.id for d in LOG.sessions[0].drops], [1, 2, 3, 4])
        self.assertEqual([d.id for d in LOG.sessions[1].drops], list(range(5, 15)))
        self.assertEqual([len(s.mems) for s in LOG.sessions], [2, 1])
        self.assertEqual(LOG.sessions[0].row['ram_mb'], 16384.0)

    def test_values(self):
        d, _ = BY_ID[(1, 12)]
        self.assertIsNone(d.row['ft_p50'])
        self.assertEqual(d.row['stall_s'], 1.0)
        self.assertEqual(d.row['future_key'], 7.0)
        self.assertEqual(BY_ID[(0, 3)][0].row['top'].split(',')[0], 'mds_stores:1.80')

    def test_comments_unknown_kinds_and_split_on_first_equals(self):
        log = dr.parse('# totk-drops v1\nsession\tram_mb=100\nweird\tx=1\ndrop_start\tid=1\tt=5\tthr=a=b\n')
        self.assertEqual(len(log.sessions), 1)
        self.assertEqual(log.sessions[0].drops[0].start['thr'], 'a=b')
        self.assertEqual(log.truncated, 0)

    def test_truncated_last_line(self):
        self.assertEqual(LOG.truncated, 1)
        d, _ = BY_ID[(1, 14)]
        self.assertTrue(d.partial)
        self.assertEqual(dr.parse('session\tram_mb=1\nmem\tt=3').truncated, 1)
        self.assertEqual(dr.parse('session\tram_mb=1\nmem\tt=3').sessions[0].mems, [])


class Causes(unittest.TestCase):
    def check(self, session, drop_id, cause, label_part=''):
        got, label, notes = cls(session, drop_id)
        self.assertEqual(got, cause, (drop_id, label))
        self.assertIn(label_part, label)
        return notes

    def has(self, notes, *parts):
        for part in parts:
            self.assertTrue(any(part in n for n in notes), (part, notes))

    def test_thermal_with_gpu_bound_also(self):
        self.has(self.check(0, 1, 'thermal'), 'also: GPU-bound')

    def test_memory_pressure(self):
        notes = self.check(0, 2, 'memory pressure')
        self.has(notes, 'swap +600 MB', 'page-ins 40.0/s (5.0/s before)')

    def test_background_load_names_process(self):
        self.check(0, 3, 'background load', 'mds_stores')

    def test_shader_compile(self):
        self.check(0, 4, 'shader compile')

    def test_texture_streaming(self):
        self.check(1, 5, 'texture streaming')

    def test_gpu_bound_at_lowest_step(self):
        self.check(1, 6, 'GPU-bound', 'at the lowest step (2760x1552)')

    def test_gpu_bound_without_lowest_step(self):
        _, label, _ = cls(1, 13)
        self.assertNotIn('lowest step', label)

    def test_cpu_bound_names_thread_and_interval(self):
        notes = self.check(1, 7, 'game-thread CPU-bound', 'g h0x1d main+0x1a2b3c')
        self.has(notes, 'interval >= 2 for 62% of frames')

    def test_stall(self):
        self.has(self.check(1, 8, 'stall'), '3 hitches')

    def test_unknown_without_contributors(self):
        self.assertEqual(self.check(1, 9, 'unknown'), [])

    def test_unknown_with_contributors(self):
        notes = self.check(1, 10, 'unknown')
        self.has(notes, 'swap +500 MB', 'page-ins 6.0/s (2.4/s before)', '35% in kernel', 'on battery', 'Low Power Mode')

    def test_stall_with_missing_values(self):
        self.assertEqual(self.check(1, 12, 'stall'), [])

    def test_gpu_bound_with_other_load_contributor(self):
        self.has(self.check(1, 13, 'GPU-bound'), 'other load 2.6 cores (Time Machine:1.40)')

    def test_mac_memory_pressure(self):
        # 2026-12-08 test run: macOS swapped and compressed while the game streamed textures; the kernel's CPU is unnamed
        d, s = BY_ID[(0, 3)]
        row = dict(d.row, pressure_max=2.0, swap0_mb=3045.0, swap1_mb=3778.0, sys_comp_s=129.9, other_cores=2.89,
                   top='CodexBar:0.56,spotlightknowledged.updater:0.09')
        cause, label, notes = dr.classify(row, s)
        self.assertEqual(cause, 'memory pressure')
        self.assertIn('on the Mac (swap +733 MB, compression 130 MB/s)', label)
        self.assertIn('also: background load', notes)
        cause, label, _ = dr.classify(dict(row, pressure_max=1.0), s)
        self.assertEqual(cause, 'background load')
        self.assertIn('2.89 cores, 2.2 unnamed', label)

    def test_cpu_bound_needs_gpu_coverage(self):
        d, s = BY_ID[(1, 7)]
        thin = dict(d.row, thr_pct=92.0, gpu_ms=10.0, ft_p50=24.0, gpu_n=3.0, frames=700.0)
        self.assertEqual(dr.classify(thin, s)[0], 'unknown')
        covered = dict(thin, gpu_n=680.0)
        self.assertEqual(dr.classify(covered, s)[0], 'game-thread CPU-bound')

    def test_missing_input_does_not_match(self):
        d, s = BY_ID[(1, 9)]
        row = dict(d.row, thermal=None, lowpower=1, game_cores=None)
        self.assertEqual(dr.classify(row, s)[0], 'unknown')
        row = dict(d.row, make_ms=5000.0, dur=None, pso_n=9.0)
        self.assertEqual(dr.classify(row, s)[0], 'unknown')

    def test_footprint_contributor_at_ninety_percent(self):
        d, s = BY_ID[(1, 9)]
        notes = dr.classify(dict(d.row, fp_max_mb=0.9 * s.row['ram_mb']), s)[2]
        self.assertTrue(any(n.startswith('footprint') for n in notes))

    def test_partial_drops(self):
        for i in (11, 14):
            self.assertTrue(BY_ID[(1, i)][0].partial)
        line, cause = dr.drop_line(*BY_ID[(1, 11)])
        self.assertIsNone(cause)
        self.assertIn('partial: no end row (game closed or killed)', line)


class TornRows(unittest.TestCase):
    # What the recorder writes after a kill: the cut row, then at the next start "\ttorn=1\n" and the new session.
    TORN = ('# totk-drops v1\nsession\twall=2026-12-08T10:00:00+0800\tram_mb=16384\n'
            'drop_start\tid=1\twall=2026-12-08T10:10:00+0800\tt=600\tfps_base=61.0\tfps=44.0\n'
            'drop\tid=1\twall=2026-12-08T10:10:00+0800\tt=600\tdu' '\ttorn=1\n'
            'session\twall=2026-12-08T11:00:00+0800\tram_mb=16384\n'
            'drop_start\tid=1\twall=2026-12-08T11:20:00+0800\tt=1200\tfps_base=61.0\tfps=44.0\n')

    def test_torn_row_is_skipped(self):
        log = dr.parse(self.TORN)
        self.assertEqual(len(log.sessions), 2)
        self.assertEqual(log.sessions[1].row['ram_mb'], 16384.0)
        self.assertTrue(log.sessions[0].drops[0].partial)
        self.assertEqual(len(log.sessions[1].drops), 1)
        self.assertTrue(log.sessions[1].drops[0].partial)
        text = dr.report(log)
        self.assertIn('2 drops, 2 partial', text)
        self.assertIn(dr.PARTIAL_TEXT, text)

    def test_fixture_cut_then_restarted(self):
        text = FIXTURE.read_text(encoding='utf-8') + '\ttorn=1\nsession\twall=2026-12-09T09:00:00+0800\tram_mb=16384\n'
        log = dr.parse(text)
        self.assertEqual(len(log.sessions), 3)
        self.assertEqual(log.truncated, 0)
        self.assertTrue(next(d for d in log.sessions[1].drops if d.id == 14).partial)

    def test_wrong_type_value_is_missing(self):
        text = ('session\tram_mb=lots\ndrop\tid=1\tt=5\tdur=abc\tthermal=hot\tgpu_ms=nan\tft_p50=inf\tthr_pct=x\t'
                'scene_min=big\twall=never\tpower=ac\n')
        log = dr.parse(text)
        row = log.sessions[0].drops[0].row
        for key in ('dur', 'thermal', 'gpu_ms', 'ft_p50', 'thr_pct'):
            self.assertIsNone(row[key], key)
        self.assertIsNone(log.sessions[0].row['ram_mb'])
        report = dr.report(log, since=datetime(2000, 1, 1), mem=True)
        self.assertIn('0 drops', report)
        self.assertIn('1 drops, 0 partial; unknown 1', dr.report(log))


class Report(unittest.TestCase):
    def test_one_line_per_drop_in_file_order(self):
        lines = dr.report(LOG).split('\n')
        self.assertEqual(len(lines), 15)
        self.assertTrue(lines[0].startswith('2026-12-07 19:40:02  t=2290 s  25 s  fps 61 -> 45 (min 40)  thermal'))
        self.assertIn('fps 61 -> 46.5 (min 40)  GPU-bound at the lowest step (2760x1552)', lines[5])
        self.assertEqual(drop_ids('\n'.join(lines[:-1])), list(range(1, 15)))

    def test_summary(self):
        summary = dr.report(LOG).split('\n')[-1]
        self.assertTrue(summary.startswith('14 drops, 2 partial; '), summary)
        for part in ('thermal 1', 'memory pressure 1', 'background load 1', 'shader compile 1', 'texture streaming 1',
                     'GPU-bound 2', 'game-thread CPU-bound 1', 'stall 2', 'unknown 2'):
            self.assertIn(part, summary)
        self.assertTrue(summary.endswith('1 truncated last line skipped'))

    def test_no_truncated_note_for_whole_file(self):
        text = FIXTURE.read_text(encoding='utf-8').rsplit('\n', 1)[0] + '\n'
        self.assertNotIn('truncated', dr.report(dr.parse(text)))

    def test_last_session(self):
        text = dr.report(LOG, last_session=True)
        self.assertEqual(drop_ids(text), list(range(5, 15)))

    def test_since_local_time(self):
        since = datetime(2026, 12, 8, 21, 0)
        expected = [d.id for d, _ in ALL if dr.local_time(d.row['wall']) >= since]
        self.assertEqual(drop_ids(dr.report(LOG, since=since)), expected)
        self.assertEqual(dr.parse_since('2026-12-08T21:00'), since)
        self.assertEqual(dr.parse_since('2026-12-08'), datetime(2026, 12, 8))

    def test_since_keeps_later_drops(self):
        since = dr.local_time(BY_ID[(1, 9)][0].row['wall'])
        self.assertEqual(drop_ids(dr.report(LOG, since=since)), list(range(9, 15)))

    def test_mem_table(self):
        lines = dr.report(LOG, mem=True).split('\n\n', 1)[1].split('\n')
        self.assertEqual(len(lines), 4)
        self.assertTrue(lines[0].startswith('wall'))
        self.assertIn('idle copies', lines[0])
        self.assertIn('3456x1944', lines[1])
        self.assertIn('2760x1552', lines[2])
        self.assertEqual(lines[3].split()[2:], ['5400', '-', '-', '-', '11800', '-', '-', '-', '-', '-', '57.9', '-'])
        last = dr.report(LOG, last_session=True, mem=True).split('\n\n', 1)[1].split('\n')
        self.assertEqual(len(last), 2)


class Cli(unittest.TestCase):
    def test_missing_file(self):
        with tempfile.TemporaryDirectory() as tmp:
            code, out, err = run_main(Path(tmp) / 'none.tsv')
        self.assertEqual(code, 1)
        self.assertEqual(out, '')
        self.assertIn('no file', err)

    def test_prints_report(self):
        code, out, _ = run_main(FIXTURE, '--last-session', '--mem')
        self.assertEqual(code, 0)
        self.assertEqual(drop_ids(out), list(range(5, 15)))
        self.assertIn('idle copies', out)


if __name__ == '__main__':
    unittest.main()
