"""A default-only rebuild must preserve verified libraries of recorded bindings."""
import contextlib
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import sys
import tempfile
import types
import unittest
from unittest import mock

GAME=Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('oot_libraries',GAME/'scripts/build_shader_libs.py')
libraries=importlib.util.module_from_spec(spec);spec.loader.exec_module(libraries)


class LibraryTests(unittest.TestCase):
    def test_default_only_rebuild_keeps_verified_recorded_library(self):
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder);cache=root/'cache';cache.mkdir();out=root/'libs';out.mkdir()
            source=cache/'fixture_b.metal';source.write_text('kernel void main0() {}')
            base=out/(libraries.digest(source)+'.metallib');base.write_bytes(b'default fixture')
            recorded=out/('a'*64+'.metallib');recorded.write_bytes(b'recorded binding fixture')
            damaged=out/('b'*64+'.metallib');damaged.write_bytes(b'changed after verification')
            identity=' '.join(['fixture',*libraries.METAL_FLAGS])
            (out/'compiler.txt').write_text(identity)
            expected={p.name:libraries.digest(p)for p in (base,recorded)}
            (out/'libraries-manifest.json').write_text(json.dumps(dict(
                compiler=identity,math_rule=libraries.MATH_RULE,files={**expected,damaged.name:'0'*64})))
            with mock.patch.object(sys,'argv',['build_shader_libs.py','--cache',str(cache),'--out',str(out)]), \
                 mock.patch.object(libraries,'metal_compiler',return_value=('unused','fixture',{})), \
                 mock.patch.object(libraries,'GameSlot',return_value=contextlib.nullcontext()), \
                 mock.patch.object(libraries.subprocess,'run') as compile_call:
                with self.assertRaises(SystemExit) as result:
                    libraries.main()
                self.assertEqual(result.exception.code,0)
                compile_call.assert_not_called()
            manifest=json.loads((out/'libraries-manifest.json').read_text())
            self.assertTrue(manifest['complete'])
            self.assertEqual(manifest['files'],expected)

    def test_an_update_that_compiles_nothing_reads_no_library(self):
        """2026-11-16 (user: "极速更新 还是 太慢"): with nothing to compile, every library was read again for the manifest (most
        of the step's 41 s). A second run over unchanged libraries now reads none and writes the same manifest."""
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder);cache=root/'cache';cache.mkdir();out=root/'libs';out.mkdir()
            source=cache/'fixture_b.metal';source.write_text('kernel void main0() {}')
            base=out/(libraries.digest(source)+'.metallib');base.write_bytes(b'default fixture')
            recorded=out/('a'*64+'.metallib');recorded.write_bytes(b'recorded binding fixture')
            identity=' '.join(['fixture',*libraries.METAL_FLAGS])
            (out/'compiler.txt').write_text(identity)
            expected={p.name:libraries.digest(p)for p in (base,recorded)}
            (out/'libraries-manifest.json').write_text(json.dumps(dict(compiler=identity,math_rule=libraries.MATH_RULE,files=expected)))
            def run():
                with mock.patch.object(sys,'argv',['build_shader_libs.py','--cache',str(cache),'--out',str(out)]), \
                     mock.patch.object(libraries,'metal_compiler',return_value=('unused','fixture',{})), \
                     mock.patch.object(libraries,'GameSlot',return_value=contextlib.nullcontext()), \
                     mock.patch.object(libraries.subprocess,'run') as compile_call, \
                     mock.patch.object(libraries,'digest',side_effect=libraries.digest) as read:
                    with self.assertRaises(SystemExit) as result:
                        libraries.main()
                    self.assertEqual(result.exception.code,0)
                    compile_call.assert_not_called()
                    return [c.args[0].name for c in read.call_args_list if c.args[0].suffix=='.metallib']
            run()   # the first run checks them and records them (libraries-verified.json)
            self.assertEqual(run(),[])   # the second reads none of them
            self.assertEqual(json.loads((out/'libraries-manifest.json').read_text())['files'],expected)

    def test_a_recorded_library_of_another_math_rule_is_dropped(self):
        """A binding variant's source is not here to judge, so its library stays only when the last run followed today's rule."""
        with tempfile.TemporaryDirectory() as folder:
            root=Path(folder);cache=root/'cache';cache.mkdir();out=root/'libs';out.mkdir()
            source=cache/'fixture_b.metal';source.write_text('kernel void main0() {}')
            base=out/(libraries.digest(source)+'.metallib');base.write_bytes(b'default fixture')
            recorded=out/('a'*64+'.metallib');recorded.write_bytes(b'recorded binding fixture')
            identity=' '.join(['fixture',*libraries.METAL_FLAGS,'math-rule=an-older-rule'])
            (out/'compiler.txt').write_text(identity)
            (out/'libraries-manifest.json').write_text(json.dumps(dict(
                compiler=identity,math_rule='an-older-rule',files={p.name:libraries.digest(p)for p in (base,recorded)})))
            with mock.patch.object(sys,'argv',['build_shader_libs.py','--cache',str(cache),'--out',str(out)]), \
                 mock.patch.object(libraries,'metal_compiler',return_value=('unused','fixture',{})), \
                 mock.patch.object(libraries,'GameSlot',return_value=contextlib.nullcontext()), \
                 mock.patch.object(libraries.subprocess,'run') as compile_call:
                with self.assertRaises(SystemExit) as result:
                    libraries.main()
                self.assertEqual(result.exception.code,0)
                compile_call.assert_not_called()   # the kernel's own library stays: no rule relaxes a kernel
            manifest=json.loads((out/'libraries-manifest.json').read_text())
            self.assertEqual(list(manifest['files']),[base.name]);self.assertEqual(manifest['math_rule'],libraries.MATH_RULE)
            self.assertIn('math-rule='+libraries.MATH_RULE,(out/'compiler.txt').read_text())


def lamp(name, extra=''):
    """A pixel shader with a lamp loop, in the translator's style, that shader_opt rewrites."""
    return f"""struct main0_out
{{
    float4 m_0 [[color(0)]];
}};

fragment main0_out main0(main0_in in [[stage_in]])
{{
    main0_out out = {{}};
    float _10 = in.m_0.x;
    float _12 = sqrt(_10);
    int _13 = as_type<int>(_10) + (-100);
    bool _14 = _13 > 0;
    float _16 = 0.0;
    if (_14)
    {{
        float _18 = _12 * 2.0;
        _16 = _18;
    }}
    out.m_0.x = _16 + {name};{extra}
    return out;
}}
"""


class OptimizedTextTests(unittest.TestCase):
    """The text that shader_opt makes is compiled under the digest of the original; the compiler here is a fake that
    writes the text it was given into the library."""
    def setUp(self):
        self.root = Path(tempfile.mkdtemp())
        self.addCleanup(shutil.rmtree, self.root, True)
        self.cache, self.out = self.root/'cache', self.root/'libs'
        self.cache.mkdir()
        self.texts = {'plain': 'kernel void main0() {}', 'one': lamp('1.5'), 'two': lamp('2.5'),
                      'refused': lamp('3.5', '\n    for (int i = 0; i < 4; i++) {}')}
        for name, text in self.texts.items():
            (self.cache/f'{name}_b.metal').write_text(text)
        self.compiled, self.broken = [], lambda text: False
        os.environ.pop('OOT_SHADER_OPT', None)

    def sha(self, name):
        return libraries.digest(self.cache/f'{name}_b.metal')

    def build(self, **env):
        def run(command, **kw):
            text = Path(command[-1]).read_text()
            self.compiled.append(text)
            if self.broken(text):
                return types.SimpleNamespace(returncode=1, stdout='', stderr='x.metal:3:1: error: broken\nnote')
            Path(command[command.index('-o') + 1]).write_text('LIB ' + text)
            return types.SimpleNamespace(returncode=0, stdout='', stderr='')
        self.compiled.clear()
        argv = ['build_shader_libs.py', '--cache', str(self.cache), '--out', str(self.out), '--jobs', '1']
        with mock.patch.object(sys, 'argv', argv), mock.patch.dict(os.environ, env), \
             mock.patch.object(libraries, 'metal_compiler', return_value=('unused', 'fixture', {})), \
             mock.patch.object(libraries, 'GameSlot', return_value=contextlib.nullcontext()), \
             mock.patch.object(libraries.subprocess, 'run', side_effect=run):
            with self.assertRaises(SystemExit) as result:
                libraries.main()
        self.assertEqual(result.exception.code, 0)
        return json.loads((self.out/'libraries-manifest.json').read_text())

    def library(self, name):
        return (self.out/f'{self.sha(name)}.metallib').read_text()

    def optimized(self, name):
        return (self.out.with_name('shader-opt')/libraries.optimizer_rule()/f'{self.sha(name)}.metal').read_text()

    def test_the_optimized_text_is_compiled_under_the_name_of_the_original(self):
        manifest = self.build()
        self.assertEqual(self.library('one'), 'LIB ' + self.optimized('one'))
        self.assertNotEqual(self.optimized('one'), self.texts['one'])
        self.assertEqual(self.library('plain'), 'LIB ' + self.texts['plain'])
        self.assertEqual(manifest['optimized'], {f'{self.sha(n)}.metallib': hashlib.sha256(self.optimized(n).encode()).hexdigest() for n in ('one', 'two')})
        self.assertTrue(manifest['complete'])

    def test_a_refused_text_is_compiled_as_it_is(self):
        manifest = self.build()
        refused = (self.out.with_name('shader-opt')/libraries.optimizer_rule()/f'{self.sha("refused")}.refused').read_text()
        self.assertIn('form for', refused)
        self.assertEqual(self.library('refused'), 'LIB ' + self.texts['refused'])
        self.assertNotIn(self.sha('refused') + '.metallib', manifest['optimized'])

    def test_a_text_that_hardly_gains_keeps_its_original(self):
        with mock.patch.object(libraries.shader_opt, 'gains', side_effect=lambda text, result: '1.5' not in text):
            manifest = self.build()
        folder = self.out.with_name('shader-opt')/libraries.optimizer_rule()
        self.assertEqual((folder/f'{self.sha("one")}.refused').read_text(), 'no gain')
        self.assertEqual(self.library('one'), 'LIB ' + self.texts['one'])
        self.assertEqual(list(manifest['optimized']), [f'{self.sha("two")}.metallib'])

    def test_the_math_rule_of_a_text_reaches_the_optimizer(self):
        real, seen = libraries.shader_opt.optimize, {}

        def optimize(text, relaxed):
            seen[text] = relaxed
            return real(text, relaxed)
        verdict = lambda src: libraries.FRAG_MATH_RELAXED if src.name == 'one_b.metal' else None
        with mock.patch.object(libraries, 'source_verdict', side_effect=verdict), \
             mock.patch.object(libraries.shader_opt, 'optimize', side_effect=optimize):
            manifest = self.build()
        self.assertEqual((seen[self.texts['one']], seen[self.texts['two']]), (True, False))
        self.assertEqual(manifest['relaxed_math'], [self.sha('one')])

    def test_an_optimized_text_that_does_not_compile_falls_back_to_the_original(self):
        self.broken = lambda text: 'float v' in text and '1.5' in text
        manifest = self.build()
        self.assertEqual(self.library('one'), 'LIB ' + self.texts['one'])
        folder = self.out.with_name('shader-opt')/libraries.optimizer_rule()
        self.assertEqual((folder/f'{self.sha("one")}.refused').read_text(), 'x.metal:3:1: error: broken')
        self.assertFalse((folder/f'{self.sha("one")}.metal').exists())
        self.assertNotIn(self.sha('one') + '.metallib', manifest['optimized'])
        self.build()
        self.assertEqual(self.compiled, [])   # the next run keeps the original's library

    def test_another_rule_compiles_only_the_texts_that_changed(self):
        self.build()
        old = self.out.with_name('shader-opt')/libraries.optimizer_rule()
        real = libraries.shader_opt.optimize
        with mock.patch.object(libraries.shader_opt, 'RULE', 'a' * 16), \
             mock.patch.object(libraries.shader_opt, 'optimize', side_effect=lambda text, relaxed: real(text, relaxed) + ('// changed\n' if '1.5' in text else '')):
            manifest = self.build()
            self.assertEqual(len(self.compiled), 1)
            self.assertTrue(self.compiled[0].endswith('// changed\n'))
            self.assertEqual(self.library('one'), 'LIB ' + self.compiled[0])
            self.assertFalse(old.exists())   # the folder of the old rule is gone
        self.assertEqual(len(manifest['optimized']), 2)

    def test_the_switch_turns_the_optimizer_off(self):
        self.build()
        manifest = self.build(OOT_SHADER_OPT='0')
        self.assertEqual(sorted(self.compiled), sorted([self.texts['one'], self.texts['two']]))
        self.assertEqual(manifest['optimized'], {})
        self.assertEqual(self.library('two'), 'LIB ' + self.texts['two'])

    def test_a_second_run_compiles_nothing_and_rewrites_nothing(self):
        self.build()
        with mock.patch.object(libraries.shader_opt, 'optimize', wraps=libraries.shader_opt.optimize) as rewrite, \
             mock.patch.object(libraries.shader_opt, 'wanted', wraps=libraries.shader_opt.wanted) as wanted:
            manifest = self.build()
        self.assertEqual(self.compiled, [])
        rewrite.assert_not_called()
        wanted.assert_not_called()
        self.assertEqual(len(manifest['optimized']), 2)


if __name__=='__main__':
    unittest.main()
