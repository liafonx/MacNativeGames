"""Tears of the Kingdom NS2's game-code patches (games/totk/runtime/tk2_patches.h through game_patches_ns2.c, GAME_TOTK2),
compiled without game files against a module image laid out as the NS2 main that holds the verified words at every site
(tests/test_tk2_patches.c).

- The real-time frame step: without it the game advanced one fixed 1/60 s step per presented frame, so uncapped at 98 fps
  its clock ran 50 minutes in 30 s where the Switch 1 version's ran 30. With it the clock ran 0.935 game minutes a second
  against the Switch 1 version's 0.957 (same save, a picture every 2 s, 2026-12-10). Checked: the patched words, the data
  page the game reads, the mean of the last five present intervals with its hitch cut and restart, and "framestep".
- The trampoline check and the fade counters: 1.4.3's high-frame-rate fixes at the NS2 Edition's own sites, in veneers
  in the patch-area tail. Checked: every site and veneer word, and the branch back.
- At least one physics step a frame (shared/runtime/physics_steps.h): the calls at both places that count the steps, and
  their veneer; tests/test_physics_steps.py runs that code.
- Cloth and hair get no patch: the NS2 Edition's clock already includes the frame ratio (the header's comment).
- The settings panel's resolution (tk2_canvas.h; user 2026-12-11: "[分辨率 1080p, 画面比例 16:9] 为什么 不能调整？"): the
  game's display-0 setter, its "publish?" test and its publication go through three veneers, so the game's own size is
  what the game sets and a requested canvas is published by the game's own code on its own thread. Checked: the
  branches, the words they rely on, and what the veneers do, run by a small interpreter of the instructions they use
  (any other fails) against the game's flow at those words: no register they do not own changes, the game draws at,
  publishes and crops to each picked size once, back to its own size after other sizes (run r1-res had read the
  previous request back as the game's own), a size the game sets later followed or kept under a pick, and the scaled
  output (flags bit 4) left to the game. The modes the panel gets: nothing before the game set its canvas, then its own
  2048x1152, 720p and 2K (with MetalFX as on 1.4.3), the screen size (as 1.4.3's: the main display's largest 16:9 size,
  where the heaps hold it and it is none of 2K, 4K and 5K), and 4K and 4K + MetalFX to 5K (1.4.3's picture_4k_to_5k: the
  4K canvas, MetalFX to a fixed 5120x2880) only with the 3840x2160 heap overlay build_app.py makes (the
  game's own heaps crashed above 2560x1440; with the overlay its 4K canvas ran, run i4-canvas), whose extra_kib grows
  the application pool.
- The settings panel's aspect ratio (aspect_patch.h through tk2_patches.h patch_aspect, as on 1.4.3; same user question,
  the "画面比例 16:9" row): the four places that hand sead's perspective projection its ratio (+0xb0) are 1.4.3's four
  (camera update, camera setup, two viewports), the words around them the same. Checked: each site's B to its stub,
  every stub word decoded (the game's instruction, the data page's ratio at +56 in its place while one is set, the
  branch back), the store after each site kept, the panel's ratios (16:10, 21:9, 32:9, a window's shape) on the data
  page and 16:9 as 0, out-of-range ratios refused, the canvas's slots beside it untouched, and TOTK_ASPECT=21:9 as the
  starting ratio. The stubs stay in with every switch off, as on 1.4.3: with no ratio they keep the game's own value.
- The telescope's vertical aim, the event-skip sound stop and the dynamic resolution: 1.4.3's patches at the NS2
  Edition's own sites (the same instructions around each, the controller's budget table and level list as 1.4.3's).
  Checked: every site and veneer word, the fixed 100 % scale by default, under TOTK_FIXED_RES=0 the GPU time the host
  hands the data page and the 95-70 % levels veneer around the game's level builder, and the layout table of the
  patch-area tail and the data page (no two rows overlap, all within the verified tail).
- Suit auto-equip (tk2_suit.h, 1.4.3's play-only mod): the pouch screen's call of PouchMgr::equip, the pouch figure's
  call that dresses a changed slot and the two comparator calls of the "by set" sort go through one veneer each to the
  host's hooks. Checked: the calls, the veneers, the first word of every game function the hooks call, and
  TOTK_SUIT_EQUIP=0 leaving all of it as shipped. The hooks themselves run against stand-ins of those functions
  (test_tk2_suit.h): the figure gets every changed armour slot in one update, a pick counts one use of its set, the
  count is read back from the profile, and the sort puts the set used more often first.
- Fog-of-war map (tk2_fog.h, 1.4.3's play-only mod): the Hero's Path writer, the shrine icon query, the big map's name
  call, the cave icons' two queries (caves and chasms) and the Depths icon query go through one veneer to the host's
  hook, only with a fog table (TOTK_FOG_TABLE; here an empty one, one with a cave, or one with a cave, a Depths icon and
  a Lightroot) and a Metal side the runtime finds by name (the harness stands one in). Checked: the six calls, the
  veneer, the Metal side's start with the table, the cave icon calls patched only for a table with a cave and not with
  TOTK_FOG_CAVES=0 or TOTK_FOG_SHRINE_PCT=0, the Depths icon call patched only for a table with Depths icons and
  Lightroots and not with TOTK_FOG_DEPTHS=0 or TOTK_FOG_SHRINE_PCT=0, TOTK_FOG_SHRINES=0 patching the Hero's Path call
  alone, and no table or TOTK_FOG=0 leaving all of it as shipped.
- Sale-list guard (tk2_sale_guard.h): the for-sale list's count call goes through a veneer that goes on to the count
  with a ForSale node and, without one, to the host's hook, which logs the target and gives a count of 0. Checked: the
  call, the veneer, the words it relies on, the hook's count, and TOTK_SALE_GUARD=0 leaving all of it as shipped.
- TOTK_PCHTXT (pchtxt.h, as on 1.4.3): a line is applied before the patches; a line on a site of tk2_pchtxt_sites.h
  stops the start. That table is kept equal to the rewriter's signed jump tables for this build (scripts/patch_sites.py)
  and every word the patches check (this harness's SITES).
- TOTK_REALTIME=0, TOTK_HIGHFPS_FIX=0, TOTK_FADE_FIX=0 and TOTK_OUTPUT_RES=0 leave what they cover as shipped; a module
  whose code differs, or whose veneer space is in use, is refused."""
from pathlib import Path
import ast
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
TOTK = ROOT / 'games/totk'
SWITCHES = ('TOTK_PCHTXT', 'TOTK_REALTIME', 'TOTK_HIGHFPS_FIX', 'TOTK_FADE_FIX', 'TOTK_EXCL_ACQUIRE', 'TOTK_OUTPUT_RES',
            'TOTK_ROMFS_PATCHES_OUT', 'TOTK_ASPECT', 'TOTK_ASPECT_VERT', 'TOTK_TELESCOPE_REALTIME', 'TOTK_FIXED_RES',
            'TOTK_DRS_TARGET_MS', 'TOTK_DRS_STEPS', 'TOTK_SUIT_EQUIP', 'TOTK_SALE_GUARD', 'TOTK_FOG', 'TOTK_FOG_TABLE', 'TOTK_FOG_SHRINES',
            'TOTK_FOG_CAVES', 'TOTK_FOG_DEPTHS', 'TOTK_FOG_ROOT_RADIUS', 'TOTK_FOG_SHRINE_DIM', 'TOTK_FOG_SHRINE_PCT', 'TOTK_FOG_RADIUS', 'TOTK_FOG_DARK', 'TOTK_FOG_LOG', 'TOTK_PROFILE_DIR',
            'TOTK_LOD_SCALE', 'TOTK_FAR_SCALE', 'TOTK_FOV_SCALE', 'TOTK_SHADOW_SCALE', 'TOTK_EXPORT_IOS', 'TOTK_VR_HEADLOOK',
            'TOTK_VR_CONTROL', 'TOTK_CAMERA_SETTINGS', 'TOTK_RENDER_RES', 'TOTK_RESOURCE_EXTRA_MB', 'TOTK_ROMFS_MODS',
            'TOTK_APP_POOL', 'TOTK_MOUSE_DIRECT', 'TOTK_AUTO_ATTACH', 'TOTK_AUTO_ATTACH_LOG', 'TOTK_SURVEY',
            'TOTK_TEXTURE_CACHE_MIB')
ASPECT_LINE = ('Tears of the Kingdom NS2 aspect ratio: the settings panel picks Auto / 16:9 / 16:10 / 21:9 / 32:9, starts at %s; '
               '4 site(s), vertical view kept below 16:9')
OVERLAY_SCRIPT = TOTK / 'scripts/make_output_res_overlay.py'
TK2_4K_EXTRA_KIB = 536576   # make_output_res_overlay.py --version tk2 3840x2160 (run i4-canvas, 2026-12-11)
TK2_5K_EXTRA_KIB = 1118208  # make_output_res_overlay.py --version tk2 5120x2880 (the same formula, 6.25 times the pixels)


@unittest.skipUnless(sys.platform == 'darwin', 'the runtime builds on macOS')
class Tk2Patches(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        compiler = shutil.which('cc') or shutil.which('clang')
        if not compiler:
            raise unittest.SkipTest('A C compiler is required for the patch harness')
        cls.directory = tempfile.TemporaryDirectory()
        cls.executable = Path(cls.directory.name) / 'test-tk2-patches'
        build = subprocess.run(
            [compiler, '-std=c11', '-Wall', '-Wextra', '-Werror', '-Wno-deprecated-declarations',
             '-DGAME_TOTK2=1', '-DGAME_NS2=1', '-I' + str(TOTK / 'runtime'),
             '-I' + str(TOTK / 'third_party/d2r_gfx/gfx/nvn/include'),
             str(ROOT / 'tests/test_tk2_patches.c'), str(TOTK / 'runtime/game_patches_ns2.c'),
             str(TOTK / 'runtime/auto_attach.c'),
             '-framework', 'CoreGraphics', '-framework', 'CoreFoundation', '-o', str(cls.executable)],
            capture_output=True, text=True)
        if build.returncode:
            cls.directory.cleanup()
            raise AssertionError(build.stdout + build.stderr)

    @classmethod
    def tearDownClass(cls):
        cls.directory.cleanup()

    def run_mode(self, mode, *arguments, **env):
        environment = {k: v for k, v in os.environ.items() if k not in SWITCHES}
        environment.update(env)
        # in an empty folder: the runtime looks for the heap overlay under extracted/tk2/romfs-patches-out by default
        return subprocess.run([str(self.executable), mode, *arguments], capture_output=True, text=True, env=environment, timeout=60,
                              cwd=self.directory.name)

    def assert_passes(self, mode, *arguments, **env):
        result = self.run_mode(mode, *arguments, **env)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn(f'0 failures; {mode}', result.stdout)
        return result

    def test_every_patch_in_place(self):
        result = self.assert_passes('patch')
        self.assertIn('real-time frame step: producer and second path at 9 guarded words', result.stderr)
        self.assertIn('trampoline check at the game\'s own 60 Hz scale', result.stderr)
        self.assertIn('fade counters at least 1 at 4 sites', result.stderr)
        self.assertIn('at least one physics step a frame at 2 sites', result.stderr)
        self.assertIn('resolution: up to 2560x1440 (the game\'s own heaps; no 3840x2160 heap overlay in this app)', result.stderr)
        self.assertIn('canvas: the settings panel picks it up to 2560x1440', result.stderr)
        self.assertIn(ASPECT_LINE % '16:9', result.stderr)   # Auto is a choice, never the start
        self.assertIn('telescope vertical aim takes the frame ratio (main+0x2470e9c)', result.stderr)
        self.assertIn('event-skip sound stop also at an immediate duck release (4 words)', result.stderr)
        self.assertIn('fixed resolution: the dynamic resolution scale is held at 100 %', result.stderr)
        self.assertIn('suit auto-equip hook enabled (main+0x221a160', result.stderr)
        self.assertIn('sale-list guard enabled (main+0x21d8374', result.stderr)
        self.assertIn('sale-list guard: Test_Actor (record ', result.stderr)
        self.assertIn('fog map off: table user-data/fog-map/totk_fog.bin: missing', result.stderr)
        self.assertNotIn('render resolution (TOTK_RENDER_RES)', result.stderr)
        self.assertIn('Tears of the Kingdom NS2 effects page: LOD distance x1 at 12 sites, render distance x1, field of view '
                      'scaled, shadow resolution x1 (cascades and the sun\'s map), depth of field on', result.stderr)

    def fog_table(self, content=None, cave=False, depths=False, well=False, icons=False):
        """A fog table with no tiles, shrines or towers: the 80-byte header and a region map of 255 (no tower) a cell.
        cave: one tower and one cave of its region (a place record of kind 1). depths: one Depths icon (kind 3) and one
        Lightroot (the section after the region map, named at header +72 and +76). well: one well (kind 4). icons: the
        places, the tower and its region of 3 x 3 cells that test_tk2_fog.h describes."""
        regions = bytearray(b'\xff' * 750 * 625)
        places = struct.pack('<IffBBBB', 0x1234, 100, 200, 1, 0, 0, 1) if cave else b''
        places += struct.pack('<IffBBBB', 0x9abc, 300, 400, 2, 0, 255, 3) if depths else b''
        places += struct.pack('<IffBBBB', 0x2468, 100, 300, 1, 0, 255, 4) if well else b''
        if icons:
            for name, tower, kind in ((0x1111, 255, 1), (0x3333, 255, 2), (0x2222, 255, 4), (0x4444, 0, 4)):
                places += struct.pack('<IffBBBB', name, 1000, 1000, 1, 0, tower, kind)
            for row in range(374, 377):
                regions[row * 750 + 436:row * 750 + 439] = bytes(3)
        towers = struct.pack('<Iff', 0x5678, 0, 0) + bytes(4) if cave or icons else b''
        roots = struct.pack('<Iff', 0xdef0, 310, 410) if depths else b''
        tower_off = 80 + len(places)
        region = tower_off + len(towers)
        header = b'TOTKFOGT' + struct.pack('<I', 1) + struct.pack('<3I', 0, len(places) // 16, len(towers) // 16) + \
            struct.pack('<4I', 80, 80, tower_off, region) + struct.pack('<2I', 750, 625) + struct.pack('<5I', 0, 0, 0, 0, 0) + \
            struct.pack('<I', region + len(regions) + len(roots)) + struct.pack('<2I', len(roots) // 12, region + len(regions) if roots else 0)
        path = Path(tempfile.mkdtemp(dir=self.directory.name)) / 'totk_fog.bin'
        path.write_bytes(header + places + towers + regions + roots if content is None else content)
        return str(path)

    def test_fog_map(self):
        """With a fog table three calls go to one veneer and the Metal side starts, the three cave icon calls too when the
        table holds a cave or a well, the Depths icon call when it holds Depths icons and Lightroots; TOTK_FOG_CAVES=0,
        TOTK_FOG_DEPTHS=0 or TOTK_FOG_SHRINE_PCT=0 leaves those calls alone, TOTK_FOG_SHRINES=0 keeps the Hero's Path call
        only; no table, a bad one or TOTK_FOG=0 leaves the game as shipped."""
        table = self.fog_table()
        result = self.assert_passes('fog', TOTK_FOG_TABLE=table)
        self.assertIn(f'fog map on (NS2 1.4.3, table {table}): reveal radius 60 m, unvisited keeps 30%; shrines on at 65% of a region, '
                      'tower shares on the big map; 0 caves, 0 wells and 0 chasms off; 0 Depths icons and 0 Lightroots off (TOTK_FOG=0 off); veneer main+0x', result.stderr)
        result = self.assert_passes('fog-no-shrines', TOTK_FOG_TABLE=table, TOTK_FOG_SHRINES='0')
        self.assertIn('shrines off at 65% of a region; 0 caves, 0 wells and 0 chasms off; 0 Depths icons and 0 Lightroots off (TOTK_FOG=0 off)', result.stderr)
        caves = self.fog_table(cave=True)
        result = self.assert_passes('fog-caves', TOTK_FOG_TABLE=caves)
        self.assertIn('shrines on at 65% of a region, tower shares on the big map; 1 caves, 0 wells and 0 chasms with their region; '
                      '0 Depths icons and 0 Lightroots off (TOTK_FOG=0 off)', result.stderr)
        result = self.assert_passes('fog-caves', TOTK_FOG_TABLE=self.fog_table(well=True))
        self.assertIn('0 caves, 1 wells and 0 chasms with their region', result.stderr)
        for mode, env, line in (('fog', {'TOTK_FOG_CAVES': '0'}, 'shrines on at 65% of a region, tower shares on the big map; 1 caves, 0 wells and 0 chasms off'),
                                ('fog', {'TOTK_FOG_SHRINE_PCT': '0'}, 'shrines on at 0% of a region, tower shares on the big map; 1 caves, 0 wells and 0 chasms off'),
                                ('fog-no-shrines', {'TOTK_FOG_SHRINES': '0'}, 'shrines off at 65% of a region; 1 caves, 0 wells and 0 chasms off')):
            with self.subTest(**env):
                result = self.assert_passes(mode, TOTK_FOG_TABLE=caves, **env)
                self.assertIn(line, result.stderr)
        depths = self.fog_table(cave=True, depths=True)
        result = self.assert_passes('fog-depths', TOTK_FOG_TABLE=depths)
        self.assertIn('1 caves, 0 wells and 0 chasms with their region; 1 Depths icons and 1 Lightroots with their 300 m Lightroot area (TOTK_FOG=0 off)', result.stderr)
        for mode, env, line in (('fog-depths-only', {'TOTK_FOG_CAVES': '0'}, '1 caves, 0 wells and 0 chasms off; 1 Depths icons and 1 Lightroots with their 300 m Lightroot area'),
                                ('fog-caves', {'TOTK_FOG_DEPTHS': '0'}, '1 caves, 0 wells and 0 chasms with their region; 1 Depths icons and 1 Lightroots off'),
                                ('fog', {'TOTK_FOG_SHRINE_PCT': '0'}, 'shrines on at 0% of a region, tower shares on the big map; 1 caves, 0 wells and 0 chasms off; 1 Depths icons and 1 Lightroots off'),
                                ('fog-depths', {'TOTK_FOG_ROOT_RADIUS': '500'}, '1 Depths icons and 1 Lightroots with their 500 m Lightroot area')):
            with self.subTest(**env):
                result = self.assert_passes(mode, TOTK_FOG_TABLE=depths, **env)
                self.assertIn(line, result.stderr)
        result = self.assert_passes('patch', TOTK_FOG_TABLE=self.fog_table(b'not a table'))
        self.assertIn('fog map off: table', result.stderr)
        self.assertIn(': not a fog table', result.stderr)
        result = self.assert_passes('as-shipped', TOTK_FOG='0', TOTK_FOG_TABLE=table, TOTK_REALTIME='0', TOTK_HIGHFPS_FIX='0',
                                    TOTK_OUTPUT_RES='0', TOTK_TELESCOPE_REALTIME='0', TOTK_SUIT_EQUIP='0',
                                    TOTK_SALE_GUARD='0')
        self.assertIn('fog map off (TOTK_FOG=0)', result.stderr)

    def test_fog_icons(self):
        """The cave icon hooks on one icon: hidden until the region under it is visited, then clear, and dim with the check
        mark once a cave's Bubbulfrog is found or a well or chasm is visited."""
        self.assert_passes('fog-icons', TOTK_FOG_TABLE=self.fog_table(icons=True))

    def test_suit_hooks(self):
        """One picked piece: the inventory figure gets every changed slot, the pick counts one use of its set (none for a piece
        taken off or of no set), and the set sort lists the sets by use. The counts add up over two starts of the game."""
        profile = Path(tempfile.mkdtemp(dir=self.directory.name))
        for start in (1, 2):
            result = self.assert_passes('suit-hooks', TK2_TEST_PROFILE=str(profile))
            self.assertIn(f'suit order: PouchSort_ArmorSeries_Snow used {2 * start} time(s)', result.stderr)
            self.assertEqual((profile / 'suit-use/user.txt').read_text(),
                             f'PouchSort_ArmorSeries_OldWear {start}\nPouchSort_ArmorSeries_Snow {2 * start}\n')
        self.assertEqual([p.name for p in (profile / 'suit-use').iterdir()], ['user.txt'])

    def test_dynamic_resolution(self):
        """TOTK_FIXED_RES=0 steers the game's own controller on the host's GPU time, with the 95-70 % levels or, with
        TOTK_DRS_STEPS=0, the game's own; a target outside 5-100 ms falls back to 16.7 ms."""
        result = self.assert_passes('drs', TOTK_FIXED_RES='0', TOTK_DRS_TARGET_MS='20')
        self.assertIn('dynamic resolution steers on the GPU time, target 20.0 ms, one level up at a time', result.stderr)
        self.assertIn('dynamic resolution levels 95, 90, 85, 80, 75, 70 % with FSR in place of the game\'s', result.stderr)
        result = self.assert_passes('drs-game-levels', TOTK_FIXED_RES='0', TOTK_DRS_TARGET_MS='20', TOTK_DRS_STEPS='0')
        self.assertIn('dynamic resolution levels: the game\'s own (TOTK_DRS_STEPS=0)', result.stderr)
        result = self.assert_passes('drs-fallback', TOTK_FIXED_RES='0', TOTK_DRS_TARGET_MS='200')
        self.assertIn('TOTK_DRS_TARGET_MS=200 ignored (5 to 100 ms): target 16.7 ms', result.stderr)

    def pchtxt(self, line):
        """A TOTK_PCHTXT file of one line for the build ID the harness's folder names (extracted/tk2/exefs/main.build-id)."""
        build_id = '0123456789ABCDEF0123456789ABCDEF01234567'
        exefs = Path(self.directory.name) / 'extracted/tk2/exefs'
        exefs.mkdir(parents=True, exist_ok=True)
        (exefs / 'main.build-id').write_text(build_id + '\n')
        sys.path.insert(0, str(TOTK / 'scripts'))
        try:
            import rewritten_words
        finally:
            sys.path.pop(0)
        (exefs / 'main.rewritten-words').write_bytes(rewritten_words.encode('0123456789abcdef' * 4, []))   # the cheats' record: none of main's words rewritten here
        path = Path(tempfile.mkdtemp(dir=self.directory.name)) / 'mod.pchtxt'
        path.write_text(f'@nsobid-{build_id}\n@flag offset_shift 0x100\n@enabled\n{line}\n@stop\n')
        return str(path)

    def test_pchtxt(self):
        """A TOTK_PCHTXT line goes in before the patches; one on a checked word or the rewriter's jump table stops the start."""
        result = self.assert_passes('pchtxt', TOTK_PCHTXT=self.pchtxt('00100000 1F2003D5'))
        self.assertIn('TOTK_PCHTXT', result.stderr)
        self.assertIn(': 1 patches, 4 bytes in main', result.stderr)
        for line in ('02470E9C 1F2003D5', '0005E928 1F2003D5'):
            with self.subTest(line):
                result = self.run_mode('patch', TOTK_PCHTXT=self.pchtxt(line))
                self.assertEqual(result.returncode, 3, result.stdout + result.stderr)
                self.assertIn('a patch line touches a site the app patches or checks itself', result.stdout)

    def test_pchtxt_stops_at_the_key_page(self):
        """A line may reach the end of .bss (the key page starts there) but not cross into the key page or the patch area."""
        result = self.assert_passes('patch', TOTK_PCHTXT=self.pchtxt('03C2FFFC 1F2003D5'))
        self.assertIn(': 1 patches, 4 bytes in main', result.stderr)
        for line in ('03C2FFFC 1F2003D51F2003D5', '03C30000 1F2003D5'):
            with self.subTest(line):
                result = self.run_mode('patch', TOTK_PCHTXT=self.pchtxt(line))
                self.assertEqual(result.returncode, 3, result.stdout + result.stderr)
                self.assertIn('a patch line is malformed or outside main', result.stdout)

    def test_pchtxt_reserved_table(self):
        """tk2_pchtxt_sites.h holds the rewriter's sites for this build and every word the patches check or write, nothing else."""
        sys.path.insert(0, str(TOTK / 'scripts'))
        try:
            import patch_sites
        finally:
            sys.path.pop(0)
        build_id = '6fc84352f8ff29908d3e708f11be183a'
        rewriter = {(s.offset, s.size) for s in patch_sites.rewriter_sites(build_id) + patch_sites.signed_table_sites(build_id)}
        checked = {(int(line, 16), 4) for line in self.checked_words()}
        self.assertTrue(rewriter and checked)
        header = (TOTK / 'runtime/tk2_pchtxt_sites.h').read_text()
        table = {(int(a, 16), int(b, 16)) for a, b in re.findall(r'\{(0x[0-9a-f]+), (0x[0-9a-f]+)\}', header)}
        want = rewriter | checked
        self.assertEqual(table, want, 'tk2_pchtxt_sites.h should hold:\n' +
                         '\n'.join(f'    {{0x{o:x}, 0x{z:x}}},' for o, z in sorted(want)))

    def test_the_layout_table(self):
        self.assert_passes('layout')

    def test_auto_attach_defaults_off(self):
        self.assertIn('optional arrow repeat installed (off)', self.assert_passes('patch').stderr)

    def test_auto_attach_explicit_opt_in(self):
        self.assertIn('optional arrow repeat installed (on)', self.assert_passes('patch', TOTK_AUTO_ATTACH='1').stderr)

    def test_the_camera_distance_hook(self):
        """1.4.3's camera hook (totk_vr_headlook.h) at this program's camera update and view-0 setter: the harness checks
        the veneers and runs the real path, entry -> shared hook -> back, the camera moved 3 m back (2026-12-13)."""
        result = self.assert_passes('patch')
        self.assertIn('[vr] head look: camera hook at main+0x6e0664, all native views at main+0x2b8d7c', result.stderr)
        self.assertIn('camera distance (third person): +300 cm', result.stderr)

    def test_the_benchmark_camera_is_survey_only(self):
        """TOTK_SURVEY=1 installs the look-at and FOV override at main+0x6e04e8; without it main+0x6e04e8 stays untouched."""
        result = self.assert_passes('bench-cam', TOTK_SURVEY='1')
        self.assertIn('Tears of the Kingdom NS2 benchmark camera: look-at and FOV override at main+0x6e04e8', result.stderr)
        for mode, message in (('mismatch-bench-cam', 'benchmark camera code differs from verified 1.4.3'),
                              ('bench-cam-tail-in-use', 'benchmark camera veneer space in use')):
            with self.subTest(mode):
                res = self.run_mode(mode, TOTK_SURVEY='1')
                self.assertEqual(res.returncode, 3, res.stdout + res.stderr)
                self.assertIn(message, res.stdout)
        exported = self.run_mode('patch', TOTK_SURVEY='1', TOTK_EXPORT_IOS='1')
        self.assertNotIn('benchmark camera:', exported.stderr)

    def test_a_head_look_that_cannot_go_in_switches_off(self):
        """As on 1.4.3: the camera code differs, its veneer space holds a byte, or TOTK_VR_HEADLOOK=0: the game's code
        stays as it is and the settings panel leaves the camera distance row out; nothing else changes."""
        for mode, env, message in (('mismatch-headlook', {}, "[vr] head look: the camera code is not Tears of the Kingdom NS2's"),
                                   ('headlook-tail-in-use', {}, '[vr] head look: patch area tail at'),
                                   ('no-headlook', {'TOTK_VR_HEADLOOK': '0'}, '')):
            with self.subTest(mode):
                result = self.assert_passes(mode, **env)
                self.assertIn(message, result.stderr)
                self.assertNotIn('[vr] head look: camera hook', result.stderr)

    def test_effects_page_from_the_environment(self):
        """TOTK_*_SCALE set the start factors; out of range stops the start; the iOS export leaves the game's code."""
        result = self.run_mode('as-shipped', TOTK_REALTIME='0', TOTK_HIGHFPS_FIX='0', TOTK_OUTPUT_RES='0',
                               TOTK_TELESCOPE_REALTIME='0', TOTK_SUIT_EQUIP='0', TOTK_SALE_GUARD='0', TOTK_LOD_SCALE='4', TOTK_FAR_SCALE='2', TOTK_FOV_SCALE='1.2', TOTK_SHADOW_SCALE='2')
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        self.assertIn('LOD distance x4 at 12 sites, render distance x2, field of view scaled, shadow resolution x2', result.stderr)
        result = self.run_mode('patch', TOTK_FOV_SCALE='3')
        self.assertEqual(result.returncode, 3, result.stdout + result.stderr)
        self.assertIn('factor out of range', result.stdout)
        result = self.run_mode('patch', TOTK_EXPORT_IOS='1')
        self.assertNotIn('effects page:', result.stderr)

    def test_aspect_ratio_from_the_start(self):
        """TOTK_ASPECT=21:9 starts on that ratio (the panel then offers it too); TOTK_ASPECT=0 starts on 16:9; VR holds its ratio across Auto's screen changes; a malformed TOTK_ASPECT stops the start."""
        result = self.assert_passes('aspect-start', TOTK_ASPECT='21:9')
        self.assertIn(ASPECT_LINE % '2.3333 (TOTK_ASPECT)', result.stderr)
        result = self.assert_passes('aspect-zero', TOTK_ASPECT='0')
        self.assertIn(ASPECT_LINE % '16:9', result.stderr)
        self.assert_passes('aspect-vr-hold', TOTK_ASPECT_VERT='1')
        result = self.run_mode('patch', TOTK_ASPECT='wide')
        self.assertEqual(result.returncode, 3, result.stdout + result.stderr)
        self.assertIn('TOTK_ASPECT must be <w>:<h>, <w>x<h> or a ratio between 0.5 and 8', result.stdout)

    def overlay(self, sizes=(('3840x2160', TK2_4K_EXTRA_KIB),), **record):
        """A folder of heap overlays (3840x2160, and 5120x2880 for native 5K), each overlay.json written as
        make_output_res_overlay.py writes it."""
        root = Path(tempfile.mkdtemp(dir=self.directory.name))
        for size, kib in sizes:
            (root / size).mkdir()
            fields = dict(script='make_output_res_overlay.py', script_sha256='0' * 64, version='tk2', size=size,
                          scene=None, extra_kib=kib, heapdef=None, heapdef_sha256=None)
            fields.update(record)
            (root / size / 'overlay.json').write_text(json.dumps(fields, indent=2) + '\n')
        return str(root)

    def test_4k_with_the_heap_overlay(self):
        """With the build's 3840x2160 overlay the panel offers 4K and the pool grows by its extra_kib; another game's
        overlay is not taken for it."""
        result = self.assert_passes('overlay', TOTK_ROMFS_PATCHES_OUT=self.overlay())
        self.assertIn('resolution: up to 3840x2160 (the 3840x2160 heap overlay)', result.stderr)
        result = self.assert_passes('patch', TOTK_ROMFS_PATCHES_OUT=self.overlay(version='dkb'))
        self.assertIn('is not a tk2 heap overlay; the game\'s own heaps', result.stderr)

    def test_native_5k_with_its_heap_overlay(self):
        """build_app.py --native-5k adds the 5120x2880 overlay beside the 4K one: the panel then offers native 5K too, the
        pool grows by the 5K overlay's extra_kib (romfs.c loads the capacity's folder), and 4K and 4K + MetalFX to 5K
        stay. As on 1.4.3, native 5K is the Mac's only."""
        result = self.assert_passes('overlay5k', TK2_TEST_EXTRA_KIB=str(TK2_5K_EXTRA_KIB), TOTK_ROMFS_PATCHES_OUT=self.overlay(
            (('3840x2160', TK2_4K_EXTRA_KIB), ('5120x2880', TK2_5K_EXTRA_KIB))))
        self.assertIn('resolution: up to 5120x2880 (the 5120x2880 heap overlay)', result.stderr)
        self.assertIn('swapchain 5120x2880 (the largest canvas)', result.stderr)

    def checked_words(self):
        """The words of main's text the patches check or write (the harness's sites mode, every patch on), as 0x<offset>."""
        result = self.run_mode('sites', TOTK_FOG_TABLE=self.fog_table(cave=True, depths=True), TOTK_RENDER_RES='1920x1080',
                               TOTK_RESOURCE_EXTRA_MB='1024', TOTK_ROMFS_PATCHES_OUT=self.overlay(
            (('3840x2160', TK2_4K_EXTRA_KIB), ('5120x2880', TK2_5K_EXTRA_KIB))))
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return [line for line in result.stdout.splitlines() if line.startswith('0x')]

    def test_the_sites_a_code_mod_may_not_change(self):
        """games/totk/scripts/tk2_runtime_sites.txt is what the runtime's patches check or write in main's text (the
        harness's sites mode, every patch on): scripts/patch_sites.py refuses a code mod that edits one of them
        (mod_exefs.py), so a patch added to the runtime cannot be left out of it. TK2_SITES_WRITE=1 writes it again."""
        found = self.checked_words()
        self.assertGreater(len(found), 50)   # 87 on 2026-12-13
        self.assertIn('0xc0b22c', found)   # the swapchain's size, only written with the 5K overlay
        self.assertIn('0x6b8b8c', found)   # fixed resolution (TOTK_FIXED_RES)
        self.assertIn('0x6bb420', found)   # manual render resolution (TOTK_RENDER_RES)
        self.assertIn('0x6b7178', found)   # render resolution canvas-sync veneer site
        self.assertIn('0xca7140', found)   # the resource-memory constant, written when mods / TOTK_RESOURCE_EXTRA_MB are on
        table = TOTK / 'scripts/tk2_runtime_sites.txt'
        text = ('# The words of the Nintendo Switch 2 Edition main\'s text that the runtime\'s patches check or write\n'
                '# (tests/test_tk2_patches.py writes it with TK2_SITES_WRITE=1; scripts/patch_sites.py reads it)\n'
                + ''.join(line + '\n' for line in found))
        if os.environ.get('TK2_SITES_WRITE') == '1':
            table.write_text(text)
        self.assertEqual(table.read_text(), text, 'run the test with TK2_SITES_WRITE=1 after changing a tk2 patch')

    def test_the_swapchain_code_is_checked(self):
        """With the 5K overlay the game's display size is rewritten (main+0xc0b22c / 0xc0b230): a word that differs stops
        the game; with only the 4K one those words are not read."""
        overlays = self.overlay((('3840x2160', TK2_4K_EXTRA_KIB), ('5120x2880', TK2_5K_EXTRA_KIB)))
        result = self.run_mode('mismatch-swapchain', TOTK_ROMFS_PATCHES_OUT=overlays)
        self.assertEqual(result.returncode, 3, result.stdout + result.stderr)
        self.assertIn('the display-size code differs from the verified program', result.stdout)
        self.assertNotIn('swapchain', self.assert_passes('overlay', TOTK_ROMFS_PATCHES_OUT=self.overlay()).stderr)

    def test_the_overlay_script_writes_what_the_runtime_reads(self):
        """The runtime reads "version" and "extra_kib" from the overlay.json the script writes (json.dumps, indent 2),
        and the script's tk2 heaps grow by the 1.4.3 formula over the game's own 2048x1152: 536576 KiB for 4K."""
        source = OVERLAY_SCRIPT.read_text()
        for text in ("elif version == 'tk2':", 'DTA_KIB, GRAPHICS_KIB = 212992, 403456', 'BASE_W, BASE_H = 2048, 1152',
                     'version=version', 'extra_kib=extra', 'indent=2) + '):
            self.assertIn(text, source)
        function = next(node for node in ast.parse(source).body
                        if isinstance(node, ast.FunctionDef) and node.name == 'extra_kib')
        space = dict(math=math, BASE_W=2048, BASE_H=1152, DTA_KIB=212992, SCENE_W=1600, SCENE_H=900)
        exec(compile(ast.Module([function], []), str(OVERLAY_SCRIPT), 'exec'), space)
        self.assertEqual(space['extra_kib'](3840, 2160), TK2_4K_EXTRA_KIB)
        self.assertEqual(space['extra_kib'](5120, 2880), TK2_5K_EXTRA_KIB)
        self.assertEqual(space['extra_kib'](2048, 1152), 0)

    def test_fixed_res_and_render_res(self):
        """TOTK_FIXED_RES holds DRS at 100 % by default (TOTK_FIXED_RES=0 leaves it dynamic); TOTK_RENDER_RES sets a
        manual 16:9 multiple-of-8 3D scene size within this start's heap capacity (unset, 0, or VR leaves code untouched)."""
        result = self.assert_passes('no-fixed-res', TOTK_FIXED_RES='0')
        self.assertNotIn('fixed resolution (TOTK_FIXED_RES)', result.stderr)
        result = self.assert_passes('patch', TOTK_RENDER_RES='0')
        self.assertNotIn('render resolution (TOTK_RENDER_RES)', result.stderr)
        result = self.assert_passes('render-res', TOTK_RENDER_RES='1280x720')
        self.assertIn('render resolution (TOTK_RENDER_RES): scene 1280x720 (4 words at main+0x6bb420', result.stderr)
        self.assert_passes('render-res-no-canvas', TOTK_RENDER_RES='1280x720', TOTK_OUTPUT_RES='0')
        self.assert_passes('render-res-no-canvas-2k', TOTK_RENDER_RES='2560x1440', TOTK_OUTPUT_RES='0')
        self.assert_passes('render-res-drs', TOTK_RENDER_RES='1280x720', TOTK_FIXED_RES='0')

        # Heap capacity ceiling: without 4K/5K overlay (or with TOTK_OUTPUT_RES=0), native heaps cap at 2560x1440.
        ov4k = self.overlay()
        ov5k = self.overlay((('3840x2160', TK2_4K_EXTRA_KIB), ('5120x2880', TK2_5K_EXTRA_KIB)))
        for label, env in (('4k-without-overlay', {'TOTK_RENDER_RES': '3840x2160'}),
                           ('4k-with-output-res-0', {'TOTK_RENDER_RES': '3840x2160', 'TOTK_OUTPUT_RES': '0',
                                                     'TOTK_ROMFS_PATCHES_OUT': ov4k}),
                           ('5k-with-4k-overlay-only', {'TOTK_RENDER_RES': '5120x2880', 'TOTK_ROMFS_PATCHES_OUT': ov4k})):
            with self.subTest(label):
                res = self.run_mode('patch', **env)
                self.assertEqual(res.returncode, 3, res.stdout + res.stderr)
                self.assertIn('TOTK_RENDER_RES exceeds available heap capacity', res.stdout)
        self.assert_passes('render-res-4k', TOTK_RENDER_RES='3840x2160', TOTK_ROMFS_PATCHES_OUT=ov4k)
        self.assert_passes('render-res-5k', TOTK_RENDER_RES='5120x2880', TOTK_ROMFS_PATCHES_OUT=ov5k)
        # IEEE-754 1-ULP quantization regression cases on 1280x720 / 2560x1440 / 5120x2880 canvases.
        self.assert_passes('render-res-1664', TOTK_RENDER_RES='1664x936')
        self.assert_passes('render-res-2688', TOTK_RENDER_RES='2688x1512', TOTK_ROMFS_PATCHES_OUT=ov4k)
        self.assert_passes('render-res-3328', TOTK_RENDER_RES='3328x1872', TOTK_ROMFS_PATCHES_OUT=ov4k)

        # VR owns non-16:9 per-eye render targets: TOTK_RENDER_RES is ignored cleanly while VR is active.
        res = self.assert_passes('render-res-vr', TOTK_VR_CONTROL='1', TOTK_RENDER_RES='1280x720')
        self.assertIn('ignored while VR is active', res.stderr)

        # Strict decimal parsing and 32-bit wrap / overflow protection.
        for bad in ('960x540x', '32x32', '6000x3000', '1080p', '-1280x720', '+1280x720', ' 1280x720',
                    '1280x+720', '1280x-720', '1280x 720', '1280x720 ', '0x500x720',
                    '4294968576x720', '18446744073709551616x720'):
            with self.subTest(bad):
                res = self.run_mode('patch', TOTK_RENDER_RES=bad)
                self.assertEqual(res.returncode, 3, res.stdout + res.stderr)
                self.assertIn('TOTK_RENDER_RES must be <width>x<height>', res.stdout)

        # 16:9 aspect consistency and multiple-of-8 alignment (engine quantizes layers to multiples of 8).
        for bad in ('1280x800', '1920x1200', '64x64', '1296x729', '1281x721', '1600x900', '960x540'):
            with self.subTest(bad):
                res = self.run_mode('patch', TOTK_RENDER_RES=bad)
                self.assertEqual(res.returncode, 3, res.stdout + res.stderr)
                self.assertIn('TOTK_RENDER_RES must be a 16:9 <width>x<height> with multiples of 8', res.stdout)

    def test_the_switches_leave_the_game_as_shipped(self):
        self.assert_passes('as-shipped', TOTK_REALTIME='0', TOTK_HIGHFPS_FIX='0', TOTK_OUTPUT_RES='0', TOTK_TELESCOPE_REALTIME='0',
                           TOTK_SUIT_EQUIP='0', TOTK_SALE_GUARD='0')
        self.assert_passes('realtime-only', TOTK_HIGHFPS_FIX='0')
        self.assert_passes('no-fade', TOTK_FADE_FIX='0')
        self.assert_passes('no-canvas', TOTK_OUTPUT_RES='0')

    def test_resource_memory_patch_and_refusal(self):
        """With TOTK_RESOURCE_EXTRA_MB (or a mod manifest), main+0xca7140 grows from 0x43400000; any mismatch at the
        load or its callee's mov x19, x4 stops the start before writing."""
        result = self.assert_passes('resource', TOTK_RESOURCE_EXTRA_MB='1024')
        self.assertIn('Tears of the Kingdom NS2 resource memory: +1024 MiB for the player\'s mods (TOTK_RESOURCE_EXTRA_MB)',
                      result.stderr)
        for mode in ('mismatch-resource', 'mismatch-resource-callee'):
            with self.subTest(mode):
                refused = self.run_mode(mode, TOTK_RESOURCE_EXTRA_MB='1024')
                self.assertEqual(refused.returncode, 3, refused.stdout + refused.stderr)
                self.assertIn('resource-memory code differs from verified 1.4.3', refused.stdout)

    def test_the_texture_cache_size(self):
        """TOTK_TEXTURE_CACHE_MIB sets the size of the game's texture cache, 0 keeps the game's own 4480 MiB; without it a Mac
        with less than 24 GB of memory gets 2048 MiB. A size outside 512 to 4080 MiB, or no number, stops the game."""
        for size in ('512', '2048', '4080'):
            self.assertIn(f'texture cache: {size} MiB (main+0xe04c8)', self.assert_passes('texture-cache', size, TOTK_TEXTURE_CACHE_MIB=size).stderr)
        self.assertIn("texture cache: the game's own size", self.assert_passes('texture-cache', '0', TOTK_TEXTURE_CACHE_MIB='0').stderr)
        memory = int(subprocess.run(['/usr/sbin/sysctl', '-n', 'hw.memsize'], capture_output=True, text=True, check=True).stdout)
        self.assert_passes('texture-cache', '2048' if memory < 24 << 30 else '0')
        for size in ('511', '4081', '-1', '2048MB', 'on'):
            result = self.run_mode('texture-cache', TOTK_TEXTURE_CACHE_MIB=size)
            self.assertEqual(result.returncode, 3, size)
            self.assertIn('TOTK_TEXTURE_CACHE_MIB: 512 to 4080', result.stdout)

    def test_code_that_differs_is_refused(self):
        """One word differs at a site of each patch, or the veneer space holds a byte: the game stops before anything
        is written over unknown code."""
        for mode, env, message in (('mismatch-step', {}, 'frame-step code differs from verified 1.4.3'),
                                   ('mismatch-bounce', {}, 'trampoline check differs from verified 1.4.3'),
                                   ('mismatch-fade', {}, 'fade code differs from verified 1.4.3'),
                                   ('mismatch-canvas', {}, 'display-configuration code differs from verified 1.4.3'),
                                   ('mismatch-setter', {}, 'display-configuration code differs from verified 1.4.3'),
                                   ('mismatch-aspect', {}, 'aspect-ratio code differs from verified 1.4.3'),
                                   ('tail-in-use', {}, 'fade veneer space in use'),
                                   ('canvas-tail-in-use', {}, 'canvas veneer space in use'),
                                   ('aspect-tail-in-use', {}, 'aspect patch: text padding in use'),
                                   ('mismatch-telescope', {}, 'telescope camera code differs from verified 1.4.3'),
                                   ('mismatch-skip', {}, 'event-skip sound code differs from verified 1.4.3'),
                                   ('mismatch-fixed', {}, 'dynamic resolution code differs from verified 1.4.3'),
                                   ('mismatch-drs', {}, 'dynamic resolution code differs from verified 1.4.3'),
                                   ('mismatch-levels', {}, 'dynamic resolution level code differs from verified 1.4.3'),
                                   ('telescope-tail-in-use', {}, 'telescope veneer space in use'),
                                   ('levels-tail-in-use', {}, 'dynamic resolution levels veneer space in use'),
                                   ('mismatch-suit', {}, 'suit auto-equip code differs from verified 1.4.3'),
                                   ('mismatch-suit-figure', {}, 'suit auto-equip code differs from verified 1.4.3'),
                                   ('mismatch-suit-order', {}, 'suit auto-equip code differs from verified 1.4.3'),
                                   ('suit-tail-in-use', {}, 'suit auto-equip veneer space in use'),
                                   ('suit-order-tail-in-use', {}, 'suit auto-equip veneer space in use'),
                                   ('mismatch-fog', {}, 'fog map code differs from verified 1.4.3'),
                                   ('mismatch-fog-c', {}, 'fog map code differs from verified 1.4.3'),
                                   ('mismatch-fog-d', {}, 'fog map code differs from verified 1.4.3'),
                                   ('mismatch-fog-e', {}, 'fog map code differs from verified 1.4.3'),
                                   ('mismatch-fog-f', {}, 'fog map code differs from verified 1.4.3'),
                                   ('fog-tail-in-use', {}, 'fog map veneer space in use'),
                                   ('mismatch-sale', {}, 'sale-list code differs from the verified program'),
                                   ('sale-tail-in-use', {}, 'sale-list guard veneer space in use'),
                                   ('mismatch-effects', {}, 'effects page patch: the game\'s code does not match'),
                                   ('mismatch-lod', {}, 'effects page patch: the LOD code does not match'),
                                   ('effects-tail-in-use', {}, 'effects page patch: stub space in use'),
                                   ('mismatch-prompt', {}, 'prompt cache: unexpected flush call'),
                                   ('prompt-tail-in-use', {}, 'prompt cache: veneer space occupied'),
                                   ('mismatch-physics', {}, 'physics-step code differs from verified 1.4.3'),
                                   ('physics-tail-in-use', {}, 'physics-step veneer space in use'),
                                   ('mismatch-render-res', {'TOTK_RENDER_RES': '1280x720'}, 'render-resolution code differs from verified 1.4.3'),
                                   ('mismatch-render-sync', {'TOTK_RENDER_RES': '1280x720'}, 'render-resolution scale code differs from verified 1.4.3'),
                                   ('render-res-tail-in-use', {'TOTK_RENDER_RES': '1280x720'}, 'render-resolution veneer space in use'),
                                   ('mismatch-mouse', {}, 'direct mouse camera code differs from verified 1.4.3'),
                                   ('mouse-tail-in-use', {}, 'direct mouse camera veneer space in use'),
                                   ('mismatch-cache', {}, 'texture cache code differs from verified 1.4.3')):
            with self.subTest(mode):
                env = dict(env)
                if mode in ('mismatch-drs', 'mismatch-levels', 'levels-tail-in-use'):
                    env['TOTK_FIXED_RES'] = '0'
                if mode in ('mismatch-fog', 'mismatch-fog-c', 'mismatch-fog-d', 'mismatch-fog-e', 'mismatch-fog-f', 'fog-tail-in-use'):
                    env['TOTK_FOG_TABLE'] = self.fog_table()   # the mod patches (and checks) only with a table
                result = self.run_mode(mode, **env)
                self.assertEqual(result.returncode, 3, result.stdout + result.stderr)
                self.assertIn(message, result.stdout)


if __name__ == '__main__':
    unittest.main()
