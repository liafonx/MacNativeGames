"""Cuts the text of a water shader into parts that the renderer draws one after the other (oot_parts.inc).

A pixel holds the registers of the longest part of its shader all the time, and a core of the Mac's GPU runs 512 pixels at once
with 104 registers, but 832 with 60. The loops over the shadow boxes, over the lamps and along the reflection give the rest of
the shader a few numbers each. So each loop becomes a draw of its own, and its numbers stay in the tile memory (an explicit
imageblock, raster order), where the next draw of the same triangles finds them.

parts() proves what the cut needs and raises NoParts otherwise: the shader writes nothing but its colour, a loop is a whole
block of the entry function, and the numbers fit into the tile. A number that goes only into sums and products is kept as a
half, as the colour target has fewer bits; a number that a comparison, an index or a texture read depends on stays a float."""
import re

MOST_BYTES = 24   # of numbers a pixel; with the 8 of the colour target and its order group, 32 bytes keep the largest tile
LEAST_LINES = 200   # a shorter loop costs less than the draw
_ENTRY = re.compile(r'^(?:\[\[ early_fragment_tests \]\] )?fragment main0_out main0\((.*)\)$')
_NAME = re.compile(r'(?<![.\w])([a-z_]\w*\d\w*)\b')
_SET = re.compile(r'^\s*(?:(?:const )?(?:float|int|uint|bool|half)[234]? )?([a-zA-Z_]\w*)(?:\.\w+)* = ')
_DECLARED = re.compile(r'^\s*(?:const )?(float|int|uint|bool|half)([234]?) (\w+)(?: = |;)')
_LOOP = re.compile(r'\s*(?:while|for|do)\b')
_OPENS = re.compile(r'\s*(?:\} )?(?:if|while|for|else if|switch)\b')
_EXACT = re.compile(r'\.(?:sample|read|gather)\w*\(|\b(?:if|while|for|switch) \(|\bint[234]?\(|\buint[234]?\(|as_type<|\bbool \w+ = ')
_SAMPLES = re.compile(r'\.sample(?:_compare)?\(')
_LEVELS = re.compile(r'\b(?:level|gradient\w*)\(')
_NEIGHBOURS = re.compile(r'\bdfd[xy]\(|\bfwidth\(|\.calculate_\w+\(|\b(?:quad|simd)_')
_BITS = re.compile(r'\s*(?:u?int )?\w+ = as_type<u?int>\(\w+\);')
_COPY = re.compile(r'\s*(?:u?int )?\w+ = \w+;|\s*(?:float )?\w+ = as_type<float>\(\w+\);')
_PIN = re.compile(r'\s*if \(\+\+dm_pt\d+ == \d+u\)')   # march.py: keeps values in front of a loop, never true
_HALF_MOST = '65504.0'


class NoParts(Exception):
    """The text cannot be cut; the message names the reason."""


def _uses(line):
    m = _SET.match(line)
    return set(_NAME.findall(line[m.end():] if m else line))


def _set(line):
    m = _SET.match(line)
    return m and m[1]


def _end(lines, start):
    """The line past the end of the block that opens at or after start with the indent of that line."""
    close = lines[start][:len(lines[start]) - len(lines[start].lstrip())] + '}'
    return next(i for i in range(start, len(lines)) if lines[i].startswith(close)) + 1


def _blocks(lines, start):
    """The blocks of the entry function (first line, line past the last), each with its else branches."""
    out, i = [], start
    while i < len(lines) and lines[i] != '}':
        if lines[i] == '    {':
            end = _end(lines, i)
            while lines[end] == '    else' or lines[end].startswith('    else if'):
                end = _end(lines, end)
            out.append((i - 1 if _OPENS.match(lines[i - 1]) or lines[i - 1] == '    do' else i, end))
            i = end
        else:
            i += 1
    return out


def _needs(lines, seeds):
    """The names that the names in seeds depend on: through values, through the conditions around them, and through every
    condition in a loop, as any of them can end it."""
    by, around, last, closed, loop, end = {}, [], set(), set(), set(), 0
    for i, line in enumerate(lines):
        s = line.strip()
        if i >= end:
            loop = set()
            if _LOOP.match(line):
                end = _end(lines, i)
                loop = set().union(*(_uses(own) for own in lines[i:end] if _OPENS.match(own)))
        if s.startswith('}') and around:
            closed = around.pop()
        name = 'return' if re.match(r'return\b', s) else _set(line)
        if name:
            by.setdefault(name, set()).update(_uses(line), loop, *around)
        if s.startswith('else'):
            last = closed | _uses(line)
        elif _OPENS.match(line) and not s.startswith('}'):
            last = _uses(line)
        if s.endswith('{'):
            around.append(last)
            last = set()
    seen, todo = set(), list(seeds)
    while todo:
        name = todo.pop()
        if name not in seen:
            seen.add(name)
            todo += by.get(name, set()) - seen
    return seen


def _purpose(lines, name):
    """What name goes into: 'neighbours' for a texture read that finds its level by the pixels around, or for another operation
    with them; 'exact' for a comparison, an index, a conversion or another texture read (a copy as the bits of an integer does not
    count); else 'colour'."""
    tainted, bits, changed, exact = {name}, set(), True, False
    lines = [(line, _uses(line)) for line in lines if ('=' in line or _OPENS.match(line)) and not _PIN.match(line)]
    while changed:
        changed = False
        for line, uses in lines:
            if uses & tainted:
                if _NEIGHBOURS.search(line) or len(_SAMPLES.findall(line)) > len(_LEVELS.findall(line)):
                    return 'neighbours'
                copied = _BITS.fullmatch(line) or uses & bits and _COPY.fullmatch(line)
                exact = exact or not copied and bool(uses & bits or _EXACT.search(line)) or any(_uses(index) & tainted for index in re.findall(r'\[([^\[\]]*)\]', line))
                target = _set(line)
                if target and target not in tainted:
                    tainted.add(target)
                    changed = True
                    if copied and 'as_type<float>' not in line:
                        bits.add(target)
    return 'exact' if exact else 'colour'


def parts(text):
    """The texts of the draws in their order, or NoParts(reason)."""
    lines = text.split('\n')
    entry = next((i for i, line in enumerate(lines) if _ENTRY.match(line)), None)
    if entry is None:
        raise NoParts('no entry function')
    head, body = '\n'.join(lines[:entry]), lines[entry + 1:]
    out = re.search(r'struct main0_out\s*\{(.*?)\n\};', head, re.S)
    if not out or len(re.findall(r'\[\[color\(\d+\)\]\]', out[1])) != 1 or out[1].count('[[') != 1:
        raise NoParts('outputs other than one colour')
    if '[[color(' in lines[entry]:
        raise NoParts('it reads the picture in the tile')
    if re.search(r'discard_fragment|\.write\(|\batomic_|^\s*\*?\(\*[^\n;]*\) ?[^\n;=]* = |^\s*\(\*[^\n;=]* = ', text, re.M):
        raise NoParts('a discard or a store')
    kind = {m[3]: m[1] + m[2] for line in body for m in [_DECLARED.match(line)] if m}

    # the cuts: each long loop with the declarations of what it gives
    cuts = []
    for a, b in _blocks(lines, entry + 1):
        if b - a < LEAST_LINES or not any(_LOOP.match(line) for line in lines[a:b]):
            continue
        given = {_set(line) for line in lines[a:b]} - {None}
        while (m := _DECLARED.match(lines[a - 1])) and lines[a - 1].endswith(';') and '=' not in lines[a - 1] and m[3] in given:
            a -= 1
        after = set().union(*map(_uses, lines[b:]))
        cuts.append((a, b, sorted(given & after)))
    if not cuts:
        raise NoParts('no long loop')
    if any(re.search(r'\bout\.|\breturn\b', line) for line in lines[entry + 1:cuts[-1][1]]):
        raise NoParts('a way out in front of a cut')
    kept = [name for _, _, names in cuts for name in names]
    if any(kind.get(name) != 'float' for name in kept):
        raise NoParts('a loop gives more than floats')
    purpose = {name: _purpose(lines[entry + 1:], name) for name in kept}
    if 'neighbours' in purpose.values():   # a pixel around that the triangle does not cover has no numbers in the tile
        raise NoParts('a texture read finds its level by a number of a loop')
    half = {name for name in kept if purpose[name] == 'colour'}

    def draw(k):
        """The lines of draw k; 'LOAD name' stands for a number out of the tile."""
        out, at = [], 0
        for a, b, names in cuts[:k]:
            out += lines[at:a] + ['LOAD ' + name for name in names]
            at = b
        return out + (lines[at:] if k == len(cuts) else lines[at:cuts[k][1]])

    def reads(k):
        """The numbers out of the tile that draw k needs."""
        own = draw(k)[entry + 1:]
        seeds = cuts[k][2] if k < len(cuts) else ('out', 'return')
        loads = {line[5:] for line in own if line.startswith('LOAD ')}
        return loads & _needs([line for line in own if not line.startswith('LOAD ')], seeds)
    wanted = [reads(k) for k in range(len(cuts) + 1)]

    # a place in the tile for each number: 2 or 4 bytes. It is free again for the draw after the last one that reads the number: when
    # two triangles of a draw meet a pixel at the same depth, the second must not find what the first has just put there
    place, busy = {}, {}
    for k, (_, _, names) in enumerate(cuts):
        for at in [at for at, name in busy.items() if not any(name in wanted[j] for j in range(k, len(cuts) + 1))]:
            del busy[at]
        for name in names:
            at = next(at for at in range(99) if (name in half, at) not in busy)
            busy[name in half, at] = name
            place[name] = f'{"h" if name in half else "f"}{at}'
    fields = sorted(set(place.values()))
    if sum(2 if f[0] == 'h' else 4 for f in fields) > MOST_BYTES:
        raise NoParts('too many numbers for the tile')
    types = ('struct dm_px_t { ' + ' '.join(f'{"half" if f[0] == "h" else "float"} {f} [[raster_order_group(0)]];' for f in fields)
             + ' };\nstruct dm_px_out { dm_px_t px [[imageblock_data]]; };\n[[early_fragment_tests]] ')
    texts = []
    for k in range(len(cuts) + 1):
        own, last = draw(k), k == len(cuts)
        for i, line in enumerate(own):
            if line.startswith('LOAD '):
                name = line[5:]
                own[i] = f'    float {name} = ' + (f'float(dm_in.{place[name]});' if name in wanted[k] else '0.0;')
        inputs = _ENTRY.match(own[entry])[1] + (', dm_px_t dm_in [[imageblock_data]]' if k else '')
        own[entry] = types + f'fragment {"main0_out" if last else "dm_px_out"} main0({inputs})'
        if not last:
            own = [line for line in own if line.strip() != 'main0_out out = {};']
            own += ['    dm_px_out dm_keep;', '    dm_keep.px = dm_in;' if k else '    dm_keep.px = {};']
            own += [f'    dm_keep.px.{place[name]} = ' + (f'half(clamp({name}, -{_HALF_MOST}, {_HALF_MOST}));' if name in half else f'{name};') for name in cuts[k][2]]
            own += ['    return dm_keep;', '}', '']
        texts.append('\n'.join(own))
    return texts
