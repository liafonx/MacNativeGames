"""Small text steps that give the main rewrite plain values to work with. Each step keeps every operation and its inputs:
(1) an array that is only written, never read, goes away; (2) a helper read that returns its values through result
parameters returns a vector instead; (3) a float2 that is set by its two parts becomes one value; (4) an array that is
read and written at fixed places becomes single values; (5) an input that the renderer rebuilds from the packed outputs of a
mesh shader (nvn_mesh_pack.inc) gives way to the packed input itself. A step applies only when the text has exactly the form
it names."""
import re
def rewrite(t):
    """The pixel shader text t after the five steps; the text of the helper functions before `fragment` gets the vector reads."""
    for n in set(re.findall(r'\nstruct (_\d+)\b', t)): t = re.sub(rf'(?<![\w.]){n}\b', 'T' + n[1:], t)      # type names look like value names
    f = max(t.rfind('\nfragment '), t.rfind(' fragment ')); h, b = t[:f], t[f:]
    for m in list(re.finditer(r'\n *float4 (dm_m_\d+) = float4\(([^\n()]*)\);', b)):      # (5)
        a = m[2].split(', '); use = re.findall(rf'\b{m[1]}\b(\.\w+)?', b)
        if len(a) == 4 and all(u in ('.x', '.y', '.z', '.w') for u in use[1:]): b = re.sub(rf'\b{m[1]}\.([xyzw])\b', lambda q: a['xyzw'.index(q[1])], b.replace(m[0], '', 1))
    for m in list(re.finditer(r'\n *spvUnsafeArray<[^\n;]*?> (_\d+)(?: = \{\})?;', b)):      # (1)
        n = m[1]; use = re.findall(rf'(?<![\w.]){n}\b', b); wr = re.findall(rf'\n *{n}\[\d+\] = [^\n;]*;', b)
        if len(use) == 1 + len(wr) and not any(re.search(rf'(?<![\w.]){n}\b', w.split('=', 1)[1]) for w in wr): b = re.sub(rf'\n *{n}\[\d+\] = [^\n;]*;', '', b.replace(m[0], '', 1))
    b = re.sub(r'\bdm_zw\b', '_9zw', b)
    b = re.sub(r'\n *float2 (_\d+);(\n *)\1\.x = ([^\n;]*);\n *\1\.y = ([^\n;]*);', r'\2float2 \1 = float2(\3, \4);', b)      # (3)
    for m in list(re.finditer(r'\n( *)spvUnsafeArray<(\w+), (\d+)> _(\d+);', b)):      # (4)
        n = '_' + m[4]; use = re.findall(rf'(?<![\w.]){n}\b(\[\d+\])?', b)
        if all(use[1:]): b = re.sub(rf'(?<![\w.]){n}\[(\d+)\]', lambda q: f'_9{m[4]}{int(q[1]):03d}', b.replace(m[0], ''.join(f'\n{m[1]}{m[2]} _9{m[4]}{i:03d};' for i in sorted({int(u[1:-1]) for u in use[1:]})), 1))
    k = [0]; used = set()
    def rd(m):                                                                                # (2)
        ind, x, n = m[1], m[2], int(m[3]); s = m[4]; a = []; d = 0; j = 0
        for i, c in enumerate(s):
            if c in '([{<': d += 1
            elif c in ')]}>': d -= 1
            elif c == ',' and d == 0: a.append(s[j:i].strip()); j = i + 1
        a.append(s[j:].strip())
        if len(a) != n + 3: return m[0]
        k[0] += 1; v = f'_{k[0]}rd'; used.add(n); o = a[2:1 + n]
        return f'{ind}int{n} {v} = dm_rv{n}({a[0]}, {a[1]}, {a[-2]}, {a[-1]});{ind}{x} = {v}.x;' + ''.join(f'{ind}{y} = {v}.{c};' for y, c in zip(o, 'yzw'))
    b = re.sub(r'(\n *)((?:int )?_\w+) = dm_read([34])\(([^\n]*)\);', rd, b)
    if used:
        h.index('\nstatic inline __attribute__((always_inline)) int dm_read1(')   # the helper that the vector reads copy must be there
        F = ''
        for n in sorted(used):
            m = re.search(rf'\nstatic inline __attribute__\(\(always_inline\)\) int dm_read{n}\(.*?\n\}}', h, re.S); g = m[0]
            g = re.sub(r', thread int& o\d', '', g).replace(f'int dm_read{n}(', f'int{n} dm_rv{n}('); g = re.sub(r'\n *o\d = int\(v\.\w\);', '', g).replace('return int(v.x);', f'return int{n}(v);'); F += g
        h = h + F + '\n' if not h.endswith(']]') else h[:h.rindex('\n[[')] + F + h[h.rindex('\n[['):]
    return h + b
