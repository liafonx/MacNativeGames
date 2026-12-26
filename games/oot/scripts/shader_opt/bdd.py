"""Binary decision diagrams over numbered atoms (0 = false, 1 = true).

The rewrite asks whether a value is read on any path of the shader. A diagram answers that exactly for a condition built
of branch tests, and two conditions are equal when they are the same node."""
class Big(Exception): """The diagram has more nodes than the limit."""
class BDD:
    """Reduced ordered diagram with a shared node table (mk) and the operations ite, And, Or, Not."""
    def __init__(s, lim=400000): s.v = [1 << 60, 1 << 60]; s.lo = [0, 1]; s.hi = [0, 1]; s.u = {}; s.m = {}; s.lim = lim
    def mk(s, v, lo, hi):
        if lo == hi: return lo
        k = (v, lo, hi); n = s.u.get(k)
        if n is None:
            n = s.u[k] = len(s.v); s.v.append(v); s.lo.append(lo); s.hi.append(hi)
            if n > s.lim: raise Big()
        return n
    def var(s, v): return s.mk(v, 0, 1)
    def ite(s, f, g, h):
        if f == 1: return g
        if f == 0: return h
        if g == h: return g
        if g == 1 and h == 0: return f
        k = (f, g, h); r = s.m.get(k)
        if r is None:
            v = min(s.v[f], s.v[g], s.v[h]); c = lambda n, b: (s.hi[n] if b else s.lo[n]) if s.v[n] == v else n
            r = s.m[k] = s.mk(v, s.ite(c(f, 0), c(g, 0), c(h, 0)), s.ite(c(f, 1), c(g, 1), c(h, 1)))
        return r
    def And(s, a, b): return s.ite(a, b, 0)
    def Or(s, a, b): return s.ite(a, 1, b)
    def Not(s, a): return s.ite(a, 0, 1)
