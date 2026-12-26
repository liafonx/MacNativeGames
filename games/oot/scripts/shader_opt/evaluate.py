"""Value of a small integer or bool expression of a shader text for given operands.

A value is (type, 32-bit pattern or bool). The rewrite uses this to test a branch condition against every value that a
table entry can hold; an expression with any operation outside the table below raises Bad, and the caller then keeps
the branch as it is. Integer arithmetic wraps at 32 bits as the shader does, and float values are only compared, so the
result is the value the shader computes."""
import re, struct
TOK = re.compile(r'\s*(as_type<\w+>|\(\*spvDescriptorSet0\.fp_c1\)\._m0|0[xX][0-9a-fA-F]+[uU]?|\d+\.\d*(?:[eE][-+]?\d+)?|\d+[uU]?|\$\d+|[A-Za-z_]\w*(?:::\w+)?|<<|>>|<=|>=|==|!=|&&|\|\||[-+*/%&|^~!<>?:()\[\],])')
class Bad(Exception): """The expression has a form that this evaluator does not know."""
M = 0xffffffff
def s32(x): return x - (1 << 32) if x & 0x80000000 else x
def fl(x): return struct.unpack('<f', struct.pack('<I', x))[0]
def fb(x): return struct.unpack('<I', struct.pack('<f', x))[0]
class P:
    """Recursive-descent parser that evaluates while it parses; $n in the text stands for operand n."""
    def __init__(s, t, ops, c1): s.k = []; t = t.strip(); s.ops = ops; s.c1 = c1; s.i = 0; s.tok(t)
    def tok(s, t):
        i = 0
        while i < len(t):
            m = TOK.match(t, i)
            if not m: raise Bad(t[i:i + 20])
            s.k.append(m[1]); i = m.end()
            while i < len(t) and t[i].isspace(): i += 1
    def pk(s): return s.k[s.i] if s.i < len(s.k) else None
    def nx(s): s.i += 1; return s.k[s.i - 1]
    def eat(s, x):
        if s.pk() != x: raise Bad(f'{x} expected, {s.pk()}')
        s.i += 1
    def tern(s):
        c = s.bin(0)
        if s.pk() == '?': s.nx(); a = s.tern(); s.eat(':'); b = s.tern(); return a if s.b(c) else b
        return c
    @staticmethod
    def b(v): return bool(v[1]) if v[0] != 'float' else fl(v[1]) != 0
    L = [['||'], ['&&'], ['|'], ['^'], ['&'], ['==', '!='], ['<', '>', '<=', '>='], ['<<', '>>'], ['+', '-'], ['*', '/', '%']]
    def bin(s, l):
        if l == len(s.L): return s.un()
        a = s.bin(l + 1)
        while s.pk() in s.L[l]:
            o = s.nx(); b = s.bin(l + 1); a = s.ap(o, a, b)
        return a
    def ap(s, o, a, b):
        if o == '||': return ('bool', s.b(a) or s.b(b))
        if o == '&&': return ('bool', s.b(a) and s.b(b))
        if o in ('<<', '>>'):
            n = int(b[1]) & 31
            if a[0] not in ('int', 'uint'): raise Bad(o)
            return (a[0], (a[1] << n) & M if o == '<<' else ((s32(a[1]) >> n) & M if a[0] == 'int' else a[1] >> n))
        if 'float' in (a[0], b[0]):
            x, y = [fl(v[1]) if v[0] == 'float' else float(s32(v[1]) if v[0] == 'int' else v[1]) for v in (a, b)]
            if o in ('==', '!=', '<', '>', '<=', '>='): return ('bool', {'==': x == y, '!=': x != y, '<': x < y, '>': x > y, '<=': x <= y, '>=': x >= y}[o])
            raise Bad('float ' + o)
        if a[0] == b[0] == 'bool' and o in ('==', '!='): return ('bool', (a[1] == b[1]) == (o == '=='))
        ty = 'uint' if 'uint' in (a[0], b[0]) else 'int'; x, y = [int(v[1]) & M for v in (a, b)]
        if ty == 'int': x, y = s32(x), s32(y)
        if o in ('==', '!=', '<', '>', '<=', '>='): return ('bool', {'==': x == y, '!=': x != y, '<': x < y, '>': x > y, '<=': x <= y, '>=': x >= y}[o])
        if o in '/%': raise Bad(o)
        return (ty, {'+': x + y, '-': x - y, '*': x * y, '&': x & y, '|': x | y, '^': x ^ y}[o] & M)
    def un(s):
        t = s.pk()
        if t == '!': s.nx(); return ('bool', not s.b(s.un()))
        if t == '-':
            s.nx(); v = s.un(); return ('float', v[1] ^ 0x80000000) if v[0] == 'float' else (v[0], -v[1] & M)
        if t == '~': s.nx(); v = s.un(); return (v[0], ~v[1] & M)
        return s.pr()
    def pr(s):
        t = s.nx()
        if t is None: raise Bad('end')
        if t == '(': v = s.tern(); s.eat(')'); return v
        if t[0] == '$':
            v = s.ops[int(t[1:])]
            if v is None: raise Bad('operand')
            return v
        if t in ('true', 'false'): return ('bool', t == 'true')
        if t[0].isdigit():
            if '.' in t: return ('float', fb(float(t)))
            return ('uint', int(t[:-1], 0) & M) if t[-1] in 'uU' else ('int', int(t, 0) & M)
        if t == '(*spvDescriptorSet0.fp_c1)._m0':
            s.eat('['); a = s.tern(); s.eat(']'); s.eat('['); b = s.tern(); s.eat(']'); o = int(a[1]) * 16 + int(b[1]) * 4
            return ('float', int.from_bytes(s.c1[o:o + 4].ljust(4, b'\0'), 'little'))
        if s.pk() == '(':
            s.nx(); A = [s.tern()]
            while s.pk() == ',': s.nx(); A.append(s.tern())
            s.eat(')')
            if t.startswith('as_type<'):
                if A[0][0] == 'bool': raise Bad('bool bits')
                return (t[8:-1], A[0][1])
            if t in ('int', 'uint') and A[0][0] in ('int', 'uint', 'bool'): return (t, int(A[0][1]) & M)
            if t == 'bool': return ('bool', s.b(A[0]))
            if t in ('min', 'max') and A[0][0] in ('int', 'uint') and A[1][0] in ('int', 'uint'):
                f = s32 if A[0][0] == 'int' else int; return (A[0][0], (min if t == 'min' else max)(f(A[0][1]), f(A[1][1])) & M)
            if t == 'clamp': f = s32 if A[0][0] == 'int' else int; return (A[0][0], min(max(f(A[0][1]), f(A[1][1])), f(A[2][1])) & M)
            if t == 'extract_bits' and A[0][0] == 'uint': return ('uint', (A[0][1] >> A[1][1]) & ((1 << A[2][1]) - 1))
            if t == 'isnan' and A[0][0] == 'float': x = fl(A[0][1]); return ('bool', x != x)
            if t == 'float' and A[0][0] in ('int', 'uint'): return ('float', fb(float(s32(A[0][1]) if A[0][0] == 'int' else A[0][1])))
        raise Bad(t)
def ev(t, ops, c1=b''):
    """Value of text t with operands ops; c1 is the bytes of constant buffer 1 that the text may read."""
    p = P(t, ops, c1); v = p.tern()
    if p.i != len(p.k): raise Bad('rest')
    return v
