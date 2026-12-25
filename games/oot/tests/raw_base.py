#!/usr/bin/env python3
"""RawBase.cs: a read through a guest pointer looks up its base pointer's pool, once.

Text: a read whose address comes from a pointer pair in a storage buffer becomes dm_read<words>, another read keeps its
helper, a mesh shader with few reads and a source without the helpers are unchanged. GPU (raw_base_gpu.m): the rewritten
kernel and the kernel before it read the same words as a scan of the pools on the CPU, for pointers inside and outside
the pools and offsets that leave the pointer's pool.
Usage: raw_base.py --service <totk_xlate> --work <folder outside the checkout>
"""
import argparse
from pathlib import Path
import shutil
import subprocess

MSL = '''#include <metal_stdlib>
using namespace metal;
template<typename T, size_t N> struct spvUnsafeArray { T e[N]; thread T& operator[](size_t i) thread { return e[i]; } };
struct _31 { uint _m0[1]; };
struct _32 { uint _m0[16]; };
struct spvDescriptorSetBuffer0 { const device _32* cp_s0 [[id(0)]]; const device _31* cp_s1 [[id(1)]]; };

static inline __attribute__((always_inline))
int _20(thread const int& _21, thread const int& _22, const device _31& cp_s1, thread spvUnsafeArray<uint, 8>& _23)
{
    ulong a = as_type<ulong>(uint2(uint(_21), uint(_22)));
    const device ulong4* t = reinterpret_cast<const device ulong4*>(&cp_s1);
    for (uint i = 1; i < cp_s1._m0[4]; i++) if (a >= t[i].x && a < t[i].y) return int(*reinterpret_cast<const device uint*>(a + t[i].z));
    return 0;
}

static inline __attribute__((always_inline))
int _24(thread const int& _25, thread const int& _26, thread int& _27, thread int& _28, const device _31& cp_s1, thread spvUnsafeArray<uint, 8>& _29)
{
    ulong a = as_type<ulong>(uint2(uint(_25), uint(_26)));
    int2 b = as_type<int2>(a + 4), c = as_type<int2>(a + 8); int bx = b.x, by = b.y, cx = c.x, cy = c.y;
    _27 = _20(bx, by, cp_s1, _29); _28 = _20(cx, cy, cp_s1, _29);
    return _20(_25, _26, cp_s1, _29);
}

kernel void main0(constant spvDescriptorSetBuffer0& spvDescriptorSet0 [[buffer(0)]], const device uint4* in [[buffer(1)]], device uint* out [[buffer(2)]], uint id [[thread_position_in_grid]])
{
    spvUnsafeArray<uint, 8> _41 = {};
    int _49 = int(in[id].x);
    int _50 = as_type<int>((*spvDescriptorSet0.cp_s0)._m0[2]);
    int _51 = _50 + _49;
    bool _52 = uint(_51) < uint(_50);
    int _53 = as_type<int>((*spvDescriptorSet0.cp_s0)._m0[3]) + int(_52) + int(in[id].y);
    int _60 = _20(_51, _53, (*spvDescriptorSet0.cp_s1), _41);
    int _61;
    int _62;
    int _63 = _24(_51, _53, _61, _62, (*spvDescriptorSet0.cp_s1), _41);
    int _70 = int(in[id].z);
    int _71 = int(in[id].w);
    int _72 = _20(_70, _71, (*spvDescriptorSet0.cp_s1), _41);
    out[id * 5] = uint(_60); out[id * 5 + 1] = uint(_63); out[id * 5 + 2] = uint(_61); out[id * 5 + 3] = uint(_62); out[id * 5 + 4] = uint(_72);
}
'''
BASE = 'as_type<ulong>(uint2(*reinterpret_cast<constant packed_uint2*>(reinterpret_cast<ulong>(spvDescriptorSet0.cp_s0) + 8ul))), reinterpret_cast<ulong>(spvDescriptorSet0.cp_s1))'


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--work', type=Path, required=True)
    ap.add_argument('--service', type=Path, required=True)
    a = ap.parse_args()
    work = a.work.resolve()
    here = Path(__file__).resolve().parent
    root = here.parents[2]
    if work == root or root in work.parents:
        raise ValueError('generated fixtures must remain outside the checkout')
    work.mkdir(parents=True, exist_ok=True)

    def rewrite(name, msl):
        src = work / (name + '.in.metal')
        src.write_text(msl)
        r = subprocess.run([str(a.service), '--raw-base', str(src)], capture_output=True, text=True, check=True)
        return r.stdout, int(r.stderr)

    failures = []

    def check(what, ok):
        print(('ok      ' if ok else 'FAILED  ') + what)
        if not ok:
            failures.append(what)

    out, count = rewrite('raw_base', MSL)
    check('the two reads behind the pointer are rewritten', count == 2)
    check('one word', 'int _60 = dm_read1(_51, _53, ' + BASE + ';' in out)
    check('three words, the later two in out parameters', 'int _63 = dm_read3(_51, _53, _61, _62, ' + BASE + ';' in out)
    check('a read with no pointer keeps its helper', 'int _72 = _20(_70, _71, (*spvDescriptorSet0.cp_s1), _41);' in out)
    check('the search of that helper is the page lookup', 'for (uint i = 1;' not in out and 'dm_find(reinterpret_cast<ulong>(&cp_s1._m0[0]), a)' in out)
    check('no buffer looks written to the reflection', '&(*spvDescriptorSet0.' not in out)
    plain = MSL.replace('thread spvUnsafeArray<uint, 8>&', 'thread spvUnsafeArray<uint, 7>&')
    check('a source without the helpers is unchanged', rewrite('plain', plain) == (plain, 0))
    mesh = MSL.replace('kernel void main0(', 'static void dm_stage_body(') + '[[mesh]] void main0() {}\n'
    check('a mesh shader with few reads is unchanged', rewrite('mesh', mesh) == (mesh, 0))
    many = mesh.replace('    int _70 =', ''.join(f'    int _{90 + i} = _20(_51, _53, (*spvDescriptorSet0.cp_s1), _41);\n' for i in range(6)) + '    int _70 =')
    check('a mesh shader with eight reads is rewritten', rewrite('many', many)[1] == 8)
    if shutil.which('xcrun'):
        libs = []
        for name, text in (('before', MSL), ('after', out)):
            src, lib = work / (name + '.metal'), work / (name + '.metallib')
            src.write_text(text)
            r = subprocess.run(['xcrun', '-sdk', 'macosx', 'metal', '-fmetal-math-mode=safe', '-fpreserve-invariance', '-fwrapv', str(src), '-o', str(lib)], capture_output=True, text=True)
            check(f'the kernel {name} compiles', r.returncode == 0)
            print(r.stderr[-800:], end='')
            libs.append(str(lib))
        host = work / 'raw_base_gpu'
        subprocess.run(['xcrun', 'clang', '-fobjc-arc', '-O1', '-Wall', '-Wextra', '-Werror', '-framework', 'Metal', '-framework', 'Foundation', str(here / 'raw_base_gpu.m'), '-o', str(host)], check=True)
        if not failures:
            check('GPU: both kernels read what the CPU finds', subprocess.run([str(host), *libs]).returncode == 0)
    if failures:
        raise SystemExit(f'FAILED: {len(failures)} checks')
    print('PASSED')


if __name__ == '__main__':
    main()
