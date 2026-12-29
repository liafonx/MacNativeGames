"""The body of a pixel shader as a tree of statements, and the exact rewrites of that tree before it becomes a graph.

A tree is a list of ('s', statement), ('if', condition, then list, else list) and ('do', body list, line) items. A
`break` inside nested branches becomes one flag that leaves the loop at its end, so every loop body has one way out that
the graph builder can follow; a statement that follows a branch with a way out goes into the paths that stay, so it runs
on the same paths as before."""
import re
NAME = re.compile(r'(?<![\w.])(?:_[0-9]\w*|lf\d+|pin_\d+)\b(?!\()')   # a value name of the translator's text
SPREAD = 400   # largest size of the common end that spread() copies into the arms of a branch
class Un(Exception): """The text has a form that the rewrite does not handle."""
def close(L, i):
    """Index of the line that closes the brace block that line i opens."""
    d = 0
    while True:
        d += L[i].count('{') - L[i].count('}')
        if d == 0: return i
        i += 1
def ast(L, a, b):
    """Statement tree of lines a..b (exclusive). A form other than if, do-while(true) and plain statements raises Un."""
    out = []; i = a
    while i < b:
        s = L[i].strip()
        if not s: i += 1; continue
        if s == 'do':
            e = close(L, i + 1); m = re.match(r'\} while \((.*)\);$', L[e].strip()); body = ast(L, i + 2, e)
            if m[1] != 'true': body.append(('if', '!' + m[1] if re.fullmatch(r'\w+', m[1]) else f'!({m[1]})', [('s', 'break;')], []))
            out.append(('do', spread(norm(body), SPREAD), i)); i = e + 1; continue
        m = re.match(r'if \((.*)\)$', s)
        if m and L[i + 1].strip() == '{':
            e1 = close(L, i + 1); k = e1 + 1; el = []; th = ast(L, i + 2, e1); nx = k
            while k < b and not L[k].strip(): k += 1
            if k < b and L[k].strip() == 'else': e2 = close(L, k + 1); el = ast(L, k + 2, e2); nx = e2 + 1
            q = re.match(r'(_\w+) = true;$', out[-1][1]) if out and out[-1][0] == 's' else None
            if q and q[1] == m[1] and not el: out += th
            else: out.append(('if', m[1], th, el))
            i = nx; continue
        if s.startswith(('else', 'for', 'while', 'switch', '{')) or 'spvUnsafeArray' in s: raise Un('form ' + s[:40])
        out.append(('s', s)); i += 1
    return out
def hasb(T):
    """Does the list hold a break at any depth of its branches?"""
    return any(n == ('s', 'break;') or n[0] == 'if' and (hasb(n[2]) or hasb(n[3])) for n in T)
BRK = [0]   # number of the last break flag; rewrite() sets it to 0 so that the same text always gets the same names
def flagged(T, f):
    """the body with one flag for all ways out: what follows a way out goes into the paths that stay"""
    for i, n in enumerate(T):
        if n == ('s', 'break;'): return T[:i] + [('s', f'{f} = true;')]
        if n[0] == 'if' and hasb([n]): return T[:i] + [('if', n[1], flagged(n[2] + T[i + 1:], f), flagged(n[3] + T[i + 1:], f))]
    return T
def norm(T):
    """The list with each way out of the loop in tail position, or with one flag for them all when they cannot be moved there."""
    for i, n in enumerate(T):
        if n == ('s', 'break;'): return T[:i + 1]
        if n[0] == 'if' and hasb([n]):
            a, b = n[2], n[3]
            if a and a[-1] == ('s', 'break;') and not hasb(a[:-1]) and not (hasb(b) and T[i + 1:]): return T[:i] + [('if', n[1], a, norm(b + T[i + 1:]))]
            if b and b[-1] == ('s', 'break;') and not hasb(b[:-1]) and not hasb(a): return T[:i] + [('if', f'!({n[1]})', b, norm(a + T[i + 1:]))]
            if size(T[i + 1:]) > 120: raise Un('nested break')
            BRK[0] += 1; f = f'_9b{BRK[0]}'; return [('s', f'bool {f} = false;')] + flagged(T, f) + [('if', f, [('s', 'break;')], [])]
    return T
def drop_break(T, tail):
    """the body of the turn that is written out before the loop: a break leaves it, the last path goes on with `tail`"""
    if T and T[-1] == ('s', 'break;'): return T[:-1]
    if T and T[-1][0] == 'if' and hasb([T[-1]]): n = T[-1]; return T[:-1] + [('if', n[1], drop_break(n[2], tail), drop_break(n[3], tail))]
    return T + tail
def assigned(T, out=None):
    """Names of the values and outputs that the list assigns."""
    out = set() if out is None else out
    for n in T:
        if n[0] == 's':
            m = re.match(r'(_[0-9]\w*|lf\d+|out\.[\w.]+)(?:\.\w+)? = ', n[1])
            if m: out.add(m[1])
        elif n[0] == 'if': assigned(n[2], out); assigned(n[3], out)
        else: assigned(n[1], out)
    return out
def names(T, rd, wr):
    """Adds the value names that the list reads to rd and those it writes to wr; returns both."""
    for n in T:
        if n[0] == 's':
            m = re.match(r'(?:\w+ )?(_[0-9]\w*|lf\d+)(?:\.\w+)? = (.*);$', n[1])
            if m: wr.add(m[1]); rd.update(NAME.findall(m[2]))
            else: rd.update(NAME.findall(n[1]))
        elif n[0] == 'if': rd.update(NAME.findall(n[1])); names(n[2], rd, wr); names(n[3], rd, wr)
        else: names(n[1], rd, wr)
    return rd, wr
def size(T):
    """Number of statements of the list (a loop counts as 1000: nothing is copied into it)."""
    return sum(1 if n[0] == 's' else size(n[2]) + size(n[3]) if n[0] == 'if' else 1000 for n in T)
def push(T, R):
    """statement list T with R at the end of each path: what follows the last large branch goes into its arms"""
    i = next((i for i in range(len(T) - 1, -1, -1) if T[i][0] == 'if' and (size([T[i]]) > 60 or i == len(T) - 1)), None)
    if i is None: return T + R
    n = T[i]; q = T[i + 1:] + R; return T[:i] + [('if', n[1], push(n[2], q), push(n[3], q))]
def spread(body, lim):
    """[start, type branch, common end, way out] -> [start, counter, type branch with the common end in each arm, way out]"""
    if not body or body[-1][0] != 'if' or not hasb([body[-1]]): return body
    big = [i for i, n in enumerate(body[:-1]) if n[0] == 'if' and size([n]) > 250 or n[0] == 'if' and re.search(r'fp_s\d', str(n[2:])) and size([n]) > 100]
    if not big: return body
    i = big[0]; rest = body[i + 1:-1]; out = body[-1]
    if not rest or size(rest) > lim: return body
    sl = []; oth = []
    wr1 = names([body[i]], set(), set())[1]
    exitneed = set(NAME.findall(out[1]))
    for n in reversed(rest):
        w = names([n], set(), set())[1]
        if n[0] == 's' and w & exitneed: sl.append(n); exitneed |= names([n], set(), set())[0]
        else: oth.append(n)
    sl.reverse(); oth.reverse(); r = names(sl, set(), set())[0]
    if r & (wr1 | names(oth, set(), set())[1]): return body
    return body[:i] + sl + [push([body[i]], oth)[0]] + [out]
