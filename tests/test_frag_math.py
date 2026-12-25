"""Tears of the Kingdom 1.4.3 compiles the fragment shaders that the rule of nvn_frag_math.h allows with relaxed math, at
run time and in the libraries the build puts into the app. build_app.py keeps a copy of the rule: both copies take the
cases of tests/frag_math_cases.txt (tests/test_frag_math.c the C one). The rule id is in the library stamp, so a rule
change compiles every library again and the app's shader data bundle carries the stamp.
Ocarina of Time follows its own rule of that header; its games/oot/scripts/build_shader_libs.py compiles only the
libraries whose verdict changes."""
import contextlib
import hashlib
import importlib.util
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

import build_app

ROOT = Path(__file__).resolve().parents[1]
HEADER = ROOT / 'games/totk/third_party/d2r_gfx/gfx/nvn/nvn_frag_math.h'
VERDICTS = {'relaxed': build_app.FRAG_MATH_RELAXED, 'not-fragment': build_app.FRAG_MATH_NOT_FRAGMENT,
            'depth': build_app.FRAG_MATH_DEPTH, 'ulp-step': build_app.FRAG_MATH_ULP_STEP}
RELAXED = 'fragment float4 main0() { return float4(1.0); }\n'
DEPTH = 'struct O { float d [[depth(any)]]; };\nfragment O main0() { O o; o.d = 0.5; return o; }\n'


def cases():
    text = (ROOT / 'tests/frag_math_cases.txt').read_bytes()
    for part in (b'\n' + text).split(b'\n@@ ')[1:]:
        head, _, body = part.partition(b'\n')
        want = VERDICTS[head.split()[0].decode()]
        yield head.decode(), want, build_app.FRAG_MATH_RELAXED if b' oot=relaxed ' in head else want, body + b'\n'


class Rule(unittest.TestCase):
    def test_cases(self):
        found = list(cases())
        self.assertGreaterEqual(len(found), 10)
        for name, want, oot, body in found:
            with self.subTest(name):
                self.assertEqual(build_app.frag_math_verdict(body), want)
                self.assertEqual(build_app.frag_math_verdict(body, loaded=True), oot)

    def test_the_rule_id_is_the_headers(self):
        for name, rule in (('TOTK', build_app.FRAG_MATH_RULE), ('OOT', build_app.OOT_FRAG_MATH_RULE)):
            self.assertEqual(re.search(rf'#define {name}_FRAG_MATH_RULE "([^"]+)"', HEADER.read_text()).group(1), rule)

    def test_only_totk_143_follows_it(self):
        self.assertEqual(build_app.frag_math_rule('v143'), build_app.FRAG_MATH_RULE)
        self.assertEqual(build_app.frag_math_rule('tk2'), build_app.FRAG_MATH_RULE)   # the NS2 Edition: the same programs
        for version in ('v0', 'v121', 'botw160', 'botw190', 'pkp', 'dkb'):
            self.assertIsNone(build_app.frag_math_rule(version))
            self.assertEqual(build_app.shader_lib_identity('fake 1', version), 'fake 1 -fmetal-math-mode=safe')
        self.assertEqual(build_app.shader_lib_identity('fake 1', 'v143'),
                         f'fake 1 -fmetal-math-mode=safe math-rule={build_app.FRAG_MATH_RULE}')


class Libraries(unittest.TestCase):
    """step_shader_libs: the flags per shader, and a library set of another rule (or of none) compiled again."""
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        self.calls = {}

    def compiler(self, args, **kwargs):
        self.calls[Path(args[-1]).name] = args
        Path(args[args.index('-o') + 1]).write_bytes(b'compiled')
        return subprocess.CompletedProcess(args, 0, stdout='', stderr='')

    def build(self, version, stamp=None, old=()):
        tree = self.root / version
        seed = tree / f'build/shader-seed/{version}'
        seed.mkdir(parents=True, exist_ok=True)
        (seed / 'a_b.metal').write_text(RELAXED)
        (seed / 'c_d.metal').write_text(DEPTH)
        libs = build_app.shader_lib_folder(tree, version)
        if stamp is not None or old:
            libs.mkdir(parents=True, exist_ok=True)
            for name in old:
                (libs / name).write_bytes(b'old')
            if stamp is not None:
                (libs / 'compiler.txt').write_text(stamp)
        self.calls.clear()
        with mock.patch.object(build_app, 'metal_compiler', return_value=('metal', 'fake 1', None)), \
                mock.patch.object(build_app, 'variant_sources', return_value=[]), mock.patch.object(build_app, 'say'), \
                mock.patch.object(build_app.subprocess, 'run', side_effect=self.compiler):
            build_app.step_shader_libs(tree, tree / 'logs', version=version)
        return libs

    def test_v143_fragment_shaders_take_relaxed_math_unless_flagged(self):
        libs = self.build('v143')
        self.assertIn('-fmetal-math-mode=relaxed', self.calls['a_b.metal'])
        self.assertIn('-fmetal-math-mode=safe', self.calls['c_d.metal'])
        self.assertEqual((libs / 'compiler.txt').read_text(), build_app.shader_lib_identity('fake 1', 'v143'))

    def test_other_versions_stay_safe(self):
        for version in ('v121', 'botw190'):
            self.build(version)
            self.assertTrue(all('-fmetal-math-mode=safe' in a for a in self.calls.values()), version)

    def test_a_complete_set_of_the_old_stamp_is_compiled_again(self):
        names = [hashlib.sha256(t.encode()).hexdigest() + '.metallib' for t in (RELAXED, DEPTH)]
        libs = self.build('v143', stamp='fake 1 -fmetal-math-mode=safe', old=names)
        self.assertEqual(set(self.calls), {'a_b.metal', 'c_d.metal'})
        self.assertTrue(all((libs / n).read_bytes() == b'compiled' for n in names))
        self.build('v143')   # stamped now: nothing to compile
        self.assertEqual(self.calls, {})

    def test_each_rule_keeps_its_own_folder(self):   # branches without the rule share the work folder
        libs = self.build('v143')
        self.assertEqual(libs.name, f'shader-libs-{build_app.FRAG_MATH_RULE}')
        with mock.patch.object(build_app, 'frag_math_rule', return_value=None):
            safe = self.build('v143')
        self.assertEqual((safe.name, set(self.calls)), ('shader-libs', {'a_b.metal', 'c_d.metal'}))
        self.build('v143')
        self.assertEqual(self.calls, {})
        self.assertEqual((safe / 'compiler.txt').read_text(), 'fake 1 -fmetal-math-mode=safe')

    def test_libraries_without_a_stamp(self):
        names = [hashlib.sha256(t.encode()).hexdigest() + '.metallib' for t in (RELAXED, DEPTH)]
        self.build('v143', old=names)   # of an unknown rule: compiled again
        self.assertEqual(set(self.calls), {'a_b.metal', 'c_d.metal'})
        self.build('botw190', old=names)   # no rule: safe math, as they were
        self.assertEqual(self.calls, {})

    def test_refused_libraries_belong_to_the_rule(self):
        libs = self.build('v143')
        (libs / build_app.REFUSED_LIBS).write_text('["' + 'r' * 64 + '"]')
        self.assertEqual(build_app.refused_shader_libs(self.root / 'v143', 'fake 1', 'v143'), {'r' * 64})
        self.assertEqual(build_app.refused_shader_libs(self.root / 'v143', 'fake 1', 'v121'), frozenset())


class OotLibraries(unittest.TestCase):
    STEP = 'fragment void main0() { int _1 = as_type<int>((*spvDescriptorSet0.fp_c3)._m0[1].x) + (-1); }\n'
    ULP = 'fragment void main0() { int _1 = as_type<int>(1.0 / _2) + (-2); }\n'
    KERNEL = 'kernel void main0() {}\n'

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.cache, self.out = Path(tmp.name) / 'seed', Path(tmp.name) / 'libs'
        self.cache.mkdir()
        self.sources = dict(plain=RELAXED, step=self.STEP, ulp=self.ULP, depth=DEPTH, kernel=self.KERNEL)
        for name, text in self.sources.items():
            (self.cache / f'{name}_b.metal').write_text(text)

    def build(self, rule=build_app.OOT_FRAG_MATH_RULE, verdict=None):
        """What one run of the tool compiled: source name -> math mode."""
        spec = importlib.util.spec_from_file_location('oot_math_libraries', ROOT / 'games/oot/scripts/build_shader_libs.py')
        tool = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(tool)
        calls = {}

        def compiler(args, **kwargs):
            modes = [a.split('=')[1] for a in args if str(a).startswith('-fmetal-math-mode=')]
            calls[Path(args[-1]).name.removesuffix('_b.metal')] = modes[-1]   # the last one counts
            Path(args[args.index('-o') + 1]).write_bytes(b'compiled')
            return subprocess.CompletedProcess(args, 0, '', '')
        with mock.patch.object(tool, 'metal_compiler', return_value=('metal', 'fake 1', {})), \
                mock.patch.object(tool, 'GameSlot', return_value=contextlib.nullcontext()), \
                mock.patch.object(tool, 'MATH_RULE', rule), mock.patch('builtins.print'), \
                mock.patch.object(tool, 'frag_math_verdict', verdict or tool.frag_math_verdict), \
                mock.patch.object(tool.subprocess, 'run', side_effect=compiler), \
                mock.patch.object(sys, 'argv', ['build_shader_libs.py', '--cache', str(self.cache), '--out', str(self.out)]), \
                self.assertRaises(SystemExit) as done:
            tool.main()
        self.assertEqual(done.exception.code, 0)
        return calls

    def test_steps_on_loaded_bits_stay_relaxed(self):
        self.assertEqual(self.build(), dict(plain='relaxed', step='relaxed', ulp='safe', depth='safe', kernel='safe'))
        self.assertIn(f'math-rule={build_app.OOT_FRAG_MATH_RULE}', (self.out / 'compiler.txt').read_text().split())
        self.assertEqual(self.build(), {})

    def test_libraries_of_no_rule_compile_only_the_relaxed_ones(self):
        self.build()
        manifest = self.out / 'libraries-manifest.json'
        record = json.loads(manifest.read_text())
        self.assertEqual(record.pop('math_rule'), build_app.OOT_FRAG_MATH_RULE)
        self.assertEqual(set(record.pop('relaxed_math')),
                         {hashlib.sha256(self.sources[n].encode()).hexdigest() for n in ('plain', 'step')})
        manifest.write_text(json.dumps(record))   # as an app built before the rule left it: every library safe
        (self.out / 'compiler.txt').write_text('fake 1 ' + ' '.join(build_app.shader_lib_options(record['compiler'])))
        self.assertEqual(self.build(), dict(plain='relaxed', step='relaxed'))

    def test_another_rule_compiles_what_its_verdict_changes(self):
        self.build()
        self.assertEqual(self.build('other', lambda text, loaded: build_app.frag_math_verdict(text)), dict(step='safe'))
        self.assertEqual(self.build('other', lambda text, loaded: self.fail('judged again')), {})


class Bundle(unittest.TestCase):
    """The shader data bundle is made again when the libraries were compiled again under the same names, and carries
    their stamp (the game logs its rule, update_runtime.py checks it)."""
    def test_a_new_stamp_makes_the_bundle_again(self):
        with tempfile.TemporaryDirectory() as tmp:
            tree = Path(tmp)
            (tree / 'build/shader-seed/v143').mkdir(parents=True)
            stamp = build_app.shader_lib_folder(tree, 'v143') / 'compiler.txt'
            stamp.parent.mkdir(parents=True)
            stamp.write_text('fake 1 -fmetal-math-mode=safe')
            said = []

            def seal(bundle, seed, libs, version, logs, bundle_id, lib_stamp=None):
                (bundle / 'Contents/_CodeSignature').mkdir(parents=True, exist_ok=True)
                (bundle / 'Contents/_CodeSignature/CodeResources').write_text('')
                said.append(lib_stamp)
            with mock.patch.object(build_app, 'check_seed', return_value={}), \
                    mock.patch.object(build_app, 'shader_libs_of', return_value=[]), \
                    mock.patch.object(build_app, 'seal_shader_bundle', side_effect=seal), \
                    mock.patch.object(build_app, 'say') as say:
                build_app.shader_bundle(tree, 'v143', tree / 'logs')
                build_app.shader_bundle(tree, 'v143', tree / 'logs')
                self.assertEqual(said, [stamp])
                stamp.write_text(build_app.shader_lib_identity('fake 1', 'v143'))
                build_app.shader_bundle(tree, 'v143', tree / 'logs')
            self.assertEqual(said, [stamp, stamp])
            self.assertIn('compiled again', say.call_args.args[0])

    def test_the_sealed_bundle_holds_the_stamp(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / 'seed').mkdir()
            (root / 'seed/a.metal').write_text('x')
            stamp = root / 'compiler.txt'
            stamp.write_text('fake 1 -fmetal-math-mode=safe math-rule=r')
            with mock.patch.object(build_app, 'run'), mock.patch.object(build_app, 'say'):
                bundle = build_app.seal_shader_bundle(root / 'S.bundle', root / 'seed', [], 'v143', root / 'logs', 'id', stamp)
            self.assertEqual((bundle / 'Contents/Resources/shader-libs/compiler.txt').read_text(), stamp.read_text())


if __name__ == '__main__':
    unittest.main()
