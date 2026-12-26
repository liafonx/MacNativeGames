import re, collections, functools
from .blocks import NAME, Un, ast, assigned, close, drop_break, hasb
from . import blocks, entries, linear
from .flow import Flow, WID, INF
from .bdd import BDD, Big
from . import evaluate as tev
NUM = re.compile(r'\(?-?(?:0[xX][0-9a-fA-F]+|\d+\.?\d*(?:[eE][+-]?\d+)?)[uUfFhH]*\)?$')
PIN = re.compile(r'\.(?:sample|gather|sample_compare|gather_compare|calculate_clamped_lod|calculate_unclamped_lod)\(|\bdf?d[xy]\(|\bfwidth\(|\bdfd[xy]\(|quad_|simd_|get_num_samples')
OP_COST = 150   # what a repeated operation costs in the choice of hoist(), in thousandths of a register
SHFL = ('int v0 = P2 & 31; uint v1 = uint(int(uint(P2) >> uint(8))); int v2 = int(v1) & 31; float v3 = as_type<float>(gl_SubgroupInvocationID); int v4 = as_type<int>(v3) & v2; int v5 = ~v2; int v6 = v0 & v5; int v7 = v6 | v4; int v8 = as_type<int>(v3) ^ P1; bool v9 = uint(v8) <= uint(v7); P3 = v9 ? (-1) : 0; float v10 = spvSubgroupShuffle(as_type<float>(P0), uint(v8)); uint v11 = uint(v9 ? as_type<int>(v10) : P0); return int(v11);', 'int v0 = P2 & 31; uint v1 = uint(int(uint(P2) >> uint(8))); int v2 = int(v1) & 31; float v3 = as_type<float>(gl_SubgroupInvocationID); int v4 = as_type<int>(v3) & v2; int v5 = ~v2; int v6 = v0 & v5; int v7 = v6 | v4; int v8 = ~v2; int v9 = P1 & v8; int v10 = v9 | v4; bool v11 = uint(v10) <= uint(v7); P3 = v11 ? (-1) : 0; float v12 = spvSubgroupShuffle(as_type<float>(P0), uint(v10)); uint v13 = uint(v11 ? as_type<int>(v12) : P0); return int(v13);')   # guest shuffle: value of lane (offset & ~28 | lane & 28) when that is <= (3 & ~28 | lane & 28)
TAPS = 12      # sums of at least so many shadow reads are done in groups
class Again(Exception): """A loop value turned out to be constant, so the graph is built again."""
class Reg:
    """A region: the root, an arm of a branch or a loop body; each value stands in one region."""
    __slots__ = ('kind', 'par', 'dep', 'ld', 'own', 'id')
    def __init__(s, kind, par, own, i): s.kind = kind; s.par = par; s.own = own; s.id = i; s.dep = par.dep + 1 if par else 0; s.ld = (par.ld if par else 0) + (kind == 'body')
class If:
    """A branch on condition c, with the merge values (phis) of its arms."""
    __slots__ = ('c', 'par', 'th', 'el', 'phis', 'pos', 'brk', 'tt', 'te', 'eff', 'used')
class Loop:
    """A loop: its carried values (lph), the places where it exits and the values that leave it (xph)."""
    __slots__ = ('par', 'body', 'lph', 'next', 'exits', 'xph', 'pos', 'tail', 'eff', 'used', 'key', 'xp')
class Node:
    """A value of the graph: const, op, pin (an operation that must stay in its region, as a texture read with implicit derivatives), phi, lphi, xphi, eff (return, discard) or undef."""
    __slots__ = ('k', 'ty', 't', 'a', 'r', 'pos', 'id', 'reg')
class MC:
    """The rewrite of one shader text. build() reads the text into a graph of values (each assigned once) and a tree of regions,
    needs() removes what no path reads, and text() places each value, orders each region and writes the text. Operations and
    their inputs stay as they are, so every output is bit-identical; only linear.py changes them, for a text with relaxed math.
    A memory read runs only where the shader runs it (ok()): elsewhere its address can lie outside the mapped memory, and
    such a read costs the GPU a page walk in every pixel."""
    def __init__(S, t, facts=None, c1=b'', sums=False, narrow=False):
        """Reads text t and rewrites the graph until it is stable. facts and c1 are known scene values that let a test on a table entry be decided;
        sums = the order of sums and products after a loop may change (linear.py); narrow = also trade operations for registers (sink(), groups())."""
        S.narrow = narrow; S.c1 = c1; S.facts = facts or {}      # (list of the cluster table, bytes an entry, byte offset, shift, mask) -> the values that entries of this scene hold there
        for m in list(re.finditer(r'\nint (_\w+)\(thread const int& (_\w+), thread const int& (_\w+), thread const int& (_\w+), thread int& (_\w+), thread uint& gl_SubgroupInvocationID\)\n\{\n(.*?)\n\}', t, re.S)):
            b = m[6]; nn = {}
            for i, x in enumerate((m[2], m[3], m[4], m[5])): b = re.sub(rf'\b{x}\b', f'P{i}', b)
            b = ' '.join(re.sub(r'\b_\d+\b', lambda q: nn.setdefault(q[0], f'v{len(nn)}'), b).split())
            if b not in SHFL: continue
            d = dict(re.findall(r'\bint (_\w+) = (-?\d+);', t))
            xor = b == SHFL[0]
            def qb(c): return (f'= simd_shuffle({c[1]}, ushort(gl_SubgroupInvocationID ^ {d[c[2]]}u))' if xor else f'= quad_broadcast({c[1]}, ushort({d[c[2]]}))') if d.get(c[2]) in ('0', '1', '2', '3') and d.get(c[3]) == '7171' and len(re.findall(rf'\b{c[4]}\b', t)) == 2 else c[0]
            t = re.sub(r'= ' + m[1] + r'\((\w+), (\w+), (\w+), (\w+), gl_SubgroupInvocationID\)', qb, t)   # lane 4n + k of the own group of four
        S.L = t.split('\n'); S.F = next((i for i, l in enumerate(S.L) if l.startswith(('fragment', '[[ early_fragment_tests ]] fragment'))), None)
        if S.F is None: raise Un('no fragment function')
        S.E = close(S.L, S.F + 1); S.T = ast(S.L, S.F + 2, S.E); S.inv = collections.defaultdict(set); S.nz = set(); S.nopeel = set()
        S.oty = {}; st = re.search(r'struct main0_out\n\{(.*?)\n\};', t, re.S)
        for m in re.finditer(r'(\w+?)([234]?) (\w+) \[\[', st[1] if st else ''): S.oty[m[3]] = (m[1], m[2])
        for _ in range(60):
            try: S.build(); break
            except Again: pass
        else: raise Un('no fixed point')
        S.settle()
        if sums and linear.rewrite(S): S.settle()
        while entries.rewrite(S): S.settle()
    def settle(S):
        """Drops what no path reads until nothing more goes."""
        for _ in range(12):
            if not S.needs(): break
    # ------------------------------------------------------------ graph
    def reg(S, kind, par, own): r = Reg(kind, par, own, len(S.R)); S.R.append(r); return r
    def node(S, k, ty, t, a, reg=None, r=None):
        n = Node(); n.k = k; n.ty = ty; n.t = t; n.a = list(a); n.r = r; n.reg = reg; S.cnt += 1; n.pos = S.cnt; n.id = len(S.N); S.N.append(n); return n
    def const(S, ty, t):
        t = t.strip('()') if NUM.match(t) and not t.startswith('(-') else t; k = ('c', ty, t); n = S.cse.get(k)
        if n is None: n = S.cse[k] = S.node('const', ty, t, [])
        return n
    def val(S, n):
        if n.k != 'const': return None
        if n.t in ('true', 'false'): return n.t == 'true'
        try: return int(n.t.strip('()').rstrip('uU'), 0) if n.ty in ('int', 'uint') else None
        except ValueError: return None
    def mk(S, ty, t, a, reg):
        """Node of type ty for operation t (text with $n for operand n) over the nodes a in region reg: folds constants and logic with a known side, and returns the node that an equal operation already made."""
        if t == '$0':
            if a[0].ty == ty or a[0] is S.undef: return a[0]
            t = f'{ty}($0)'
        if not a and (NUM.match(t) or t in ('true', 'false')): return S.const(ty, t)
        if re.fullmatch(r'isnan\(-?[\d.]+(?:e-?\d+)?\)', t): return S.const('bool', 'false')
        if t in ('as_type<float>($0)', 'as_type<int>($0)', 'as_type<uint>($0)'):
            b = a[0]
            if b.k == 'op' and re.fullmatch(r'as_type<\w+>\(\$0\)', b.t): b = b.a[0]; return b if b.ty == ty else S.mk(ty, f'as_type<{ty}>($0)', [b], reg)
            if b.ty == ty: return b
            if b.k == 'const' and re.fullmatch(r'0(?:\.0*)?', b.t): return S.const(ty, '0.0' if ty == 'float' else '0')
        if t == '!$0':
            v = S.val(a[0])
            if v is not None: return S.const('bool', 'false' if v else 'true')
            if a[0].k == 'op' and a[0].t == '!$0': return a[0].a[0]
        m = re.fullmatch(r'(true|false) (\|\||&&) \$0', t) or re.fullmatch(r'\$0 (\|\||&&) (true|false)', t)
        if m:
            o = m[2] if m[2] in ('||', '&&') else m[1]; c = m[1] if m[1] in ('true', 'false') else m[2]
            return a[0] if (c == 'false') == (o == '||') else S.const('bool', c)
        if t in ('$0 || $1', '$0 && $1'):
            v = [S.val(x) for x in a]; o = t[3:5]
            for i in (0, 1):
                if v[i] is not None: return a[1 - i] if v[i] == (o == '&&') else a[i]
        m = re.fullmatch(r'\$0 (!=|==|&|\+|<|>|<=|>=) (\(?-?\d+\)?)', t)
        if m and a[0].ty in ('int', 'uint'):
            k = int(m[2].strip('()')); v = S.val(a[0])
            if a[0].k == 'lphi' and (a[0].r.key, a[0].t) in S.nz and k == 0 and m[1] in ('!=', '=='): return S.const('bool', 'true' if m[1] == '!=' else 'false')
            if v is not None and not isinstance(v, bool): x = eval(f'{v} {m[1]} ({k})'); return S.const('bool', str(x).lower()) if isinstance(x, bool) else S.const(ty, str(x))
        q = re.fullmatch(r'(.*\$0.*) (!=|==) (\(?-?\d+\)?)', t) if S.facts and len(a) == 1 else None
        if q and a[0].k == 'op' and (fd := S.field(q[1], a)) and fd in S.facts:
            k = int(q[3].strip('()')); al = sorted(S.facts[fd])
            if k not in al or len(al) == 1: return S.const('bool', 'true' if (k not in al) == (q[2] == '!=') else 'false')
            if q[2] == '==': return S.mk('bool', '!$0', [S.mk('bool', f'{q[1]} != {k}', a, reg)], reg)
            if len(al) == 2 and k == al[1]: return S.mk('bool', '!$0', [S.mk('bool', f'{q[1]} != {al[0]}', a, reg)], reg)
        if len(a) == 1 and a[0].k == 'phi' and t in ('!$0', '$0 != 0', '$0 == 0', '$0 & 1', 'int($0)') and S.constphi(a[0]):
            return S.over(a[0], lambda n: S.mk(ty, t, [n], reg), ty)
        if t.startswith(('true ? ', 'false ? ')):
            m = re.fullmatch(r'(true|false) \? (\$\d+|[-\d.e]+) : (\$\d+|[-\d.e]+)', t)
            if m: x = m[2] if m[1] == 'true' else m[3]; return a[int(x[1:])] if x[0] == '$' else S.const(ty, x)
        if t.startswith('$0 ? ') and S.val(a[0]) is not None and a[0].ty == 'bool':
            m = re.fullmatch(r'\$0 \? (\$\d+|[-\d.e]+) : (\$\d+|[-\d.e]+)', t)
            if m: x = m[1] if S.val(a[0]) else m[2]; return a[int(x[1:])] if x[0] == '$' else S.const(ty, x)
        if t == '-$0' and a[0].k == 'op' and a[0].t == '-$0': return a[0].a[0]
        if t != '-$0' and any(x.k == 'op' and x.t == '-$0' for x in a):
            b = []; to = {}
            for i, x in enumerate(a):
                ng = x.k == 'op' and x.t == '-$0'; y = x.a[0] if ng else x
                if y not in b: b.append(y)
                to[i] = f'(-${b.index(y)})' if ng else f'${b.index(y)}'
            t = re.sub(r'\$(\d+)', lambda m: to[int(m[1])], t); a = b
        pin = bool(PIN.search(t)); k = (ty, t, tuple(x.id for x in a), reg.id if pin else None); n = S.cse.get(k)
        if n is None: n = S.cse[k] = S.node('pin' if pin else 'op', ty, t, a, reg)
        if not pin and S.READ.search(t): S.org.setdefault(n.id, set()).add(reg)
        return n
    def field(S, t, a, base=None):
        """(buffer, bytes an entry, byte offset, shift, mask) when text t over the operands a is a whole word or a bit field of an entry of a storage buffer"""
        sh = 0; mask = -1; off = 0; buf = None; w = 0
        def paren(t):
            while t[:1] == '(' and t[-1:] == ')':
                d = 0
                for i, c in enumerate(t):
                    d += (c == '(') - (c == ')')
                    if d == 0: break
                if i < len(t) - 1: break
                t = t[1:-1].strip()
            return t
        def whole(t, f):
            """argument of f(...) when the call spans the whole text"""
            if not t.startswith(f + '(') or not t.endswith(')'): return None
            return t[len(f) + 1:-1] if paren(t[len(f):]) != t[len(f):] else None
        for _ in range(60):
            t = paren(t.strip()); m = re.fullmatch(r'\$(\d+)', t)
            if m:
                n = a[int(m[1])]
                if n.k != 'op': return None
                t = n.t; a = n.a; continue
            for f in ('as_type<int>', 'as_type<uint>', 'as_type<float>', 'int', 'uint'):
                x = whole(t, f)
                if x is not None: t = x; break
            else:
                m = re.fullmatch(r'(.*) >> uint\((\d+)\)', t) or re.fullmatch(r'(.*) >> (\d+)', t)
                if m and buf is None and mask == -1 or m and buf is not None and m[2] == '2' and not w:
                    t = m[1]
                    if buf is None: sh += int(m[2])
                    else: w = 1
                    continue
                if buf is None:
                    m = re.fullmatch(r'(.*) & (\d+)', t)
                    if m and mask == -1: t = m[1]; mask = int(m[2]); continue
                    m = re.fullmatch(r'extract_bits\((.*), (\d+)u, (\d+)u\)', t)
                    if m and mask == -1: t = m[1]; sh += int(m[2]); mask = (1 << int(m[3])) - 1; continue
                    m = re.fullmatch(r'\(\*spvDescriptorSet0\.fp_(s\d)\)\._m0\[(.*)\]', t)
                    if m: buf = m[1]; t = m[2]; w = 0; continue
                    return None
                m = re.fullmatch(r'(.*) \+ (\d+)', t)
                if m and w: off += int(m[2]); t = m[1]; continue
                m = re.fullmatch(r'(.*) \* (\d+)', t)
                if not (m and w): return None
                if base is not None: base.append((buf, m[1], tuple(x.id for x in a)))
                return (S.cat(m[1], a), int(m[2]), off, sh, mask)
        return None
    def cat(S, t, a):
        """list of the cluster table that an entry number comes from: 0 = lamps, 1 = the second list, None = unknown.
        The number is word[first of the list + base + turn] of the table, and "first of the list" is word 1 (lamps) or 3 of the cluster"""
        LD = re.compile(r'\(\*spvDescriptorSet0\.fp_(s\d)\)\._m0\[')
        def down(t, a, n=0):
            """nodes with a load that an address expression adds up, through casts, shifts and sums"""
            if LD.search(t): return [(t, a)]
            r = []
            if n < 12:
                for x in {int(m) for m in re.findall(r'\$(\d+)', t)}:
                    if a[x].k == 'op': r += down(a[x].t, a[x].a, n + 1)
            return r
        L = down(t, a)
        if len(L) != 1: return None
        t1, a1 = L[0]; q = LD.search(t1); t2 = t1[q.end():t1.rindex(']')]; L = down(t2, a1)
        if len(L) != 1: return None
        t3, a3 = L[0]; q3 = LD.search(t3)
        if q3[1] != q[1]: return None
        t = t3[q3.end():t3.rindex(']')]; a = a3
        for _ in range(12):      # byte offset of that word in its cluster
            m = re.search(r'\+ (\d+)', t)
            if m: return {4: 0, 12: 1}.get(int(m[1]))
            x = {int(m) for m in re.findall(r'\$(\d+)', t)}
            if len(x) != 1 or a[min(x)].k != 'op': return None
            n = a[min(x)]; t = n.t; a = n.a
        return None
    def tval(S, n, env, memo):
        """value of node n when it depends on one entry field with a known set of values only; env = {field of that entry: value}, filled with the field on first sight"""
        r = memo.get(n.id)
        if r is not None: return r
        if n.k == 'const':
            t = n.t.strip('()')
            r = ('bool', t == 'true') if t in ('true', 'false') else tev.ev(n.t, [], S.c1)
            if n.ty == 'float' and r[0] != 'float': raise tev.Bad('const')
            r = (n.ty, r[1])
        elif n.k == 'op':
            b = []; fd = S.field(n.t, n.a, b)
            if fd in S.facts:
                k = (fd, b[0]); env.setdefault('key', k)
                if env['key'] != k: raise tev.Bad('second field')
                v = env['v'] & 0xffffffff; r = (n.ty, v)
            elif 'spvDescriptorSet0' in n.t.replace('(*spvDescriptorSet0.fp_c1)', ''): raise tev.Bad('load')
            else:
                r = tev.ev(n.t, [S.tval(x, env, memo) for x in n.a], S.c1)
                if r[0] != n.ty: r = (n.ty, r[1])
        else: raise tev.Bad(n.k)
        memo[n.id] = r; return r
    def tbf(S, n):
        """bool node over one field with a known set of values: a chain of tests for each value"""
        al = None; out = []; env = {}
        try:
            env = {'v': 0}; S.tval(n, env, {}); k = env.get('key')
            if k is None: return None
            al = sorted(S.facts[k[0]]); out = [S.tval(n, {'v': v}, {})[1] for v in al]
        except (tev.Bad, IndexError, ValueError, OverflowError): return None
        r = 1 if out[-1] else 0
        for v, x in list(zip(al, out))[-2::-1]: r = S.B.ite(S.B.var(S.av.setdefault(('is', k, v), len(S.av))), 1 if x else 0, r)
        return r
    def constphi(S, n): return n.k == 'const' or n is S.undef or n.k == 'phi' and S.constphi(n.a[0]) and S.constphi(n.a[1])
    def over(S, n, f, ty): return S.phi(n.r, S.over(n.a[0], f, ty), S.over(n.a[1], f, ty), ty) if n.k == 'phi' else n if n is S.undef else f(n)
    def phi(S, q, a, b, ty):
        """The merge of a and b at the end of branch q; a side that is undefined merges away."""
        if a is b: return a
        for x, y in ((a, b), (b, a)):
            if y is S.undef and (x.k == 'const' or S.inside(q.par, S.early(x)) and S.ok(x, q.par, False)): return x
        k = ('phi', q.th.id, a.id, b.id); n = S.cse.get(k)
        if n is None: n = S.cse[k] = S.node('phi', ty, '', [a, b], q.par, q); q.phis.append(n)
        return n
    def ex(S, ty, e, env, reg):
        """Node for expression e, with the names in e taken from env."""
        nm = []
        def f(m):
            if m[0] not in nm: nm.append(m[0])
            return '$%d' % nm.index(m[0])
        t = NAME.sub(f, e)
        try: a = [env[x] for x in nm]
        except KeyError as x: raise Un('name ' + str(x))
        return S.mk(ty, t, a, reg)
    def early(S, n):
        """The deepest region among those that hold the inputs of n: n cannot stand outside it."""
        r = S.ear.get(n.id)
        if r is None:
            if n.k == 'phi': r = n.r.par
            elif n.k == 'lphi': r = n.r.body
            elif n.k == 'xphi': r = n.r.par
            elif n.k in ('pin', 'eff'): r = n.reg
            else:
                r = S.root
                for x in n.a:
                    e = S.early(x); r = e if e.dep > r.dep else r
            S.ear[n.id] = r
        return r
    def reads(S, n):
        """The memory reads that a computation of n needs."""
        k = S.cone.get(n.id)
        if k is None: k = S.cone[n.id] = frozenset([n.id] if n.id in S.org else []).union(*(S.reads(x) for x in n.a)) if n.k == 'op' else frozenset()
        return k
    @staticmethod
    def inside(r, q):
        while r is not None and r.dep > q.dep: r = r.par
        return r is q
    # ------------------------------------------------------------ text -> graph
    def build(S):
        """Reads the statement tree into the graph."""
        S.N = []; S.R = []; S.cse = {}; S.cnt = 0; S.ty = {}; S.ear = {}; S.ifs = []; S.loops = []; S.eff = []; S.cur = []; S.org = {}; S.cone = {}
        S.undef = S.node('undef', '?', '', []); S.root = S.reg('root', None, None); S.lst(S.T, {}, S.root)
    def lst(S, T, env, reg):
        """returns (values by name at the end, region of the end) or (None, None) when the path left"""
        for i, n in enumerate(T):
            if n[0] == 's':
                s = n[1]
                if s == 'break;': S.cur[-1].exits.append((reg, dict(env))); return None, None
                if s == 'return out;':
                    if S.cur: raise Un('return in a loop')
                    o = [(k, v) for k, v in env.items() if k.startswith('out.')]; e = S.node('eff', '', 'ret', [v for _, v in o], reg, ([k for k, _ in o], env.get('#post', ()))); S.eff.append(e); return None, None
                if s == 'discard_fragment();': S.eff.append(S.node('eff', '', 'discard', [], reg)); continue
                if s.startswith('main0_out out'): S.head = s; continue
                if s.startswith('if (dm_blend'): env['#post'] = env.get('#post', ()) + (s,); continue
                m = re.match(r'(?:(\w+) )?(_[0-9]\w*|lf\d+) = (.*);$', s)
                if m:
                    if m[1]: S.ty[m[2]] = m[1]
                    env[m[2]] = S.ex(S.ty[m[2]], m[3], env, reg); continue
                m = re.match(r'(\w+) (_[0-9]\w*|lf\d+);$', s)
                if m and m[1] != 'return': S.ty[m[2]] = m[1]; env[m[2]] = S.undef; continue
                m = re.match(r'(out\.(\w+)(\.\w)?) = (.*);$', s)
                if m and m[2] in S.oty: b, w = S.oty[m[2]]; env[m[1]] = S.ex(b if m[3] else b + w, m[4], env, reg); continue
                raise Un('statement ' + s[:50])
            if n[0] == 'if':
                c = S.ex('bool', n[1], env, reg); v = S.val(c)
                if v is not None:
                    env, reg = S.lst(n[2] if v else n[3], env, reg)
                    if env is None: return None, None
                    continue
                neg = c.k == 'op' and c.t == '!$0'; T1, T2 = (n[3], n[2]) if neg else (n[2], n[3]); c = c.a[0] if neg else c
                q = If(); q.c = c; q.par = reg; q.phis = []; S.cnt += 1; q.pos = S.cnt; q.th = S.reg('then', reg, q); q.el = S.reg('else', reg, q); S.ifs.append(q)
                e1 = dict(env); e2 = dict(env)
                if '#post' in env: e1['#post'] = e2['#post'] = env['#post']
                q.brk = 0; b1, b2 = hasb(T1), hasb(T2); x1, q.tt = S.lst(T1, e1, q.th); x2, q.te = S.lst(T2, e2, q.el)
                if b1 or b2:     # a way out of the loop: what follows is on the other side already
                    if x1 is not None and x2 is not None: raise Un('break shape')
                    q.brk = 1; return (x1, q.tt) if x1 is not None else (x2, q.te)
                if x1 is None and x2 is None: return None, None
                new = {}
                for k in env:
                    if k == '#post': continue
                    a = x1[k] if x1 is not None else S.undef; b = x2[k] if x2 is not None else S.undef; o = env[k]
                    if c.k == 'phi' and x1 is not None and x2 is not None and a is o and b is o: new[k] = o; continue
                    new[k] = S.phi(q, a, b, S.oty.get(k.split('.')[1], ('float',))[0] if k.startswith('out.') else S.ty[k])
                for x in (x1, x2):
                    if x is not None:
                        for k in x:
                            if k.startswith('out.') and k not in new: raise Un('out in a branch')
                p1 = (x1 or x2).get('#post'); p2 = (x2 or x1).get('#post')
                if p1 != p2: raise Un('blend in a branch')
                if p1: new['#post'] = p1
                env = new; continue
            # loop
            body, key = n[1], n[2]
            if key not in S.nopeel and S.first(body, env):
                T2 = drop_break(body, [('do', body, key)]); S.nopeel.add(key)
                try: return S.lst(T2 + T[i + 1:], env, reg)
                finally: S.nopeel.discard(key)
            l = Loop(); l.par = reg; l.key = key; S.cnt += 1; l.pos = S.cnt; l.body = S.reg('body', reg, l); l.lph = {}; l.exits = []; l.xph = []; l.next = {}; S.loops.append(l); e = dict(env); l.xp = {}
            for x in sorted(assigned(body)):
                if x in env and x not in S.inv[key]:
                    if x.startswith('out.'): raise Un('out in a loop')
                    p = e[x] = S.node('lphi', S.ty[x], x, [env[x]], l.body, l); l.lph[x] = p
            S.cur.append(l); e2, l.tail = S.lst(body, e, l.body); S.cur.pop()
            if e2 is None or not l.exits: raise Un('loop end')
            again = False
            for x, p in l.lph.items():
                nx = e2[x]; l.next[x] = nx; p.a = [p.a[0], nx]
                if nx is p or nx is p.a[0] or nx is S.undef: S.inv[key].add(x); again = True
                elif p.ty == 'int' and (key, x) not in S.nz and (S.val(p.a[0]) or 0) >= 1 and nx.k == 'op' and re.fullmatch(r'\$0 \+ [1-9]\d*', nx.t) and nx.a[0] is p: S.nz.add((key, x)); again = True
            if again: raise Again()
            new = {}
            for k in env:
                if k == '#post': new[k] = env[k]; continue
                vs = [x[1][k] for x in l.exits]
                if all(v is vs[0] for v in vs) and not S.inside(S.early(vs[0]), l.body): new[k] = vs[0]; continue
                kk = tuple(v.id for v in vs)
                if kk not in l.xp: l.xp[kk] = S.node('xphi', S.ty[k], '', vs, reg, l); l.xph.append(l.xp[kk])
                new[k] = l.xp[kk]
            env = new
        return env, reg
    def first(S, body, env):
        """does the body test a counter that starts at 0 against 0?"""
        z = {x for x in assigned(body) if x in env and S.val(env[x]) == 0 and env[x].ty == 'int'}
        for n in body[:120]:
            if n[0] != 's': break
            m = re.match(r'(?:\w+ )?(_\w+) = (.*);$', n[1])
            if m and m[2] in z: z.add(m[1])
            if m and re.fullmatch(r'(_\w+) != 0', m[2]) and m[2].split()[0] in z: return True
        return False
    # ------------------------------------------------------------ what a path really needs
    LOAD = re.compile(r'fp_s\d+\)|fp_c\d+\)._m0\[[^\]]*\$|\.read\(|\bdevice\b')
    READ = re.compile(r'fp_s\d+\)|\[[^\]]*\$|\bdevice\b')      # its address can be wrong on a path that does not run it
    def paths(S):
        """Starts new decision diagrams for the graph as it is now."""
        S.B = BDD(); S.bm = {}; S.av = {}; S.pcm = {}; S.run = {}; S.cone = {}
    def pc(S, r):
        """The condition of the paths that run region r."""
        if r.par is None: return 1
        k = S.pcm.get(r.id)
        if k is None:
            k = S.pc(r.par)
            if r.kind != 'body': c = S.bf(r.own.c); k = S.B.And(k, c if r.kind == 'then' else S.B.Not(c))
            S.pcm[r.id] = k
        return k
    def ran(S, i):
        """The condition of the paths on which the shader runs read i."""
        k = S.run.get(i)
        if k is None: k = S.run[i] = functools.reduce(S.B.Or, (S.pc(r) for r in S.org[i]), 0)
        return k
    def ok(S, n, r, deep=True):
        """Can n stand in region r: does the shader run every read that n needs on all paths of r? deep=False looks at the regions only."""
        for i in S.reads(n):
            if any(S.inside(r, x) for x in S.org[i]): continue
            try:
                if not deep or S.B.And(S.pc(r), S.B.Not(S.ran(i))): return False
            except (Big, RecursionError): return False
        return True
    def bf(S, n):
        """a bool as a decision diagram over the branch conditions; merges and logic are opened, every other value is an atom"""
        r = S.bm.get(n.id)
        if r is not None: return r
        B = S.B; atom = lambda k: B.var(S.av.setdefault(k, len(S.av)))
        if S.facts and n.k == 'op' and (r := S.tbf(n)) is not None: S.bm[n.id] = r; return r
        if n.k == 'const': r = 1 if n.t == 'true' else 0 if n.t == 'false' else atom(n.id)
        elif n.k == 'phi': r = B.ite(S.bf(n.r.c), S.bf(n.a[0]), S.bf(n.a[1]))
        elif n.k == 'op' and re.fullmatch(r'(?:true|false|\$\d+|[()!&| ])+', n.t) and all(x.ty == 'bool' or x is S.undef for x in n.a):
            K = re.findall(r'true|false|\$\d+|\|\||&&|[()!]', n.t); i = 0
            def unit():
                nonlocal i
                k = K[i]; i += 1
                if k == '!': return B.Not(unit())
                if k == '(': x = disj(); i += 1; return x
                return 1 if k == 'true' else 0 if k == 'false' else S.bf(n.a[int(k[1:])])
            def conj():
                nonlocal i
                x = unit()
                while i < len(K) and K[i] == '&&': i += 1; x = B.And(x, unit())
                return x
            def disj():
                nonlocal i
                x = conj()
                while i < len(K) and K[i] == '||': i += 1; x = B.Or(x, conj())
                return x
            r = disj()
        elif n.k == 'op' and len(n.a) == 1 and n.a[0].k == 'phi' and (m := re.fullmatch(r'\$0 (==|!=|<|<=|>|>=) \(?(-?\d+(?:\.\d*)?(?:e[-+]?\d+)?)\)?|(isnan)\(\$0\)', n.t)):
            def leaf(v):
                if v.k == 'phi': return B.ite(S.bf(v.r.c), leaf(v.a[0]), leaf(v.a[1]))
                if v.k == 'const' and re.fullmatch(r'\(?-?\d+(?:\.\d*)?(?:e[-+]?\d+)?\)?', v.t):
                    if m[3]: return 0
                    x, y = float(v.t.strip('()')), float(m[2]); return int({'==': x == y, '!=': x != y, '<': x < y, '<=': x <= y, '>': x > y, '>=': x >= y}[m[1]])
                return atom((n.t, v.id))
            r = leaf(n.a[0])
        else: r = atom(n.id) if not (n.k == 'op' and len(n.a) == 1) else atom((n.t, n.a[0].id))
        S.bm[n.id] = r; return r
    def topo(S):
        order = []; seen = set()
        for i in sorted(S.live):
            st = [(S.N[i], 0)]
            while st:
                n, k = st.pop()
                if k: order.append(n); continue
                if n.id in seen or n.id not in S.live: continue
                seen.add(n.id); st.append((n, 1)); a = n.a[:1] if n.k == 'lphi' else n.a; st += [(x, 0) for x in a] + ([(n.r.c, 0)] if n.k == 'phi' else [])
        return order
    def needs(S):
        """an operand of a merge that no path reads becomes undefined and the merge goes away. Read = it reaches an output, a branch, a memory address, the coordinates of a texture read with implicit derivatives, or the next turn. True when the graph changed"""
        S.ear = {}; S.mark(); order = S.topo(); S.paths(); B = S.B; pc = S.pc
        try:
            used = set(); lpn = set()
            while True:
                need = collections.defaultdict(int); n0 = len(used) + len(lpn); done = set()
                def add(x, f):
                    if f and x.k not in ('const', 'undef'): need[x.id] = B.Or(need[x.id], f)
                def chain(r):
                    while r is not None and r.id not in done:
                        done.add(r.id); o = r.own
                        if isinstance(o, If): add(o.c, pc(o.par))
                        elif isinstance(o, Loop): loop(o)
                        r = r.par
                def loop(l):
                    used.add(id(l)); chain(l.tail); chain(l.par)
                    for r, _ in l.exits: chain(r)
                for l in S.loops:
                    if id(l) in used: loop(l)
                for p in S.N:
                    if p.id in lpn: add(p.a[1], pc(p.r.tail))
                for e in S.eff:
                    chain(e.reg)
                    for x in e.a: add(x, pc(e.reg))
                for n in reversed(order):
                    N = need[n.id]
                    if not N: continue
                    if n.k == 'phi':
                        N = need[n.id] = B.And(N, pc(n.r.par)); c = S.bf(n.r.c); add(n.a[0], B.And(N, c)); add(n.a[1], B.And(N, B.Not(c))); add(n.r.c, N)
                    elif n.k == 'lphi': lpn.add(n.id); add(n.a[0], pc(n.r.par)); used.add(id(n.r))
                    elif n.k == 'xphi':
                        used.add(id(n.r))
                        for x, (r, _) in zip(n.a, n.r.exits): add(x, pc(r))
                    elif n.k == 'pin':
                        chain(n.reg)
                        for x in n.a: add(x, pc(n.reg))
                    elif n.k == 'op':
                        if S.LOAD.search(n.t): N = B.And(pc(S.early(n)), S.ran(n.id) if n.id in S.org else 1)
                        if n.t == '$0 ? $1 : $2' and n.a[0].ty == 'bool': c = S.bf(n.a[0]); add(n.a[0], N); add(n.a[1], B.And(N, c)); add(n.a[2], B.And(N, B.Not(c)))
                        else:
                            for x in n.a: add(x, N)
                if len(used) + len(lpn) == n0: break
            rep = {}
            for n in order:
                if n.k == 'phi' and need[n.id]:
                    c = S.bf(n.r.c); N = need[n.id]; a = list(n.a)
                    if a[0] is not S.undef and not B.And(N, c): a[0] = S.undef
                    if a[1] is not S.undef and not B.And(N, B.Not(c)): a[1] = S.undef
                    if a != n.a: n.a = a; rep[n.id] = n
                elif n.k == 'xphi' and need[n.id]:
                    for i, (r, _) in enumerate(n.r.exits):
                        if n.a[i] is not S.undef and not pc(r): n.a[i] = S.undef; rep[n.id] = n
            for q in S.ifs:      # a condition that its path decides
                if S.facts and q.used and q.c.k != 'const' and pc(q.par):
                    P = pc(q.par); c = S.bf(q.c)
                    if not B.And(P, B.Not(c)): q.c = S.const('bool', 'true'); rep['c', id(q)] = q
                    elif not B.And(P, c): q.c = S.const('bool', 'false'); rep['c', id(q)] = q
        except (Big, RecursionError): return False
        ch = S.simplify(order, bool(rep)); return S.inline() or ch
    def inline(S):
        """a branch with a known condition: its side becomes part of the block around it"""
        done = False
        for q in list(S.ifs):
            if q.c.k != 'const' or q.brk: continue
            r, o, k = (q.th, q.el, 0) if S.val(q.c) else (q.el, q.th, 1); p = q.par; done = True; S.ifs.remove(q)
            for n in S.N:
                if n.reg is r: n.reg = p
            for x in S.org.values():
                if r in x: x.remove(r); x.add(p)
            for x in S.ifs:
                if x.par is r: x.par = p
                if x.tt is r: x.tt = p
                if x.te is r: x.te = p
            for l in S.loops:
                if l.par is r: l.par = p
                if l.tail is r: l.tail = p
                l.exits = [(p if e is r else e, v) for e, v in l.exits]
            for x in S.R:
                if x.par is r: x.par = p
            to = {f.id: f.a[k] for f in q.phis}
            def g(n):
                while n.id in to: n = to[n.id]
                return n
            for n in S.N: n.a = [g(x) for x in n.a]
            for x in S.ifs: x.c = g(x.c)
            for l in S.loops: l.next = {a: g(v) for a, v in l.next.items()}
            for x in S.R:
                if x.par is not None: x.dep = x.par.dep + 1; x.ld = x.par.ld + (x.kind == 'body')
            S.ear = {}
        return done
    def simplify(S, order, ch, to=None):
        """merges with one side, conditions that are known now, loop values that never change; to = values (by id) with their replacements"""
        to = to or {}; S.cone = {}
        def f(n):
            while n.id in to: n = to[n.id]
            return n
        for n in order:
            if n.k in ('const', 'undef'): continue
            a = [f(x) for x in n.a]; moved = any(x is not y for x, y in zip(a, n.a)); n.a = a; r = n
            if n.k == 'phi':
                S.ear = {}
                if a[0] is a[1]: r = a[0]
                elif S.val(f(n.r.c)) is not None and f(n.r.c).ty == 'bool' and ((x := a[0 if S.val(f(n.r.c)) else 1]).k in ('const', 'undef') or S.inside(n.r.par, S.early(x))): r = x      # else the value stays in its block, which always runs
                else:
                    for x, y in ((a[0], a[1]), (a[1], a[0])):
                        if y is S.undef and (x.k == 'const' or S.inside(n.r.par, S.early(x)) and S.ok(x, n.r.par)): r = x
            elif n.k == 'op' and moved:
                S.ear = {}; n0 = len(S.N); r = S.mk(n.ty, n.t, a, n.reg)
                for x in S.N[n0:]: x.pos = n.pos
                if n.id in S.org and r.id in S.org: S.org[r.id] |= S.org[n.id]
            if r is not n: to[n.id] = r
        for l in S.loops:
            for p in l.lph.values():
                if p.id not in S.live or p.id in to or len(p.a) < 2: continue
                nx = f(p.a[1]); p.a[1] = nx
                if nx is p or nx is f(p.a[0]) or nx is S.undef: to[p.id] = f(p.a[0])
        if not to: return ch
        for n in S.N: n.a = [f(x) for x in n.a]
        for q in S.ifs: q.c = f(q.c)
        for l in S.loops: l.next = {k: f(v) for k, v in l.next.items()}
        S.ear = {}; return True
    # ------------------------------------------------------------ what is read
    def mark(S):
        """Marks what is read: values that reach an effect, a branch condition or a way out of a loop, and the branches and loops that hold them."""
        for q in S.ifs: q.used = False; q.eff = False
        for l in S.loops: l.used = False; l.eff = False
        S.live = set(); st = []; rs = set()
        def region(r):
            while r is not None and r.id not in rs:
                rs.add(r.id); o = r.own
                if isinstance(o, If): o.used = True; st.append(o.c)
                elif isinstance(o, Loop): loop(o)
                r = r.par
        def loop(l):
            if l.used: return
            l.used = True
            for r, _ in l.exits: region(r)
            region(l.tail); region(l.par)
        for e in S.eff:
            st += e.a; r = e.reg
            while r is not None:
                if r.own is not None: r.own.eff = True
                r = r.par
            region(e.reg)
        while st:
            n = st.pop()
            if n.id in S.live or n.k in ('undef',): continue
            S.live.add(n.id); st += n.a
            if n.k == 'phi': n.r.used = True; st.append(n.r.c); region(n.r.par)
            elif n.k in ('lphi', 'xphi'): loop(n.r)
            elif n.k == 'pin': region(n.reg)
    def lca(S, a, b):
        while a is not b:
            if a.dep >= b.dep: a = a.par
            else: b = b.par
        return a
    def place(S):
        """uniform values, then the region of each value: the innermost that holds all readers, but not inside a loop its inputs do not need"""
        S.mark(); S.paths(); S.uni = set(); S.ear = {}; order = S.topo()
        for n in order:
            if n.k == 'const' or n.k == 'op' and not re.search(r'\bin\.|gl_|front_facing|\.read\(', n.t) and all(x.id in S.uni for x in n.a): S.uni.add(n.id)
        use = collections.defaultdict(list)       # value -> (region of a reader, reader, slot)
        for n in order:
            if n.k == 'phi': use[n.a[0].id].append((n.r.tt, n, 0)); use[n.a[1].id].append((n.r.te, n, 1))
            elif n.k == 'lphi': use[n.a[0].id].append((n.r.par, n, 0)); use[n.a[1].id].append((n.r.tail, n, 1))
            elif n.k == 'xphi':
                for i, (x, (r, _)) in enumerate(zip(n.a, n.r.exits)): use[x.id].append((r, n, i))
        for q in S.ifs:
            if q.used: use[q.c.id].append((q.par, q, 0))
        for e in S.eff:
            for i, x in enumerate(e.a): use[x.id].append((e.reg, e, i))
        S.at = {}; extra = []
        def clonable(n): return n.k == 'op' and (re.search(r'fp_s\d+\)\._m0\[', n.t) or n.ty in ('int', 'uint') and len([x for x in n.a if x.id not in S.uni]) == 1) and n.id not in S.uni
        def child(r, q):
            while q.par is not r: q = q.par
            return q
        def put(n, us):
            r = us[0][0]
            for x in us[1:]: r = S.lca(r, x[0])
            ok = S.ok(n, r)
            if (not ok or clonable(n)) and all(x[0] is not r for x in us):
                ch = {}
                for x in us: ch.setdefault(child(r, x[0]), []).append(x)
                if not ok or len(ch) == 2 and len({id(c.own) for c in ch}) == 1 and isinstance(next(iter(ch)).own, If):
                    for i, c in enumerate(sorted(ch, key=lambda c: c.id)):
                        m = n
                        if i:
                            m = S.node(n.k, n.ty, n.t, n.a, n.reg); m.pos = n.pos; S.live.add(m.id); extra.append((n, m))
                            if n.id in S.org: S.org[m.id] = S.org[n.id]
                            if n.id in S.uni: S.uni.add(m.id)
                            for r2, u, k in ch[c]:
                                if isinstance(u, If): u.c = m
                                else: u.a = [m if j == k and x is n else x for j, x in enumerate(u.a)]
                        put(m, ch[c])
                    return
            if not ok: raise Un('read outside its paths')
            e = S.early(n); assert S.inside(r, e), (n, r.id, e.id); S.at[n.id] = r
            for i, x in enumerate(n.a): use[x.id].append((r, n, i))
        for n in reversed(order):
            if n.k == 'const': continue
            if n.k in ('phi', 'lphi', 'xphi', 'pin'):
                S.at[n.id] = r = S.early(n)
                if n.k == 'pin':
                    for i, x in enumerate(n.a): use[x.id].append((r, n, i))
            else: put(n, use[n.id])
        if extra:
            ins = collections.defaultdict(list)
            for n, m in extra: ins[n.id].append(m)
            def every(n): return [n] + [y for m in ins[n.id] for y in every(m)]      # a copy may have copies
            order = [y for n in order for y in every(n)]
        for l in sorted((l for l in S.loops if l.used), key=lambda l: l.body.ld): S.hoist(l, order)
        if S.narrow: order = S.groups(S.sink(order))
        us = collections.defaultdict(list)        # uniform values stand where their readers are
        for q in S.ifs:
            if q.used: us[q.c.id].append(q.par)
        for e in S.eff:
            for x in e.a: us[x.id].append(e.reg)
        for n in reversed(order):
            if n.k == 'const': continue
            if n.id in S.uni:
                S.at[n.id] = r = functools.reduce(S.lca, us[n.id])
                if not S.ok(n, r): raise Un('uniform read outside its paths')
            if n.k == 'phi': us[n.a[0].id].append(n.r.tt); us[n.a[1].id].append(n.r.te)
            elif n.k == 'lphi': us[n.a[0].id].append(n.r.par); us[n.a[1].id].append(n.r.tail)
            elif n.k == 'xphi':
                for x, (r, _) in zip(n.a, n.r.exits): us[x.id].append(r)
            else:
                for x in n.a: us[x.id].append(S.at[n.id])
        S.order = order
    def hoist(S, l, order):
        """values that do not change in loop l: compute them before it, or in it from what is alive there anyway; the fewest registers win, a repeated operation has a price"""
        def before(n):
            r = l.par; e = S.early(n)
            while r.ld > e.ld and r is not e: r = r.par
            return r
        ins = lambda r: S.inside(r, l.body); C = []; cs = set(); stay = set()
        for n in order:
            if n.k != 'op' or n.id in S.uni or not ins(S.at[n.id]) or ins(S.early(n)): continue
            if any(x.id in stay for x in n.a) or not S.ok(n, before(n)): stay.add(n.id)
            else: C.append(n); cs.add(n.id)
        if not C: return
        G = Flow(); s, t = G.node(), G.node(); V = {n.id: G.node() for n in C}; Z = {}
        def z(x):
            if x.id not in Z: Z[x.id] = G.node(); G.edge(V.get(x.id, s), Z[x.id], int(1000 * WID.get(x.ty, 1)))
            return Z[x.id]
        for n in C:
            hard = re.search(r'fp_s\d+\)|\.sample|\.read|gather', n.t); G.edge(s, V[n.id], INF if hard else 500 if re.search(r'exp2|log2|sqrt|1\.0 / |sin|cos|pow', n.t) else OP_COST)
            for x in n.a:
                if x.id in cs: G.edge(V[n.id], V[x.id], INF)
        def rd(x, u):
            if x.k in ('const', 'undef') or x.id in S.uni or x.id in stay or x.id not in cs and ins(S.early(x)): return
            G.edge(z(x), u, INF)
        for n in order:
            if n.k in ('op', 'pin') and ins(S.at[n.id]):
                for x in n.a: rd(x, V.get(n.id, t))
            elif n.k == 'phi' and ins(n.r.par): [rd(x, t) for x in n.a]
            elif n.k == 'lphi' and ins(n.r.body): [rd(x, t) for x in n.a[(n.r is l):]]
            elif n.k == 'xphi' and (ins(n.r.par) or n.r is l): [rd(x, t) for x in n.a]
        for q in S.ifs:
            if q.used and ins(q.par): rd(q.c, t)
        f, lev = G.run(s, t)
        for n in C:
            if lev[V[n.id]] >= 0: S.at[n.id] = before(n)
    def sink(S, order):
        """A value that only branches read: computed in each of them, not in front of them, when that leaves fewer registers alive"""
        use = collections.defaultdict(list); at = collections.defaultdict(list); copies = collections.defaultdict(list); rank = {n.id: i for i, n in enumerate(order)}
        for n in order:
            if n.k == 'phi': use[n.a[0].id].append((n.r.tt, n, 0)); use[n.a[1].id].append((n.r.te, n, 1))
            elif n.k == 'lphi': use[n.a[0].id].append((n.r.par, n, 0)); use[n.a[1].id].append((n.r.tail, n, 1))
            elif n.k == 'xphi': [use[x.id].append((r, n, i)) for i, (x, (r, _)) in enumerate(zip(n.a, n.r.exits))]
            elif n.k != 'const':
                at[S.at[n.id].id].append(n)
                for i, x in enumerate(n.a): use[x.id].append((S.at[n.id], n, i))
        for q in S.ifs:
            if q.used: use[q.c.id].append((q.par, q, 0))
        for e in S.eff:
            for i, x in enumerate(e.a): use[x.id].append((e.reg, e, i))
        def up(q, r):      # the region around q that is in no loop inside r
            while q.ld > r.ld: q = q.par
            return q
        def child(r, q):
            while q.par is not r: q = q.par
            return q
        for r in S.R:      # a region stands after the one around it
            C = {}; kids = {}
            for n in sorted(at[r.id], key=lambda n: -rank[n.id]):
                if n.k == 'op' and n.id not in S.uni and not re.search(r'fp_s\d+\)|\.sample|\.read|gather|quad_|simd|dfd|fwidth', n.t) and use[n.id] \
                        and all(up(q, r) is not r or isinstance(u, Node) and u.id in C for q, u, _ in use[n.id]):
                    C[n.id] = n; kids[n.id] = set().union(*[{child(r, up(q, r)).id} if up(q, r) is not r else kids[u.id] for q, u, _ in use[n.id]])
            if not C: continue
            G = Flow(); s, t = G.node(), G.node(); V = {i: G.node() for i in C}; Z = {}
            def z(x):
                if x.id not in Z: Z[x.id] = G.node(); G.edge(V.get(x.id, s), Z[x.id], int(1000 * WID.get(x.ty, 1)))
                return Z[x.id]
            for n in C.values():
                G.edge(s, V[n.id], OP_COST * (len(kids[n.id]) - 1))
                for x in n.a:
                    if x.id in C: G.edge(V[n.id], V[x.id], INF)
                    if x.k not in ('const', 'undef') and x.id not in S.uni: G.edge(z(x), V[n.id], INF)
            for i in list(Z):
                if any(up(q, r) is not r for q, u, _ in use[i]): G.edge(Z[i], t, INF)
            for n in C.values():
                if any(up(q, r) is not r for q, u, _ in use[n.id]): G.edge(z(n), t, INF)
            f, lev = G.run(s, t)
            for n in C.values():      # readers first
                if lev[V[n.id]] >= 0: continue
                ch = {}
                for q, u, k in use[n.id]: ch.setdefault(child(r, up(q, r)).id, []).append((q, u, k))
                for i, c in enumerate(sorted(ch)):
                    m = n
                    if i:
                        m = S.node(n.k, n.ty, n.t, list(n.a), n.reg); m.pos = n.pos; rank[m.id] = rank[n.id]; S.live.add(m.id); copies[n.id].append(m)
                        for q, u, k in ch[c]:
                            if isinstance(u, If): u.c = m
                            else: u.a = [m if j == k and x is n else x for j, x in enumerate(u.a)]
                        for j, x in enumerate(m.a): use[x.id].append((None, m, j))
                    p = up(functools.reduce(S.lca, [q for q, _, _ in ch[c]]), r); S.at[m.id] = p; at[p.id].append(m); use[m.id] = ch[c]
                    for x in {x.id for x in m.a}: use[x] = [(p, u, k) if u is m else (q, u, k) for q, u, k in use[x]]
            at[r.id] = [n for n in at[r.id] if S.at[n.id] is r]
        def every(n): return [n] + [y for m in copies[n.id] for y in every(m)]      # a copy may have copies
        return [y for n in order for y in every(n)]
    def groups(S, order):
        """A sum of many shadow reads: the compiler puts all their coordinates into registers at once. The coordinates of each further group take part
        in the sum of the groups before (by a value that is always 0), so that a group starts when the one before has its registers back."""
        rd = collections.Counter(x.id for n in order for x in n.a); tap = lambda n: n.k in ('op', 'pin') and '.sample_compare(' in n.t and rd[n.id] == 1; new = collections.defaultdict(list)
        add = {}
        for n in order:
            if n.k == 'op' and n.t == '$0 + $1' and len(n.a) == 2: add.update({x.id: n for x in n.a})
        for n in order:
            if not (n.id in add and tap(n)): continue
            a = add[n.id]; o = a.a[0] if a.a[1] is n else a.a[1]
            if not (tap(o) and a.a[0] is n and S.at[a.id] is S.at[n.id] is S.at[o.id]): continue      # the first addition of a sum
            T = [n, o]; P = [a]
            while rd[a.id] == 1 and a.id in add:
                b = add[a.id]; x = b.a[0] if b.a[1] is a else b.a[1]
                if not tap(x) or S.at[b.id] is not S.at[a.id] or S.at[x.id] is not S.at[a.id]: break
                T.append(x); P.append(b); a = b
            if len(T) < TAPS: continue
            g = (len(T) + 1) // 2 if len(T) <= 18 else 8
            for i in range(g, len(T), g):
                z = S.node('op', 'float', 'select(0.0, $0, $0 > 100.0)', [P[i - 2]]); z.pos = P[i - 2].pos; S.live.add(z.id); S.at[z.id] = S.at[n.id]; new[P[i - 2].id].append(z)
                for t in T[i:i + g]:
                    m = re.search(r'select\(\$(\d+), float2\(0\.0\), isnan\(\$\1\)\)', t.t)
                    if not m: continue
                    c = t.a[int(m[1])]; k = S.node('op', 'float2', '$0 + $1', [c, z]); k.pos = t.pos; S.live.add(k.id); S.at[k.id] = S.at[t.id]; new[P[i - 2].id].append(k); t.a = [k if j == int(m[1]) else x for j, x in enumerate(t.a)]
        return [y for n in order for y in [n] + new[n.id]]
    # ------------------------------------------------------------ order inside the regions
    def w(S, n):
        if n.id in S.uni or n.k in ('const', 'undef'): return 0
        return S.wid.get(n.id, WID.get(n.ty, 1))
    def items(S):
        """The items of each region (values, branches, loops, effects) and, for each item, the values it reads from outside and the values it makes."""
        S.it = collections.defaultdict(list); S.wid = {}; comp = collections.defaultdict(set)
        for n in S.order:
            if n.k in ('op', 'pin') : S.it[S.at[n.id].id].append(n)
            for x in n.a:
                if n.k in ('op', 'pin') and x.ty[-1:] in '234' and x.ty[:1] in 'fuih':
                    m = set(re.findall(r'\$%d\.([xyzw]+)' % [y.id for y in n.a].index(x.id), n.t)); comp[x.id] |= set(''.join(m)) if m and len(re.findall(r'\$%d(?!\d)' % [y.id for y in n.a].index(x.id), n.t)) == len(re.findall(r'\$%d\.[xyzw]+' % [y.id for y in n.a].index(x.id), n.t)) else set('xyzw'[:int(x.ty[-1])])
                elif x.ty[-1:] in '234' and x.ty[:1] in 'fuih': comp[x.id] |= set('xyzw'[:int(x.ty[-1])])
        for i, c in comp.items(): S.wid[i] = len(c)
        for q in S.ifs:
            if q.used: S.it[q.par.id].append(q)
        for l in S.loops:
            if l.used: S.it[l.par.id].append(l)
        for e in S.eff: S.it[e.reg.id].append(e)
        S.uses = {}; S.inr = {}; S.endv = collections.defaultdict(set)
        for l in S.loops:
            if not l.used: continue
            for k, (r, _) in enumerate(l.exits): S.endv[r.id] |= {p.a[k] for p in l.xph if p.id in S.live and p.a[k].k not in ('const', 'undef')}
            S.endv[l.tail.id] |= {p.a[1] for p in l.lph.values() if p.id in S.live and p.a[1].k not in ('const', 'undef')}
        def U(o):
            """values an item reads from outside itself, values it makes"""
            k = id(o)
            if k in S.uses: return S.uses[k]
            if isinstance(o, Node): r = (set(x for x in o.a if x.k not in ('const', 'undef')), {o} if o.k != 'eff' else set())
            else:
                rd = set(); wr = set()
                for r in ((o.th, o.el) if isinstance(o, If) else (o.body,)):
                    rd |= S.endv[r.id]
                    for x in S.it[r.id]: a, b = U(x); rd |= a; wr |= b
                if isinstance(o, If):
                    ph = [p for p in o.phis if p.id in S.live]; rd |= {x for p in ph for x in p.a if x.k not in ('const', 'undef')} | ({o.c} if o.c.k != 'const' else set()); out = set(ph)
                else:
                    lp = [p for p in o.lph.values() if p.id in S.live]; rd |= {p.a[1] for p in lp if p.a[1].k not in ('const', 'undef')}; wr |= set(lp); xp = [p for p in o.xph if p.id in S.live]; rd |= {x for p in xp for x in p.a if x.k not in ('const', 'undef')}; out = set(xp); S.inr[k] = rd - wr; rd |= {p.a[0] for p in lp if p.a[0].k not in ('const', 'undef')}
                r = (rd - wr, out)
            S.uses[k] = r; return r
        S.U = U
    def loopy(S, o): return isinstance(o, Loop) or isinstance(o, If) and any(S.loopy(x) for r in (o.th, o.el) for x in S.it[r.id])
    def cut(S, I, D, out):
        """which items go before and which after each loop of a region, so that the fewest registers are alive across it"""
        K = [i for i, o in enumerate(I) if S.loopy(o)]
        if not K: return
        n = len(I); m = len(K); KS = set(K); G = Flow(); s, t = G.node(), G.node(); V = [[G.node() for _ in range(n)] for _ in range(m)]; rd = collections.defaultdict(list)
        for i, o in enumerate(I):
            for x in S.U(o)[0]: rd[x.id].append(i)
        for q, kk in enumerate(K):
            for u in range(n):
                if u in KS: G.edge(s, V[q][u], INF) if u < kk else G.edge(V[q][u], t, INF) if u > kk else None
                elif I[u] in S.barr: G.edge(s, V[q][u], INF) if I[u].pos < I[kk].pos else G.edge(V[q][u], t, INF)
                else: G.edge(V[q][u], t, 1)
                for v in D[u]: G.edge(V[q][u], V[q][v], INF)
                if kk in D[u]: G.edge(V[q][u], t, INF)
            for v in D[kk]: G.edge(s, V[q][v], INF)
            inl = S.inr[id(I[kk])] if isinstance(I[kk], Loop) else S.U(I[kk])[0]
            for i, o in enumerate(I):
                if i == kk: continue
                for x in S.U(o)[1]:
                    if not S.w(x) or x in inl: continue
                    z = G.node(); G.edge(V[q][i], z, int(S.w(x) * 1000))
                    for r in rd[x.id]: G.edge(z, V[q][r], INF)
                    if x in out: G.edge(z, t, INF)
            if q:
                for u in range(n):
                    if u not in KS: G.edge(V[q - 1][u], V[q][u], INF)
        f, lev = G.run(s, t)
        if f >= INF: return
        for u in range(n):
            if u in KS: continue
            for q, kk in enumerate(K): (D[kk] if lev[V[q][u]] >= 0 else D[u]).add(u if lev[V[q][u]] >= 0 else kk)
    def sched(S, r, out):
        """order of region r's items; out = values read after it"""
        I = sorted(S.it[r.id], key=lambda o: o.pos); n = len(I)
        if not n: return []
        mk = {}; D = [set() for _ in I]; S.barr = {o for o in I if isinstance(o, Node) and o.k == 'eff' or isinstance(o, (If, Loop)) and o.eff}
        for i, o in enumerate(I):
            for x in S.U(o)[1]: mk[x.id] = i
        last = None; need = set()
        for i, o in enumerate(I): D[i] |= {mk[x.id] for x in S.U(o)[0] if x.id in mk and mk[x.id] != i}
        for i, o in enumerate(I):
            if o in S.barr:
                if last is not None: D[i].add(last)
                last = i; q = [i]      # everything this barrier needs stands before it, also a value that its own side made first
                while q:
                    for j in D[q.pop()]:
                        if j not in need: need.add(j); q.append(j)
            elif last is not None and i not in need: D[i].add(last)
        # an item that was before a barrier may not be needed before it, but the barrier's inputs are
        S.cut(I, D, out)
        best = None
        for mode in (0, 1, 2):
            P, pk = S.greedy(I, D, out, mode)
            if P is not None and (best is None or pk < best[1]): best = (P, pk)
        if best is None: raise Un('cycle')
        return [I[i] for i in best[0]]
    def greedy(S, I, D, out, mode):
        """An order of the items I (item i stands after the items in D[i]) built from the last to the first, with few values alive; returns the order and its peak of live registers."""
        n = len(I); users = [set() for _ in I]
        for i in range(n):
            for j in D[i]: users[j].add(i)
        left = [len(u) for u in users]; ready = {i for i in range(n) if not left[i]}; live = {x.id for x in out}; cur = sum(S.w(x) for x in out); pk = cur; res = []; stamp = {}; W = [[(x.id, S.w(x)) for x in S.U(o)[0]] for o in I]; M = [[(x.id, S.w(x)) for x in S.U(o)[1]] for o in I]
        while ready:
            b = None
            for i in ready:
                fr = sum(w for x, w in M[i] if x in live); nw = sum(w for x, w in W[i] if x not in live)
                key = (nw - fr, -stamp.get(i, -1), -I[i].pos) if mode == 0 else (nw - fr > 0, -stamp.get(i, -1), nw - fr, -I[i].pos) if mode == 1 else (-I[i].pos,)
                if b is None or key < b[0]: b = (key, i, fr, nw)
            _, i, fr, nw = b; ready.discard(i); res.append(i); pk = max(pk, cur + nw)
            for x, w in M[i]: live.discard(x)
            for x, w in W[i]: live.add(x)
            cur += nw - fr; pk = max(pk, cur)
            for j in D[i]:
                left[j] -= 1; stamp[j] = len(res)
                if not left[j]: ready.add(j)
        return (res[::-1], pk) if len(res) == n else (None, 0)
    # ------------------------------------------------------------ graph -> text
    def text(S):
        """The shader text: its head, then each region in order with its branches and loops, then its end."""
        S.place(); S.items(); out = []; S.npin = 0; S.fresh = 0
        def name(n):
            if n is S.undef: return None
            if n.k == 'const': return f'({n.t})' if n.t.startswith('-') else n.t
            return S.nmap.get(n.id) or {'phi': 'p', 'lphi': 'q', 'xphi': 'x'}.get(n.k, 'v') + str(n.id)
        def fmt(n): return re.sub(r'\$(\d+)', lambda m: name(n.a[int(m[1])]) or '0', n.t)
        S.nmap = {}
        S.pst = []
        def pin(o, aft, made, pad):
            """values that only cross the loop travel as variables that the loop could change"""
            rd = S.inr[id(o)] if isinstance(o, Loop) else S.U(o)[0]; ren = []; had = {x.id for x, _ in S.pst}
            for x in sorted((x for x in aft if x not in made and x not in rd and x.id not in had and S.w(x) and re.fullmatch(r'(?:float|int|uint)[234]?', x.ty)), key=lambda x: x.id):
                S.npin += 1; out.append(f'{pad}{x.ty} z{S.npin} = {name(x)};'); ren.append((x, f'z{S.npin}'))
            return ren
        def region(r, liveout, ind):
            liveout = liveout | S.endv[r.id]; order = S.sched(r, liveout); after = [None] * len(order); lv = set(liveout)
            for i in range(len(order) - 1, -1, -1):
                after[i] = set(lv); a, b = S.U(order[i]); lv = (lv - b) | a
            for i, o in enumerate(order):
                pad = '    ' * ind
                if isinstance(o, Node):
                    if o.k != 'eff': out.append(f'{pad}{o.ty} {name(o)} = {fmt(o)};')
                    elif o.t == 'discard': out.append(pad + 'discard_fragment();')
                    else:
                        for k, v in zip(o.r[0], o.a):
                            if v is not S.undef: out.append(f'{pad}{k} = {name(v)};')
                        out.extend(pad + p for p in o.r[1]); out.append(pad + 'return out;')
                elif isinstance(o, If):
                    ph = [p for p in o.phis if p.id in S.live]; thru = after[i] - set(ph); ren = pin(o, after[i], set(ph), pad) if S.loopy(o) else []; S.pst += ren; keep = dict(S.nmap)
                    for p in ph: out.append(f'{pad}{p.ty} {name(p)};')
                    c = name(o.c); out.append(f'{pad}if ({c})'); out.append(pad + '{'); a = len(out); region(o.th, thru | {p.a[0] for p in ph if p.a[0].k not in ('const', 'undef')}, ind + 1)
                    out.extend(f'{pad}    {name(p)} = {name(p.a[0])};' for p in ph if p.a[0] is not S.undef); S.end(o.th, out, pad + '    ', name); n1 = len(out) - a
                    out.append(pad + '}'); S.nmap = dict(keep); out.append(pad + 'else'); out.append(pad + '{'); b = len(out); region(o.el, thru | {p.a[1] for p in ph if p.a[1].k not in ('const', 'undef')}, ind + 1)
                    out.extend(f'{pad}    {name(p)} = {name(p.a[1])};' for p in ph if p.a[1] is not S.undef); S.end(o.el, out, pad + '    ', name); n2 = len(out) - b; out.append(pad + '}')
                    if not n2: del out[b - 2:]
                    elif not n1: out[a - 2:b] = [f'{pad}if (!{c})', pad + '{']
                    S.nmap = keep; S.pst = S.pst[:len(S.pst) - len(ren)]
                    for x, z in ren: S.nmap[x.id] = z
                else:
                    lp = [p for p in o.lph.values() if p.id in S.live]; xp = [p for p in o.xph if p.id in S.live]
                    for p in lp: out.append(f'{pad}{p.ty} {name(p)}' + (f' = {name(p.a[0])};' if p.a[0] is not S.undef else ';'))
                    for p in xp: out.append(f'{pad}{p.ty} {name(p)};')
                    ren = pin(o, after[i], set(xp), pad); S.pst += ren; k = f'dm_pt{o.body.id}'; keep = dict(S.nmap)
                    if S.pst: out.append(f'{pad}uint {k} = 0u;')
                    out.extend([pad + 'do', pad + '{'])
                    if S.pst: out.append(f'{pad}    if (++{k} == 4099u) {{ ' + ' '.join(f'{z} = {x.ty}(0);' for x, z in S.pst) + ' }')
                    lo = {x for p in lp for x in p.a[1:] if x.k not in ('const', 'undef')} | {x for p in xp for x in p.a if x.k not in ('const', 'undef')} | S.inr[id(o)] | (after[i] - set(xp))
                    region(o.body, lo, ind + 1); S.end(o.body, out, pad + '    ', name); out.append(pad + '} while (true);'); S.nmap = keep; S.pst = S.pst[:len(S.pst) - len(ren)]
                    for x, z in ren: S.nmap[x.id] = z
        region(S.root, set(), 1)
        return '\n'.join(S.L[:S.F + 2] + ['    ' + S.head] + out + S.L[S.E:])
    def end(S, r, out, pad, name):
        """the end of a region: a way out of a loop, or the values of the next turn"""
        for l in S.loops:
            if not l.used: continue
            for k, (x, _) in enumerate(l.exits):
                if x is r:
                    out.extend(f'{pad}{name(p)} = {name(p.a[k])};' for p in l.xph if p.id in S.live and p.a[k] is not S.undef); out.append(pad + 'break;')
            if l.tail is r:
                lp = [p for p in l.lph.values() if p.id in S.live and p.a[1] is not p and p.a[1] is not S.undef]; tmp = []
                for p in lp:
                    v = name(p.a[1])
                    if p.a[1].k == 'lphi' and p.a[1].r is l: S.fresh += 1; out.append(f'{pad}{p.ty} y{S.fresh} = {v};'); v = f'y{S.fresh}'
                    tmp.append(f'{pad}{name(p)} = {v};')
                out.extend(tmp)
def rewrite(t, facts=None, c1=b'', sums=False, narrow=False):
    """Text t with fewer values alive; the result depends on the arguments only."""
    blocks.BRK[0] = 0
    return MC(t, facts, c1, sums, narrow).text()
