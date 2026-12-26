"""Reads of a table entry through one address.

The lamp lists are tables in storage buffers. The translator computes the index of each word anew, as (entry * size + byte
offset) >> 2 with a sum that wraps in 32 bits, so the compiler computes an address for every word. Here a word is read as
_m0[long(first) + offset], and the words of an entry share `first`."""
import re

_READ = re.compile(r'(.*\(\*spvDescriptorSet0\.fp_s\d+\)\._m0)\[int\(\$0\)\](.*)', re.S)
_WORD = re.compile(r'uint\(int\(uint\(\$0\) >> uint\(2\)\)\)')
_ITEM = r'(\$0|as_type<int>\(\$0\)|int\(\$0\))'   # an integer operand
_SUM = re.compile(_ITEM + r' \+ (\d+)')
_TIMES = re.compile(_ITEM + r' (\*|<<) (\d+)')


def split(g, n):
    """An integer as (value, constant)."""
    c = 0
    while n.k == 'op' and (m := _SUM.fullmatch(n.t)):
        c += int(m[2])
        n = g.mk('int', m[1], n.a, None)
    return n, c


def quarter(g, n):
    """The node for n / 4, right in its low 30 bits. None when n may be no multiple of 4."""
    if n.k != 'op':
        return None
    if m := _TIMES.fullmatch(n.t):
        f = int(m[3]) if m[2] == '*' else 1 << int(m[3])
        if f % 4:
            return None
        return g.mk('int', m[1] if f == 4 else f'{m[1]} * {f // 4}', n.a, None)
    if n.t == '$0 + $1':
        a, b = (split(g, x) for x in n.a)
        if (a[1] + b[1]) % 4 == 0 and (x := quarter(g, a[0])) and (y := quarter(g, b[0])):
            s = g.mk('int', '$0 + $1', [x, y], None)
            return s if not a[1] + b[1] else g.mk('int', f'$0 + {(a[1] + b[1]) // 4}', [s], None)
    return None


def rewrite(g):
    """Gives each word of a table entry its short address. True when the graph changed: an entry whose number is a word of another
    entry gets its address in the next call."""
    g.ear = {}
    g.mark()
    to, order = {}, g.topo()
    for n in order:
        m = _READ.fullmatch(n.t) if n.k == 'op' else None
        if not m or n.id not in g.org or len(n.a) != 1:
            continue
        i = n.a[0]
        if i.k != 'op' or not _WORD.fullmatch(i.t):
            continue
        base, c = split(g, i.a[0])
        if c % 4 or (first := quarter(g, base)) is None:
            continue
        # The shift drops the bits that the byte sum lost: the game adds 2^30 - 1 to an entry number for - 1.
        first = g.mk('int', f'$0 & {(1 << 30) - 1}', [first], None)
        r = to[n.id] = g.mk(n.ty, f'{m[1]}[long($0) + {c // 4}]{m[2]}', [first], n.reg)
        r.pos = n.pos
        g.org[r.id] |= g.org[n.id]
    return bool(to) and g.simplify(order, False, to)
