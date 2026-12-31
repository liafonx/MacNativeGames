"""Tears of the Kingdom NS2 with the log on (shared/runtime/crash_log.h): a thread that prints a line does not wait for the
disk, and the log has every line, in each thread's order, the reason of the end last. A flight over Hyrule stood still for
146 ms while three threads of the game waited for write() with their virtual cores (2026-12-31)."""
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROGRAM = r'''
#include "crash_log.h"
static void *printer(void *a) { for (int i = 0; i < 5000; i++) fprintf(stderr, "%d %d\n", (int)(intptr_t)a, i); return NULL; }
int main(int argc, char **argv) {
  (void)argc; const char *mode = argv[1];
  int f = open(argv[2], O_WRONLY | O_CREAT | O_TRUNC, 0644); dup2(f, 1); dup2(f, 2); close(f);
  crash_log_start();
  if (!strcmp(mode, "hang")) {   /* the disk takes nothing: as if the writer were in write() until the end */
    while (__atomic_exchange_n(&crash_lines_busy, 1, __ATOMIC_SEQ_CST)) usleep(100);
    for (int i = 0; i < 1000; i++) fprintf(stderr, "0 %d\n", i);
    printf("0 1000\n"); fflush(stdout);
    struct stat st; if (fstat(2, &st) || st.st_size) _exit(3);
    __atomic_store_n(&crash_lines_busy, 0, __ATOMIC_SEQ_CST);
  } else if (!strcmp(mode, "full")) {   /* more than the ring holds, faster than a disk */
    char b[900]; memset(b, 'x', sizeof b - 1); b[sizeof b - 1] = 0;
    for (int i = 0; i < 5000; i++) fprintf(stderr, "0 %d %s\n", i, b);
  } else {
    pthread_t t[4]; for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, printer, (void *)(intptr_t)i);
    for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
  }
  mng__exit(0, "exit-close", "the window's close button");
}
'''


@unittest.skipUnless(sys.platform == 'darwin', 'the crash log is for macOS')
class LogLines(unittest.TestCase):
    def test_no_line_waits_and_none_is_lost(self):
        with tempfile.TemporaryDirectory() as tmp:
            source, exe = Path(tmp) / 'lines.c', Path(tmp) / 'lines'
            source.write_text(PROGRAM)
            subprocess.run(['xcrun', 'clang', '-std=gnu11', '-O1', '-Wall', '-Wextra', '-Werror', '-DGAME_TOTK2', f'-I{ROOT / "shared/runtime"}',
                            str(source), '-o', str(exe)], check=True)
            for mode, threads, lines in (('hang', 1, 1001), ('full', 1, 5000), ('threads', 4, 5000)):
                with self.subTest(mode=mode):
                    log = Path(tmp) / f'{mode}.log'
                    subprocess.run([str(exe), mode, str(log)], env={'HOME': tmp, 'PATH': '/usr/bin:/bin'}, timeout=60, check=True)
                    text = log.read_text().splitlines()
                    self.assertEqual(text[-1], "[exit] exit-close (code 0): the window's close button")
                    seen = [[] for _ in range(threads)]
                    for line in text[:-1]:
                        thread, number = line.split()[:2]
                        seen[int(thread)].append(int(number))
                    self.assertEqual(seen, [list(range(lines))] * threads)


if __name__ == '__main__':
    unittest.main()
