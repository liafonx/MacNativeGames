"""Takes the stage memory out of a translated mesh shader.

The translator (MeshStage.cs) gives a mesh shader the console's stage memory: an array that its 32 lanes first clear, then
fill with the vertices and the triangles, and at the end copy into the mesh. Up to 20 KB a threadgroup, in device memory when
it is over 4 KB, cost more GPU time than the shader's own work. But no lane reads what another lane wrote. So each value goes
into a variable of its lane, and the lane writes its vertices and triangles straight into the mesh.

rewrite() proves the form it needs for every access and raises NoMesh otherwise: a read lies in the input words; a store
writes row k of vertex v, where v is one value for all the rows of that vertex; a byte store writes the number of triangles or
one corner of a triangle. The proof: the address depends on that one value alone, and it is right for each number."""
import random
import re
from . import evaluate


class NoMesh(Exception):
    """The text has not the form that rewrite() needs; the message names the part."""


_BODY = re.compile(r'static inline __attribute__\(\(always_inline\)\) void dm_stage_body\(([^\n]*), (device|threadgroup) spvUnsafeArray<uint, (\d+)>& (_\d+)\)\n\{\n(.*?)\n\}\n', re.S)
_VALUE = re.compile(r'^\s*(uint|int|float|bool) (_\d+) = (.*);$', re.M)
_NAME = re.compile(r'\b_\d+\b|\bgl_SubgroupInvocationID\b')
_ENTRY = re.compile(r'\[\[mesh\]\] void (main0\w*)\(([^\n]*)\)\n\{\n(.*?)\n\}(?:\n|$)', re.S)
_SEEDS = 8   # random inputs for a test
_LANE = 'gl_SubgroupInvocationID'


def _need(match, part):
    if not match:
        raise NoMesh(part)
    return match


class _Addresses:
    """Values of address expressions. A name that is set once by a plain expression has that value; any other is an input."""

    def __init__(self, body):
        self.defs, self.keys = {}, {}
        for m in _VALUE.finditer(body):
            self.defs[m[2]] = (m[1], m[3])
        for name in re.findall(r'^\s*(_\d+) = ', body, re.M):
            self.defs.pop(name, None)

    def value(self, name, known, seed):
        if name in known:
            return known[name]
        kind, text = self.defs.get(name, ('uint', None))
        try:
            v = evaluate.ev(*self.operands(text, known, seed)) if text is not None else None
        except (evaluate.Bad, ValueError, KeyError):
            v = None
        if v is None:   # an input: random bits, or 0 for seed None
            bits = 0 if seed is None else random.Random(f'{seed}{name}').getrandbits(5 if name == _LANE else 32)
            v = ('bool', bool(bits & 1)) if kind == 'bool' else (kind, bits)
        known[name] = v
        return v

    def operands(self, text, known, seed):
        names = list(dict.fromkeys(_NAME.findall(text)))
        return _NAME.sub(lambda m: f'${names.index(m[0])}', text), [self.value(n, known, seed) for n in names]

    def of(self, text, seed, **given):
        """The address text for a seed, with the bit pattern given[name] for some names."""
        known = {n: (self.defs.get(n, ('uint',))[0], bits) for n, bits in given.items()}
        kind, bits = evaluate.ev(*self.operands(text, known, seed))
        return bits

    def names(self, text, cut=None):
        """The names that text depends on, the innermost first, and the inputs among them. Nothing behind the name cut counts."""
        seen, order, inputs = set(), [], []

        def visit(name):
            if name in seen:
                return
            seen.add(name)
            if name == cut:
                return
            text = self.defs.get(name, ('', None))[1]
            if text is None or not self.plain(text):
                inputs.append(name)
            else:
                for n in _NAME.findall(text):
                    visit(n)
            order.append(name)
        for n in _NAME.findall(text):
            visit(n)
        return order, inputs

    def key(self, name):
        """Equal for two names that are defined by the same operations on the same inputs."""
        if name not in self.keys:
            text = self.defs.get(name, ('', None))[1]
            if text is not None and self.plain(text):
                bits = re.fullmatch(r'as_type<\w+>\((\w+)\)', text)   # the same bits under another type
                self.keys[name] = self.key(bits[1]) if bits else _NAME.sub(lambda m: f'<{self.key(m[0])}>', text)
            else:
                self.keys[name] = name
        return self.keys[name]

    def plain(self, text):
        """Is text an expression that evaluate can compute from its operands?"""
        try:
            evaluate.ev(_NAME.sub('$0', text), [('uint', 1)])
        except evaluate.Bad:
            try:
                evaluate.ev(_NAME.sub('$0', text), [('bool', True)])
            except evaluate.Bad:
                return False
        except ValueError:
            return False
        return True


def _item(addresses, text, place, numbers):
    """(n, k): the address text is place k of item n, as place(address, item) says. n is the innermost value that decides the
    address alone; every number below numbers is tried."""
    for name in addresses.names(text)[0]:
        if addresses.names(text, name)[1]:
            continue
        k = place(addresses.of(text, 0, **{name: 0}), 0)
        if k is not None and all(place(addresses.of(text, 0, **{name: n}), n) == k for n in range(numbers)):
            return name, k
    raise NoMesh('a store with an address of another form: ' + text[:60])


def _first_lane(addresses, name):
    """A condition that is true in one lane for each item: the lanes past the last item compute that item again. The number is
    min(lane + 32 k, last item); without that form the condition is empty."""
    m = re.fullmatch(r'min\((.*), (.*?)\)', addresses.defs.get(name, ('', ''))[1] or '')
    lane = _LANE
    if not m or addresses.names(m[1])[1] != [lane] or lane in addresses.names(m[2])[1]:
        return ''
    start = addresses.of(m[1], 0, **{lane: 0})
    if start % 32 or any(addresses.of(m[1], 0, **{lane: i}) != start + i for i in range(32)):
        return ''
    return f' == {lane} + {start}u' if start else f' == {lane}'


def _bits(addresses, name):
    return name if addresses.defs.get(name, ('uint',))[0] == 'uint' else f'as_type<uint>({name})'


def _blocks(lines):
    """For each line the numbers of the open braces around it."""
    stack, out, n = [], [], 0
    for line in lines:
        if line.strip().startswith('}'):
            stack = stack[:-1]
        out.append(tuple(stack))
        if line.strip() == '{' or line.strip().endswith('{'):
            n += 1
            stack = stack + [n]
    return out


def rewrite(text):
    """The mesh shader without stage memory, or NoMesh(part)."""
    head = _need(_BODY.search(text), 'no stage body')
    params, space, words, mem, body = head[1], head[2], int(head[3]), head[4], head[5]
    entry = _need(_ENTRY.search(text), 'no mesh entry')[3]
    if 'dm_prim_t' in text:
        raise NoMesh('outputs of a triangle')
    lid = _need(re.search(r'if\((\w+(?:\.x)?)==0u\)dm_out\.set_primitive_count\(np\);', entry), 'no triangle count')[1]
    count, triangles = map(int, _need(re.search(rf'uint np=min\({mem}\[(\d+)\]>>24,(\d+)u\);', entry), 'no triangle count').groups())
    vertices, first, stride, export = _need(re.search(
        rf'for\(uint n={re.escape(lid)};n<(\d+)u;n\+=32u\)\{{uint b=(\d+)u\+\(n/32u\)\*(\d+)u\+n%32u; dm_vertex_t v;\n(.*?)dm_out\.set_vertex\(n,v\);\}}', entry, re.S), 'no vertex export').groups()
    vertices, first, rows = int(vertices), int(first), int(stride) // 32
    corners = int(_need(re.search(rf'uint at=(\d+)u\+n;dm_out\.set_index\(n,\({mem}\[at>>2\]>>\(\(at&3u\)\*8u\)\)&255u\);', entry), 'no index export')[1])
    if corners != count * 4 + 4 or count < first + rows * 32 * ((vertices + 31) // 32):
        raise NoMesh('layout of the stage memory')
    # the input words: number 0, and with a task stage number 4 and the payload behind it
    task = re.search(rf'for\(uint i={re.escape(lid)};i<(\d+)u;i\+=32u\){mem}\[4u\+i\]=dm_payload\.w\[i\];', entry)
    group = _need(re.search(rf'if\({re.escape(lid)}==0u\)\{{?{mem}\[0\]=([^;]*);', entry), 'no input words')[1]
    payload = int(task[1]) if task else 0
    if task and f'{mem}[4]={group};' not in entry or first < 4 + payload:
        raise NoMesh('input words')
    helper = re.search(rf'static inline __attribute__\(\(always_inline\)\)\nvoid (_\d+)\(thread const int& (_\d+), thread const int& (_\d+), {space} spvUnsafeArray<uint, {words}>& (_\d+)\)\n\{{\n'
                       r'    reinterpret_cast<\w+ uchar\*>\(&\4\[0\]\)\[uint\(\2\)\] = uchar\(uint\(\3\)\);\n\}\n', text)

    used = re.compile(rf'\b{mem}\b').search
    addresses = _Addresses(body)
    lines = body.split('\n')
    stores, put = [], re.compile(rf'(\s*){helper[1]}\((_\d+), (_\d+), {mem}\);') if helper else None
    for i, line in enumerate(lines):
        if not used(line):
            continue
        m = re.fullmatch(rf'(\s*){mem}\[(.*?)\] = (.*);', line)
        if m and not used(m[3]):
            stores.append((i, m[1], m[2], m[3]))
            continue
        m = put and put.fullmatch(line)
        if m:
            at = addresses.of(m[2], None)   # with every input 0 the address is its constant part
            constant = all(addresses.of(m[2], s) == at for s in range(_SEEDS))
            if constant and at == corners - 1:
                lines[i] = f'{m[1]}dm_np = uint({m[3]}) & 255u;'
            else:
                for step in (3, 6):   # one or two triangles for each item
                    try:
                        p, k = _item(addresses, m[2], lambda at, n: at - corners - step * n if 0 <= at - corners - step * n < 96 * 6 else None, triangles // (step // 3))
                        break
                    except NoMesh:
                        if step == 6:
                            raise
                number = _bits(addresses, p)
                last = (triangles * 3 - k + step - 1) // step   # the first item past the last corner
                lines[i] = f'{m[1]}if ({number} < {last}u) dm_out.set_index({number} * {step}u + {k}u, uint({m[3]}) & 255u);'
            continue

        def read(m):
            at = addresses.of(m[1], None)
            if not at < first:
                raise NoMesh('a read of word ' + str(at))
            if m[1].isdigit():
                return 'dm_group' if at in (0, 4 if task else 0) else f'dm_payload.w[{at - 4}]' if 4 <= at < 4 + payload else '0u'
            return f'dm_input(uint({m[1]}), dm_group, dm_payload)' if task else f'(uint({m[1]}) == 0u ? dm_group : 0u)'
        lines[i] = re.sub(rf'\b{mem}\[([^\[\]]*)\]', read, line)
        if used(lines[i]):
            raise NoMesh('another use of the stage memory: ' + line.strip()[:60])

    # the stores of one vertex: one group for each different v, or for each block that stores all rows of v
    same, named = {}, {}

    def row(at, v):
        d = at - first - (v // 32) * rows * 32 - v % 32
        return d // 32 if d % 32 == 0 and 0 <= d < rows * 32 else None
    for i, indent, at, value in stores:
        own, k = _item(addresses, at, row, vertices)
        same.setdefault(named.setdefault(addresses.key(own), own), []).append((i, indent, k, value, own))
    names = list(same)
    for a in range(len(names)):
        for b in range(a):
            if all(addresses.of(names[a], s) == addresses.of(names[b], s) for s in range(_SEEDS)):
                raise NoMesh('two names of one vertex')
    read_rows = {int(k) // 32 for k in re.findall(rf'{mem}\[b\+(\d+)u\]', export)}
    where = _blocks(lines)
    leaves = [i for i, line in enumerate(lines) if re.match(r'\s*(return|break|continue)\b', line)]
    groups = []
    for v, rows_of in same.items():
        blocks = {}
        for one in rows_of:
            blocks.setdefault(where[one[0]], []).append(one)
        every = {one[2] for one in rows_of}
        if len(blocks) > 1 and all({one[2] for one in part} == every for part in blocks.values()):
            parts = sorted(blocks.items(), key=lambda b: b[1][0][0])
            for (block, part), _ in zip(parts, parts[1:]):   # only one of them runs in a lane
                if not any(where[i] == block and i > part[-1][0] and lines[i].strip() == 'return;' for i in leaves):
                    raise NoMesh('a vertex stored twice')
            groups += [(part[0][4], part) for _, part in parts]
        else:
            groups.append((v, rows_of))
    if len({frozenset(k for _, _, k, *_ in g) for _, g in groups}) > 1:
        raise NoMesh('vertices with different rows')
    before, after = {}, {}
    for g, (v, rows_of) in enumerate(groups):
        block = where[rows_of[0][0]]
        for i, *_ in rows_of:
            block = tuple(x for x, y in zip(block, where[i]) if x == y)
        number = _bits(addresses, v)
        home = next((where[i] for i, line in enumerate(lines) if re.match(rf'\s*\w+ {v}\b[ ;]', line)), ())
        outside = home != block[:len(home)]   # v is set in an inner block: the variable dm_n carries it to the export
        for i, indent, k, value, own in rows_of:
            lines[i] = indent + (f'dm_n{g} = {_bits(addresses, own)}; ' if outside else '') + (f'dm_v{g}_{k} = {value};' if k in read_rows else '')
        start, end = rows_of[0][0], rows_of[-1][0]
        while where[start] != block or lines[start].strip() == '{':
            start -= 1
        while where[end] != block:
            end += 1
        if any(start < i <= end for i in leaves):
            raise NoMesh('a way out between the stores of a vertex')
        pad = re.match(r'\s*', lines[start])[0]
        out = re.sub(rf'{mem}\[b\+(\d+)u\]', lambda m: f'dm_v{g}_{int(m[1]) // 32}', export).rstrip('\n').replace('\n', '\n' + pad)
        out = out.replace('v.position.z=fma(', 'if (dm_gl) v.position.z=fma(')
        before.setdefault(start, []).append(f'{pad}uint ' + ', '.join(([f'dm_n{g} = ~0u'] if outside else []) + [f'dm_v{g}_{k} = 0u' for k in sorted(read_rows)]) + ';')
        if outside:
            number = f'dm_n{g}'
        once = _first_lane(addresses, v)
        test = f'{number}{once} && {number} < {vertices}u' if once else f'{number} < {vertices}u'
        after.setdefault(end, []).append(f'{pad}if ({test}) {{ dm_vertex_t v;\n{pad}{out}\n{pad}dm_out.set_vertex({number}, v); }}')
    done = []
    for i, line in enumerate(lines):
        done += before.get(i, []) + [line] + after.get(i, [])
    if any(used(line) for line in done):
        raise NoMesh('stage memory left')

    # the text: the output types in front of the body, then the body with the mesh as a parameter, then the entries
    types = text[_need(re.search(r'struct dm_payload_t \{', text), 'no types').start():_need(re.search(r'\[\[(?:mesh|object)\]\]', text), 'no entry').start()]
    source = 'const object_data dm_payload_t& dm_payload, ' if task else ''
    new = types
    if task:
        new += (f'static inline __attribute__((always_inline)) uint dm_input(uint at, uint group, const object_data dm_payload_t& payload) '
                f'{{ return at == 0u || at == 4u ? group : at > 4u && at < {4 + payload}u ? payload.w[at - 4u] : 0u; }}\n')
    new += (f'static inline __attribute__((always_inline)) uint dm_stage_body({params}, dm_mesh_t dm_out, {source}uint dm_group, bool dm_gl)\n{{\n'
            '    uint dm_np = 0u;\n' + re.sub(r'\breturn;', 'return dm_np;', '\n'.join(done)) + '\n    return dm_np;\n}\n')
    call = _need(re.search(rf'dm_stage_body\((.*), {mem}\);', entry), 'no call')[1]

    def main(m):
        signature = re.sub(r', device uint\* dm_scratch \[\[buffer\(\d+\)\]\]', '', m[2])
        gl = 'true' if 'v.position.z=fma(' in m[3] else 'false'
        return (f'[[mesh]] void {m[1]}({signature})\n{{\n    uint np = simd_max(dm_stage_body({call}, dm_out, {"dm_payload, " if task else ""}{group}, {gl}));\n'
                f'    if ({lid} == 0u) dm_out.set_primitive_count(min(np, {triangles}u));\n}}\n')
    result = text[:head.start()] + new + _ENTRY.sub(main, text[head.end():].replace(types, '', 1))
    if helper:
        result = result.replace(helper[0], '', 1)
    result = re.sub(r'static inline __attribute__\(\(always_inline\)\) void dm_release_slot\([^\n]*\n', '', result, count=1)
    if used(result, result.index('uint dm_stage_body(')) or 'dm_scratch' in result:
        raise NoMesh('stage memory left')
    return result
