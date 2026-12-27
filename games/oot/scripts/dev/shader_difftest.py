#!/usr/bin/env python3
"""shader_difftest.py: offline differential test of two MSL pixel shader texts (SPIRV-Cross style) on the CPU.

  single:  python3 games/oot/scripts/dev/shader_difftest.py <orig.metal> <new.metal> [--n N] [--tol R] [--seed S] [--ignore-nonfinite] [--calm] [--texq B] [--trace] [--keep]
  parts:   python3 games/oot/scripts/dev/shader_difftest.py --parts <optimized.metal> ... [-j 3] [--n N]   (each text against the draws that shader_opt/fission.py cuts it into)
  batch:   python3 games/oot/scripts/dev/shader_difftest.py --set <folder of <sha256 of original bytes>.metal> --originals <folder of the original texts> [-j 3] [--n N] [--tol R] [--only k1,k2] [--ignore-nonfinite]

Both texts become C++ in namespaces A and B (shader_difftest_shim.h), run on N random pixels with identical random inputs; every output
component is compared bit for bit (NaN == NaN, +0 == -0; with --tol R also |a-b| <= R*max(1,|a|,|b|)). A component that is
NaN/inf on one side only is a difference unless --ignore-nonfinite (it is then only counted).
A buffer read of the new text that the original does not do for the same pixel fails the test too: its index can be wrong
there, and the GPU spends a page walk in every pixel on an address that is not mapped.
A loop that turns more than 40 times (DT_LOOPS) ends the sample (counted, not compared); a discarded pixel is compared too (its helpers go on), and the discard flags must agree.
Coverage counts the blocks of text A that ran in compared samples (DT_GUARDS=1 also prints the enclosing conditions of large missed blocks).
Sample i uses seed S+i, so `--seed S --n 1` replays it; --trace (with --n 1) lists the variables that end with different values and
the out expression of both texts with the values behind it. --texq B drops the lowest B mantissa bits of texture coordinates before
they are hashed (use it when a rewrite regroups coordinate arithmetic). --noise K runs the original K more times for each differing
sample, with its sums and products moved by the last bit at random: a difference that this noise reaches to a tenth counts as rounding;
a sample in which the original itself has a number above 1e18, infinity or NaN is counted apart. Compile and run use nice -n 19; -j is limited to 3.
Exit code: 0 all equal, 1 differences, 2 error."""
import argparse, hashlib, json, os, re, subprocess, sys, tempfile, shutil, time, concurrent.futures as cf
from pathlib import Path

HERE = Path(__file__).resolve().parent
DT = Path(tempfile.gettempdir()) / 'oot-shader-difftest'   # compiled test programs
CXX = ['nice', '-n', '19', 'clang++', '-std=c++17', '-O1', '-ffp-contract=off', '-fno-fast-math', '-fwrapv', '-w']
GUARD = int(os.environ.get('DT_LOOPS', 40))


class Un(Exception):
    pass


# ---------------------------------------------------------------- text analysis and conversion
_SUM = re.compile(r'^(\s+(?:float[234]? )?\w+(?:\.\w+)? = )(?!as_type<|[^;]*\bas_type<float)([^;?]*(?: [-+*/] |\bfma\(|sqrt\(|\bdot\(|\bpow\()[^;?]*);$', re.M)


def noisy(cpp):
    """The C++ of a text whose every sum, product and root is one step of the last bit too high, right or too low, at random"""
    return _SUM.sub(lambda m: f'{m[1]}mt_noise({m[2]});', cpp)


def items_of(L):
    """top-level items of a text as (start, end) line ranges (end exclusive); blank lines between items are skipped"""
    out = []; d = 0; s = None
    for i, l in enumerate(L):
        st = l.strip()
        if s is None:
            if not st: continue
            s = i
        d += l.count('{') - l.count('}')
        if d == 0 and (st.endswith('}') or st.endswith('};') or st.endswith(';')):
            out.append((s, i + 1)); s = None
    if s is not None: out.append((s, len(L)))
    return out


def head_of(L, a, b):
    h = []
    for i in range(a, b):
        h.append(L[i])
        if '{' in L[i]: break
    return '\n'.join(h)


DROP = re.compile(r'\b(spvSubgroupShuffle|spvDepthCast|spvFAdd|spvUnsafeArray)\b')
ATTR = re.compile(r'\s*\[\[(?: ?early_fragment_tests|id|buffer|stage_in|position|point_coord|color|user|front_facing|thread_index_in_simdgroup|sample_mask|depth|texture|sampler|clang::\w+)\b[^\]]*\]\]')
FLT = re.compile(r'(?<![\w.])(\d+\.\d*(?:[eE][+-]?\d+)?|\.\d+(?:[eE][+-]?\d+)?|\d+[eE][+-]?\d+)(?![\w.])')
HLT = re.compile(r'(?<![\w.])(\d+\.\d*)h(?![\w.])')
REN = re.compile(r'(?<![\w.:])(fma|min|max|abs|clamp|floor|trunc|rint|ceil|sqrt|rsqrt|exp2|log2|sin|cos|isnan|select)\s*\(')
PREC = re.compile(r'(?<![\w.])(?:precise|fast|metal)::(\w+)\s*\(')
QUAL = re.compile(r'\b(?:thread|constant|device|fragment)\s+')
UNINIT = re.compile(r'^(\s*)((?:float|int|uint|bool|half)[234]?) ([A-Za-z_]\w*);\s*$')
TRSET = re.compile(r'^(\s*)(?:(?:float|int|uint|bool)[234]? )?((?:_|v|p_)[0-9]\w*|lf\d+) = [^;]*;\s*$')


def prep(text, cov=False, trace=None):
    """returns (cpp text, info). cov: instrument blocks. trace: dict name->id shared by both texts (None = off)"""
    L = text.split('\n'); its = items_of(L)
    info = dict(blocks=[], cov=0, loops=0)
    out = []; nb = 0; nl = 0
    for (a, b) in its:
        h = head_of(L, a, b)
        if DROP.search(h): continue
        seg = L[a:b]
        isstruct = bool(re.match(r'\s*struct\b', h)) or bool(re.match(r'\s*(template|#)', h) and 'struct' in h)
        isfunc = ('{' in h) and not isstruct and not h.lstrip().startswith(('template', 'struct'))
        if isfunc and 'dm_bz' not in h:
            stack = []; seg = list(seg)
            for k, l in enumerate(seg):
                st = l.strip()
                if st == 'do':
                    if k + 1 >= len(seg) or seg[k + 1].strip() != '{': raise Un('do without { line')
                    nl += 1; seg[k] = f'{l.rstrip()[:len(l) - len(l.lstrip())]}int mt_gu{nl} = 0; do'
                    seg[k + 1] = f'{seg[k + 1]} if (++mt_gu{nl} > {GUARD}) mt_gu({nl});'
                    continue
                elif re.search(r'\bdo\b', st) and not st.startswith(('} while', '//')) and 'dm_' not in st: raise Un('do form: ' + st[:40])
                if st == '{' or (st.startswith('{ if (++mt_gu') and 'int mt_gu' not in st):
                    if cov:
                        nb += 1; stack.append([nb, a + k + 1, 0])
                        seg[k] = seg[k] + f' MT_COV({nb});'
                    else: stack.append(None)
                elif st.startswith('}'):
                    if stack:
                        s = stack.pop()
                        if s:
                            info['blocks'].append(dict(id=s[0], line=s[1], n=s[2]))
                            if stack and stack[-1]: stack[-1][2] += s[2]
                elif st.endswith(';') and stack and stack[-1]: stack[-1][2] += 1
            while stack:
                s = stack.pop()
                if s: info['blocks'].append(dict(id=s[0], line=s[1], n=s[2]))
        out.extend(seg); out.append('')
    s = '\n'.join(out)
    # texts that carry no block ids keep the same line count after this point
    s = re.sub(r'^\s*(#include|#pragma|using namespace)[^\n]*$', '', s, flags=re.M)
    s = ATTR.sub('', s)
    s = QUAL.sub('', s)
    s = HLT.sub(lambda m: f'((half){m[1]}f)', s)
    s = FLT.sub(lambda m: m[1] + 'f', s)
    s = PREC.sub(lambda m: f'mt_{m[1]}(', s)
    s = REN.sub(lambda m: f'mt_{m[1]}(', s)
    lines = s.split('\n')
    # arrays inside buffer structs wrap their index
    info['loops'] = nl
    # zero-initialise declarations without a value, trace
    res = []
    for l in lines:
        m = UNINIT.match(l)
        if m: l = f'{m[1]}{m[2]} {m[3]} = {{}};'
        res.append(l)
    s = '\n'.join(res)
    s = re.sub(r'(spvDescriptorSet0\.(?:fp_c\d+|support_buffer)\)\._m\d+)\[(\d+)\]', r'\1.a[\2]', s)   # a fixed place of a uniform buffer is no computed index
    s = re.sub(r'^(\s+)(\w+) (_m\d+)\[(\d+)\];$', lambda m: f'{m[1]}wa<{m[2]}, {m[4]}> {m[3]};', s, flags=re.M)
    if trace is not None:
        res = []
        for l in s.split('\n'):
            m = TRSET.match(l)
            if m and not l.rstrip().endswith('= {};'):
                nm = m[2]; k = trace.setdefault(nm, len(trace))
                l = l + f' MT_TR({k}, {nm});'
            res.append(l)
        s = '\n'.join(res)
    return s, info


STRUCT_RE = r'struct %s\s*\{(.*?)\n\};'


def struct_body(text, name):
    m = re.search(r'struct %s\n\{(.*?)\n\};' % re.escape(name), text, flags=re.S)
    return m[1] if m else None


def parse_info(text):
    """facts the test program needs, read from the original text"""
    I = {}
    ds = struct_body(text, 'spvDescriptorSetBuffer0')
    if ds is None: raise Un('no descriptor struct')
    mem = []
    for l in ds.split('\n'):
        m = re.match(r'\s*(.*?)\s*(\w+)\s*\[\[id\((\d+)\)\]\];', l)
        if m: mem.append((m[1].strip(), m[2]))
    I['ds'] = mem
    for nm in ('main0_in', 'main0_out'):
        b = struct_body(text, nm); fl = []
        if b:
            for l in b.split('\n'):
                m = re.match(r'\s*(\w+)\s+(\w+)\s*\[\[([^\]]*)\]\];', l)
                if m: fl.append((m[1], m[2], m[3]))
        I[nm] = fl
    m = re.search(r'^(?:\[\[ early_fragment_tests \]\] )?fragment\s+\w+\s+main0\((.*?)\)\s*$', text, flags=re.M)
    if not m: raise Un('no main0')
    ps = []
    for p in m[1].split(','):
        p = ATTR.sub('', p).strip()
        mm = re.match(r'(.*?)\s*([&*]?)\s*(\w+)$', p)
        if not mm: raise Un(f'main0 parameter {p}')
        ps.append((mm[1].replace('constant', '').replace('thread', '').strip(), mm[3]))
    I['params'] = ps
    # structs of the descriptor
    I['structs'] = {}
    for ty, nm in mem:
        mm = re.match(r'(?:constant|const device)\s+(\w+)\*$', ty)
        if mm: I['structs'][nm] = mm[1]
    return I


def struct_text(text, name):
    """the members of a struct; a rewrite may give the struct another name"""
    m = re.search(r'struct %s\n(\{.*?\n\};)' % re.escape(name), text, flags=re.S)
    return re.sub(r'\s+', ' ', m[1]) if m else None


CONST_RE = re.compile(r'\(\*spvDescriptorSet0\.(fp_c\d+)\)\._m0\[([^\]]*)\]((?:\.\w+)?)')


def as_int_args(text):
    """(argument, text after the closing parenthesis) of each as_type<int> / as_type<uint> call"""
    res = []
    for m in re.finditer(r'as_type<(?:int|uint)>\(', text):
        i = m.end(); d = 1
        while d and i < len(text):
            d += (text[i] == '(') - (text[i] == ')'); i += 1
        res.append((text[m.end():i - 1], text[i:i + 24]))
    return res


def magics(text):
    """integers that as_type<int/uint>(...) is compared with: such values are mixed into the constant buffers"""
    r = set()
    for arg, after in as_int_args(text):
        m = re.match(r'\s*(?:==|!=)\s*(-?\d+)u?\b', after)
        if m: r.add(int(m[1]) & 0xffffffff)
    return r


def usage(text):
    """constant entries used: literal (buf, idx) set, dynamic buffers, entries read as integers"""
    lit = set(); dyn = set(); ints = set()
    for m in CONST_RE.finditer(text):
        if m[2].isdigit(): lit.add((m[1], int(m[2])))
        else: dyn.add(m[1])
    var = {}
    for m in re.finditer(r'^\s*float ([_v]\d+) = \(\*spvDescriptorSet0\.(fp_c\d+)\)\._m0\[(\d+)\]\.(\w);', text, flags=re.M):
        var[m[1]] = ('c', m[2], int(m[3]), m[4])
    for m in re.finditer(r'^\s*float ([_v]\d+) = in\.(\w+)\.(\w);', text, flags=re.M):
        var[m[1]] = ('i', m[2], 0, m[3])
    for x, _ in as_int_args(text):
        x = x.strip()
        mm = re.fullmatch(r'\(\*spvDescriptorSet0\.(fp_c\d+)\)\._m0\[(\d+)\]\.(\w)', x)
        if mm: ints.add(('c', mm[1], int(mm[2]), mm[3])); continue
        mm = re.fullmatch(r'in\.(\w+)\.(\w)', x)
        if mm: ints.add(('i', mm[1], 0, mm[2])); continue
        if x in var: ints.add(var[x])
    return lit, dyn, ints


# ---------------------------------------------------------------- C++ glue
def idnum(s):
    h = 2166136261
    for c in s.encode(): h = ((h ^ c) * 16777619) & 0xffffffff
    return h


def glue(ns, text, info, inames, onames):
    g = []
    g.append('static %sspvDescriptorSetBuffer0 g_ds;' % '')
    pools = []
    inits = []
    for ty, nm in info['ds']:
        if nm.startswith('fp_c') and re.match(r'fp_c\d+$', nm): inits.append(f'g_ds.{nm} = reinterpret_cast<{info["structs"][nm]}*>(G_CB[{nm[4:]}]);')
        elif nm == 'support_buffer': inits.append(f'g_ds.support_buffer = reinterpret_cast<{info["structs"][nm]}*>(G_SUP);')
        elif re.match(r'fp_s\d+$', nm): inits.append(f'g_ds.{nm} = reinterpret_cast<const {info["structs"][nm]}*>(G_SB[{nm[4:]}]);')
        elif ty.startswith('spvPool') or (nm in info['structs'] and info['structs'][nm].startswith('spvPool')):
            pt = info['structs'][nm]; k = len(pools); pools.append(pt)
            inits.append(f'static {pt} pool{k}; pool{k}.n = 0u; pool{k}.e[0].id = {idnum(nm)}u; g_ds.{nm} = &pool{k};')
        elif re.match(r'array<(?:texture|depth|sampler)', ty): inits.append(f'for (uint i = 0u; i < 32u; i++) g_ds.{nm}[i].id = {idnum(nm)}u + i;')
        elif ty.startswith(('texture', 'depth')): inits.append(f'g_ds.{nm}.id = {idnum(nm)}u;')
        elif ty == 'sampler': inits.append(f'g_ds.{nm}.id = {idnum(nm)}u;')
        else: raise Un(f'descriptor member {ty} {nm}')
    g.append('static void init() { %s }' % ' '.join(inits))
    ins = []
    for ty, nm, att in info['main0_in']:
        k = inames[nm]
        ins.append(f'in.{nm} = float4{{I.in[{k}][0], I.in[{k}][1], I.in[{k}][2], I.in[{k}][3]}};')
    args = []
    for ty, nm in info['params']:
        if nm == 'in': args.append('in')
        elif nm == 'spvDescriptorSet0': args.append('g_ds')
        elif nm in ('gl_FragCoord', 'gl_SubgroupInvocationID', 'gl_FrontFacing', 'dm_blend'): args.append(nm)
        elif nm == 'totk_fb_pos': args.append('gl_FragCoord')
        elif nm == 'gl_PointCoord': args.append('float2{I.point[0], I.point[1]}')
        elif re.fullmatch(r'totk_fb_in[0-7]', nm): args.append('float4{%s}' % ', '.join(f'I.tile[{nm[-1]}][{q}]' for q in range(4)))   # the colour in the tile
        else: raise Un('main0 parameter ' + nm)
    outs = []
    for ty, nm, att in info['main0_out']:
        k = onames[nm]
        if ty == 'float': outs.append(f'o[{4 * k}] = r.{nm};'); continue
        if ty != 'float4': raise Un('output type ' + ty)
        outs.append(f'{{ float4 v = r.{nm}; o[{4 * k}] = v.x; o[{4 * k + 1}] = v.y; o[{4 * k + 2}] = v.z; o[{4 * k + 3}] = v.w; }}')
    g.append('''static void run(const Inputs& I, float* o) {
    %s%s
    float4 gl_FragCoord = float4{I.frag[0], I.frag[1], I.frag[2], I.frag[3]}; uint gl_SubgroupInvocationID = I.lane; bool gl_FrontFacing = I.front; uint dm_blend = I.dm;
    (void)gl_FragCoord; (void)gl_SubgroupInvocationID; (void)gl_FrontFacing; (void)dm_blend;
    main0_out r = main0(%s);
    %s
}''' % ('main0_in in = {}; ' if any(nm == 'in' for ty, nm in info['params']) else '', ' '.join(ins), ', '.join(args), ' '.join(outs)))
    return f'namespace {ns} {{\n{text}\n' + '\n'.join(g) + f'\n}} // namespace {ns}\n'


def fill_code(info, text):
    """code that fills support_buffer (typed) at A::_10"""
    st = info['structs'].get('support_buffer')
    return st


HARNESS = r'''
struct Rng { uint64_t s; explicit Rng(uint64_t x) : s(x) {} uint64_t next() { s += 0x9e3779b97f4a7c15ULL; return MtHash::mix(s); }
  float u01() { return (float)((next() >> 40) & 0xffffff) * (1.0f / 16777216.0f); } uint32_t below(uint32_t n) { return (uint32_t)(next() % n); } };
static int g_calm = 0;
static int g_smode = 0;  // 0: floats in -4..4, 1: in 0..4, 2: in 0..1 (so that products and alpha tests are positive in some samples)
static float rfl(Rng& r, bool large) { uint32_t k = r.below(100); if (k < 8) return 0.0f; if (k < 16) return 1.0f; if (large && !g_calm && k < 20) return g_smode == 0 ? (r.u01() * 2.0f - 1.0f) * 1000.0f : r.u01() * 1000.0f;
  if (k < 23) return g_smode == 0 ? -1.0f : 0.5f; float u = r.u01(); return g_smode == 0 ? (u * 2.0f - 1.0f) * 4.0f : g_smode == 1 ? u * 4.0f : u; }
static uint32_t fbits(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
static float bitsf(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
static int g_imode = 1;
enum { SMALLMAX = 16 };
// table mix per 256-sample epoch, as cumulative percent: small ints, 100..103, magic, zero, (rest random floats in -4..4)
static const uint32_t STA[4] = {30, 35, 42, 52}, STB[4] = {55, 60, 67, 75}, STC[4] = {20, 35, 70, 75};
static uint32_t rint_(Rng& r) { if (g_imode == 0) return r.below(2); if (g_imode == 1) return r.below(9); return fbits(rfl(r, true)); }
static uint32_t rsmall(Rng& r) { return r.below(9); }
static void fm(Rng& r, float& x) { x = rfl(r, true); }
static void fm(Rng& r, float4& x) { x = float4{rfl(r, true), rfl(r, true), rfl(r, true), rfl(r, true)}; }
static void fm(Rng& r, uint& x) { x = rsmall(r); }
static void fm(Rng& r, int& x) { x = (int)rsmall(r); }
static void fm(Rng& r, uint4& x) { x = uint4{rsmall(r), rsmall(r), rsmall(r), rsmall(r)}; }
static void fm(Rng& r, int4& x) { x = int4{(int)rsmall(r), (int)rsmall(r), (int)rsmall(r), (int)rsmall(r)}; }
template <class T, size_t N> static void fm(Rng& r, wa<T, N>& x) { for (size_t i = 0; i < N; i++) fm(r, x.a[i]); }
static void one(float4& x) { x.x = 1.0f; }
static void one(float& x) { x = 1.0f; }
template <class T, size_t N> static void one(wa<T, N>& x) { one(x.a[0]); }

struct Cfg { int n = 20000; uint64_t seed = 1; double tol = 0; int texq = 0; int ignorenf = 0; int calm = 0; int noise = 0; };
enum { NOISE = 4096 };
// constant entries: LITS = {buffer, index}; DYNB = buffers filled whole; INTS = {buffer, index, component mask}; INTIN = {input, component}
struct CE { int b, i; };
struct IE { int b, i, c; };
@TABLES@

static float* cbf(int b, int i) { return (float*)(G_CB[b] + (size_t)i * 16); }
static uint8_t g_covA[@NCOV@ + 1];
// Does the original read this word too? Its index has 30 bits, and the new text counts on behind them inside a table entry (28 words at
// most with the table's head). An entry across 2^30 words lies in no buffer, so there the words behind the wrap are the original's first ones.
static bool read_too(const std::vector<MtRead>& reads, MtRead x) {
    if (std::binary_search(reads.begin(), reads.end(), x)) return true;
    x.index -= int64_t(1) << 30;
    return x.index >= 0 && x.index < 28 && std::binary_search(reads.begin(), reads.end(), x);
}
std::vector<MtRead>* g_reads; uint64_t g_noise = 0; bool g_over = false; int g_texq = 0; bool g_discard = false, g_gave_up = false; int g_gave_loop = 0; static long gaveLoopA[16], gaveLoopB[16];
uint8_t g_cov[@NCOV@ + 2];
#ifdef MT_TRACE
float g_trA[@NTR@ + 1][4]; uint32_t g_trAw[@NTR@ + 1]; float g_trB[@NTR@ + 1][4]; uint32_t g_trBw[@NTR@ + 1]; int g_trwhich = 0;
#endif

int main(int argc, char** argv) {
    Cfg c; if (argc > 1) c.n = atoi(argv[1]); if (argc > 2) c.seed = strtoull(argv[2], 0, 10); if (argc > 3) c.tol = atof(argv[3]); if (argc > 4) c.texq = atoi(argv[4]); if (argc > 5) c.ignorenf = atoi(argv[5]); if (argc > 6) c.calm = atoi(argv[6]); g_calm = c.calm; if (argc > 7) c.noise = std::min(atoi(argv[7]), (int)NOISE);
    g_texq = c.texq;
    static uint8_t cbmem[@NCB@][4096 * 16] __attribute__((aligned(16)));
    static uint32_t sbmem[@NSB@][65536];
    static uint8_t supmem[@SUPSZ@] __attribute__((aligned(16)));
    for (int i = 0; i < 32; i++) { G_CB[i] = i < @NCB@ ? cbmem[i] : nullptr; G_SB[i] = i < @NSB@ ? (uint8_t*)sbmem[i] : nullptr; }
    G_SUP = supmem;
    A::init(); B::init(); C::init();
    long nfd = 0; long compared = 0, gaveA = 0, gaveB = 0, disc = 0, bad = 0, discMismatch = 0; double maxabs = 0, maxrel = 0, maxpure = 0; long firstBad = -1; uint64_t firstSeed = 0; int firstComp = -1; float fa = 0, fb = 0;
    static uint32_t covAll[@NCOV@ + 2]; static uint8_t covAny[@NCOV@ + 2]; long nanboth = 0;
    uint64_t tkey = ~0ull, dkey = ~0ull;
    std::vector<MtRead> readsA, readsB, readsC; long byNoise = 0, overflow = 0, extraReads = 0; uint64_t extraSeed = 0; char extraKind = '-'; int extraTable = -1; long long extraIndex = 0;
    double worstRel = -1; long worstIdx = -1; uint64_t worstSeed = 0;
    for (int s = 0; s < c.n; s++) {
        uint64_t sd = c.seed + (uint64_t)s; Rng r(sd * 0x2545F4914F6CDD1DULL + 12345);
        if ((sd >> 8) != tkey) { tkey = sd >> 8; Rng t(tkey * 7919ull + 17); int tm = (int)((tkey / 3) % 3); const uint32_t* ST = tkey % 3 == 1 ? STB : tkey % 3 == 2 ? STC : STA; for (int b = 0; b < @NSB@; b++) for (int w = 0; w < 65536; w++) { uint32_t k = t.below(100); sbmem[b][w] = k < ST[0] ? t.below(SMALLMAX) : k < ST[1] ? 100 + t.below(4) : k < ST[2] && NMAGIC ? MAGIC[t.below(NMAGIC)] : k < ST[3] ? 0u : fbits(tm == 0 ? (t.u01() * 2.0f - 1.0f) * 4.0f : tm == 1 ? t.u01() * 4.0f : t.u01()); } }
        if ((sd >> 4) != dkey) { dkey = sd >> 4; Rng t(dkey * 104729ull + 5); g_smode = (int)((dkey / 4) % 3); for (int bi = 0; bi < NDYN; bi++) { int b = DYNB[bi]; float* p = (float*)G_CB[b]; for (int w = 0; w < 4096 * 4; w++) { uint32_t k = t.below(100); if (k < 12) { uint32_t v = t.below(9); memcpy(&p[w], &v, 4); } else if (k < (uint32_t)((dkey & 3) == 0 ? 50 : 20) && NMAGIC) { uint32_t v = MAGIC[t.below(NMAGIC)]; memcpy(&p[w], &v, 4); } else p[w] = rfl(t, true); } } }
        // per-sample constants: used entries
        { uint32_t q = r.below(100); g_smode = q < 45 ? 0 : q < 85 ? 1 : 2; }
        g_imode = r.below(100) < 10 ? 0 : r.below(100) < 94 ? 1 : 2;
        for (int k = 0; k < NLIT; k++) { float* p = cbf(LITS[k].b, LITS[k].i); for (int q = 0; q < 4; q++) p[q] = rfl(r, true); }
        for (int k = 0; k < NINT; k++) { float* p = cbf(INTS[k].b, INTS[k].i); uint32_t v = rint_(r); if (INTS[k].c >= 0 && INTS[k].c < 4) memcpy(&p[INTS[k].c], &v, 4); }
        { Rng t2(r.next()); @FILLSUP@ }
        Inputs I; for (int k = 0; k < NIN; k++) for (int q = 0; q < 4; q++) I.in[k][q] = rfl(r, false);
        for (int k = 0; k < NINTIN; k++) { uint32_t v = rint_(r); memcpy(&I.in[INTIN[k].b][INTIN[k].i], &v, 4); }
        I.frag[0] = (float)r.below(3456) + 0.5f; I.frag[1] = (float)r.below(1944) + 0.5f; I.frag[2] = r.u01(); I.frag[3] = 0.001f + r.u01() * 0.999f;
        I.lane = r.below(32); I.front = r.below(2); I.dm = r.below(4);
        for (int k = 0; k < 8; k++) for (int q = 0; q < 4; q++) I.tile[k][q] = r.u01() * 2.0f;
        I.point[0] = r.u01(); I.point[1] = r.u01();
        float oa[@NOUT@ * 4], ob[@NOUT@ * 4];
        memset(g_cov, 0, sizeof g_cov);
        bool ga = false, gb = false, da = false, db = false;
        g_discard = false; g_gave_up = false;
#ifdef MT_TRACE
        g_trwhich = 0; memset(g_trAw, 0, sizeof g_trAw); memset(g_trBw, 0, sizeof g_trBw);
#endif
        g_reads = &readsA; readsA.clear(); readsB.clear();
        try { A::run(I, oa); } catch (GaveUp&) { ga = true; gaveLoopA[g_gave_loop & 15]++; } da = g_discard;
        uint8_t covNow[@NCOV@ + 2]; memcpy(covNow, g_cov, sizeof g_cov);
        g_discard = false; g_gave_up = false;
#ifdef MT_TRACE
        g_trwhich = 1;
#endif
        g_reads = &readsB;
        try { B::run(I, ob); } catch (GaveUp&) { gb = true; gaveLoopB[g_gave_loop & 15]++; } db = g_discard;
        if (ga) gaveA++; if (gb) gaveB++;
        if (ga || gb) continue;
        std::sort(readsA.begin(), readsA.end());
        for (const MtRead& x : readsB) if (!read_too(readsA, x)) {
            if (!extraReads++) {
                extraSeed = sd; extraIndex = x.index;
                for (int i = 0; i < 32; i++) if (x.table == G_CB[i]) { extraKind = 'c'; extraTable = i; } else if (x.table == G_SB[i]) { extraKind = 's'; extraTable = i; }
            }
            break;
        }
        for (int k = 0; k < @NCOV@ + 2; k++) covAny[k] |= covNow[k];
        static float on[NOISE][@NOUT@ * 4]; static bool dn[NOISE]; int runs = 0; bool noisy = false, over = false; g_over = false;
        auto noise = [&](int i) { for (; runs <= i; runs++) { g_discard = false; g_gave_up = false; g_noise = sd * 977 + runs; g_reads = &readsC; readsC.clear();
            try { C::run(I, on[runs]); } catch (GaveUp&) { for (float& v : on[runs]) v = NAN; } dn[runs] = g_discard; } };
        if (da != db && c.noise) { for (int i = 0; i < c.noise && !noisy; i++) { noise(i); noisy = dn[i] == db; } if (noisy) { byNoise++; continue; } }
        if (da != db) { discMismatch++; if (firstBad < 0) { firstBad = s; firstSeed = sd; firstComp = -2; } bad++; continue; }
        if (da) disc++;
        compared++;
        for (int k = 0; k < @NCOV@ + 2; k++) covAll[k] += covNow[k];
        bool sbad = false; double srel = 0;
        for (int k = 0; k < @NOUT@ * 4; k++) {
            float a = oa[k], b = ob[k]; uint32_t ba = fbits(a), bb = fbits(b);
            if (ba == bb) continue;
            if (a != a && b != b) { nanboth++; continue; }
            if (a == 0.0f && b == 0.0f) continue;
            double ab, rel, pure;
            if (c.noise) {   // the original's own noise moves this number as far, or a tenth of it
                bool own = false;
                for (int i = 0; i < c.noise && !own; i++) { noise(i); own = std::isfinite(on[i][k]) ? std::isfinite(a) && std::isfinite(b) ? fabs((double)on[i][k] - a) * 10.0 >= fabs((double)b - a) : std::isfinite(b) : !std::isfinite(a) || !std::isfinite(b); }
                if (own) { noisy = true; continue; }
                if (g_over || !std::isfinite(a) && !std::isfinite(b)) { over = true; continue; }   // an overflow inside the original: another order of its products can miss it
            }
            if (!(std::isfinite(a) && std::isfinite(b))) { nfd++; if (c.ignorenf) continue; ab = INFINITY; rel = INFINITY; pure = INFINITY; sbad = true; if (firstBad < 0) { firstBad = s; firstSeed = sd; firstComp = k; fa = a; fb = b; } continue; }
            ab = fabs((double)a - (double)b); double m = std::max(1.0, std::max(fabs((double)a), fabs((double)b))); rel = ab / m; double m2 = std::max(fabs((double)a), fabs((double)b)); pure = m2 > 0 ? ab / m2 : 0;
            if (c.tol > 0 && rel <= c.tol) { if (rel > maxrel) maxrel = rel; if (ab > maxabs) maxabs = ab; if (pure > maxpure) maxpure = pure; continue; }
            sbad = true; if (ab > maxabs) maxabs = ab; if (rel > maxrel) maxrel = rel; if (pure > maxpure) maxpure = pure; if (rel > srel) srel = rel;
            if (firstBad < 0) { firstBad = s; firstSeed = sd; firstComp = k; fa = a; fb = b; }
        }
        if (over && !sbad) overflow++; else if (noisy && !sbad) byNoise++;
        if (sbad) { bad++; if (srel > worstRel) { worstRel = srel; worstIdx = s; worstSeed = sd; } }
#ifdef MT_TRACE
        if (sbad && c.n == 1) {
            for (int k = 0; k <= @NTR@; k++) if (g_trAw[k] || g_trBw[k]) printf("TRACE %d %u %u %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g\n", k, g_trAw[k], g_trBw[k], g_trA[k][0], g_trA[k][1], g_trA[k][2], g_trA[k][3], g_trB[k][0], g_trB[k][1], g_trB[k][2], g_trB[k][3]);
        }
#endif
    }
    printf("{\"byNoise\":%ld,\"overflow\":%ld,\"n\":%d,\"compared\":%ld,\"gaveA\":%ld,\"gaveB\":%ld,\"discarded\":%ld,\"bad\":%ld,\"discMismatch\":%ld,\"nanboth\":%ld,\"nonfinite\":%ld,\"maxabs\":%.9g,\"maxrel\":%.9g,\"maxrelpure\":%.9g,\"firstBad\":%ld,\"firstSeed\":%llu,\"firstComp\":%d,\"fa\":%.9g,\"fb\":%.9g,\"fabits\":%u,\"fbbits\":%u,\"worstSeed\":%llu,\"extraReads\":%ld,\"extraSeed\":%llu,\"extraAt\":\"%c%d[%lld]\",\"cov\":[",
           byNoise, overflow, c.n, compared, gaveA, gaveB, disc, bad, discMismatch, nanboth, nfd, maxabs, maxrel, maxpure, firstBad, (unsigned long long)firstSeed, firstComp, fa, fb, fbits(fa), fbits(fb), (unsigned long long)worstSeed, extraReads, (unsigned long long)extraSeed, extraKind, extraTable, extraIndex);
    bool first = true; for (int k = 1; k <= @NCOV@; k++) { printf("%s%u", first ? "" : ",", covAll[k]); first = false; }
    printf("],\"covany\":[");
    first = true; for (int k = 1; k <= @NCOV@; k++) if (covAny[k]) { printf("%s%d", first ? "" : ",", k); first = false; }
    printf("],\"gaveLoopA\":[");
    for (int k = 1; k < 16; k++) printf("%s%ld", k > 1 ? "," : "", gaveLoopA[k]);
    printf("],\"gaveLoopB\":[");
    for (int k = 1; k < 16; k++) printf("%s%ld", k > 1 ? "," : "", gaveLoopB[k]);
    printf("]}\n");
    return 0;
}
'''

HEAD = r'''#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <cstdint>
#include <algorithm>
#include <vector>
#include "%s"
#define MT_COV(k) (g_cov[k] = 1)
extern uint8_t g_cov[];
struct Inputs { float in[@NIN@ + 1][4]; float frag[4]; uint lane; bool front; uint dm; float tile[8][4]; float point[2]; };
static uint8_t* G_CB[32]; static uint8_t* G_SB[32]; static uint8_t* G_SUP;
#ifdef MT_TRACE
extern float g_trA[][4]; extern uint32_t g_trAw[]; extern float g_trB[][4]; extern uint32_t g_trBw[]; extern int g_trwhich;
template <class V> static inline void mt_trrec(int k, V v) {
    float t[4] = {0, 0, 0, 0}; float* d = g_trwhich ? g_trB[k] : g_trA[k];
    if constexpr (mtd::is_vec<V>::value) { for (int i = 0; i < mtd::nel<V>() && i < 4; i++) t[i] = (float)v[i]; } else t[0] = (float)v;
    memcpy(d, t, 16); (g_trwhich ? g_trBw[k] : g_trAw[k]) = 1;
}
#define MT_TR(k, v) mt_trrec(k, v)
#else
#define MT_TR(k, v)
#endif
'''


def cxx_arr(name, ty, vals):
    return f'static const {ty} {name}[] = {{{", ".join(vals) if vals else "0"}}};'


def build_cpp(ta, tb, trace):
    """returns (cpp text, meta). raises Un"""
    ia = parse_info(ta); ib = parse_info(tb)
    # the descriptors and the layout of the buffer structs must agree between the two texts
    members = lambda t, i: [(re.sub(r'(?<=^constant )\w+|(?<=^const device )\w+', lambda m: m[0] if m[0].startswith('spvPool') else struct_text(t, m[0]), ty), nm) for ty, nm in i['ds']]
    if members(ta, ia) != members(tb, ib): raise Un('descriptor sets differ')
    inames = {}
    for ty, nm, att in ia['main0_in'] + ib['main0_in']: inames.setdefault(nm, len(inames))
    onames = {}
    for ty, nm, att in ia['main0_out']: onames.setdefault(nm, len(onames))
    if set(nm for ty, nm, att in ib['main0_out']) != set(onames): raise Un('outputs differ')
    tr = {} if trace else None
    ca, meta = prep(ta, cov=True, trace=tr); cb, _ = prep(tb, cov=False, trace=tr)
    la, da, ia_ = usage(ta); lb, db, ib_ = usage(tb)
    lits = sorted(la | lb); dyn = sorted(da | db); ints = ia_ | ib_
    nlit = sorted((int(b[4:]), i) for b, i in lits)
    ncb = max([int(b[4:]) for b, i in lits] + [int(b[4:]) for b in dyn] + [0]) + 1
    sbs = [int(nm[4:]) for ty, nm in ia['ds'] if re.match(r'fp_s\d+$', nm)]
    nsb = max(sbs + [-1]) + 1
    # storage struct: arrays of one word become a table of 65536 words
    for nm, st in ia['structs'].items():
        if re.match(r'fp_s\d+$', nm):
            ca = re.sub(r'(struct %s\n\{\n\s*)wa<uint, 1>' % st, r'\1wa<uint, 65536>', ca)
            cb = re.sub(r'(struct %s\n\{\n\s*)wa<uint, 1>' % ib['structs'][nm], r'\1wa<uint, 65536>', cb)
    # integer-read entries
    lit_ints = []; in_ints = []
    for k, b, i, c in ints:
        if k == 'c':
            lit_ints.append((int(b[4:]), i, 'xyzw'.index(c)))
        else:
            if b in inames: in_ints.append((inames[b], 'xyzw'.index(c)))
    lit_ints = sorted(set(lit_ints)); in_ints = sorted(set(in_ints))
    sup = ia['structs'].get('support_buffer')
    supfill = ''
    if sup:
        supfill = f'A::{sup}* sb = reinterpret_cast<A::{sup}*>(G_SUP); '
        body = struct_body(ta, sup)
        for l in body.split('\n'):
            m = re.match(r'\s*(\w+)\s+(_m\d+)(?:\[(\d+)\])?;', l)
            if m: supfill += f'fm(t2, sb->{m[2]}); '
        supfill += 'one(sb->_m5);'
    nin = len(inames)
    mg = sorted(magics(ta) | magics(tb))
    head = HEAD % str(HERE / 'shader_difftest_shim.h')
    tables = '\n'.join([
        'struct CEi { int b, i; };',
        'static const CE LITS[] = {%s};' % (', '.join('{%d,%d}' % (b, i) for b, i in nlit) or '{0,0}'),
        'enum { NLIT = %d };' % len(nlit),
        'static const int DYNB[] = {%s};' % (', '.join(str(int(b[4:])) for b in dyn) or '0'),
        'enum { NDYN = %d };' % len(dyn),
        'static const IE INTS[] = {%s};' % (', '.join('{%d,%d,%d}' % t for t in lit_ints) or '{0,0,0}'),
        'enum { NINT = %d };' % len(lit_ints),
        'static const CE INTIN[] = {%s};' % (', '.join('{%d,%d}' % t for t in in_ints) or '{0,0}'),
        'enum { NINTIN = %d };' % len(in_ints),
        'enum { NIN = %d };' % nin,
        'static const uint32_t MAGIC[] = {%s};' % (', '.join('%du' % v for v in mg) or '0u'),
        'enum { NMAGIC = %d };' % len(mg),
    ])
    nsup = 16 * 1024
    h = HARNESS
    for k, v in {'@TABLES@': tables, '@NCOV@': str(max(1, len(meta['blocks']))), '@NCB@': str(ncb), '@NSB@': str(max(1, nsb)), '@SUPSZ@': str(nsup),
                 '@NOUT@': str(max(1, len(onames))), '@FILLSUP@': supfill, '@NTR@': str(max(1, len(tr or {})))}.items():
        h = h.replace(k, v)
    hd = head.replace('@NIN@', str(nin))
    cpp = hd + '\n' + glue('A', ca, ia, inames, onames) + glue('B', cb, ib, inames, onames) + glue('C', noisy(prep(ta)[0]), ia, inames, onames) + h
    # INTIN entry: {input index, component}: stored in CE.b / CE.i
    meta.update(trace=tr, nin=nin, nlit=len(nlit), ndyn=len(dyn), nint=len(lit_ints) + len(in_ints), nloops=meta['loops'])
    return cpp, meta


# ---------------------------------------------------------------- run
def run_pair(ta, tb, n=20000, tol=0.0, seed=1, texq=0, trace=False, ignorenf=False, calm=False, work=None, keep=False, tag='x', noise=0):
    work = Path(work or DT); work.mkdir(parents=True, exist_ok=True)
    t0 = time.time()
    try: cpp, meta = build_cpp(ta, tb, trace)
    except Un as e: return dict(ok=False, error='Un: %s' % e)
    d = Path(tempfile.mkdtemp(prefix=tag + '-', dir=work))
    try:
        (d / 'p.cpp').write_text(cpp)
        args = CXX + (['-DMT_TRACE'] if trace else []) + [str(d / 'p.cpp'), '-o', str(d / 'p')]
        p = subprocess.run(args, capture_output=True, text=True)
        t1 = time.time()
        if p.returncode != 0:
            err = [l for l in p.stderr.split('\n') if 'error' in l][:6]
            return dict(ok=False, error='compile: ' + ' | '.join(err), cpp=str(d / 'p.cpp'))
        q = subprocess.run(['nice', '-n', '19', str(d / 'p'), str(n), str(seed), repr(tol), str(texq), str(int(ignorenf)), str(int(calm)), str(noise)], capture_output=True, text=True)
        t2 = time.time()
        if q.returncode != 0:
            return dict(ok=False, error='run: exit %d %s' % (q.returncode, q.stderr[-200:]), cpp=str(d / 'p.cpp'))
        lines = q.stdout.strip().split('\n')
        r = json.loads(re.sub(r':(-?)(inf|nan)\b', lambda m: ':' + m[1] + ('Infinity' if m[2] == 'inf' else 'NaN'), lines[-1]))
        r['trace'] = [l for l in lines[:-1] if l.startswith('TRACE')]
        r['ok'] = True; r['tcompile'] = t1 - t0; r['trun'] = t2 - t1; r['cpp'] = str(d / 'p.cpp')
        # coverage numbers against text A's blocks
        bl = meta['blocks']; cnt = r['cov']; ran = {i + 1 for i, c in enumerate(cnt) if c}; allb = len(bl)
        r['blocks'] = allb; r['blocks_ran'] = len(ran)
        r['blocks_ran_any'] = len(set(r['covany']))
        r['big_missing'] = [(b['line'], b['n']) for b in bl if b['id'] not in ran and b['n'] > 20]
        r['thin'] = sorted((cnt[b['id'] - 1], b['line'], b['n']) for b in bl if 0 < cnt[b['id'] - 1] < max(20, r['compared'] // 500))
        r['tracenames'] = meta['trace']
        r['nloops'] = meta['nloops']
        return r
    finally:
        if not keep and d.exists(): shutil.rmtree(d, ignore_errors=True)


def outermost(bl_missing, text):
    """large missing blocks, outermost only: a block nested in another reported one is dropped"""
    L = text.split('\n'); res = []
    ends = {}
    for line, n in bl_missing:
        d = 0; e = line - 1
        for i in range(line - 1, len(L)):
            d += L[i].count('{') - L[i].count('}')
            if d <= 0: e = i + 1; break
        ends[line] = e
    for line, n in sorted(bl_missing):
        if any(o < line <= ends[o] for o, _ in bl_missing if o != line): continue
        res.append((line, n))
    return res


def guard_chain(L, line, depth=4):
    """headers (if/else lines) of the blocks that enclose the block opened at 1-based `line`, innermost first"""
    out = []; d = 0
    for i in range(line - 1, -1, -1):
        d += L[i].count('}') - L[i].count('{')
        if d < 0 and L[i].strip().startswith('{'):
            hdr = L[i - 1].strip() if i > 0 else ''
            out.append(f'{i}:{hdr[:60]}'); d = 0
            if len(out) >= depth: break
    return out


def verdict(r, tol):
    if not r['ok']: return 'ERROR'
    if r['compared'] == 0: return 'NOTCOMP'
    return 'FAIL' if r['bad'] or r['extraReads'] else 'PASS'


def explain(r, ta, tb, tol):
    out = []
    out.append(f"compared {r['compared']}/{r['n']}  gave up A {r['gaveA']} B {r['gaveB']}  discarded {r['discarded']}  differing {r['bad']}"
               f"{' (discard flags differ %d)' % r['discMismatch'] if r['discMismatch'] else ''}")
    out.append(f"finite pairs: max abs diff {r['maxabs']:.6g}  max rel diff {r['maxrel']:.6g} (|a-b|/max(1,|a|,|b|); pure relative {r['maxrelpure']:.6g}); components with NaN/inf on one side only: {r['nonfinite']}")
    if r['extraReads']: out.append(f"reads that the original does not do: in {r['extraReads']} samples, first seed {r['extraSeed']} at {r['extraAt']} (c = uniform buffer, s = storage buffer)")
    if r['firstBad'] >= 0:
        out.append(f"first bad: sample {r['firstBad']} seed {r['firstSeed']} (replay: --seed {r['firstSeed']} --n 1 --trace) component {r['firstComp']} a={r['fa']:.9g} b={r['fb']:.9g}")
    gl = [(i + 1, v) for i, v in enumerate(r['gaveLoopA']) if v]
    if gl: out.append('gave up by loop (A): ' + ', '.join(f'loop {i}: {v}' for i, v in gl))
    out.append(f"coverage (compared samples): blocks {r['blocks_ran']}/{r['blocks']}  ({r['blocks_ran_any']} in any non-given-up sample)  loops {r['nloops']}")
    big = outermost(r['big_missing'], ta)
    if big: out.append('large blocks never run (line:statements): ' + ', '.join(f'{a}:{b}' for a, b in big[:12]) + (' ...' if len(big) > 12 else ''))
    if big and os.environ.get('DT_GUARDS'):
        L = ta.split('\n')
        for a, b in big[:12]: out.append(f'  block {a}: ' + ' | '.join(guard_chain(L, a)))
    if r.get('thin'): out.append(f"blocks run in fewer than {max(20, r['compared'] // 500)} compared samples ({len(r['thin'])}; samples:line:statements): " + ', '.join(f'{c}:{a}:{b}' for c, a, b in r['thin'][:10]) + (' ...' if len(r['thin']) > 10 else ''))
    out.append(f"time: compile {r['tcompile']:.1f}s run {r['trun']:.1f}s")
    return '\n'.join(out)


def trace_report(r, ta, tb, comp):
    """one differing sample: the variables whose last value differs, and the output expression of both texts with the values behind it"""
    names = {v: k for k, v in (r.get('tracenames') or {}).items()}
    vals = {}
    for l in r.get('trace', []):
        p = l.split(); f = [float(x.replace('inf', 'Infinity').replace('nan', 'NaN')) for x in p[4:12]]
        vals[names.get(int(p[1]), '?')] = (int(p[2]), int(p[3]), f[:4], f[4:])
    LA = ta.split('\n'); LB = tb.split('\n'); first = {}
    NAMES = re.compile(r'(?<![\w.])((?:_|v|p_?)[0-9]\w*|lf\d+)\b')
    for i, l in enumerate(LA):
        for m in NAMES.finditer(l): first.setdefault(m[1], i + 1)
    out = []
    rows = sorted((first.get(nm, 10 ** 9), nm) for nm, v in vals.items() if v[0] and v[1] and v[2] != v[3] and not all(x != x for x in v[2] + v[3]) and v[2] != v[3])
    out.append(f'{len(rows)} variables written by both texts end with different values; first by line of A:')
    for ln, nm in rows[:5]: out.append(f'  line {ln} {nm}: A {vals[nm][2][0]:.9g} B {vals[nm][3][0]:.9g}')
    if comp is None or comp < 0: return out
    fields = list(dict.fromkeys(re.findall(r'^\s*out\.(\w+)[. =]', ta, flags=re.M)))
    fld = fields[comp // 4]; c = 'xyzw'[comp % 4]
    pat = re.compile(r'^\s*out\.%s\.%s = (.*);\s*$' % (fld, c))

    def show(tag, L, which):
        ln = next((i for i in range(len(L) - 1, -1, -1) if pat.match(L[i])), None)
        if ln is None: out.append(f'  {tag}: no out.{fld}.{c} line'); return
        out.append(f'  {tag} line {ln + 1}: {L[ln].strip()[:150]}')
        todo = [(ln, 0)]; done = set()
        defl = {}
        for i, l in enumerate(L):
            m = re.match(r'\s*(?:(?:float|int|uint|bool)[234]? )?((?:_|v|p_?)[0-9]\w*|lf\d+)(?:\.\w+)? = ', l)
            if m: defl[m[1]] = i
        while todo:
            i, dp = todo.pop(0)
            for nm in dict.fromkeys(NAMES.findall(L[i].split('=', 1)[1])):
                if nm in done: continue
                done.add(nm); v = vals.get(nm); vv = '?' if not v else '%.9g' % (v[2][0] if which == 0 else v[3][0])
                bonly = which == 1 and nm not in first
                out.append(f'    {nm} = {vv}{" (only in B)" if bonly else ""}' + (f'  <- {L[defl[nm]].strip()[:110]}' if (bonly or (v and v[0] and v[1] and v[2] != v[3])) and nm in defl else ''))
                if (bonly or (v and v[0] and v[1] and v[2] != v[3])) and nm in defl and dp < 3: todo.append((defl[nm], dp + 1))
    show('A', LA, 0); show('B', LB, 1)
    return out


# ---------------------------------------------------------------- batch
def joined(texts):
    """The parts of a shader (shader_opt/fission.py) as one text: each part in front of the last is a function, and its result
    stands for the numbers in the tile. They stay floats here, so the result must be that of the whole shader bit for bit."""
    entry = re.compile(r'^\[\[early_fragment_tests\]\] fragment (\w+) main0\(([^\n]*)\)$', re.M)
    own = lambda text: re.sub(r', dm_px_t dm_in \[\[imageblock_data\]\]', '', text)
    m = entry.search(texts[-1]); inputs = own(m[2])
    names = ', '.join(re.sub(r'\s*\[\[.*', '', p).split()[-1].lstrip('&*') for p in re.split(r',\s*(?![^\[]*\]\])', inputs))
    head = texts[-1][:m.start()].replace('half h', 'float h')
    call, functions = '', []
    for k, text in enumerate(texts[:-1], 1):
        e = entry.search(text)
        functions.append(f'static inline __attribute__((always_inline))\ndm_px_out dm_part{k}({inputs}' + (', dm_px_t dm_in' if k > 1 else '') + ')' + re.sub(r'= half\(clamp\((\w+), [^()]*\)\);', r'= \1;', text[e.end():]))
        call = f'dm_part{k}({names}{", " + call + ".px" if call else ""})'
    body = texts[-1][m.end():].replace('{', '{\n    dm_px_t dm_in = ' + call + '.px;', 1)
    return head + '\n'.join(functions) + f'\nfragment main0_out main0({inputs})' + body


def test_parts(a):
    sys.path.insert(0, str(HERE.parent))
    import shader_opt

    def one(f):
        text = Path(f).read_text(); texts = shader_opt.parts(text, True)
        return f, texts and run_pair(text, joined(texts), a.n, a.tol, a.seed, a.texq, ignorenf=a.ignore_nonfinite, calm=a.calm, work=DT, keep=a.keep, tag='parts')
    worst = 0
    with cf.ThreadPoolExecutor(min(a.j, 3)) as ex:
        for f, r in ex.map(one, a.files):
            v = verdict(r, a.tol) if r else 'WHOLE'
            worst = max(worst, {'PASS': 0, 'WHOLE': 0, 'FAIL': 1}.get(v, 2))
            print(v, Path(f).stem[:16], '' if not r else r.get('error', '')[:300] if not r['ok'] else f"compared {r['compared']} bad {r['bad']} maxrel {r['maxrel']:.3g} extra reads {r['extraReads']} blocks {r['blocks_ran']}/{r['blocks']}", flush=True)
    sys.exit(worst)


def originals(folder):
    """sha256 of the bytes -> the files of `folder` that hold them"""
    m = {}
    for p in sorted(Path(folder).glob('*.metal')):
        m.setdefault(hashlib.sha256(p.read_bytes()).hexdigest(), []).append(p)
    return m


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('files', nargs='*'); ap.add_argument('--parts', action='store_true'); ap.add_argument('--set'); ap.add_argument('--originals', help='folder of the original texts (with --set)'); ap.add_argument('-j', type=int, default=3)
    ap.add_argument('--n', type=int, default=20000); ap.add_argument('--tol', type=float, default=0.0)
    ap.add_argument('--seed', type=int, default=1); ap.add_argument('--texq', type=int, default=0)
    ap.add_argument('--noise', type=int, default=0, help='runs of the original with rounding noise for each differing sample (for a text with relaxed math)')
    ap.add_argument('--ignore-nonfinite', action='store_true'); ap.add_argument('--calm', action='store_true', help='no values up to 1000 (less cancellation when a rewrite regroups sums)'); ap.add_argument('--only'); ap.add_argument('--trace', action='store_true'); ap.add_argument('--keep', action='store_true')
    a = ap.parse_args()
    DT.mkdir(exist_ok=True)
    if a.parts:
        test_parts(a)
    if a.set:
        if not a.originals: ap.error('--set needs --originals')
        orig = originals(a.originals); jobs = []
        for p in sorted(Path(a.set).glob('*.metal')):
            k = p.stem
            if k not in orig: print('no original for', p.name); continue
            if a.only and not any(q.name.startswith(o) for q in orig[k] for o in a.only.split(',')) and not any(k.startswith(o) for o in a.only.split(',')): continue
            jobs.append((orig[k][0], p))
        print(f'{len(jobs)} pairs, n={a.n}, j={min(a.j, 3)}', flush=True)
        results = []

        def one(j):
            o, p = j
            ta = o.read_text(); tb = p.read_text()
            r = run_pair(ta, tb, a.n, a.tol, a.seed, a.texq, ignorenf=a.ignore_nonfinite, calm=a.calm, work=DT, tag=o.name[:8], noise=a.noise)
            return o, p, r
        with cf.ThreadPoolExecutor(min(a.j, 3)) as ex:
            for o, p, r in ex.map(one, jobs):
                v = verdict(r, a.tol)
                extra = (f" seed {r['firstSeed']} maxrel {r['maxrel']:.3g}" if r['bad'] else '') + (f" extra reads {r['extraReads']} at {r['extraAt']}" if r['extraReads'] else '') if v == 'FAIL' else (' ' + r.get('error', '')[:120] if v == 'ERROR' else '')
                if r['ok']: extra += f" compared {r['compared']} gaveup {r['gaveA']} blocks {r['blocks_ran']}/{r['blocks']}" + (f" nonfinite {r['nonfinite']}" if r['nonfinite'] else '') + (f" by rounding {r['byNoise']}" if r['byNoise'] else '') + (f" with overflow {r['overflow']}" if r['overflow'] else '')
                print(f'{v:7s} {o.name[:16]} {extra}', flush=True)
                results.append((o, p, r, v))
        cnt = {}
        for o, p, r, v in results: cnt[v] = cnt.get(v, 0) + 1
        print('SUMMARY', cnt, '| pairs with NaN/inf-only differences:', sum(1 for x in results if x[2]['ok'] and x[2]['nonfinite']))
        for o, p, r, v in results:
            if v == 'FAIL': print(f"  failed: {o.name[:24]} first bad seed {r['firstSeed']} (sample {r['firstBad']}) bad {r['bad']}/{r['compared']} maxrel {r['maxrel']:.3g} extra reads {r['extraReads']} at {r['extraAt']}")
        for o, p, r, v in results:
            if v in ('NOTCOMP', 'ERROR'): print(f"  not comparable: {o.name[:24]} {v} {r.get('error', 'no compared sample')[:200]}")
        ok = [x for x in results if x[2]['ok']]
        ok.sort(key=lambda x: -x[2]['maxrel'])
        print('worst relative differences:')
        for o, p, r, v in ok[:10]: print(f"  {r['maxrel']:.4g}  {o.name[:16]}  {v}")
        if ok:
            tot = sum(x[2]['blocks_ran'] for x in ok); al = sum(x[2]['blocks'] for x in ok)
            print(f'coverage blocks run / all (sum over pairs): {tot}/{al}')
        return
    if len(a.files) != 2: ap.error('give <orig.metal> <new.metal> or --set')
    ta = Path(a.files[0]).read_text(); tb = Path(a.files[1]).read_text()
    r = run_pair(ta, tb, a.n, a.tol, a.seed, a.texq, a.trace, a.ignore_nonfinite, a.calm, work=DT, keep=a.keep, noise=a.noise)
    if not r['ok']:
        print('ERROR', r['error']); print(r.get('cpp', '')); sys.exit(2)
    print(verdict(r, a.tol)); print(explain(r, ta, tb, a.tol))
    if a.trace:
        print('\n'.join(trace_report(r, ta, tb, r['firstComp'])))
    sys.exit(1 if verdict(r, a.tol) == 'FAIL' else 0)


if __name__ == '__main__':
    main()
