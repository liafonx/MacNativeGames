"""What the code after a loop makes of the loop's results by sums and products, written as P + Q * result.

The shading after a lamp loop scales each light sum by a few factors and adds a few terms, step by step, and each factor
and term lives across the loop. In the form P + Q * result, P and Q can stand before the loop, and only they live across it.
This changes the order of sums and products, so it is for texts that compile with relaxed math, where the compiler changes
that order too. A merge of two paths has the form only when both paths use the same results: a result that one path
ignores stays ignored, also when it is infinite or not a number."""
import re

# An operand: a value $n, a number, a word of a uniform buffer or an input of the shader, with an optional sign.
_X = (r'\(?-?(?:\$\d+|\d+\.?\d*(?:e[-+]?\d+)?|\(\*spvDescriptorSet0\.fp_c\d+\)\._m0\[\d+\]\.[xyzw]|in\.\w+(?:\.[xyzw])?)\)?')
SUM = re.compile(rf'({_X}) ([-+*]) ({_X})')
FMA = re.compile(rf'fma\(({_X}), ({_X}), ({_X})\)')
NEG = re.compile(r'-\$0')
CONST = None   # the key of P in a form; every other key is a result, its value the factor Q


class Forms:
    """The forms of the values of graph g (rewrite.MC) that stand outside all loops."""

    def __init__(self, g):
        self.g = g
        self.one = g.const('float', '1.0')
        self.zero = g.const('float', '0.0')
        # The blocks with a loop, in the order in which they end: each loop, and each branch with loops inside, whose merges
        # are results as well (a scene without lamps goes round the loop).
        ends, inner = {}, {}
        for l in g.loops:
            if l.used and not l.par.ld:
                ends[l], r = (l.pos, -l.par.dep), l.par
                while r.own is not None:
                    ends[r.own] = max(ends.get(r.own, (0, 0)), (l.pos, -r.own.par.dep))
                    inner[r.own] = min(inner.get(r.own, l), l, key=lambda x: x.pos)
                    r = r.own.par
        self.place = {b: i for i, b in enumerate(sorted(ends, key=ends.get), 1)}
        self.first = {q: self.place[l] for q, l in inner.items()}   # the first loop inside a branch
        self.lasts = {}
        self.forms = {}
        self.steps = {}

    def last(self, n):
        """The place of the last block whose results n depends on, 0 for none."""
        r = self.lasts.get(n.id)
        if r is None:
            if n.k == 'xphi':
                r = self.place[n.r]
            else:
                r = max((self.last(x) for x in (*n.a, *((n.r.c,) if n.k == 'phi' else ()))), default=0)
                if n.k == 'phi' and r >= self.first.get(n.r, r + 1):
                    r = self.place[n.r]
            self.lasts[n.id] = r
        return r

    def result(self, n):
        """Is n a result of a block, not a value made of one?"""
        return n.k in ('phi', 'xphi') and self.last(n) == self.place.get(n.r)

    def make(self, text, *values):
        """The node for text, {} standing for each value in turn."""
        a = list(dict.fromkeys(values))
        return self.g.mk('float', text.format(*(f'${a.index(x)}' for x in values)), a, None)

    def negative(self, x):
        return self.g.const('float', '-1.0') if x is self.one else self.make('-{}', x)

    def operand(self, n, text):
        """The node for one operand text of n."""
        minus, text = re.fullmatch(r'\(?(-?)(.*?)\)?', text).groups() if text.startswith(('-', '(-')) else ('', text)
        if text[0] == '$':
            x = n.a[int(text[1:])]
        elif text[0].isdigit():
            return self.g.const('float', minus + text)
        else:
            x = self.g.mk('float', text, [], None)
        return self.make('-{}', x) if minus else x

    def part(self, x, loop):
        """The form of x over the results of the loop; a value that does not depend on it is a P. None: no such form."""
        return self.form(x) if self.last(x) == loop else {CONST: x}

    def product(self, a, b, c, loop):
        """The form of a * b, or of a * b + c."""
        if self.last(b) == loop:
            a, b = b, a
        fa, fc = self.part(a, loop), self.part(c, loop) if c else {}
        if self.last(b) == loop or fa is None or fc is None:
            return None
        f = {}
        for k in {**fa, **fc}:
            if k not in fa:
                f[k] = fc[k]
            elif k not in fc:
                f[k] = b if fa[k] is self.one else self.make('{} * {}', fa[k], b)
            else:
                f[k] = self.make('{} + {}', b, fc[k]) if fa[k] is self.one else self.make('fma({}, {}, {})', fa[k], b, fc[k])
        return f

    def total(self, a, b, sign, loop):
        """The form of a + b or a - b."""
        fa, fb = self.part(a, loop), self.part(b, loop)
        if fa is None or fb is None:
            return None
        return {k: fa[k] if k not in fb
                else self.make('{} %s {}' % sign, fa[k], fb[k]) if k in fa
                else fb[k] if sign == '+' else self.negative(fb[k]) for k in {**fa, **fb}}

    def merge(self, n, loop):
        """The form of a merge, when both of its paths use the same results."""
        g = self.g
        if self.last(n.r.c) == loop:
            return None
        sides = [None if x is g.undef else self.part(x, loop) for x in n.a]
        if any(f is None and x is not g.undef for f, x in zip(sides, n.a)):
            return None
        keys = [set(f) - {CONST} for f in sides if f is not None]
        if any(k != keys[0] for k in keys):
            return None
        order = dict.fromkeys(k for f in sides if f is not None for k in f)
        return {k: g.phi(n.r, *(g.undef if f is None else f.get(k, self.zero) for f in sides), 'float') for k in order}

    def form(self, n):
        """{CONST: P, result: Q, ...} over the results of the last block that n depends on, or None."""
        if n.id in self.forms:
            return self.forms[n.id]
        if self.g.early(n).ld:   # inside a loop
            self.forms[n.id] = None
            return None
        loop, f = self.last(n), None
        if n.ty == 'float' and loop:
            if self.result(n):
                f = {n: self.one}
            elif n.k == 'phi':
                f = self.merge(n, loop)
            elif n.k == 'op' and all(x.ty == 'float' for x in n.a):
                if m := SUM.fullmatch(n.t):
                    a, b = self.operand(n, m[1]), self.operand(n, m[3])
                    f = self.product(a, b, None, loop) if m[2] == '*' else self.total(a, b, m[2], loop)
                elif m := FMA.fullmatch(n.t):
                    f = self.product(*(self.operand(n, x) for x in m.groups()), loop)
                elif NEG.fullmatch(n.t):
                    f = self.part(n.a[0], loop)
                    f = f and {k: self.negative(q) for k, q in f.items()}
        self.forms[n.id] = f
        self.steps[n.id] = 0 if self.result(n) else 1 + max((self.steps.get(x.id, 0) for x in n.a if self.last(x) == loop), default=0)
        return f

    def value(self, n):
        """The node that computes n from its form."""
        f = self.form(n)
        v = f.get(CONST)
        for k in sorted((k for k in f if k is not CONST), key=lambda k: k.id):
            if v is None:
                v = k if f[k] is self.one else self.make('{} * {}', f[k], k)
            else:
                v = self.make('{} + {}', v, k) if f[k] is self.one else self.make('fma({}, {}, {})', f[k], k, v)
        return v


def rewrite(g):
    """Gives each value of graph g that code outside its form reads, two or more steps after the loop, the form P + Q * result.
    True when the graph changed."""
    if not g.loops:
        return False
    g.ear = {}
    g.mark()
    order = g.topo()
    s = Forms(g)

    def positioned(n, make):   # new nodes stand where n stands
        first = len(g.N)
        r = make(n)
        for x in g.N[first:]:
            x.pos = n.pos
        return r
    for n in order:
        positioned(n, s.form)
    read = {}
    for n in order:
        for x in n.a:
            if s.forms.get(x.id) and s.steps[x.id] > 1 and not (s.forms.get(n.id) and s.last(n) == s.last(x)):
                read[x.id] = x
    for e in g.eff:
        read.update((x.id, x) for x in e.a if s.forms.get(x.id) and s.steps[x.id] > 1)
    to = {i: v for i, x in read.items() if (v := positioned(x, s.value)) is not x}
    return g.simplify(order, False, to)
