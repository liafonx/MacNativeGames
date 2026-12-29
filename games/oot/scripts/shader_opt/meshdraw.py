"""Texts that draw a translated task / mesh shader pair without Metal's object and mesh stages.

An M1 has no hardware for these stages: the driver runs them as hidden compute work, keeps up to 2.5 GB of locked memory for
it and never gives that back. Here the same shaders run as compute kernels, and an ordinary indexed draw makes the triangles
(runtime: oot_mesh_draw.inc, which names the buffers below).

  cull(task)     a kernel: the task shader's body; it writes the payload and the number of mesh workgroups of each task workgroup
  kernel(mesh)   a kernel, one threadgroup a launched mesh workgroup: the mesh shader's body; it writes three indices for each
                 of the shader's most triangles (one point three times past the last triangle)
  vertex(mesh)   the vertex function of the draw

Two forms. Form 'store' (any mesh shader): the kernel also writes the vertices into an area, an index is the number of the
vertex's first float4 there, and the vertex function reads it. Form 'again' (form() decides): lane n of the shader makes the
vertices n, n + 32, ..., each with its own copy of the code, and no lane reads what another one wrote. An index names the workgroup
and the vertex v, and the vertex function runs the copy v / 32 of the body as lane v % 32. It moves no vertex through memory.

A library also holds an empty function whose name gives its sizes: dm_sizes_<payload words> in a cull library,
dm_sizes_<most vertices>_<most triangles>_<float4s of a vertex>_<payload words>_<1 in the form 'again'> in a kernel library."""
import re


class NoDraw(Exception):
    """The text has not the form that this module needs; the message names the part."""


# buffers of the kernels and of the vertex function (oot_mesh_draw.inc has the same numbers)
PLACE, PAYLOAD, AREA, INDEX = 20, 22, 23, 24
# a draw's places in the areas: task workgroups (0: no task stage or nothing to draw), first index, first float4, and in
# the payload area the first word of the workgroups' counts and of their payloads
_PLACE = 'struct dm_place_t { uint groups, first_index, first_vertex, base, payload; };\n'
_ENTRY = re.compile(r'\[\[(mesh|object)\]\] void (main0\w*)\(([^\n]*)\)\n\{\n(.*?)\n\}(?:\n|$)', re.S)
_MESH = re.compile(r'using dm_mesh_t ?= ?metal::mesh<dm_vertex_t, ?void, ?(\d+), ?(\d+), ?metal::topology::triangle>;\n')
_LANE = 'gl_SubgroupInvocationID'
_BODY = re.compile(r'static inline __attribute__\(\(always_inline\)\) uint dm_stage_body\([^\n]*\)\n\{\n(.*?)\n\}\n', re.S)
# the store of one vertex by the lane that owns it
_EXPORT = re.compile(rf'^(\s*)if \([^\n]* == {_LANE}(?: \+ \d+u)? && [^\n]*\) \{{ dm_vertex_t v;\n.*?\n\s*dm_out\.set_vertex\([^\n]*\); \}}\n', re.S | re.M)


def _need(match, part):
    if not match:
        raise NoDraw(part)
    return match


def _params(text):
    out, depth, at = [], 0, 0
    for i, c in enumerate(text + ','):
        if c in '([<':
            depth += 1
        elif c in ')]>':
            depth -= 1
        elif c == ',' and depth == 0:
            out.append(text[at:i].strip())
            at = i + 1
    return out


def cull(text):
    """The kernel of a task shader."""
    m = _need(_ENTRY.search(text), 'no task entry')
    if m[1] != 'object' or len(_ENTRY.findall(text)) != 1:
        raise NoDraw('not a task shader')
    words = int(_need(re.search(r'struct dm_payload_t \{ uint w\[(\d+)\]; \};', text), 'no payload')[1])
    params = [p for p in _params(m[3]) if '[[payload]]' not in p and 'mesh_grid_properties' not in p]
    body, n = re.subn(r'\n    for\(uint i=dm_lid;i<(\d+)u;i\+=(\d+)u\)dm_payload\.w\[i\]=(\w+)\[(\d+)u\+i\];\n'
                      r'    if\(dm_lid==0u\)dm_grid\.set_threadgroups_per_grid\(uint3\((min\((\w+\[\d+\]),1024u\)),1u,1u\)\);',
                      lambda k: (f'\n    if({k[6]}!=0u)for(uint i=dm_lid;i<{k[1]}u;i+={k[2]}u)dm_pay[dm_tg*{words}u+i]={k[3]}[{k[4]}u+i];\n'
                                 f'    if(dm_lid==0u)dm_base[dm_tg]={k[5]};'), '\n' + m[4])
    if n != 1 or 'dm_payload' in body or 'dm_grid' in body:
        raise NoDraw('another end of the task entry')
    params += [f'const device dm_place_t& dm_place [[buffer({PLACE})]]', f'device uint* dm_words [[buffer({PAYLOAD})]]']
    head = '    if(dm_tg>=dm_place.groups)return;\n    device uint* dm_base=dm_words+dm_place.base;device uint* dm_pay=dm_words+dm_place.payload;'
    return (text[:m.start()] + _PLACE + f'kernel void main0({", ".join(params)})\n{{\n{head}{body}\n}}\n' + text[m.end():]
            + f'kernel void dm_sizes_{words}() {{}}\n')


def form(text):
    """'again' for a mesh shader whose lane n makes the vertices n, n + 32, ... alone, else 'store'."""
    m = re.search(r'\buint dm_stage_body\([^\n]*\)\n\{\n(.*?)\n\}\n', text, re.S)
    if not m or re.search(r'\bsimd_|\bspvSubgroup|\bquad_|threadgroup_barrier|\batomic_|\)\._m\d+\[[^\n]*\] = ', m[1]):
        return 'store'
    exports = re.findall(r'\bif \(([^\n]*)\) \{ dm_vertex_t v;', m[1])
    owners = [re.search(rf' == {_LANE}(?: \+ (\d+)u)? && ', e) for e in exports]
    most = int(_need(_MESH.search(text), 'no mesh type')[1])
    if not exports or not all(owners) or sorted(int(o[1] or 0) for o in owners) != list(range(0, most, 32)):
        return 'store'
    return 'again'


def _floats(text):
    """The members of a vertex in float4s, in order."""
    body = _need(re.search(r'struct dm_vertex_t \{(.*?)\n?\};', text, re.S), 'no vertex type')[1]
    members = re.findall(r'(\w+) (\w+) \[\[[^\]]*\]\];', body)
    if not members or any(kind != 'float4' for kind, _ in members):
        raise NoDraw('a vertex member that is not a float4')
    return [name for _, name in members]


def _mesh_parts(text):
    m = _need(_MESH.search(text), 'no mesh type')
    most_vertices, most_triangles = int(m[1]), int(m[2])
    task = re.search(r'struct dm_payload_t \{ uint w\[(\d+)\]; \};', text)
    entries = [e for e in _ENTRY.finditer(text) if e[1] == 'mesh']
    if not entries:
        raise NoDraw('no mesh entry')
    launched = 'dm_payload [[payload]]' in entries[0][3]   # by a task shader
    return m, most_vertices, most_triangles, int(task[1]) if task and launched else 0, entries


def sizes(text):
    """(most vertices, most triangles, float4s of a vertex, payload words) of a mesh shader."""
    _, v, t, words, _ = _mesh_parts(text)
    return v, t, len(_floats(text)), words


def _entries(text, change):
    """text with each mesh entry replaced by change(match) and the object entry of a shader without a task stage left out."""
    out, at = [], 0
    for m in _ENTRY.finditer(text):
        out.append(text[at:m.start()] + (change(m) if m[1] == 'mesh' else ''))
        at = m.end()
    return ''.join(out) + text[at:]


def _keep(params):
    return [p for p in params if '[[payload]]' not in p and not p.startswith('dm_mesh_t ') and '[[threadgroup_position_in_grid]]' not in p]


FIND = '''static inline uint dm_group_of(const device uint* base, uint groups, uint slot)
{
    uint lo = 0u, hi = groups;   // base[lo] <= slot < base[hi]
    while (hi - lo > 1u) { uint mid = (lo + hi) / 2u; if (base[mid] <= slot) lo = mid; else hi = mid; }
    return lo;
}
'''


def kernel(text):
    """The kernel that writes the indices, and in the form 'store' the vertices, of one mesh workgroup."""
    m, vertices, triangles, words, _ = _mesh_parts(text)
    names, again = _floats(text), form(text) == 'again'
    if again:
        out = ('struct dm_mesh_t {\n    device uint* x; uint at;\n    void set_vertex(uint, dm_vertex_t) const {}\n'
               '    void set_index(uint k, uint i) const { x[k] = at | i; }\n')
    else:
        out = ('struct dm_mesh_t {\n    device uint* x; uint at; device float4* area;\n'
               f'    void set_vertex(uint n, dm_vertex_t v) const {{ device float4* o = area + at + n * {len(names)}u; '
               + ' '.join(f'o[{i}] = v.{n};' for i, n in enumerate(names)) + ' }\n'
               f'    void set_index(uint k, uint i) const {{ x[k] = at + i * {len(names)}u; }}\n')
    out += '    void set_primitive_count(uint) const {}\n    void none(uint t) const { x[t * 3u] = at; x[t * 3u + 1u] = at; x[t * 3u + 2u] = at; }\n};\n'
    out += _PLACE + (FIND if words else '')

    def entry(e):
        params = _keep(_params(e[3])) + ['uint dm_slot [[threadgroup_position_in_grid]]', f'const device dm_place_t& dm_place [[buffer({PLACE})]]', f'device uint* dm_index [[buffer({INDEX})]]']
        if words:
            params.append(f'const device uint* dm_words [[buffer({PAYLOAD})]]')
            head = (f'    const device uint* dm_base = dm_words + dm_place.base; const device uint* dm_pay = dm_words + dm_place.payload;\n'
                    f'    uint dm_g = dm_group_of(dm_base, dm_place.groups, dm_slot), dm_tg = dm_slot - dm_base[dm_g];\n'
                    f'    const device dm_payload_t& dm_payload = *reinterpret_cast<const device dm_payload_t*>(dm_pay + dm_g * {words}u);\n')
            at = 'dm_g << 17 | dm_tg << 7'
        else:
            head, at = '    uint dm_tg = dm_slot; const dm_block_t dm_block = {0u};\n', 'dm_slot << 7'
        x = f'dm_index + dm_place.first_index + dm_slot * {triangles * 3}u'
        if again:
            head += f'    const dm_mesh_t dm_out = {{{x}, {at}}};\n'
        else:
            params.append(f'device float4* dm_area [[buffer({AREA})]]')
            head += f'    const dm_mesh_t dm_out = {{{x}, dm_place.first_vertex + dm_slot * {vertices * len(names)}u, dm_area}};\n'
        if not re.search(r'\buint np ?=', e[4]):
            raise NoDraw('no triangle count')
        # a corner that the shader leaves out is vertex 0, as in the stage memory of the original, which starts at 0
        each, barrier = f'    for (uint t = dm_lid; t < {triangles}u; t += 32u) ', '    threadgroup_barrier(mem_flags::mem_device);\n'
        return f'kernel void {e[2]}({", ".join(params)})\n{{\n{head}{each}dm_out.none(t);\n{barrier}{e[4]}\n{barrier}{each}if (t >= np) dm_out.none(t);\n}}\n'
    text = text[:m.start()] + out + text[m.end():]
    return (_entries(text, entry).replace('const object_data dm_payload_t&', 'const device dm_payload_t&')
            + f'kernel void dm_sizes_{vertices}_{triangles}_{len(names)}_{words}_{int(again)}() {{}}\n')


def vertex(text):
    """The vertex function of the draw, with the entry names of the mesh shader."""
    m, vertices, triangles, words, entries = _mesh_parts(text)
    names = _floats(text)
    if form(text) != 'again':
        kind = _need(re.search(r'struct dm_vertex_t \{.*?\n?\};', text, re.S), 'no vertex type')[0]
        read = ' '.join(f'v.{n} = dm_area[dm_id + {i}u];' for i, n in enumerate(names))
        return ('#include <metal_stdlib>\nusing namespace metal;\n' + kind + '\n' +
                ''.join(f'vertex dm_vertex_t {e[2]}(uint dm_id [[vertex_id]], const device float4* dm_area [[buffer({AREA})]]) {{ dm_vertex_t v; {read} return v; }}\n' for e in entries))
    out = (_PLACE + 'struct dm_mesh_t {\n    thread dm_vertex_t* one; uint want;\n    void set_vertex(uint n, dm_vertex_t v) const { if (n == want) *one = v; }\n'
           '    void set_index(uint, uint) const {}\n    void set_primitive_count(uint) const {}\n};\n')

    def entry(e):
        call = _need(re.search(r'simd_max\((dm_stage_body\(.*\))\);', e[4]), 'no call')[1]
        lanes = [re.search(r'(\w+) \[\[', p)[1] for p in _params(e[3]) if 'thread_index_in_simdgroup' in p or 'thread_position_in_threadgroup' in p]
        params = [p for p in _keep(_params(e[3])) if 'thread_index_in_simdgroup' not in p and 'thread_position_in_threadgroup' not in p] + ['uint dm_id [[vertex_id]]']
        head = '    uint dm_one = dm_id & 127u;\n' + ''.join(f'    uint {n} = dm_one & 31u;\n' for n in lanes)
        calls = ' else '.join((f'if (dm_one < {32 * (k + 1)}u) ' if k < vertices // 32 - 1 else '') + call.replace('dm_stage_body(', f'dm_stage_body_{k}(', 1) + ';' for k in range(vertices // 32))
        if words:
            params += [f'constant dm_place_t& dm_place [[buffer({PLACE})]]', f'const device uint* dm_words [[buffer({PAYLOAD})]]']
            head += (f'    uint dm_g = dm_id >> 17, dm_tg = dm_id >> 7 & 1023u;\n'
                     f'    const device dm_payload_t& dm_payload = *reinterpret_cast<const device dm_payload_t*>(dm_words + dm_place.payload + dm_g * {words}u);\n')
        else:
            head += '    uint dm_tg = dm_id >> 7; const dm_block_t dm_block = {0u};\n'
        return (f'vertex dm_vertex_t {e[2]}({", ".join(params)})\n{{\n{head}    dm_vertex_t dm_v = {{}}; const dm_mesh_t dm_out = {{&dm_v, dm_one}};\n    {calls}\n    return dm_v;\n}}\n')
    body = text[:m.start()] + out + text[m.end():]
    whole = _need(_BODY.search(body), 'no body')
    # one copy of the body for each 32 vertices, with the store of these vertices only
    copies = ''
    for k in range(vertices // 32):
        keep = rf' == {_LANE} && ' if not k else rf' == {_LANE} + {32 * k}u && '
        copies += _EXPORT.sub(lambda m: m[0] if keep in m[0] else '', whole[0]).replace('uint dm_stage_body(', f'uint dm_stage_body_{k}(', 1)
    if copies.count('{ dm_vertex_t v;') != vertices // 32:
        raise NoDraw('another vertex in a copy')
    body = body[:whole.start()] + copies + body[whole.end():]
    return _entries(body, entry).replace('const object_data dm_payload_t&', 'const device dm_payload_t&')
