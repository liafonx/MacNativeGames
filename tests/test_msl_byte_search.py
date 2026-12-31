"""A shader's text is searched as bytes when its library is loaded (nvn_mtl.m msl_has, refl_mark_fetches): the same answers as
a search of the whole text for each word and each texture."""
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
MTL = (ROOT / 'games/totk/third_party/d2r_gfx/gfx/nvn/nvn_mtl.m').read_text(encoding='utf-8')


def function(head):
    start = MTL.index(head)
    return MTL[start:MTL.index('\n}\n', start) + 3]


PROBE = r'''
#import <Foundation/Foundation.h>
#include <string.h>
#define NVN_REFL_MAXB 64
enum { NVN_RB_TEX = 1, NVN_RB_SAMP = 2 };
typedef struct { int kind, fetch; } nvn_rbind;
typedef struct { int nb; nvn_rbind b[NVN_REFL_MAXB]; } nvn_refl;
@interface NvShader : NSObject { @public nvn_refl rf; } @end
@implementation NvShader @end
@FUNCTIONS@
static unsigned g_seed = 1;
static unsigned rnd(unsigned n) { g_seed = g_seed * 1103515245u + 12345u; return (g_seed >> 16) % n; }
int main(void) { @autoreleasepool {
    static const char *pieces[] = {"double ", "doubl", "ouble ", "b", "bb", " ", "[[depth(", "[[dept", "h(", "[[", "unsupported_GLSLstd450", "unsupported_", "G", "GLSL",
                                   "fp_t0", "t0", "fp_t1", "xfp_t1", "fp_t10", ".read(", ".read", ".sample(", "read(", ";\n", "float4 v = "};
    static const char *names[] = {"fp_t0", "fp_t1", "t0", "fp_t10", "fp_t2", "a_name_that_is_longer_than_any_text_in_front_of_the_first_read_of_the_shader"};
    static const struct { const char *word; size_t rare; } words[] = {{"double ", 3}, {"unsupported_GLSLstd450", 12}, {"[[depth(", 6}};
    const int nn = sizeof names / sizeof *names;
    unsigned found[3] = {0}, fetched = 0;
    for (int round = 0; round < 40000; round++) { @autoreleasepool {
        char text[512]; size_t n = 0; text[0] = 0;
        for (unsigned k = rnd(14); k-- > 0;) { const char *p = pieces[rnd(sizeof pieces / sizeof *pieces)]; size_t l = strlen(p); if (n + l >= sizeof text) break; memcpy(text + n, p, l + 1); n += l; }
        for (int w = 0; w < 3; w++) {
            const int want = strstr(text, words[w].word) != NULL;
            if (msl_has(text, n, words[w].word, words[w].rare) != want) { printf("msl_has %s in <%s>: not %d\n", words[w].word, text, want); return 1; }
            found[w] += (unsigned)want;
        }
        NvShader *o = [NvShader new]; NSMutableArray *bs = [NSMutableArray array]; o->rf.nb = nn + 1;
        for (int i = 0; i < nn; i++) { o->rf.b[i].kind = NVN_RB_TEX; [bs addObject:@{@"msl_name": @(names[i])}]; }
        o->rf.b[nn].kind = NVN_RB_SAMP; [bs addObject:@{@"msl_name": @"fp_t0"}];   // not a texture: never marked
        refl_mark_fetches(o, bs, @(text));
        for (int i = 0; i <= nn; i++) {
            char pat[160]; snprintf(pat, sizeof pat, "%s.read(", i < nn ? names[i] : "fp_t0");
            const int want = i < nn && strstr(text, pat) != NULL;
            if (o->rf.b[i].fetch != want) { printf("fetch of %s in <%s>: not %d\n", i < nn ? names[i] : "a sampler", text, want); return 1; }
            fetched += (unsigned)want;
        }
    } }
    if (msl_has(NULL, 0, "double ", 3) || msl_has("doubl", 5, "double ", 3)) { printf("a text shorter than the word\n"); return 1; }
    if (found[0] < 1000 || found[1] < 1000 || found[2] < 1000 || fetched < 1000) { printf("the texts test too little: %u %u %u %u\n", found[0], found[1], found[2], fetched); return 1; }
    printf("pass: the same answers in 40000 texts\n");
    return 0;
} }
'''


@unittest.skipUnless(sys.platform == 'darwin', 'Objective-C with Foundation')
class MslByteSearch(unittest.TestCase):
    def test_same_answers_as_a_search_of_the_whole_text(self):
        source = PROBE.replace('@FUNCTIONS@', function('static int msl_has(') + function('static void refl_mark_fetches('))
        with tempfile.TemporaryDirectory() as directory:
            path, probe = Path(directory) / 'probe.m', Path(directory) / 'probe'
            path.write_text(source, encoding='utf-8')
            build = subprocess.run([shutil.which('clang') or 'clang', '-O1', '-fobjc-arc', '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined', '-fno-sanitize-recover=all',
                                    str(path), '-framework', 'Foundation', '-o', str(probe)], capture_output=True, text=True, timeout=120)
            self.assertEqual(build.returncode, 0, build.stdout + build.stderr)
            run = subprocess.run([str(probe)], capture_output=True, text=True, timeout=60)
            self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
            self.assertIn('pass: the same answers', run.stdout)

    def test_a_load_reads_the_text_once_and_searches_no_nsstring(self):
        load = MTL[MTL.index('static NvShader *shader_load_mode('):MTL.index('static NvShader *shader_load(')]
        self.assertEqual(load.count('totk_rt_read(rt_src)'), 1)
        self.assertNotIn('totk_rt_text(', load)
        for caller in (function('static NvShader *warm_shader_load('), function('static void plib_kick(')):
            self.assertIn('msl_unusable(msl)', caller)
            self.assertNotIn('containsString:@"double "', caller)


if __name__ == '__main__':
    unittest.main()
