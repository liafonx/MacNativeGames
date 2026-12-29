"""Two steps for the screen-space reflection march, the loop that follows a reflected ray over the screen.

The ray is a straight line, so clip x, y, w and the view depth of a step are straight lines in the number of the step.

rewrite() works on the translator's text. Where clip w is above 0, the steps on the screen form one run. A step off the screen
that follows a step on it, with w above 0 there and at the last step, has only steps off the screen behind it, and those change no
result. The loop then ends at that step.

straight() works on the text after the main rewrite, for relaxed math only. It computes each step from the straight lines instead of
from the full transform, and it takes several steps at a time, so that a pixel waits once for the depth of all of them. The
steps of a turn count in their order, and a step behind the last one does not count."""
import hashlib
import re
class NoMarch(ValueError): """The text has no march, or one of another form."""
def rewrite(t):
    """The text t with a flag that ends the march loop once the ray has left the screen for good."""
    m = re.search(r'\n( *)do\n\1\{\n(?:(?!\n\1\}).)*?-0\.00999999977648.*?\n\1\} while \((_\w+)\);', t, re.S)
    if not m: raise NoMarch('no march')
    b = m[0]; W = r'_[0-9]\w*'
    def g(p, s=b):
        found = re.search(p, s)
        if not found: raise NoMarch('march: ' + p)
        return found
    off = g(rf'int ({W}) = ({W}) \? 0 : 1;')[2]                                  # off the screen
    inv = g(rf'float ({W}) = 1\.0 / ({W});'); w = inv[2]                          # clip w
    n = g(rf'float ({W}) = float\(({W})\);'); T = g(rf'float ({W}) = fma\(({W}), ({W}), {n[1]}\);'); jit = f'{T[2]}, {T[3]}'; tt = T[1]
    pts = {q[1]: (q[2], q[3]) for q in re.finditer(rf'float ({W}) = fma\(({W}), {tt}, ({W})\);', b)}
    wd = g(rf'float {w} = ({W}) \+ (.*?);'); z = g(rf'float {wd[1]} = fma\(({W}), (.*?), ({W})\);'); x = g(rf'float {z[3]} = fma\(({W}), (.*?), ({W})\);'); y = g(rf'float {x[3]} = ({W}) \* (.*?);')
    end = g(rf'bool {W} = ({W}) >= ({W});\n *{m[2]} = !{W};'); last = end[2]
    P = lambda v: f'fma({pts[v][0]}, _9mt, {pts[v][1]})'
    ind = m[1]; pre = f'\n{ind}float _9mt = fma({jit}, float({last} - 1));\n{ind}float _9mx = {P(x[1])};\n{ind}float _9my = {P(y[1])};\n{ind}float _9mz = {P(z[1])};\n{ind}float _9mw = fma(_9mz, {z[2]}, fma(_9mx, {x[2]}, _9my * {y[2]})) + {wd[2]};\n{ind}bool _9mf = _9mw > 0.0;\n{ind}bool _9ms = false;'
    b2 = re.sub(rf'(\n *)({m[2]} = )!({W});', lambda q: f'{q[1]}bool _9mo = {off} && _9ms;{q[1]}bool _9mn = {w} > 0.0;{q[1]}bool _9mp = _9mn && _9mf;{q[1]}bool _9mq = !{off};{q[1]}bool _9mr = _9mp && _9mq;{q[1]}_9ms = _9ms || _9mr;{q[1]}bool _9me = {q[3]} || _9mo;{q[1]}{q[2]}!_9me;', b)
    return t[:m.start()] + pre + b2 + t[m.end():]

STEPS = 4   # steps of the ray in one turn of the loop
_FORM = '18c732484bd2ee6f1a95343605eba114fb2dfd35b55431757f1e441e56e976ca'   # the march loop after the main rewrite, in canonical names
_LOOP = re.compile(r'(?:\n *(?:float|int|uint|bool)[234]? (?:q|x|z|dm_pt)\d+(?: = [^\n]*)?;)*\n( *)do\n\1\{\n(?:(?!\n *do\n)(?!\n\1\}).)*?-0\.00999999977648(?:(?!\n *do\n)(?!\n\1\}).)*\n\1\} while \(true\);', re.S)
_DEPTH = re.compile(r'\n( *)int (\w+) = (\w+) \? 0 : 1;\n *bool (\w+) = \2 != 0;\n *(?:float (\w+) = \4 \? as_type<float>\((\w+)\) : \w+;\n *float (\w+) = fma\(\5, |int (\w+) = \4 \? (\w+) : as_type<int>\(\w+\);\n *float (\w+) = fma\(as_type<float>\(\8\), )')


def canonical(loop):
    """The loop without its indentation and its copies of outer values, each name replaced by its number; and the names."""
    lines = loop.strip('\n').split('\n')
    indent = len(lines[-1]) - len(lines[-1].lstrip())
    s = '\n'.join(l[indent:] for l in lines if not re.match(r' *\w+ z\d+ = ', l))
    s = re.sub(r'\{ (?:z\d+ = \w+\(0\); )+\}', '{}', s)
    # on the screen, the depth is the one that the texture read gave
    s = _DEPTH.sub(lambda m: f'\n{m[1]}float {m[7] or m[10]} = fma(as_type<float>({m[6] or m[9]}), ', s)
    names = {}
    s = re.sub(r'\bfp_t_\w+?(?=Smplr\b|\b)|(?<![\w.])(?:[vqpxz]|dm_pt)\d\w*', lambda m: names.setdefault(m[0], f'n{len(names)}'), s)
    return s, list(names)


def straight(t):
    """The text t, the result of the main rewrite, with STEPS steps of the march in one turn of its loop."""
    m = _LOOP.search(t)
    if not m:
        raise NoMarch('no march')
    s, n = canonical(m[0])
    if hashlib.sha256(s.encode()).hexdigest() != _FORM:
        raise NoMarch('march: another form')
    hit, front, end = n[7], n[8], n[9]                       # results: a hit; as int bits, the way to the last step in front of the depth; the way to the hit
    mist, jitter = n[12], n[15]
    dx, ox, dy, oy, dz, oz = n[17], n[18], n[20], n[21], n[29], n[30]        # one step and the origin
    depth, scale, length, count = n[55], n[74], n[78], n[65]   # depth texture, its factor, way of one step, number of steps
    after = t[m.end():]
    block = re.search(rf'\n( *)if \({hit}\)\n\1\{{\n.*?\n\1\}}', after, re.S)
    if not block or re.search(rf'\b(?:{front}|{end})\b', after[:block.start()] + after[block.end():]):
        raise NoMarch('march: results read without a hit')
    c = '(*spvDescriptorSet0.fp_c3)._m0'
    o = [l.strip() for l in m[0].split('\n') if re.match(r' *\w+ z\d+ = ', l)]
    o.append(f'float mt = {jitter} * fma({mist}, 0.89999997615814208984375, 0.100000001490116119384765625);')
    for a, r in ('x', 7), ('y', 8), ('w', 10):   # clip value of step i = mA * i + mB
        o.append(f'float mA{a} = fma({dz}, {c}[{r}].z, fma({dx}, {c}[{r}].x, {dy} * {c}[{r}].y));')
        o.append(f'float mB{a} = fma(mA{a}, mt, fma({oz}, {c}[{r}].z, fma({ox}, {c}[{r}].x, {oy} * {c}[{r}].y)) + {c}[{r}].w);')
    o += ['float mAu = (mAx + mAw) * 0.5;', 'float mBu = (mBx + mBw) * 0.5;', 'float mAv = (mAw - mAy) * 0.5;', 'float mBv = (mBw - mBy) * 0.5;',
          f'float mBz = fma(-{dz}, mt, -{oz}) - {c}[14].x;',
          f'float mthick = precise::max(({mist} + 1.0) * {length}, 9.9999997473787516355514526367188e-05);',
          f'float mn = float({count});', 'bool mfar = fma(mAw, mn - 1.0, mBw) > 0.0;',
          'float mi = 1.0;', 'float mfront = -mt;', 'float mhit = 0.0;', 'bool mfound = false;', 'bool mseen = false;', 'bool mdone;', 'do', '{']
    step = lambda k: f'mi{k}' if k else 'mi'
    p = lambda line: o.append('    ' + line)
    for k in range(STEPS):
        if k:
            p(f'float mi{k} = mi + {k}.0;')
        p(f'float mw{k} = fma(mAw, {step(k)}, mBw);')
        p(f'float mr{k} = 1.0 / mw{k};')
        p(f'float mu{k} = fma(mAu, {step(k)}, mBu) * mr{k};')
        p(f'float mv{k} = fma(mAv, {step(k)}, mBv) * mr{k};')
        p(f'bool moff{k} = max(abs(mu{k} - 0.5), abs(mv{k} - 0.5)) > 0.50999999;')
        p(f'float mz{k} = fma(-{dz}, {step(k)}, mBz);')
    for k in range(STEPS):
        p(f'float md{k} = fma(spvDescriptorSet0.{depth}.sample(spvDescriptorSet0.{depth}Smplr, float2(mu{k}, mv{k})).x, -{scale}, mz{k});')
    for k in range(STEPS):
        p(f'bool mon{k} = !moff{k}' + (f' && (mi{k} < mn)' if k else '') + ';')
        p(f'mfront = (!mfound && mon{k} && !(md{k} > 0.0)) ? {step(k)} : mfront;')
        p(f'bool mh{k} = mon{k} && (md{k} > 0.0) && (md{k} < mthick);')
        p(f'mhit = (!mfound && mh{k}) ? {step(k)} : mhit;')
        p(f'mfound = mfound || mh{k};')
        p(f'mseen = mseen || (mfar && !moff{k} && (mw{k} > 0.0));')
    p(f'mi += {STEPS}.0;')
    p(f'mdone = mfound || (mi >= mn) || (mseen && moff{STEPS - 1});')
    o += ['} while (!mdone);', f'bool {hit} = mfound;', f'int {front} = as_type<int>({length} * (mfront + mt));', f'float {end} = {length} * (mhit + mt);']
    return t[:m.start()] + ''.join(f'\n{m[1]}{l}' for l in o) + after
