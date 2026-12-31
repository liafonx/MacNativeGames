"""Tears of the Kingdom NS2 on the Mac: the scheduler's lock and sleeps (shared/runtime/sched_lock.h). Every fifth thread of
the game slept on the old lock, 3 to 11 ms a frame, and half of the late frames came from that. tests/sched_stress.c runs the
scheduler under load with this lock and with the old one (TOTK_SCHED_LOCK=0). macOS on Apple silicon with clang."""
import os
import platform
import re
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_file_handles import GAMES, GENERATED, includes  # noqa: E402
from test_writeback_pool_end import MISSING, clang, stand_ins  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
THREADS = GAMES / 'totk/runtime/threads.c'
TK2 = ['-DGAME_TOTK_RT=1', '-DGAME_TOTK2=1', '-DGAME_NS2=1']


def built(out):
    """The stress program on that scheduler; what a missing part of the runtime would do is not needed here (stand_ins)."""
    for header, text in GENERATED.items():
        (out / header).write_text(text)
    switches = ['-std=gnu11', '-O2', '-w', '-mmacosx-version-min=26.0', *TK2, f'-DTHREADS="{THREADS}"', *includes(GAMES / 'totk'), f'-I{out}']
    objects, exe, rest = [], out / 'stress', out / 'rest'
    for source in (ROOT / 'tests/sched_stress.c', GAMES / 'totk/runtime/thread_enter.S'):
        objects.append(out / f'{source.stem}.o')
        made = clang(*switches, '-c', source, '-o', objects[-1])
        if made.returncode:
            raise AssertionError(made.stderr[-3000:])
    missing = set(MISSING.findall(clang(*objects, '-o', exe).stderr))
    rest.with_suffix('.s').write_text(stand_ins(missing, objects))
    clang('-c', rest.with_suffix('.s'), '-o', rest.with_suffix('.o'))
    linked = clang(*objects, rest.with_suffix('.o'), '-o', exe)
    if linked.returncode:
        raise AssertionError(linked.stderr[-3000:])
    return exe


@unittest.skipUnless(sys.platform == 'darwin' and platform.machine() == 'arm64', 'macOS on Apple silicon')
class SchedLock(unittest.TestCase):
    def test_under_load(self):
        with tempfile.TemporaryDirectory() as tmp:
            exe = built(Path(tmp))
            for mode in ('1', '0'):
                with self.subTest(TOTK_SCHED_LOCK=mode):
                    run = subprocess.run([str(exe), '3', '12'], capture_output=True, text=True, timeout=60, env={**os.environ, 'TOTK_SCHED_LOCK': mode})
                    self.assertEqual(run.returncode, 0, run.stdout + run.stderr[-3000:])
                    self.assertIn('scheduler ok', run.stdout)

    def test_every_call_on_the_lock_and_the_sleeps(self):
        """After the include no call goes to the old mutex or the old conditions: one that did would leave a lock that nobody holds."""
        with tempfile.TemporaryDirectory() as tmp:
            for header, text in GENERATED.items():
                (Path(tmp) / header).write_text(text)
            text = clang('-E', '-P', '-std=gnu11', '-w', '-mmacosx-version-min=26.0', *TK2, *includes(GAMES / 'totk'), f'-I{tmp}', THREADS).stdout
        old, scheduler = text.split('static int g_wait_for(', 1)
        scheduler = scheduler.split('\n}\n', 1)[1]
        calls = set(re.findall(r'pthread_(?:mutex|cond)_\w+\([^;]*?[,)]', scheduler))
        self.assertEqual({call for call in calls if not re.match(r'pthread_cond_(?:init|destroy)\(&t->cv', call)}, set())
        self.assertRegex(scheduler, r'g_trylock\(&G\)')
        self.assertGreater(len(re.findall(r'g_lock\(&G\)', scheduler)), 30)

    def test_only_tears_of_the_kingdom_ns2(self):
        text = THREADS.read_text()
        self.assertEqual(text.count('#include "sched_lock.h"'), 1)
        self.assertIn('#if defined(GAME_TOTK2) && !TARGET_OS_IPHONE\n#define SCHED_FAST 1', text)


if __name__ == '__main__':
    unittest.main()
