"""Read from the sources (PR #1602): Breath of the Wild 1.9.0's ambient occlusion switch (the AO patch's helper returns
"nothing occluded" while c1[3].w bit 0 is set, before any other use of its parameters; dm_gfx_fx_available opens it on
1.9.0 only), its shadows switch (P9: the comparison samplers only, an Off choice in the shadow row), the grass and volumetric fog keys of 1.9.0 and 1.6.0 and its effects page (runtime/botw_effects.h: included on 1.9.0 only, the rows in Tears of the
Kingdom 1.4.3's order, graphics-effects.txt written and read as on 1.4.3, Reset turning the switches back on).
Read, not run: the BotW build and the game run are in the story."""
from pathlib import Path
import re
import shutil
import subprocess
import tempfile
import unittest

TOTK = Path(__file__).resolve().parents[1] / 'games/totk'
NVN = TOTK / 'third_party/d2r_gfx/gfx/nvn'
SSAO = (NVN / 'totk_ssao.h').read_text()
FX = (NVN / 'totk_fx.h').read_text()
PANEL = (TOTK / 'runtime/settings_game.h').read_text()   # the game's part of the shared panel (shared/runtime/settings_panel.h)
PAGE = (TOTK / 'runtime/botw_effects.h').read_text()


def helper(name):
    """The MSL text of one helper string (its C string literals joined)."""
    body = re.search(rf'static const char {name}\[\] =\n(.*?);\n', SSAO, re.S)[1]
    return ''.join(re.findall(r'^\s*"(.*)\\n"', body, re.M))


def branch(text, start, end):
    i = text.index(start)
    return text[i:text.index(end, i)]


def page_rows(own):
    """The page's row function as 1.9.0 and 1.6.0 (own) or the NS2 edition compile it."""
    rows = branch(PAGE, 'settings_effect_rows(void) {', '\n}\n')
    return re.sub(r'#ifdef SETTINGS_BOTW_PAGE\n(.*?)#else\n(.*?)#endif\n', lambda m: m[1 if own else 2], rows, flags=re.S)


class AoSwitch(unittest.TestCase):
    def test_the_botw_helper_returns_unoccluded_first_when_bit_0_is_set(self):
        body = helper('k_ssao_helper_botw').split('static inline float totk_ssao_botw(')[1]
        switch = 'if (fmod(p.w, 2.0) >= 0.5) return 1.0;'
        self.assertEqual(body.count(switch), 1)
        after_nan = body.index('p = select(p, float4(0.0), isnan(p));') + len('p = select(p, float4(0.0), isnan(p));')
        self.assertEqual(body[after_nan:].lstrip().index(switch), 0)        # the first statement after the NaN guard
        self.assertLess(body.index(switch), body.index('if (all(p == float4(0.0))) return stock;'))
        self.assertIn('if (fmod(p.w, 2.0) >= 0.5)', helper('k_ssao_helper_totk'))   # TOTK's own, unchanged

    def test_the_botw2_helper_and_entry(self):
        body = helper('k_ssao_helper_bw2').split('static inline float bw2_ssao_ao(')[1]
        switch = 'if (fmod(p.w, 2.0) >= 0.5)'
        self.assertEqual(body.count(switch), 1)
        self.assertLess(body.index('p = select(p, float4(0.0), isnan(p));'), body.index(switch))
        self.assertLess(body.index(switch), body.index('return stock_ao;'))
        self.assertIn('{"9cdb346fa26cfe73", 8, k_ssao_helper_bw2,', SSAO)
        self.assertIn('"_294 = as_type<int>(_1687);"', SSAO)
        self.assertIn('(*spvDescriptorSet0.fp_c1)._m0[8]', SSAO)

    def test_ao_on_both_botw_and_the_switches_with_keys(self):
        avail = branch(FX, 'int dm_gfx_fx_available(int i) {', '\n}\n')
        botw190 = branch(avail, '#if defined(GAME_BOTW190)', '#elif')
        botw160 = branch(avail, '#elif defined(GAME_BOTW)', '#elif defined(GAME_BOTW2)')   # 1.6.0: its graphics layer has GAME_BOTW alone
        for b in (botw190, botw160):
            self.assertIn('if (i == FX_AO) return ssao_on();', b)
            self.assertIn('return i > FX_SHADOW && i < FX_N && k_fx[i].fs[0];', b)
        self.assertIn('if (i == FX_SHADOW) return 1;', botw190)   # 1.9.0: the comparison samplers (PR #1753); 1.6.0 has no shadow switch
        self.assertNotIn('FX_SHADOW) return 1;', botw160)
        botw2 = branch(avail, '#elif defined(GAME_BOTW2)', '#else')
        self.assertIn('return (i == FX_AO && dm_gfx_ssao_live()) || i == FX_GRASS || i == FX_SHADOW;', botw2)
        self.assertIn('{"ao", ', FX)
        self.assertIn('if (i == FX_AO) ssao_set_off(!on);', FX)              # the switch writes the helper's w

    def test_ssao_atomic_snapshot_and_gpu_safe_ring(self):
        # Strength & radius are committed under one lock (zero torn pairs) and GPU-safe ring selection never overwrites
        # a slot whose fence > done.
        ring_fn = branch(SSAO, 'enum { SSAO_C1_RING', '\n}\n') + '\n}\n'
        self.assertNotIn('ssao_flag("ssao_strength_pct", pct); ssao_flag("ssao_radius_pct", pct);', SSAO)
        self.assertIn('ssao_c1_bind(sh, &cb, &gpu);', (NVN / 'nvn_mtl.m').read_text())
        d = tempfile.mkdtemp(); self.addCleanup(shutil.rmtree, d, True)
        src = Path(d, 'ring.c')
        src.write_text('''#include <assert.h>
#include <os/lock.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
''' + ring_fn + '''
static struct { int v[3], off; uint64_t gen; } cfg = {{0, 0, 0}, 0, 1};
static os_unfair_lock lk = OS_UNFAIR_LOCK_INIT;
static _Atomic int stop = 0;
static void *writer(void *arg) {
    (void)arg;
    static const int lv[] = {0, 150, 200, 300};
    for (int i = 0; i < 20000; i++) {
        int pct = lv[i & 3];
        os_unfair_lock_lock(&lk);
        cfg.v[0] = pct; cfg.v[1] = pct; cfg.gen++;
        os_unfair_lock_unlock(&lk);
    }
    atomic_store(&stop, 1);
    return NULL;
}
int main(void) {
    pthread_t th;
    assert(pthread_create(&th, NULL, writer, NULL) == 0);
    while (!atomic_load(&stop)) {
        os_unfair_lock_lock(&lk);
        int s = cfg.v[0], r = cfg.v[1];
        os_unfair_lock_unlock(&lk);
        assert(s == r);
    }
    pthread_join(th, NULL);
    /* Ring rotation: never pick an in-flight slot (fence > done); recycle once done >= fence; evict when full. */
    uint64_t f[4] = {10, 0, 0, 0}; int ev = -1;
    int j = ssao_ring_pick(f, 0, 5, &ev);
    assert(j == 1 && ev == 0);
    f[1] = 11; f[2] = 12; f[3] = 13;
    j = ssao_ring_pick(f, 3, 9, &ev);     /* all 4 in-flight (10..13 > 9): must evict */
    assert(j == 0 && ev == 1);
    j = ssao_ring_pick(f, 3, 10, &ev);    /* slot 0 completed (10 <= 10): recycle slot 0 without evicting */
    assert(j == 0 && ev == 0);
    return 0;
}
''')
        subprocess.run(['xcrun', 'clang', '-Wall', '-Wextra', '-Werror', '-pthread', str(src), '-o', str(Path(d, 'ring'))], check=True)
        subprocess.run([str(Path(d, 'ring'))], check=True)

    def test_ssao_patcher_rejects_dynamic_c1_and_surfaces_failure(self):
        # Dynamic c1 indexing is rejected unless proven in 0..7 (< slot); missing source or compile failure sets
        # g_ssao_failed_n so dm_gfx_ssao_live() surfaces stock fallback to settings UI.
        safe_code = branch(SSAO, 'static int ssao_var_tok(', 'static NSString *ssao_patch_src(')
        self.assertIn('atomic_fetch_add(&g_ssao_failed_n, 1);', SSAO)
        self.assertIn('int dm_gfx_ssao_live(void) { return ssao_on() && atomic_load(&g_ssao_failed_n) == 0; }', SSAO)
        d = tempfile.mkdtemp(); self.addCleanup(shutil.rmtree, d, True)
        src = Path(d, 'patcher.c')
        src.write_text('''#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
''' + safe_code + r'''
int main(void) {
    const char *why = NULL;
    assert(ssao_c1_slot_safe(NULL, 8, &why) == 0);
    assert(ssao_c1_slot_safe("float a = (*spvDescriptorSet0.fp_c1)._m0[2].x;", 3, &why) == 1);
    assert(ssao_c1_slot_safe("float a = (*spvDescriptorSet0.fp_c1)._m0[8].x;", 8, &why) == 0);
    assert(ssao_c1_slot_safe("float a = (*spvDescriptorSet0.fp_c1)._m0[int(_999)][0];", 8, &why) == 0);
    assert(ssao_c1_slot_safe("float a = (*spvDescriptorSet0.fp_c1)._m0[i].x;", 8, &why) == 0);
    const char *proven =
        "        int _1075 = _1069 & 3;\n"
        "        int _1077 = _1073 << 2;\n"
        "        int _1079 = 12 & _1077;\n"
        "        int _1081 = (-13) & _1075;\n"
        "        int _1083 = _1079 | _1081;\n"
        "        int _1085 = _1083 << 3;\n"
        "        uint _1087 = uint(int(uint(_1085) >> uint(2)));\n"
        "        uint _1089 = uint(int(uint(int(_1087)) >> uint(2)));\n"
        "        float _1093 = (*spvDescriptorSet0.fp_c1)._m0[int(_1089)][_1091];\n"
        "        int _1095 = int(_1087) + 1;\n"
        "        uint _1097 = uint(int(uint(_1095) >> uint(2)));\n"
        "        float _1101 = (*spvDescriptorSet0.fp_c1)._m0[int(_1097)][_1099];\n";
    assert(ssao_c1_slot_safe(proven, 8, &why) == 1);
    assert(ssao_c1_slot_safe(proven, 48, &why) == 1);
    assert(ssao_c1_slot_safe(proven, 7, &why) == 0);   /* 0..7 could alias slot 7 */
    const char *widened =
        "        int _1075 = _1069 & 7;\n"
        "        int _1077 = _1073 << 2;\n"
        "        int _1079 = 12 & _1077;\n"
        "        int _1081 = (-13) & _1075;\n"
        "        int _1083 = _1079 | _1081;\n"
        "        int _1085 = _1083 << 3;\n"
        "        uint _1087 = uint(int(uint(_1085) >> uint(2)));\n"
        "        uint _1089 = uint(int(uint(int(_1087)) >> uint(2)));\n"
        "        float _1093 = (*spvDescriptorSet0.fp_c1)._m0[int(_1089)][_1091];\n";
    assert(ssao_c1_slot_safe(widened, 8, &why) == 0);   /* widened mask rejected */
    return 0;
}
''')
        subprocess.run(['xcrun', 'clang', '-Wall', '-Wextra', '-Werror', str(src), '-o', str(Path(d, 'patcher'))], check=True)
        subprocess.run([str(Path(d, 'patcher'))], check=True)

    def test_grass_is_its_own_fragment_vertex_pair_on_190(self):
        table = branch(FX, '#if defined(GAME_BOTW190)\n', '#elif defined(GAME_BOTW)\n')
        self.assertIn('{"grass", "草", "Grass", {"d0cead9357ae8c7b/9a3f53268b7c3433"}, {0}},', table)   # P8: the pair seen
        totk = branch(FX, '#else\nstatic const fx_effect', '#endif\nenum { FX_N')
        self.assertIn('{"grass", "草", "Grass", {"33099f8c133950f5"}, {0}},', totk)   # TOTK's unchanged
        self.assertIn('{"grass", "草", "Grass", {"bf45a221f152b06c/8256afd18332542e"}, {0}},', totk)   # BotW NS2's: the 1.9.0 pair's counterpart
        self.assertEqual(FX.count('{"grass", '), 5)   # 1.9.0's, 1.6.0's, BotW NS2's, the NS2 Edition's (test_tk2_shader_rows), 1.4.3's
        self.assertIn('FX_GRASS = 2', FX)
        for t in (table, totk):
            ids = re.findall(r'\{"(\w+)", "', t)
            self.assertEqual(ids[:3], ['ao', 'shadow', 'grass'])   # FX_GRASS = 2 names it, in every table

    def test_shadows_off_is_the_samplers_alone_on_botw(self):
        body = branch(FX, 'if (i == FX_SHADOW) {', '\n    }\n')
        self.assertIn('#if !defined(GAME_BOTW) && !defined(GAME_BOTW2)\n        ssao_set_shadow_off(!on);', body)   # TOTK's pre-pass bit, not BotW's
        self.assertIn('dm_gfx_shadow_samplers_off(!on);', body.split('#endif')[1])


class Keys(unittest.TestCase):
    """Each version has its own table (grass: 1.9.0 the blades' fragment / vertex pair, 1.6.0 tall blades + short tufts; volumetric fog: the 1/8 and 1/16 slices; fog has
    no draw of its own); TOTK keeps its table in the #else branch."""
    def table(self, start, end):
        return dict(re.findall(r'\{"(\w+)", "[^"]*", "[^"]*", \{([^}]*)\}', branch(FX, start, end)))

    def test_tables(self):
        b190 = self.table('#if defined(GAME_BOTW190)\n', '#elif defined(GAME_BOTW)\n')
        b160 = self.table('#elif defined(GAME_BOTW)\nstatic const fx_effect', '#else\nstatic const fx_effect')
        totk = self.table('#else\nstatic const fx_effect', '#endif\nenum { FX_N')
        for t in (b190, b160, totk):
            self.assertEqual(list(t), ['ao', 'shadow', 'grass', 'vfog', 'fog'])   # same ids and order: graphics-effects.txt
        self.assertEqual(b190['grass'], '"d0cead9357ae8c7b/9a3f53268b7c3433"')   # upstream's pair (PR #1758)
        self.assertEqual(b160['grass'], '"757497916e7cd6c6", "e0b7871f7d0b84c4"')
        self.assertEqual(b190['vfog'], b160['vfog'])
        self.assertEqual(b190['vfog'], '"7a8bb7784aec9536"')
        self.assertEqual((b190['fog'], b160['fog']), ('0', '0'))
        self.assertEqual(totk['vfog'], '"3231347c1ef88f06"')


class Page(unittest.TestCase):
    def test_included_on_190_and_botw2_only(self):
        self.assertEqual(PANEL.count('#include "botw_effects.h"'), 1)
        before = PANEL[:PANEL.index('#include "botw_effects.h"')]
        self.assertTrue(before.rstrip().endswith('#if defined(SETTINGS_BOTW_PAGE) || defined(GAME_BOTW2)'))   # 1.9.0, 1.6.0 or NS2
        self.assertIn('#elif defined(SETTINGS_BOTW_PAGE) || defined(GAME_BOTW2)\nstatic void settings_effects_restore(void);', PANEL)
        reset = branch(PANEL, 'static void settings_effects_reset(void) {', '\n}\n')
        self.assertIn('settings_botw_effects_reset();', branch(reset, '#if defined(SETTINGS_BOTW_PAGE) || defined(GAME_BOTW2)', '#endif'))

    def test_rows_in_the_order_of_143(self):
        for own, lod, far, dof in ((1, 'settings_botw_distance_row(1)', 'settings_botw_distance_row(0)', 'settings_botw_dof_row()'),
                                   (0, 'Model detail distance (LOD)', 'Render distance', 'Depth of field')):
            with self.subTest(game='1.9.0 and 1.6.0' if own else 'NS2'):
                rows = page_rows(own)
                lut = branch(rows, ' NSString *lut=', '#endif')             # ours, not 1.4.3's: the test below
                rows = rows.replace(lut, '')
                titles = re.findall(r'settings_text\("[^"]*","([^"]+)"\)|(settings_botw_(?:fov|shadow|dof)_row\(\)|settings_botw_distance_row\([01]\))', rows)
                self.assertEqual([a or b for a, b in titles][1:12],        # [0] is "Not in this version"
                                 ['settings_botw_fov_row()', lod, far, 'settings_botw_shadow_row()', 'Anti-aliasing method',
                                  'Anti-aliasing quality', 'MetalFX replaces it', 'Off', 'Original', dof, 'Sharpening'])   # 1.4.3's anti-aliasing rows in 1.4.3's place
                self.assertIn('if(!strcmp(dm_gfx_fx_id(i),"shadow"))continue;', rows)
                self.assertIn('if(!dm_gfx_fx_available(i)){[rows addObject:settings_fixed(t,none)];continue;}', rows)

    def test_the_view_rows_are_working_rows(self):
        dist = branch(PAGE, 'static TOTKSettingRow *settings_botw_distance_row(int lod) {', '\n}\n')
        self.assertIn('settings_text("模型细节距离（LOD）","Model detail distance (LOD)"):settings_text("渲染距离","Render distance")', dist)
        self.assertIn('if(lod?!runtime_lod_available():!runtime_far_available())return settings_fixed(t,settings_text("这个版本没有","Not in this version"));', dist)
        self.assertIn('if(lod?runtime_lod_scale_locked():runtime_far_scale_locked())return settings_fixed(t,text(now));', dist)
        self.assertIn('@[@100,@200,@400,@1000,@2000,@5000,@10000,@-1]:@[@1000,@1250,@1500]', dist)   # 1.4.3's LOD values; 1x .. 1.5x (2x crashed the world load)
        self.assertIn('settings_text("始终最高精度","Always the finest")', dist)
        self.assertIn('runtime_setting_save("graphics-lod.txt","max","model detail distance")', dist)
        self.assertIn('settings_save_int("graphics-lod.txt",v,"model detail distance")', dist)
        self.assertIn('snprintf(word,sizeof word,"%g",v/10.0);runtime_far_scale_set(v/1000.0);runtime_setting_save("graphics-far.txt",word,"render distance")', dist)
        dof = branch(PAGE, 'static TOTKSettingRow *settings_botw_dof_row(void) {', '\n}\n')
        self.assertIn('if(!runtime_dof_available())return settings_fixed(t,settings_text("这个版本没有","Not in this version"));', dof)
        self.assertIn('runtime_setting_save("graphics-dof.txt",v?"on":"off","depth of field")', dof)
        self.assertNotIn('settings_fixed(settings_text("景深"', page_rows(1))

    def test_the_view_files_are_restored_unless_locked_and_reset(self):
        restore = branch(PAGE, 'static void settings_effects_restore(void) {', '\n}\n')
        self.assertIn('if(!runtime_lod_scale_locked()){', restore)
        self.assertIn('!strncmp(word,"max",3))runtime_lod_scale_set(SETTINGS_LOD_MAX)', restore)
        self.assertIn('settings_read_number("graphics-lod.txt",100,10000,&pct))runtime_lod_scale_set(pct/100)', restore)
        self.assertIn('if(!runtime_far_scale_locked()&&settings_read_number("graphics-far.txt",10,150,&pct))runtime_far_scale_set(pct/100);', restore)
        self.assertIn('runtime_setting_word("graphics-dof.txt",word,sizeof word)&&!strncmp(word,"off",3))runtime_dof_set(0);', restore)
        reset = branch(PAGE, 'static void settings_botw_effects_reset(void) {', '\n}\n')
        for call in ('runtime_lod_available()&&!runtime_lod_scale_locked()){runtime_lod_scale_set(1);runtime_setting_remove("graphics-lod.txt");}',
                     'runtime_far_available()&&!runtime_far_scale_locked()){runtime_far_scale_set(1);runtime_setting_remove("graphics-far.txt");}',
                     'runtime_dof_available()){runtime_dof_set(1);runtime_setting_remove("graphics-dof.txt");}'):
            self.assertIn(call, reset)

    def test_the_colour_filter_is_the_first_row(self):
        # User 2026-12-11: "放在第一行". Both rows (a filter file, none) go before the rows added so far.
        rows = branch(PAGE, 'settings_effect_rows(void) {', '\n}\n')
        lut = branch(rows, ' NSString *lut=', '#endif')
        self.assertIn('Colour filter (color-filter.cube)', lut)
        self.assertEqual(lut.count('[rows insertObject:'), 2)
        self.assertEqual(lut.count(' atIndex:0];'), 2)
        self.assertEqual(rows.count('atIndex:0]'), 2)                       # nothing later is put above it
        self.assertIn('dm_gfx_lut_set(0);', branch(PAGE, 'static void settings_botw_effects_reset(void) {', '\n}\n'))

    def test_the_file_is_143s(self):
        self.assertEqual(PAGE.count('runtime_setting_save("graphics-effects.txt",n?line:"none","effects");'), 1)
        self.assertIn('if(!strcmp(w,dm_gfx_fx_id(i)))dm_gfx_fx_set(i,0);', PAGE)
        reset = branch(PAGE, 'static void settings_botw_effects_reset(void) {', '\n}\n')
        self.assertIn('if(!dm_gfx_fx_on(i))dm_gfx_fx_set(i,1);', reset)
        for name in ('graphics-effects.txt', 'graphics-fxaa.txt', 'graphics-aa-method.txt', 'graphics-fxaa-quality.txt',
                     'graphics-smaa-quality.txt', 'graphics-sharpen.txt'):
            self.assertIn(f'"{name}"', reset)
        self.assertIn('runtime_setting_remove(*f);', reset)

    def test_the_shadow_row_offers_off_where_the_switch_acts(self):
        row = branch(PANEL, 'static TOTKSettingRow *settings_botw_shadow_row(void) {', '\n}\n')
        self.assertIn('return settings_botw190_shadow_row(t);', branch(row, '#else', '#endif'))
        self.assertIn('Not in this version', branch(row, '#if !defined(SETTINGS_BOTW_PAGE) && !defined(GAME_BOTW2)', '#else'))   # the other games: greyed (1.6.0 has the page: no switch there, the sizes only)
        own = branch(PAGE, 'static TOTKSettingRow *settings_botw190_shadow_row(NSString *t) {', '\n}\n')
        plain, with_off = own.split('if(fx<0||!dm_gfx_fx_available(fx))')[1].split('\n return settings_row(', 1)
        self.assertIn('@[@0,@2048]', plain); self.assertNotIn('@-1', plain)   # without the switch: the sizes only
        self.assertIn('@[@-1,@0,@2048]', with_off)
        self.assertIn('^int{return dm_gfx_fx_on(fx)?settings_botw_shadow_res_saved():-1;}', with_off)
        self.assertIn('^(int v){dm_gfx_fx_set(fx,v>=0);if(v>=0)settings_botw_shadow_res_save(v);settings_effects_save();}', with_off)
        self.assertIn('"Off (no shadows, at once)"', with_off)

    def test_settings_game_weak_import_standalone_and_same_tu_strong(self):
        # settings_game.h has no __attribute__((weak)) definitions (avoiding same-TU redefinition with bw2_patches.h)
        # and merges the identical SETTINGS_HAS_AA_ROWS branches.
        self.assertNotIn('__attribute__((weak))', PANEL)
        self.assertIn('#if defined(TOTK_GAME_V143) || defined(GAME_BOTW190) || defined(GAME_BOTW160) || defined(GAME_BOTW2) || defined(GAME_TOTK2)\n#define SETTINGS_HAS_AA_ROWS 1', PANEL)
        decls = branch(PANEL, 'extern int runtime_shadow_res_available(void) __attribute__((weak_import));', '#endif')
        mtl = (NVN / 'nvn_mtl.m').read_text()
        weaks = branch(mtl, '__attribute__((weak)) int runtime_shadow_res_available(void)', '#endif')
        d = tempfile.mkdtemp(); self.addCleanup(shutil.rmtree, d, True)
        (Path(d, 'hdr.h')).write_text('#include <stddef.h>\n' + decls)
        (Path(d, 'weak.c')).write_text(weaks)
        (Path(d, 'strong.c')).write_text(
            'int runtime_shadow_res_available(void){return 1;} int runtime_shadow_res_locked(void){return 0;}\n'
            'int runtime_shadow_res_saved(void){return 2048;} void runtime_shadow_res_save(int s){(void)s;}\n'
            'double runtime_fov_scale(void){return 1.25;} void runtime_fov_scale_set(double k){(void)k;}\n'
            'int runtime_fov_scale_locked(void){return 0;} int runtime_fov_available(void){return 1;}\n')
        (Path(d, 'main.c')).write_text(
            '#include <assert.h>\n#include "hdr.h"\n'
            'int main(void){assert(settings_botw_shadow_res_available()==EXPECT_AV);'
            'assert(settings_botw_shadow_res_saved()==EXPECT_SR);'
            'assert(settings_botw_fov_available()==EXPECT_AV);'
            'assert(settings_botw_fov_scale()==EXPECT_FOV);return 0;}\n')
        # 1. Standalone link (no bw2_patches.h strong defs; separate-TU weak fallbacks in nvn_mtl.m)
        subprocess.run(['xcrun', 'clang', '-Wall', '-Wextra', '-Werror', '-DEXPECT_AV=0', '-DEXPECT_SR=0', '-DEXPECT_FOV=1.0',
                        str(Path(d, 'main.c')), str(Path(d, 'weak.c')), '-o', str(Path(d, 'standalone'))], check=True)
        subprocess.run([str(Path(d, 'standalone'))], check=True)
        # 2. Combined link (separate-TU strong defs simulating bw2_patches.h in game_patches_ns2.c)
        subprocess.run(['xcrun', 'clang', '-Wall', '-Wextra', '-Werror', '-DEXPECT_AV=1', '-DEXPECT_SR=2048', '-DEXPECT_FOV=1.25',
                        str(Path(d, 'main.c')), str(Path(d, 'weak.c')), str(Path(d, 'strong.c')), '-o', str(Path(d, 'combined'))], check=True)
        subprocess.run([str(Path(d, 'combined'))], check=True)
        # 3. Same-TU strong definitions alongside settings_game.h declarations (zero redefinition error!)
        (Path(d, 'same_tu.c')).write_text(
            '#include <assert.h>\n#include "hdr.h"\n' + Path(d, 'strong.c').read_text() +
            'int main(void){assert(settings_botw_shadow_res_available()==1&&settings_botw_shadow_res_saved()==2048&&'
            'settings_botw_fov_available()==1&&settings_botw_fov_scale()==1.25);return 0;}\n')
        subprocess.run(['xcrun', 'clang', '-Wall', '-Wextra', '-Werror', str(Path(d, 'same_tu.c')), '-o', str(Path(d, 'same_tu'))], check=True)
        subprocess.run([str(Path(d, 'same_tu'))], check=True)

    def test_within_300_lines(self):
        self.assertLessEqual(len(PAGE.splitlines()), 300)


if __name__ == '__main__':
    unittest.main()
