"""Tears of the Kingdom NS2: a file call gives its virtual core up while it waits for the drive, as a request to the file
system service does on the Switch (2026-12-31: the flush after an autosave held a core for 5 ms, four times after each landing)."""
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUNTIME = ROOT / 'games/totk/runtime'


def body(src, head):
    start = src.index(head)
    return src[start:src.index('\n}\n', start)]


class FileCallsGiveTheCoreUp(unittest.TestCase):
    def test_only_this_game(self):
        src = (RUNTIME / 'fs_host.c').read_text()
        self.assertIn('#ifdef GAME_TOTK2\n#define FS_AWAY __attribute__((cleanup(runtime_core_back))) int fs_away_ = runtime_core_away();\n'
                      '#else\n#define FS_AWAY\n#endif\n', src)

    def test_every_call_that_waits_for_the_drive(self):
        src = (RUNTIME / 'fs_host.c').read_text()
        for head, waits in (('static unsigned read_file(', ('runtime_romfs_read(', 'pread(')), ('static unsigned write_file(', ('pwrite(',)),
                            ('static unsigned set_file_size(', ('ftruncate(',)), ('static unsigned flush_file(', ('F_FULLFSYNC',)),
                            ('static unsigned commit(', ('F_FULLFSYNC',))):
            code = body(src, head)
            self.assertIn('FS_AWAY', code, head)
            for call in waits:
                self.assertLess(code.index('FS_AWAY'), code.index(call), f'{head} {call}')

    def test_the_fog_map_of_a_save(self):
        code = body((RUNTIME / 'tk2_fog.h').read_text(), 'void totk_fog_save_opened(')
        self.assertIn('__attribute__((cleanup(runtime_core_back))) int off_core = runtime_core_away();', code)


if __name__ == '__main__':
    unittest.main()
