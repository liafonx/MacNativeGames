"""Ocarina of Time shader text optimizer (games/oot/scripts/shader_opt). The texts are written by hand in the translator's
style; no text of a game shader is in the repo. The rewrite moves values, drops the unread ones and writes out the first
loop turn without changing any operation, so a pair of texts is also run on random inputs (shader_difftest.py, C++)."""
import hashlib
import importlib.util
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
SCRIPTS = ROOT / 'games/oot/scripts'
sys.path.insert(0, str(SCRIPTS))
import shader_opt  # noqa: E402
from shader_opt import fission, march, meshdraw, prepare, rewrite  # noqa: E402

HEAD = '''#include <metal_stdlib>
using namespace metal;
%s
struct main0_out
{
    float4 m_0 [[color(0)]];
};

struct spvDescriptorSetBuffer0
{
};

struct main0_in
{
    float4 m_0 [[user(locn0)]];
    float4 m_1 [[user(locn1)]];
};

fragment main0_out main0(main0_in in [[stage_in]], constant spvDescriptorSetBuffer0& spvDescriptorSet0 [[buffer(0)]], float4 gl_FragCoord [[position]])
{
    main0_out out = {};
'''
TAIL = '''    out.m_0.y = 0.0;
    out.m_0.z = 0.0;
    out.m_0.w = 1.0;
    return out;
}
'''


def shader(body, helpers=''):
    return HEAD % helpers + body + TAIL


def line_of(text, marker):
    return next(i for i, line in enumerate(text.split('\n')) if marker in line)


def indent_of(text, marker):
    line = text.split('\n')[line_of(text, marker)]
    return len(line) - len(line.lstrip())


BRANCH = shader('''    float _10 = in.m_0.x;
    float _12 = sqrt(_10);
    bool _14 = _10 > 0.5;
    float _16 = 0.0;
    if (_14)
    {
        float _18 = _12 * 2.0;
        _16 = _18;
    }
    out.m_0.x = _16;
''')
# _21 is carried and never read; the loop tests "first turn" with _20 != 0
LOOP = shader('''    float _10 = in.m_0.x;
    float _11 = in.m_0.y;
    int _20 = 0;
    float _21 = 0.0;
    float _22 = _10;
    float _23 = 0.0;
    do
    {
        bool _30 = _20 != 0;
        float _31 = _22;
        if (_30)
        {
            float _32 = _23 * 3.5;
            _31 = _32;
        }
        float _33 = _31 + _11;
        float _34 = _21 + 2.5;
        int _24 = _20 + 1;
        _20 = _24;
        _21 = _34;
        _22 = _33;
        _23 = _33;
        bool _29 = _24 >= 4;
        if (_29)
        {
            break;
        }
    } while (true);
    out.m_0.x = _22;
''')
# a loop in a loop: the inner one does not read the count of the outer one, nor what the outer one adds up
NESTED = shader('''    float _10 = in.m_0.x;
    float _11 = in.m_0.y;
    int _15 = 0;
    float _16 = _10;
    float _20;
    do
    {
        int _21 = 0;
        float _22 = 0.0;
        float _30;
        do
        {
            float _23 = fma(float(_21), 0.5, _11);
            float _24 = fma(_23, _23, _22);
            int _25 = _21 + 1;
            if (_25 >= 3)
            {
                _30 = _24;
                break;
            }
            _21 = _25;
            _22 = _24;
        } while (true);
        float _31 = fma(_30, float(_15), _16);
        int _32 = _15 + 1;
        if (_32 >= 4)
        {
            float _33 = _31 * _10;
            _20 = _33;
            break;
        }
        _15 = _32;
        _16 = _31;
    } while (true);
    out.m_0.x = _20;
''')
SAMPLE = shader('''    float _10 = in.m_0.x;
    float _11 = in.m_0.y;
    float _12 = sqrt(_11);
    float _13 = spvDescriptorSet0.fp_t0.sample(spvDescriptorSet0.fp_t0Smplr, float2(_10, _11)).x;
    bool _14 = _10 > 0.5;
    float _16 = 0.0;
    if (_14)
    {
        float _18 = _12 * _13;
        _16 = _18;
    }
    out.m_0.x = _16;
''')
HELPERS = '''static inline __attribute__((always_inline)) int dm_read1(device uint* p, int i, int s, int t)
{
    uint4 v = uint4(p[i], 0u, 0u, 0u);
    return int(v.x);
}
static inline __attribute__((always_inline)) int dm_read3(device uint* p, int i, thread int& o1, thread int& o2, int s, int t)
{
    uint4 v = uint4(p[i], p[i + 1], p[i + 2], 0u);
    o1 = int(v.y);
    o2 = int(v.z);
    return int(v.x);
}
'''
ARRAYS = shader('''    float _10 = in.m_0.x;
    float _11 = in.m_0.y;
    spvUnsafeArray<float, 2> _50;
    _50[0] = _10;
    _50[1] = _11;
    spvUnsafeArray<float, 3> _51;
    _51[0] = _10;
    _51[2] = _11;
    float _52 = _51[2];
    float2 _54;
    _54.x = _10;
    _54.y = _11;
    int _60 = dm_read3(p0, 4, _61, _62, 1, 2);
    out.m_0.x = _52 + _54.x;
''', HELPERS)
# a ray of 8 steps: step i stands at start + step * (jitter * 0.25 + i); a step on the screen that is deeper than 1.0 is a hit
MARCH = shader('''    float _10 = in.m_0.x;
    float _11 = in.m_0.y;
    float _12 = in.m_0.z;
    float _13 = in.m_1.x;
    float _14 = in.m_1.y;
    float _15 = in.m_1.z;
    float _16 = in.m_0.w;
    float _17 = 0.25;
    int _18 = 8;
    int _19 = 0;
    float _20 = -1.0;
    bool _21 = true;
    do
    {
        float _30 = float(_19);
        float _31 = fma(_16, _17, _30);
        float _32 = fma(_13, _31, _10);
        float _33 = fma(_14, _31, _11);
        float _34 = fma(_15, _31, _12);
        float _40 = _33 * 0.5;
        float _41 = fma(_32, 0.25, _40);
        float _42 = fma(_34, 1.5, _41);
        float _43 = _42 + 1.0;
        float _44 = 1.0 / _43;
        float _45 = _32 * _44;
        float _46 = _33 * _44;
        bool _47 = _45 < (-0.00999999977648258209228515625);
        bool _48 = _45 > 1.0099999904632568359375;
        bool _49 = _46 < (-0.00999999977648258209228515625);
        bool _50 = _46 > 1.0099999904632568359375;
        bool _51 = _47 || _48;
        bool _52 = _49 || _51;
        bool _53 = _50 || _52;
        int _54 = _53 ? 0 : 1;
        if (!_53)
        {
            float _60 = fma(_45, _46, _34);
            bool _61 = _60 > 1.0;
            if (_61)
            {
                _20 = _30;
                break;
            }
        }
        int _70 = _19 + 1;
        _19 = _70;
        bool _71 = _70 >= _18;
        _21 = !_71;
    } while (_21);
    out.m_0.x = _20;
''').replace('    out.m_0.y = 0.0;\n', '')


# the sum of a loop goes through a factor, a term and a factor; {merge} stands for more of that shading
SUMS = shader('''    float _10 = in.m_0.x;
    float _11 = in.m_0.y;
    float _12 = in.m_0.z;
    float _13 = in.m_0.w;
    bool _14 = _13 > 0.25;
    int _20 = 0;
    float _21 = 0.0;
    do
    {
        float _31 = float(_20);
        float _32 = fma(_31, _10, _21);
        int _24 = _20 + 1;
        _20 = _24;
        _21 = _32;
        bool _29 = _24 >= 4;
        if (_29)
        {
            break;
        }
    } while (true);
    float _40 = _21 * _11;
    float _41 = _40 + _12;
{merge}    float _49 = _41 * _13;
    out.m_0.x = _49;
''')
SAME = '''    if (_14)
    {
        float _42 = _41 * 0.375;
        _41 = _42;
    }
'''


def buffers(text):
    """text with a uniform buffer fp_c3 and a storage buffer fp_s0"""
    return text.replace('struct spvDescriptorSetBuffer0\n{\n', '''struct _3
{
    float4 _m0[4096];
};

struct _4
{
    uint _m0[1];
};

struct spvDescriptorSetBuffer0
{
    constant _3* fp_c3 [[id(0)]];
    const device _4* fp_s0 [[id(1)]];
''')


# _15 is an index only when _14 is true, and only then is the read's value used
READ = buffers(shader('''    float _10 = in.m_0.x;
    float _11 = in.m_0.y;
    bool _14 = _10 > 0.5;
    int _15 = as_type<int>(_11);
    if (_14)
    {
        int _16 = int(_10);
        _15 = _16;
    }
    int _17 = int(_14);
    float _18 = _11;
    if (_14)
    {
        float _19 = (*spvDescriptorSet0.fp_c3)._m0[_15].x;
        _18 = _19;
    }
    bool _20 = _17 != 0;
    float _21 = _20 ? _18 : 2.0;
    out.m_0.x = _21;
'''))
# the same read in two branches that do not always run
READS = buffers(shader('''    float _10 = in.m_0.x;
    float _11 = in.m_0.y;
    int _15 = as_type<int>(_11);
    float _18 = 0.5;
    if (_10 > 0.5)
    {
        float _19 = as_type<float>((*spvDescriptorSet0.fp_s0)._m0[_15]);
        _18 = _19;
    }
    float _28 = _18 * 2.0;
    if (_11 > 0.75)
    {
        float _29 = as_type<float>((*spvDescriptorSet0.fp_s0)._m0[_15]);
        float _30 = _28 + _29;
        _28 = _30;
    }
    out.m_0.x = _28;
'''))
# a loop that reads one place in some turns only
READ_IN_LOOP = buffers(shader('''    float _10 = in.m_0.x;
    float _11 = in.m_0.y;
    int _15 = as_type<int>(_11);
    int _20 = 0;
    float _21 = 0.0;
    do
    {
        float _22 = float(_20);
        float _23 = _21 + _22;
        if (_22 > _10)
        {
            float _24 = as_type<float>((*spvDescriptorSet0.fp_s0)._m0[_15]);
            float _25 = _21 * _24;
            _23 = _25;
        }
        int _26 = _20 + 1;
        _20 = _26;
        _21 = _23;
        bool _29 = _26 >= 4;
        if (_29)
        {
            break;
        }
    } while (true);
    out.m_0.x = _21;
'''))
# an entry number from one table (the sum starts at 2^30 - 1, which is - 1 once the shift has dropped the high bits), three words of
# that entry of another table
ENTRY = buffers(shader('''    float _10 = in.m_0.x;
    int _12 = int(_10);
    int _13 = _12 + 1073741823;
    int _14 = _13 << 2;
    uint _15 = uint(int(uint(_14) >> uint(2)));
    float _16 = as_type<float>((*spvDescriptorSet0.fp_s0)._m0[int(_15)]);
    int _17 = as_type<int>(_16) * 96;
    int _18 = _17 + 16;
    uint _19 = uint(int(uint(_18) >> uint(2)));
    float _20 = as_type<float>((*spvDescriptorSet0.fp_s0)._m0[int(_19)]);
    int _21 = as_type<int>(_16) * 96;
    int _22 = _21 + 32;
    uint _23 = uint(int(uint(_22) >> uint(2)));
    float _24 = as_type<float>((*spvDescriptorSet0.fp_s0)._m0[int(_23)]);
    int _25 = _22 + 4;
    uint _26 = uint(int(uint(_25) >> uint(2)));
    float _27 = as_type<float>((*spvDescriptorSet0.fp_s0)._m0[int(_26)]);
    float _28 = _20 * _24;
    float _29 = _28 + _27;
    out.m_0.x = _29;
'''))
# a value that only two branches read, and the branches read what it is made of too
BRANCHES = shader('''    float _10 = in.m_0.x;
    float _11 = in.m_0.y;
    float _12 = sqrt(_10);
    float _16 = _11;
    if (_10 > 0.5)
    {
        float _18 = fma(_12, 2.0, _10);
        _16 = _18;
    }
    float _20 = _16;
    if (_11 > 0.5)
    {
        float _22 = fma(_12, _16, _10);
        _20 = _22;
    }
    float _30 = _20 + _10;
    float _31 = _30 * _11;
    out.m_0.x = _31;
''')


def taps(count):
    """the sum of count shadow reads, each at its own place"""
    lines = ['    float2 _10 = in.m_0.xy;', '    float _11 = in.m_0.z;']
    for i in range(count):
        lines += [f'    float2 _{100 + i} = _10 + float2({i}.0, 1.0);',
                  f'    float _{200 + i} = spvDescriptorSet0.fp_t_shadow.sample_compare(spvDescriptorSet0.fp_t_shadowSmplr, select(_{100 + i}, float2(0.0), isnan(_{100 + i})), _11, level(0.0));',
                  f'    float _{300 + i} = _{299 + i} + _{200 + i};' if i else f'    float _{300 + i} = _{200 + i};']
    return shader('\n'.join(lines) + f'\n    out.m_0.x = _{299 + count};\n').replace('struct spvDescriptorSetBuffer0\n{\n', '''struct spvDescriptorSetBuffer0
{
    depth2d<float> fp_t_shadow [[id(0)]];
    sampler fp_t_shadowSmplr [[id(1)]];
''')


# a loop over boxes, a loop over lamps that needs nothing of the first, and the colour; _22 chooses a path, _21 and _41 are only light
WATER = shader('''    float _10 = in.m_0.x;
    float _11 = in.m_0.y;
    float _12 = in.m_1.x;
    float _20;
    float _21;
    float _22;
    {
        float _23 = 0.0;
        float _24 = 1.0;
        int _25 = 0;
        do
        {
            float _26 = float(_25);
            float _27 = fma(_10, _26, _11);
            if (_27 > 3.0)
            {
                break;
            }
            _23 = fma(_27, 0.25, _23);
            _24 = _24 * 0.75;
            _25 = _25 + 1;
        } while (_25 < 6);
        _20 = 7.0;
        _21 = _23;
        _22 = _24;
    }
    float _30 = _21 * _12;
    float _41;
    {
        float _42 = 0.0;
        for (int _43 = 0; _43 < 4; _43++)
        {
            float _44 = fma(_12, 0.5, float(_43));
            _42 = fma(_44, _44, _42);
        }
        _41 = _42;
    }
    if (_22 > 0.5)
    {
        out.m_0.x = fma(_41, 0.125, _30);
    }
    else
    {
        out.m_0.x = _41 - _30;
    }
''').replace('    out.m_0.y = 0.0;\n', '    out.m_0.y = _30;\n')


def mesh(change=lambda body: body, own=False, task=False):
    """A mesh shader in the form of the translator (MeshStage.cs): each lane below the count in cp_c3 puts a square of four
    vertices and two triangles into the stage memory _24, and the entry function copies them into the mesh.
    own: lane n makes the vertices n, n + 32, n + 64 and n + 96, up to the last one, which the lanes past it make again.
    task: a task shader launches it, with a payload of 32 words."""
    body, n = [], [100]

    def value(kind, expression):
        n[0] += 1
        body.append(f'    {kind} _{n[0]} = {expression};')
        return f'_{n[0]}'
    lane = value('int', 'int(gl_SubgroupInvocationID)')
    group = value('float', 'as_type<float>(_24[0])')
    if task:
        group = value('float', 'as_type<float>(_24[7])')
    item = value('int', f'as_type<int>({group}) * 32 + {lane}')
    past = value('bool', f'uint({item}) >= as_type<uint>((*spvDescriptorSet0.cp_c3)._m0[0].x)')
    body.append(f'    if ({past})\n    {{\n        return;\n    }}')
    last = value('uint', 'as_type<uint>((*spvDescriptorSet0.cp_c3)._m0[0].y) & 127u') if own else ''
    depth = value('float', 'float(_24[0])') if own else '0.25'
    for corner in range(4):
        vertex = value('uint', f'min(gl_SubgroupInvocationID + {32 * corner}u, {last})') if own else value('int', f'{lane} * 4 + {corner}')
        rows = value('int', f'int({vertex if own else f"uint({vertex})"} >> uint(5)) * 768')
        place = value('int', f'{rows} + (124 & ({f"int({vertex})" if own else vertex} * 4))')
        x = value('float', f'(*spvDescriptorSet0.cp_c3)._m0[({f"int({vertex})" if own else item} & 15) + 1].{"xy"[corner & 1]}')
        y = value('float', f'(*spvDescriptorSet0.cp_c3)._m0[({f"int({vertex})" if own else item} & 15) + 1].{"zw"[corner >> 1]}')
        for row, number in enumerate((x, f'-{y}', depth, '1.0', f'{x} * {y}', y)):
            address = value('uint', f'uint(int(uint({place} + {144 + 128 * row}) >> uint(2)))')
            body.append(f'    _24[int({address})] = as_type<uint>({number});')
    for at, corner in enumerate((0, 1, 2, 2, 1, 3)):
        address, number = value('int', f'{lane} * 6 + {3220 + at}'), value('int', f'({lane} * 4 & 255) + {corner}')
        body.append(f'    _37({address}, {number}, _24);')
    address, number = value('int', '3219'), value('int', 'as_type<int>((*spvDescriptorSet0.cp_c3)._m0[0].z) & 63' if own else 'popcount(int(spvSubgroupBallot(true).x)) * 2')
    body.append(f'    _37({address}, {number}, _24);')
    memory = 'device spvUnsafeArray<uint, 853>& _24'
    entry = '''[[mesh]] void main0%s(constant spvDescriptorSetBuffer0& spvDescriptorSet0 [[buffer(0)]], uint gl_SubgroupInvocationID [[thread_index_in_simdgroup]], uint dm_lid [[thread_position_in_threadgroup]], uint dm_tg [[threadgroup_position_in_grid]], dm_mesh_t dm_out, constant uint* dm_first [[buffer(29)]], const object_data dm_block_t& dm_block [[payload]], device uint* dm_scratch [[buffer(28)]])
{
    device spvUnsafeArray<uint, 853>& _24=*reinterpret_cast<device spvUnsafeArray<uint, 853>*>(dm_scratch);
    for(uint i=dm_lid; i<853u;i+=32u) _24[i]=0u;
    threadgroup_barrier(mem_flags::mem_threadgroup | mem_flags::mem_device);
if(dm_lid==0u)_24[0]=dm_first[0]+dm_block.base+dm_tg;
threadgroup_barrier(mem_flags::mem_threadgroup | mem_flags::mem_device);
dm_stage_body(spvDescriptorSet0, gl_SubgroupInvocationID, _24);
threadgroup_barrier(mem_flags::mem_threadgroup | mem_flags::mem_device);
uint np=min(_24[804]>>24,64u);
if(dm_lid==0u)dm_out.set_primitive_count(np);
for(uint n=dm_lid;n<128u;n+=32u){uint b=36u+(n/32u)*192u+n%%32u; dm_vertex_t v;
v.position=float4(as_type<float>(_24[b+0u]), as_type<float>(_24[b+32u]), as_type<float>(_24[b+64u]), as_type<float>(_24[b+96u]));
v.a2=float4(as_type<float>(_24[b+128u]), as_type<float>(_24[b+160u]), 0.0, 1.0);
%sdm_out.set_vertex(n,v);}
for(uint n=dm_lid;n<np*3u;n+=32u){uint at=3220u+n;dm_out.set_index(n,(_24[at>>2]>>((at&3u)*8u))&255u);}
}
'''
    if task:
        entry = (entry.replace('constant uint* dm_first [[buffer(29)]], const object_data dm_block_t& dm_block [[payload]]', 'const object_data dm_payload_t& dm_payload [[payload]]')
                 .replace('if(dm_lid==0u)_24[0]=dm_first[0]+dm_block.base+dm_tg;', 'for(uint i=dm_lid;i<32u;i+=32u)_24[4u+i]=dm_payload.w[i];\n'
                          'threadgroup_barrier(mem_flags::mem_threadgroup | mem_flags::mem_device);\nif(dm_lid==0u){_24[0]=dm_tg;_24[4]=dm_tg;}'))
    return f'''#include <metal_stdlib>
using namespace metal;
template<typename T, size_t Num>
struct spvUnsafeArray
{{
    T elements[Num ? Num : 1];
}};

inline uint4 spvSubgroupBallot(bool value)
{{
    return uint4(as_type<uint2>((simd_vote::vote_t)simd_ballot(value)), 0, 0);
}}

struct _16
{{
    float4 _m0[4096];
}};

struct spvDescriptorSetBuffer0
{{
    constant _16* cp_c3 [[id(0)]];
}};

static inline __attribute__((always_inline))
void _37(thread const int& _90, thread const int& _91, {memory})
{{
    reinterpret_cast<device uchar*>(&_24[0])[uint(_90)] = uchar(uint(_91));
}}

static inline __attribute__((always_inline)) void dm_stage_body(constant spvDescriptorSetBuffer0& spvDescriptorSet0, uint gl_SubgroupInvocationID, {memory})
{{
{change(chr(10).join(body))}
}}


struct dm_payload_t {{ uint w[32]; }};
struct dm_vertex_t {{ float4 position [[position, invariant]];
float4 a2 [[user(locn2)]];
}};
using dm_mesh_t=metal::mesh<dm_vertex_t,void,128,64,metal::topology::triangle>;
struct dm_block_t {{ uint base; }};
''' + entry % ('', 'v.position.z=fma(v.position.z,0.5,v.position.w*0.5);\n') + '\n' + entry % ('_z', '')


def after_the_loop(text):
    """The number of statements after the last loop that compute a value from the loop's results."""
    rest = text[text.rindex('while (true);'):]
    made, count = set(re.findall(r'\bx\d+\b', rest)), 0
    for name, value in re.findall(r'^ +(?:\w+ )?(\w+) = ([^\n]*);$', rest, re.M):
        if made & set(re.findall(r'\w+', value)):
            made.add(name)
            count += not re.fullmatch(r'\w+', value)
    return count


class RewriteTests(unittest.TestCase):
    def test_a_value_used_in_one_branch_moves_there(self):
        out = shader_opt.optimize(BRANCH)
        self.assertGreater(line_of(out, 'sqrt('), line_of(out, 'if ('))
        self.assertGreater(indent_of(out, 'sqrt('), indent_of(out, 'if ('))

    def test_a_loop_value_that_nothing_reads_goes_away(self):
        out = shader_opt.optimize(LOOP)
        self.assertIn('2.5', LOOP)
        self.assertNotIn('2.5', out)
        self.assertIn('} while (true);', out)

    def test_the_first_loop_turn_is_written_out_before_the_loop(self):
        out = shader_opt.optimize(LOOP)
        self.assertIn('!= 0', LOOP)
        self.assertNotIn('!= 0', out)
        self.assertRegex(out, r'int q\d+ = 1;')   # the counter starts at its value after the first turn
        self.assertEqual(out.count('* 3.5'), 1)

    def test_a_texture_read_with_implicit_derivatives_does_not_move_into_a_branch(self):
        out = shader_opt.optimize(SAMPLE)
        self.assertEqual(indent_of(out, '.sample('), indent_of(out, 'if ('))
        self.assertLess(line_of(out, '.sample('), line_of(out, 'if ('))
        self.assertGreater(line_of(out, 'sqrt('), line_of(out, 'if ('))   # an ordinary value of the same branch does move

    def test_a_memory_read_stays_on_the_paths_that_run_it(self):
        self.assertGreater(indent_of(shader_opt.optimize(READ), '._m0['), 4)
        self.assertEqual(shader_opt.optimize(READS).count('._m0['), 2)
        out = shader_opt.optimize(READ_IN_LOOP)
        self.assertGreater(line_of(out, '._m0['), line_of(out, 'do'))

    def test_the_words_of_a_table_entry_share_one_address(self):
        out = shader_opt.optimize(ENTRY)
        self.assertNotIn('>> uint(2)', out)
        self.assertEqual(out.count(' & 1073741823'), 2)   # one for the entry number, one for the entry
        self.assertEqual(sorted(re.findall(r'_m0\[long\(\w+\) \+ (\d+)\]', out)), ['0', '4', '8', '9'])

    def test_a_text_with_a_march_computes_a_value_in_each_branch_that_reads_it(self):
        self.assertEqual(rewrite.rewrite(prepare.rewrite(BRANCHES)).count('sqrt('), 1)
        out = rewrite.rewrite(prepare.rewrite(BRANCHES), narrow=True)
        self.assertEqual([len(line) - len(line.lstrip()) for line in out.split('\n') if 'sqrt(' in line], [8, 8])

    def test_a_text_with_a_march_reads_many_shadow_places_in_groups(self):
        for count, groups in ((8, 0), (rewrite.TAPS, 1), (24, 2)):
            out = rewrite.rewrite(prepare.rewrite(taps(count)), narrow=True)
            self.assertEqual(out.count('select(0.0, '), groups, count)
            self.assertEqual(out.count('.sample_compare('), count)

    def test_a_set_of_values_has_the_same_order_in_every_run(self):
        values = [rewrite.Node() for _ in range(6)]
        for value, number in zip(values, (4, 1, 5, 0, 3, 2)):
            value.id = number
        self.assertEqual([value.id for value in set(values)], list(range(6)))

    def test_an_unknown_form_is_refused_with_its_reason(self):
        with self.assertRaisesRegex(shader_opt.Refused, 'form for'):
            shader_opt.optimize(shader('    for (int i = 0; i < 4; i++)\n    {\n    }\n'))
        with self.assertRaisesRegex(shader_opt.Refused, 'no fragment function'):
            shader_opt.optimize('kernel void main0() {}\n')
        with self.assertRaisesRegex(shader_opt.Refused, 'statement'):
            shader_opt.optimize(shader('    float _10 = in.m_0.x;\n    int _11 = something(_10);\n    discard_something(_10);\n'))

    def test_wanted_is_a_pixel_shader_with_a_lamp_loop(self):
        lamp = shader('    float _10 = in.m_0.x;\n    int _11 = as_type<int>(_10) + (-100);\n')
        self.assertTrue(shader_opt.wanted(lamp))
        self.assertFalse(shader_opt.wanted(lamp.replace('as_type<int>(_10)', 'as_type<int>(x)')))
        self.assertFalse(shader_opt.wanted(lamp.replace('fragment', 'vertex')))
        self.assertTrue(shader_opt.wanted(lamp.replace('\nfragment', '\n[[ early_fragment_tests ]] fragment')))

    def test_wanted_is_also_a_long_pixel_shader_and_it_must_gain(self):
        long = lambda n: shader('    float _100 = in.m_0.x;\n' + ''.join(f'    float _{101 + i} = sqrt(_{100 + i});\n    float _{901 + i} = _{101 + i};\n' for i in range(n)))
        self.assertEqual(shader_opt.work(long(149)), 149 + shader_opt.work(long(0)))   # a copy is no work
        self.assertTrue(shader_opt.wanted(long(shader_opt.LEAST_WORK)))
        self.assertFalse(shader_opt.wanted(long(shader_opt.LEAST_WORK - 10)))
        self.assertTrue(shader_opt.gains(long(200), long(190)))
        self.assertFalse(shader_opt.gains(long(200), long(199)))
        lamp = '    int _11 = as_type<int>(_100) + (-100);\n'
        self.assertTrue(shader_opt.gains(long(200) + lamp, long(200) + lamp))

    def test_with_relaxed_math_factors_and_terms_after_a_loop_are_computed_before_it(self):
        for merge in ('', SAME):
            text = SUMS.replace('{merge}', merge)
            self.assertGreaterEqual(after_the_loop(shader_opt.optimize(text)), 3)
            self.assertEqual(after_the_loop(shader_opt.optimize(text, relaxed=True)), 1)   # P + Q * sum

    def test_a_path_that_ignores_the_sum_still_ignores_it(self):
        text = SUMS.replace('{merge}', SAME.replace('_41 * 0.375', '_12 * 0.375'))
        self.assertEqual(after_the_loop(shader_opt.optimize(text, relaxed=True)), 2)   # P + Q * sum up to the merge, and the factor after it

    def test_one_text_from_the_command_line(self):
        with tempfile.TemporaryDirectory() as folder:
            src, dst = Path(folder, 'in.metal'), Path(folder, 'out.metal')
            src.write_text(BRANCH)
            run = lambda *more: subprocess.run([sys.executable, '-m', 'shader_opt', *more, str(src), str(dst)], cwd=SCRIPTS, capture_output=True, text=True)
            self.assertEqual(run().returncode, 0)
            self.assertEqual(dst.read_text(), shader_opt.optimize(BRANCH))
            src.write_text(SUMS.replace('{merge}', SAME))
            self.assertEqual(run('--relaxed').returncode, 0)
            self.assertEqual(dst.read_text(), shader_opt.optimize(src.read_text(), relaxed=True))
            src.write_text('kernel void main0() {}\n')
            self.assertIn('no fragment function', run().stderr)


class PrepareTests(unittest.TestCase):
    def test_arrays_and_helper_reads(self):
        out = prepare.rewrite(ARRAYS)
        self.assertNotIn('_50', out)   # an array that is only written goes away
        self.assertNotIn('spvUnsafeArray', out)   # an array read and written at fixed places is single values
        self.assertIn('float _951002;', out)
        self.assertIn('float2 _54 = float2(_10, _11);', out)   # a float2 set by its two parts
        self.assertIn('int3 _1rd = dm_rv3(p0, 4, 1, 2);', out)   # the read returns a vector ...
        self.assertIn('_61 = _1rd.y;', out)   # ... and its parts go to the result parameters
        self.assertIn('int3 dm_rv3(device uint* p, int i, int s, int t)', out)
        self.assertIn('return int3(v);', out)


class MarchTests(unittest.TestCase):
    def test_the_march_gets_an_early_end(self):
        out = march.rewrite(MARCH)
        self.assertIn('bool _9mo = _53 && _9ms;', out)   # off the screen after a step on it
        self.assertIn('bool _9mf = _9mw > 0.0;', out)   # w above 0 at the last step
        self.assertIn('bool _9mn = _43 > 0.0;', out)   # and at this one

    def test_a_text_that_has_no_march_of_this_form_goes_on_to_the_other_steps(self):
        text = BRANCH.replace('0.5', '-0.00999999977648258209228515625')
        self.assertRaises(march.NoMarch, march.rewrite, text)
        self.assertIn('sqrt(', shader_opt.optimize(text))

    def test_several_steps_in_one_turn_need_the_known_form_of_the_loop(self):
        self.assertRaises(march.NoMarch, march.straight, shader_opt.optimize(MARCH))
        self.assertRaises(march.NoMarch, march.straight, shader_opt.optimize(BRANCH))


class MeshTests(unittest.TestCase):
    def test_the_lanes_put_their_numbers_into_the_mesh_without_the_stage_memory(self):
        self.assertTrue(shader_opt.wanted(mesh()))
        out = shader_opt.optimize(mesh())
        for gone in ('_24[', 'dm_scratch', 'threadgroup_barrier'):
            self.assertNotIn(gone, out)
        self.assertEqual((out.count('dm_out.set_vertex('), out.count('dm_out.set_index('), out.count('simd_max(dm_stage_body(')), (4, 6, 2))

    def test_a_shader_of_another_form_stays_as_it_is(self):
        for change, reason in (
                (lambda body: body.replace(' * 6 + 3220;', ' * 5 + 3220;'), 'a store with an address of another form'),
                (lambda body: body.replace('_24[0]', '_24[40]'), 'a read of word 40'),
                (lambda body: body.replace(' * 768;', ' * 772;'), 'a store with an address of another form')):
            self.assertNotEqual(mesh(change), mesh())
            with self.assertRaisesRegex(shader_opt.Refused, reason):
                shader_opt.optimize(mesh(change))
        with self.assertRaisesRegex(shader_opt.Refused, 'outputs of a triangle'):
            shader_opt.optimize(mesh() + 'struct dm_prim_t;')


class MeshDrawTests(unittest.TestCase):
    """The texts that draw a mesh shader without Metal's mesh stage (meshdraw.py)."""

    def test_a_lane_that_makes_its_own_vertices_is_run_again_in_the_vertex_function(self):
        own = mesh(own=True, task=True)
        self.assertEqual([meshdraw.form(text) for text in (shader_opt.optimize(own), own, shader_opt.optimize(mesh()), mesh())], ['again', 'store', 'store', 'store'])
        texts = shader_opt.stages(own, shader_opt.optimize(own))
        self.assertEqual(sorted(texts), ['mesh', 'vertex'])
        self.assertIn('kernel void dm_sizes_128_64_2_32_1() {}', texts['mesh'])
        self.assertNotIn('dm_area', texts['vertex'])
        self.assertIn('kernel void dm_sizes_128_64_2_32_0() {}', shader_opt.stages(own)['mesh'])
        for text in texts.values():
            for gone in ('[[mesh]]', '[[payload]]', 'metal::mesh', 'object_data'):
                self.assertNotIn(gone, text)

    def test_a_shader_with_numbers_of_a_triangle_keeps_the_mesh_stage(self):
        self.assertEqual(shader_opt.stages(mesh().replace('metal::mesh<dm_vertex_t,void,', 'metal::mesh<dm_vertex_t,dm_prim_t,')), {})
        self.assertEqual(shader_opt.stages(BRANCH), {})

    def test_the_renderer_looks_for_the_stages_under_the_same_names(self):
        code = (ROOT / 'games/totk/third_party/d2r_gfx/gfx/nvn/oot_mesh_draw.inc').read_text(encoding='utf-8')
        form = re.search(r'appendFormat:@"(\.%s)", part', code)[1]
        self.assertEqual(sorted(set(re.findall(r'mw_library\([^"\n]*?, "(\w+)"', code))), sorted(shader_opt.STAGES))
        self.assertEqual(shader_opt.stage_name('ab', 'mesh'), hashlib.sha256(('ab' + form % 'mesh').encode()).hexdigest())
        for name in ('PLACE', 'PAYLOAD', 'AREA', 'INDEX'):
            self.assertEqual(int(re.search(rf'\bMW_{name} = (\d+)', code)[1]), getattr(meshdraw, name))


@mock.patch.object(fission, 'LEAST_LINES', 8)
class PartsTests(unittest.TestCase):
    def test_each_loop_is_a_draw_and_hands_its_numbers_on_in_the_tile(self):
        boxes, lamps, colour = fission.parts(WATER)
        self.assertNotIn('_43', boxes)
        self.assertNotIn('_41;', colour.replace('_41 = float(dm_in.', ''))
        for text in (boxes, lamps, colour):   # the light as halves, the number that chooses a path as a float
            self.assertIn('struct dm_px_t { float f0 [[raster_order_group(0)]]; half h0 [[raster_order_group(0)]]; half h1 [[raster_order_group(0)]]; };', text)
            self.assertIn('[[early_fragment_tests]] fragment ', text)
        self.assertIn('fragment dm_px_out main0(main0_in in [[stage_in]])', re.sub(r'\(main0_in in \[\[stage_in\]\][^\n]*\)$', '(main0_in in [[stage_in]])', boxes, flags=re.M))
        self.assertIn('    dm_keep.px.h0 = half(clamp(_21, -65504.0, 65504.0));\n    dm_keep.px.f0 = _22;\n    return dm_keep;', boxes)
        self.assertIn('    dm_keep.px = dm_in;\n    dm_keep.px.h1 = half(clamp(_41, -65504.0, 65504.0));', lamps)
        for load in ('float _21 = float(dm_in.h0);', 'float _22 = float(dm_in.f0);', 'float _41 = float(dm_in.h1);'):
            self.assertIn(load, colour)
        self.assertNotIn('_20', colour)   # nothing reads it

    def test_a_place_in_the_tile_is_used_again_only_after_the_draw_that_reads_it(self):
        loop = """    float _{0}1;
    {{
        float _{0}2 = 0.0;
        for (int _{0}3 = 0; _{0}3 < 3; _{0}3++)
        {{
            _{0}2 = fma(_{0}2, _11, _{1}1);
            _{0}2 = _{0}2 + 0.5;
        }}
        _{0}1 = _{0}2;
    }}
"""
        text = WATER.replace('    if (_22 > 0.5)', loop.format(5, 4) + loop.format(6, 5) + '    if (_22 > 0.5)')
        text = text.replace('fma(_41, 0.125, _30)', '_30').replace('_41 - _30', '_61 - _30')
        texts = fission.parts(text)
        self.assertEqual(len(texts), 5)
        self.assertIn('dm_keep.px.h2 = half(clamp(_51,', texts[2])   # this draw reads _41 in h1
        self.assertIn('dm_keep.px.h1 = half(clamp(_61,', texts[3])

    def test_what_cannot_be_cut_is_refused_with_its_reason(self):
        for change, reason in (
                (('    float _30 = ', '    if (_21 > 9.0)\n    {\n        discard_fragment();\n    }\n    float _30 = '), 'a discard or a store'),
                (('    float4 m_0 [[color(0)]];', '    float4 m_0 [[color(0)]];\n    float4 m_1 [[color(1)]];'), 'outputs other than one colour'),
                (('float4 gl_FragCoord [[position]])', 'float4 gl_FragCoord [[position]], float4 totk_fb_in0 [[color(0)]])'), 'it reads the picture in the tile'),
                (('    float _30 = _21 * _12;', '    float _30 = _21 * _12;\n    out.m_0.w = _30;'), 'a way out in front of a cut'),
                (('    float _30 = _21 * _12;', '    float _30 = dfdx(_21) * _12;'), 'a texture read finds its level by a number of a loop'),
                (('    float _22;\n    {\n        float _23 = 0.0;', '    int _22;\n    {\n        float _23 = 0.0;'), 'a loop gives more than floats')):
            text = WATER.replace(*change)
            self.assertNotEqual(text, WATER)
            with self.assertRaisesRegex(fission.NoParts, reason):
                fission.parts(text)
        with mock.patch.object(fission, 'MOST_BYTES', 7), self.assertRaisesRegex(fission.NoParts, 'too many numbers for the tile'):
            fission.parts(WATER)
        with mock.patch.object(fission, 'LEAST_LINES', 60), self.assertRaisesRegex(fission.NoParts, 'no long loop'):
            fission.parts(WATER)

    def test_only_a_water_shader_with_relaxed_math_is_drawn_in_parts(self):
        water = WATER + '// -0.00999999977648\n'
        self.assertEqual(len(shader_opt.parts(water, True)), 3)
        self.assertEqual(shader_opt.parts(water, False), [])
        self.assertEqual(shader_opt.parts(WATER, True), [])
        self.assertEqual(shader_opt.parts(water.replace('do\n', 'discard_fragment();\n        do\n'), True), [])
        self.assertEqual(len({shader_opt.part_name('ab', k, n) for n in (2, 3) for k in range(1, n + 1)}), 5)

    def test_the_renderer_looks_for_the_parts_under_the_same_names(self):
        code = (ROOT / 'games/totk/third_party/d2r_gfx/gfx/nvn/oot_parts.inc').read_text(encoding='utf-8')
        form = re.search(r'stringWithFormat:@"(%s\.part%dof%d)", hex, i, n', code)[1]
        self.assertEqual(shader_opt.part_name('ab', 2, 3), hashlib.sha256((form % ('ab', 2, 3)).encode()).hexdigest())
        limits = (ROOT / 'games/totk/third_party/d2r_gfx/gfx/nvn/nvn_mtl.m').read_text(encoding='utf-8')
        self.assertEqual(int(re.search(r'#define OOT_PARTS_MOST (\d+)', limits)[1]), shader_opt.MOST_PARTS)
        self.assertEqual(int(re.search(r'#define OOT_PARTS_BYTES (\d+)', limits)[1]), 8 + fission.MOST_BYTES)

    @unittest.skipUnless(os.environ.get('MNG_OOT_PROBE'), 'draws on the GPU: needs MNG_OOT_PROBE')
    def test_the_gpu_draws_the_same_picture_in_parts(self):
        texts = fission.parts(WATER)
        with tempfile.TemporaryDirectory() as folder:
            probe = Path(folder, 'parts_gpu')
            subprocess.run(['xcrun', 'clang', '-fobjc-arc', '-framework', 'Metal', '-framework', 'Foundation',
                            str(ROOT / 'games/oot/scripts/dev/shader_parts_gpu.m'), '-o', str(probe)], check=True)
            wrong = [texts[0].replace(' * 0.75;', ' * 0.5;'), *texts[1:]]
            self.assertNotEqual(wrong, texts)
            for parts, code in ((texts, 0), (wrong, 1)):
                files = []
                for i, text in enumerate([WATER, *parts]):
                    files.append(str(Path(folder, f'{i}.metal'))); Path(files[-1]).write_text(text, encoding='utf-8')
                done = subprocess.run([str(probe), *files], capture_output=True, text=True)
                self.assertEqual(done.returncode, code, done.stdout + done.stderr)
                self.assertGreater(int(done.stdout.split()[0]), 100000)   # pixels drawn


@unittest.skipUnless(shutil.which('clang++'), 'no C++ compiler')
class RandomInputTests(unittest.TestCase):
    """Both texts run as C++ on random pixels; every output must be the same bit for bit (the tool is games/oot/scripts/dev/shader_difftest.py)."""
    N = 300

    @classmethod
    def setUpClass(cls):
        spec = importlib.util.spec_from_file_location('shader_difftest', SCRIPTS / 'dev/shader_difftest.py')
        cls.tool = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.tool)
        cls.work = Path(tempfile.mkdtemp())

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.work, ignore_errors=True)

    def compare(self, a, b, tolerance=0.0):
        result = self.tool.run_pair(a, b, self.N, tolerance, 1, 0, work=self.work)
        self.assertTrue(result['ok'], result.get('error'))
        return result

    def test_the_rewrite_of_branches_and_loops_gives_the_same_results(self):
        for text in (BRANCH, LOOP, NESTED):
            result = self.compare(text, shader_opt.optimize(text))
            self.assertEqual((result['bad'], result['compared'] > 0), (0, True))

    def test_the_rewrite_reads_only_what_the_shader_reads(self):
        for text in (READ, READS, READ_IN_LOOP):
            result = self.compare(text, shader_opt.optimize(text))
            self.assertEqual((result['bad'], result['extraReads']), (0, 0))
        everywhere = READ.replace('    if (_14)\n    {\n        float _19', '    {\n        float _19')
        result = self.compare(READ, everywhere)   # the output is the same, but the index is wrong on one path
        self.assertEqual((result['bad'], result['extraReads'] > 0, result['extraAt'][:2]), (0, True, 'c3'))

    def test_a_table_entry_is_read_at_the_index_of_the_shader(self):
        out = shader_opt.optimize(ENTRY)
        result = self.compare(ENTRY, out)
        self.assertEqual((result['bad'], result['extraReads']), (0, 0))
        result = self.compare(ENTRY, out.replace(' & 1073741823', ' + 0'))   # the bits that the shift drops stay in the index
        self.assertEqual((result['extraReads'] > 0, result['extraAt'][:2]), (True, 's0'))

    def test_copies_in_branches_and_groups_of_shadow_reads_give_the_same_results(self):
        for text in (BRANCHES, taps(rewrite.TAPS), taps(24)):
            self.assertEqual(self.compare(text, rewrite.rewrite(prepare.rewrite(text), narrow=True))['bad'], 0)

    def test_the_new_order_of_sums_gives_the_same_results_but_for_rounding(self):
        for merge in ('', SAME):
            text = SUMS.replace('{merge}', merge)
            self.assertEqual(self.compare(text, shader_opt.optimize(text, relaxed=True), 1e-4)['bad'], 0)

    def test_the_whole_chain_keeps_the_results_of_a_march(self):
        self.assertEqual(self.compare(MARCH, shader_opt.optimize(MARCH))['bad'], 0)

    def test_a_ray_that_leaves_the_screen_ends_the_march(self):
        counted = MARCH.replace('    out.m_0.z = 0.0;', '    out.m_0.y = float(_19);\n    out.m_0.z = 0.0;')   # the turn count is an output now
        self.assertGreater(self.compare(counted, march.rewrite(counted))['bad'], 0)

    def test_a_ray_that_starts_off_the_screen_and_enters_is_not_cut(self):
        wrong = march.rewrite(MARCH).replace('bool _9mo = _53 && _9ms;', 'bool _9mo = _53;')
        self.assertGreater(self.compare(MARCH, wrong)['bad'], 0)

    def test_a_clip_w_that_changes_sign_is_not_cut(self):
        wrong = march.rewrite(MARCH).replace('bool _9mp = _9mn && _9mf;', 'bool _9mp = _9mf;')
        self.assertGreater(self.compare(MARCH, wrong)['bad'], 0)

    def test_a_mesh_shader_gives_the_same_mesh(self):
        spec = importlib.util.spec_from_file_location('mesh_difftest', SCRIPTS / 'dev/mesh_difftest.py')
        tool = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(tool)
        out = shader_opt.optimize(mesh())
        verdict, seen = tool.run_pair(mesh(), out, 20)
        self.assertEqual((verdict, 'triangles 0,' in seen), ('PASS', False), seen)
        for right, wrong in (('* 6u + 5u', '* 6u + 4u'), ('dm_np = uint(', 'dm_np = 31u & uint('), ('v.position.z=fma(', 'v.position.y=fma(')):
            self.assertIn(right, out)
            self.assertEqual(tool.run_pair(mesh(), out.replace(right, wrong), 20)[0], 'FAIL', wrong)

    def test_a_mesh_shader_as_an_ordinary_draw_gives_the_same_triangles(self):
        spec = importlib.util.spec_from_file_location('mesh_difftest', SCRIPTS / 'dev/mesh_difftest.py')
        tool = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(tool)
        for text in (mesh(), shader_opt.optimize(mesh()), shader_opt.optimize(mesh(own=True)), shader_opt.optimize(mesh(own=True, task=True))):
            verdict, seen = tool.run_draw(text, 20)
            self.assertEqual((verdict, 'triangles 0,' in seen), ('PASS', False), seen)
        kernel, vertex = meshdraw.kernel, meshdraw.vertex
        for name, right, wrong in (('kernel', 'if (t >= np)', 'if (t > np)'), ('kernel', 'dm_g << 17 | dm_tg << 7', 'dm_g << 17'), ('vertex', 'dm_one & 31u', 'dm_one & 15u'),
                                   ('vertex', 'dm_stage_body_1(spv', 'dm_stage_body_0(spv')):
            self.assertIn(right, {'kernel': kernel, 'vertex': vertex}[name](text))
            with mock.patch.object(meshdraw, name, side_effect=lambda t: {'kernel': kernel, 'vertex': vertex}[name](t).replace(right, wrong)):
                self.assertEqual(tool.run_draw(text, 20)[0], 'FAIL', wrong)

    def test_the_parts_of_a_shader_give_its_results(self):
        with mock.patch.object(fission, 'LEAST_LINES', 8):
            texts = fission.parts(WATER)
        result = self.compare(WATER, self.tool.joined(texts))
        self.assertEqual((result['bad'], result['blocks_ran']), (0, result['blocks']))
        texts[1] = texts[1].replace('dm_keep.px = dm_in;', 'dm_keep.px = {};')   # the second draw loses the numbers of the first
        self.assertGreater(self.compare(WATER, self.tool.joined(texts))['bad'], 0)


if __name__ == '__main__':
    unittest.main()
