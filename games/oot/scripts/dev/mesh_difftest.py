#!/usr/bin/env python3
"""mesh_difftest.py: offline differential test of two texts of a translated mesh shader on the CPU, or of one text and the
kernel and vertex function that shader_opt/meshdraw.py makes of it (--draw).

  single:  python3 games/oot/scripts/dev/mesh_difftest.py <orig.metal> <new.metal> [--n N] [--seed S]
  batch:   python3 games/oot/scripts/dev/mesh_difftest.py --set <folder of new texts> --originals <folder of the original texts> [-j 6] [--n N]
           (a new text names its original by the first 12 digits of the original's SHA-256 at the end of its name)
  draws:   python3 games/oot/scripts/dev/mesh_difftest.py --draw [-j 6] [--n N] <text.metal> ...

Both texts become C++ in namespaces A and B. One sample is one mesh threadgroup: 32 lanes, each a thread, of which one runs at
a time, the last lane first; at a barrier or a lane function (simd_max, simd_any, a ballot, a shuffle) a lane waits for the others that reach the same
place, as on the GPU. The lanes past the last vertex compute that vertex again, and in the original text the last writer wins.
The new text lets only the lane that owns the vertex write; the test takes that condition out, so both have the same writers. Buffers and textures give random values that depend on the seed, the buffer and the index only.
Compared bit for bit: the number of triangles, their corners, the stores into buffers, and every vertex that the new text sets. A vertex of a triangle
that the new text does not set must be one that the original never wrote (zero after its clear); such samples are counted.
A loop that turns more than 40 times ends the sample, and so does a vertex, triangle or input number that does not exist
(random inputs give it, the game does not: the original then writes over other parts of its own memory). Exit code: 0 all equal, 1 differences, 2 error.

--draw: the kernel runs for the same mesh workgroup, at a random place among others of the draw. Every corner of every triangle must name its
vertex; for every vertex that the mesh shader sets the vertex function must return the same numbers, bit for bit; the triangles past the last
one must have one corner three times; and the kernel must write no index and no vertex that belongs to another workgroup."""
import argparse, concurrent.futures as cf, hashlib, re, subprocess, sys, tempfile
from pathlib import Path
HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import shader_difftest as base

RUN = r'''
#include <condition_variable>
#include <mutex>
#include <pthread.h>
#include <functional>
#include <map>
#include <cstdio>
#include <cstdlib>
#include <sys/mman.h>
typedef unsigned char uchar; typedef uint atomic_uint; typedef uint64_t ulong; enum { memory_order_relaxed };
using dt_u2 = uint2; using dt_u3 = uint3; using dt_u4 = uint4;
template <class V> static V dt_load(uint64_t a) { V v; for (int i = 0; i < mtd::nel<V>(); i++) v[i] = ((const uint32_t*)a)[i]; return v; }
static uint64_t g_seed; int g_texq = 0; bool g_discard, g_gave_up; int g_gave_loop; std::vector<MtRead>* g_reads = new std::vector<MtRead>;
static uint32_t dt_word(uint64_t id, int64_t at) {   // 0, a small number, four small bytes, a float or random bits
    uint64_t x = mt_mix(g_seed * 0x9e3779b97f4a7c15ull ^ mt_mix(id * 0x1000193ull + 77) ^ mt_mix((uint64_t)at * 0x2545F4914F6CDD1Dull + 5));
    uint32_t v = (uint32_t)(x >> 32); int k = (int)(x & 15);
    if (k < 4) return 0; if (k < 8) return v % 60; if (k < 12) return v & 0x3f3f3f3f;
    if (k < 15) { float f = ((int)(v % 4001) - 2000) / 250.0f; return __builtin_bit_cast(uint32_t, f); } return v;
}
static uint64_t dt_pool(uint64_t lo) { static uint32_t* w; if (!w) { w = new uint32_t[(1 << 18) + 8192]; for (int i = 0; i < (1 << 18) + 8192; i++) w[i] = dt_word(31337, i); } return (uint64_t)(w + (mt_mix(lo ^ g_seed * 977) & 4095)); }
template <class T> struct dt_buf {   // a buffer: every index has a value
    uint64_t id = 0;
    template <class I> const T& operator[](I i) const { static thread_local T ring[256]; static thread_local int at; T& r = ring[at++ & 255]; uint32_t w[sizeof(T) / 4]; for (size_t k = 0; k < sizeof(T) / 4; k++) w[k] = dt_word(id, (int64_t)i * (int64_t)(sizeof(T) / 4) + (int64_t)k); memcpy(&r, w, sizeof r); return r; }
};
template <class T> static void dt_fill(dt_buf<T>& b, uint64_t id) { b.id = id; }
template <class T> static void dt_fill(T& x, uint64_t id) { uint32_t w[(sizeof(T) + 3) / 4]; for (size_t k = 0; k < sizeof w / 4; k++) w[k] = dt_word(id, (int64_t)k); memcpy(&x, w, sizeof x); }
// 32 lanes, one at a time
struct Group {
    std::mutex m; std::condition_variable cv[32]; int state[32];   // 0 can run, 1 waits, 2 ended
    int site[32]; uint32_t in[32], arg[32], out[32]; int kind[32]; int turn = 0; std::map<int, std::vector<char>> shared; uint32_t* scratch = nullptr; bool outside = false;
    ~Group() { if (scratch) munmap(scratch, 17ull << 30); }
    uint32_t np = 0; std::map<std::pair<int, int64_t>, uint32_t> stored; std::map<uint32_t, uint32_t> index; std::map<uint32_t, std::vector<uint32_t>> vertex; int groupid = 0;
    void next(std::unique_lock<std::mutex>& l, int me) {
        for (int i = 1; i <= 32; i++) { int k = (me - i + 64) % 32; if (state[k] == 0) { turn = k; cv[k].notify_one(); return; } }
        int s = 1 << 30; for (int k = 0; k < 32; k++) if (state[k] == 1 && site[k] < s) s = site[k];
        if (s == 1 << 30) { turn = -1; return; }
        uint32_t mx = 0, any = 0, bal = 0; for (int k = 0; k < 32; k++) if (state[k] == 1 && site[k] == s) { mx = std::max(mx, in[k]); any |= in[k] != 0; bal |= (in[k] != 0) << k; }
        int first = -1; for (int k = 0; k < 32; k++) if (state[k] == 1 && site[k] == s) { out[k] = kind[k] == 1 ? mx : kind[k] == 2 ? any : kind[k] == 3 ? bal : kind[k] == 4 ? in[arg[k] & 31] : 0; first = k; }
        for (int k = 0; k < 32; k++) if (state[k] == 1 && site[k] == s) state[k] = 0;
        turn = first; cv[first].notify_one();
    }
};
static Group* G; static thread_local int dt_me;
static bool dt_in(uint n, uint most) { if (n < most) return true; G->outside = true; return false; }
static void dt_store(int buffer, int64_t at, uint32_t v) { G->stored[{buffer, at}] = v; }
static uint32_t dt_sync(int site, int kind, uint32_t v, uint32_t arg = 0) {
    Group* g = G; std::unique_lock<std::mutex> l(g->m); int me = dt_me; g->state[me] = 1; g->site[me] = site; g->kind[me] = kind; g->in[me] = v; g->arg[me] = arg;
    g->next(l, me); g->cv[me].wait(l, [&] { return g->turn == me && g->state[me] == 0; }); return g->out[me];
}
template <class T> static T& dt_shared(int id) { auto& v = G->shared[id]; if (v.size() < sizeof(T)) v.assign(sizeof(T), (char)0xab); return *reinterpret_cast<T*>(v.data()); }
struct Lane { Group* g; std::function<void(int)>* f; int k; };
static void* run_lane(void* p) {
    Lane& a = *(Lane*)p; Group& g = *a.g; int k = dt_me = a.k; { std::unique_lock<std::mutex> l(g.m); g.cv[k].wait(l, [&] { return g.turn == k; }); }
    try { (*a.f)(k); } catch (GaveUp&) {}
    std::unique_lock<std::mutex> l(g.m); g.state[k] = 2; g.next(l, k); return nullptr;
}
static void run_group(Group& g, std::function<void(int)> f) {
    G = &g; for (int k = 0; k < 32; k++) g.state[k] = 0; g.turn = 31; pthread_t t[32]; Lane lane[32]; pthread_attr_t a; pthread_attr_init(&a); pthread_attr_setstacksize(&a, 64 << 20);
    for (int k = 0; k < 32; k++) { lane[k] = {&g, &f, k}; pthread_create(&t[k], &a, run_lane, &lane[k]); }
    for (int k = 0; k < 32; k++) pthread_join(t[k], nullptr);
}
template <class T> static T simd_shuffle_(int site, T v, uint lane) { return __builtin_bit_cast(T, dt_sync(site, 4, __builtin_bit_cast(uint32_t, v), lane)); }
template <class V> static V popcount(V x) { return (V)__builtin_popcount((uint32_t)x); }
template <class V> static V clz(V x) { return (V)((uint32_t)x ? __builtin_clz((uint32_t)x) : 32); }
template <class V> static V ctz(V x) { return (V)((uint32_t)x ? __builtin_ctz((uint32_t)x) : 32); }
template <class V> static V reverse_bits(V x) { return (V)__builtin_bitreverse32((uint32_t)x); }
static uint mulhi(uint a, uint b) { return uint(uint64_t(a) * b >> 32); }
static int mulhi(int a, int b) { return int(int64_t(a) * b >> 32); }
template <class T> static uint atomic_fetch_add_explicit(T* p, uint v, int) { uint o = *p; *p += v; return o; }
template <class T> static uint atomic_exchange_explicit(T* p, uint v, int) { uint o = *p; *p = v; return o; }
template <class T> static void atomic_store_explicit(T* p, uint v, int) { *p = v; }
namespace metal { enum topology { triangle }; }
template <class V, class P, int NV, int NP, int T> struct dt_mesh {
    void set_vertex(uint i, V v) { if (i >= NV) { G->np = ~0u; return; } std::vector<uint32_t> w(sizeof(V) / 4); memcpy(w.data(), &v, sizeof v); G->vertex[i] = w; }
    void set_index(uint i, uint x) { if (i < NP * 3) G->index[i] = x; else G->np = ~0u; }
    void set_primitive_count(uint n) { G->np = n; }
};
'''


# --draw: where the workgroup lies among those of its draw, and the areas that the kernel writes
DRAW = r'''
struct { uint32_t place[5]; std::vector<uint32_t> index, words; std::vector<float> area; } g_draw;
'''


def raw_reads(cpp):
    """A read through an address of the game gives a number that depends on the address alone."""
    while m := re.search(r'\*\(reinterpret_cast<(?:const |device |constant )*uint\*>\(', cpp):
        depth, i = 2, m.end()
        while depth:
            depth += (cpp[i] == '(') - (cpp[i] == ')')
            i += 1
        cpp = cpp[:m.start()] + 'dt_word(7777, ' + cpp[m.end():i - 1] + cpp[i:]
    return cpp


def convert(text, space):
    """The text as C++; the lane functions get the number of their place in the text."""
    lines = text.split('\n')
    keep = [lines[a:b] for a, b in base.items_of(lines) if not re.search(r'\bspvSubgroup(Shuffle|Ballot)\b|\[\[object\]\]', base.head_of(lines, a, b))]
    text = '\n\n'.join('\n'.join(k) for k in keep)
    # a read through a guest address: every address lies in a buffer of random words
    text = re.sub(r'(dm_rec dm_find\(ulong tab, ulong a\) \{\n).*?\n\}(?=\n)', r'\1    ulong lo = a & ~0xfffffull; return dm_rec{lo, 0x100000, dt_pool(lo) - lo, 0};\n}', text, count=1, flags=re.S)
    text = re.sub(r'\buint([234])\(\*reinterpret_cast<[\w ]*\bpacked_uint\1\*>\(', r'dt_load<dt_u\1>((', text)
    text = re.sub(r'\s*\[\[[^\[\]]*(?:\[[^\[\]]*\][^\[\]]*)*\]\]', lambda m: '' if m[0].strip() != '[[mesh]]' else '\n', text)
    text = re.sub(r'\bobject_data ', '', text).replace('spvUnsafeArray<', 'dt_arr<')
    n = [0]

    def shared(m):
        n[0] += 1
        return f'{m[1]}{m[2]}& {m[3]} = dt_shared<{m[2]}>({n[0]});'
    text = re.sub(r'(\n\s*)threadgroup ([\w<>, ]+?) (\w+);', shared, text)
    text = re.sub(r'\bthreadgroup (?=\w)', '', text)
    text = re.sub(r'threadgroup_barrier\([^()]*(?:\([^()]*\))?[^()]*\);', 'dt_sync(__LINE__, 0, 0);', text)
    text = re.sub(r'\bsimd_max\(', 'dt_sync(__LINE__, 1, ', text)
    text = re.sub(r'\bsimd_any\(', '(bool)dt_sync(__LINE__, 2, ', text)
    text = re.sub(r'\bspvSubgroupBallot\(', 'dt_ballot(__LINE__, ', text)
    text = re.sub(r'\bspvSubgroupShuffle\(', 'simd_shuffle_(__LINE__, ', text)
    text = re.sub(r'^(\s*)\(\*spvDescriptorSet0\.cp_s(\d+)\)\._m0\[(.*?)\] = (.*);$', r'\1dt_store(\2, \3, \4);', text, flags=re.M)
    text = text.replace('metal::mesh<', 'dt_mesh<').replace('metal::topology::triangle', 'metal::triangle')
    cpp, _ = base.prep(text)
    cpp = raw_reads(cpp)
    cpp = cpp.replace('constexpr sampler', 'const sampler').replace('dm_vertex_t,void,', 'dm_vertex_t,int,')
    cpp = re.sub(r'\n\s*wa<(\w+), \d+> (_m\d+);', r'\n    dt_buf<\1> \2;', cpp)
    cpp = re.sub(r'(_m0)\.a\[', r'\1[', cpp)
    return cpp


def entry(text):
    m = re.search(r'\[\[mesh\]\] \w+ main0\(([^\n]*?)\)(?:\n| \{)', text)
    out = []
    depth, at = 0, 0
    s = m[1]
    for i, c in enumerate(s + ','):
        if c in '([<':
            depth += 1
        elif c in ')]>':
            depth -= 1
        elif c == ',' and depth == 0:
            out.append(s[at:i].strip())
            at = i + 1
    return out


def driver(text, space, draw=None):
    """The function that runs one lane of main0 with the inputs of a sample. draw: 'kernel' or 'vertex' for the texts of meshdraw.py."""
    args = []
    for p in entry(text):
        name = re.sub(r'\s*\[\[.*', '', p).split()[-1].lstrip('*&')
        if 'spvDescriptorSetBuffer' in p: args.append('set')
        elif 'thread_index_in_simdgroup' in p or 'thread_position_in_threadgroup' in p: args.append('uint3{(uint)lane, 0, 0}' if p.startswith('uint3') else '(uint)lane')
        elif 'threadgroup_position_in_grid' in p: args.append('uint3{tg, 0, 0}' if p.startswith('uint3') else 'tg')
        elif name == 'dm_id': args.append('tg')
        elif name == 'dm_place': args.append('*(dm_place_t*)g_draw.place')
        elif name in ('dm_index', 'dm_words'): args.append(f'g_draw.{name[3:]}.data()')
        elif name == 'dm_area': args.append('(float4*)g_draw.area.data()')
        elif p.startswith('dm_mesh_t'): args.append('dm_mesh_t{}')
        elif 'dm_payload_t' in p: args.append('payload')
        elif 'dm_block_t' in p: args.append('block')
        elif 'dm_first' in p: args.append('first')
        elif 'dm_scratch' in p: args.append('scratch')
        else: raise base.Un('entry parameter ' + p[:60])
    body = re.search(r'struct spvDescriptorSetBuffer0\s*\{(.*?)\n\};', text, re.S)
    body, init = body[1] if body else '', []
    for m in re.finditer(r'\n\s*(?:const |constant |device )*([\w<>:, ]+?)\s*(\*?)\s*(\w+) \[\[id\((\d+)\)\]\]', body):
        kind, ptr, name, num = m[1], m[2], m[3], int(m[4])
        if ptr:
            fields = re.findall(r'\b(_m\d+)\b', re.search(rf'struct {kind}\s*\{{(.*?)\n\}};', text, re.S)[1])
            init.append(f'static {kind} o_{name}; set.{name} = &o_{name}; ' + ' '.join(f'dt_fill(o_{name}.{f}, {num * 64 + i});' for i, f in enumerate(fields)))
        else: init.append(f'set.{name}.id = {num};')
    task = 'dm_payload_t& dm_payload' in text and not draw
    if draw == 'vertex':
        return (('static spvDescriptorSetBuffer0 set;\n' if body else '') + 'static uint first[1];\nstatic void prepare() {\n    first[0] = dt_word(9997, 0) % 100; ' + '\n    '.join(init)
                + f'\n}}\nstatic std::vector<uint32_t> point(uint tg) {{ const int lane = 0; auto v = main0({", ".join(args)}); std::vector<uint32_t> w(sizeof v / 4); memcpy(w.data(), &v, sizeof v); return w; }}\n')
    return ('static void run(Group& g, uint tg) {\n    static spvDescriptorSetBuffer0 set; ' + '\n    '.join(init) +
            (f'\n    static dm_payload_t payload; for (size_t i = 0; i < sizeof(payload.w) / 4; i++) payload.w[i] = dt_word(9999, i) % 5000;' if task else ('' if draw else '\n    static dm_block_t block; block.base = dt_word(9998, 0) % 3 * 1024;') + '\n    static uint first[1]; first[0] = dt_word(9997, 0) % 100;') +
            '\n    uint* scratch = g.scratch = (uint*)mmap(nullptr, 17ull << 30, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0); for (int i = 8192; i < 8192 + 4096 * 4; i++) scratch[i] = 0xabababab; scratch[1] = 3; scratch[2] = 4096;'
            f'\n    run_group(g, [&](int lane) {{ main0({", ".join(args)}); }});\n}}\n')


# an array that notes a number outside of it instead of reaching other memory
ARRAY = '''static void dt_left();
template <class T, size_t N> struct dt_arr {
    T elements[N ? N : 1];
    T& operator[](size_t i) { if (i < N) return elements[i]; dt_left(); static thread_local T none; none = T{}; return none; }
    const T& operator[](size_t i) const { if (i < N) return elements[i]; dt_left(); static const T none{}; return none; }
};
'''


MAIN = r'''
int main(int c, char** v) {
    long n = atol(v[1]), s0 = atol(v[2]); long bad = 0, void_ = 0, outside = 0, tri = 0, verts = 0, unset = 0, dup = 0; long firstbad = -1; char why[200] = "";
    for (long s = s0; s < s0 + n; s++) {
        g_seed = (uint64_t)s; g_gave_up = false; Group a, b; uint tg = (uint)(dt_word(4242, 0) % 50); A::run(a, tg); bool ga = g_gave_up; g_gave_up = false; B::run(b, tg); g_reads->clear();
        if (ga || g_gave_up) { void_++; continue; }
        if (a.outside || b.outside) { outside++; continue; }
        char w[200] = "";
        if (a.np != b.np) snprintf(w, 200, "triangles %u %u", a.np, b.np);
        for (uint i = 0; i < a.np * 3 && i < 2000 && !*w; i++) { uint x = a.index.count(i) ? a.index[i] : 0, y = b.index.count(i) ? b.index[i] : 0; if (x != y) snprintf(w, 200, "corner %u: %u %u (set %d)", i, x, y, (int)b.index.count(i)); }
        for (auto& e : b.vertex) { verts++; if (*w) break; auto& x = a.vertex[e.first]; for (size_t k = 0; k < e.second.size(); k++) { float p = __builtin_bit_cast(float, x[k]), q = __builtin_bit_cast(float, e.second[k]); if (x[k] != e.second[k] && !(p != p && q != q)) { snprintf(w, 200, "vertex %u word %zu: %g %g", e.first, k, p, q); break; } } }
        for (uint i = 0; i < a.np * 3 && i < 2000 && !*w; i++) { uint x = a.index.count(i) ? a.index[i] : 0; if (!b.vertex.count(x) && a.vertex.count(x)) { bool z = true; for (size_t k = 0; k + 4 <= a.vertex[x].size() && k < 4; k++) z &= a.vertex[x][k] == 0; if (z) unset++; else snprintf(w, 200, "vertex %u is not set", x); } }
        if (!*w && a.stored != b.stored) snprintf(w, 200, "the stores into buffers differ (%zu, %zu)", a.stored.size(), b.stored.size());
        tri += a.np;
        if (*w) { bad++; if (firstbad < 0) { firstbad = s; strcpy(why, w); } }
    }
    printf("%ld %ld %ld %ld %ld %ld %ld %s\n", bad, void_, outside, tri, verts, unset, firstbad, why); return bad ? 1 : 0;
}
'''


DRAW_MAIN = r'''
static uint name(uint any, uint first, uint slot, uint v) { return AGAIN ? (any & ~127u) | v : first + (slot * VERTICES + v) * FLOATS; }   // the index of vertex v
int main(int c, char** v) {
    long n = atol(v[1]), s0 = atol(v[2]); long bad = 0, void_ = 0, outside = 0, tri = 0, unset = 0, points = 0; long firstbad = -1; char why[200] = "";
    for (long s = s0; s < s0 + n; s++) {
        g_seed = (uint64_t)s; g_gave_up = false; Group a, b; uint tg = (uint)(dt_word(4242, 0) % 50); A::run(a, tg); bool ga = g_gave_up; g_gave_up = false;
        auto r = [&](int i, uint m) { return dt_word(4243, i) % m; };
        uint groups = WORDS ? 1 + r(0, 5) : 0, mine = WORDS ? r(1, groups) : 0, base = r(2, 7), payload = base + groups + 1 + r(3, 5), slot = tg;
        g_draw.words.assign(payload + groups * WORDS + 1, 0xabababab);
        if (WORDS) { uint at = 0; for (uint k = 0; k <= groups; k++) { g_draw.words[base + k] = at; at += k == mine ? tg + 1 + r(10 + k, 3) : r(10 + k, 4); } slot = g_draw.words[base + mine] + tg; }
        for (uint k = 0; k < groups * WORDS; k++) g_draw.words[payload + k] = k / WORDS == mine ? dt_word(9999, k % WORDS) % 5000 : dt_word(9000 + k / WORDS, k % WORDS);
        uint first = r(4, 9) * 3, vertex = r(5, 6); uint32_t place[5] = {groups, first, vertex, base, payload}; memcpy(g_draw.place, place, sizeof place);
        g_draw.index.assign(first + (slot + 2) * TRIANGLES * 3, 0xfffffff0u); std::vector<float> empty(((slot + 2) * VERTICES * FLOATS + vertex) * 4, __builtin_bit_cast(float, 0x7fabcdefu)); g_draw.area = empty;
        B::run(b, slot); ga |= g_gave_up; C::prepare(); G = &b; g_reads->clear();
        if (ga) { void_++; continue; }
        for (auto& e : a.index) a.outside |= e.first < a.np * 3 && e.second >= VERTICES;
        if (a.outside || b.outside || a.np > TRIANGLES) { outside++; continue; }
        char w[200] = ""; const uint32_t* x = g_draw.index.data() + first + slot * TRIANGLES * 3;
        for (size_t i = 0; i < g_draw.index.size() && !*w; i++) { bool own = i >= first + slot * TRIANGLES * 3 && i < first + (slot + 1) * TRIANGLES * 3; if ((g_draw.index[i] != 0xfffffff0u) != own) snprintf(w, 200, "index %zu %s", i, own ? "is not written" : "belongs to another workgroup"); }
        size_t lo = (vertex + slot * VERTICES * FLOATS) * 4, hi = lo + VERTICES * FLOATS * 4;
        for (size_t i = 0; i < g_draw.area.size() && !*w; i++) if ((i < lo || i >= hi) && memcmp(&g_draw.area[i], &empty[i], 4)) snprintf(w, 200, "vertex number %zu belongs to another workgroup", i);
        for (uint t = 0; t < TRIANGLES && !*w; t++) {
            if (t >= a.np) { if (x[t * 3] != x[t * 3 + 1] || x[t * 3] != x[t * 3 + 2]) snprintf(w, 200, "triangle %u of %u is drawn", t, a.np); continue; }
            tri++;
            for (uint k = 0; k < 3 && !*w; k++) {
                uint at = a.index.count(t * 3 + k) ? a.index[t * 3 + k] : 0; if (!a.vertex.count(at)) { unset++; continue; }
                if (x[t * 3 + k] != name(x[0], vertex, slot, at)) snprintf(w, 200, "triangle %u corner %u names vertex %x, not %u", t, k, x[t * 3 + k], at);
            }
        }
        for (auto& e : a.vertex) {
            if (*w) break;
            auto& p = e.second; auto q = C::point(name(x[0], vertex, slot, e.first)); points++;
            for (size_t i = 0; i < p.size(); i++) { float f = __builtin_bit_cast(float, p[i]), g = __builtin_bit_cast(float, q[i]); if (p[i] != q[i] && !(f != f && g != g)) { snprintf(w, 200, "vertex %u number %zu: %g %g", e.first, i, f, g); break; } }
        }
        if (!*w && a.stored != b.stored) snprintf(w, 200, "the stores into buffers differ (%zu, %zu)", a.stored.size(), b.stored.size());
        if (*w) { bad++; if (firstbad < 0) { firstbad = s; strcpy(why, w); } }
    }
    printf("%ld %ld %ld %ld %ld %ld %ld %s\n", bad, void_, outside, tri, points, unset, firstbad, why); return bad ? 1 : 0;
}
'''


def preamble():
    shim = (HERE / 'shader_difftest_shim.h').read_text()
    mix = 'static inline uint64_t mt_mix(uint64_t x) { x ^= x >> 31; x *= 0x7fb5d329728ea185ull; x ^= x >> 27; x *= 0x81dadef4bc2dd44dull; x ^= x >> 33; return x; }\n'
    return ('#include <vector>\n#include <array>\n#include <cstring>\n#include <algorithm>\n' + shim + mix + ARRAY + RUN + 'static void dt_left() { if (G) G->outside = true; }\n'
            + 'static uint4 dt_ballot(int site, bool v) { return uint4{dt_sync(site, 3, v), 0, 0, 0}; }\n')


def run_cpp(source, n, seed, keep):
    """Compiles and runs a test program: (state, the numbers it prints) or ('error', reason)."""
    work = Path(keep or tempfile.mkdtemp(prefix='mdt-'))
    work.mkdir(exist_ok=True, parents=True)
    (work / 't.cpp').write_text(re.sub(r'(uint dm_input\(.* : )0u; \}', r'\1(G->outside = true, 0u); }', source))
    c = subprocess.run(['nice', '-n', '10', 'clang++', '-std=c++20', '-O0', '-ffp-contract=off', '-fno-fast-math', '-fwrapv',
                        '-ftrivial-auto-var-init=zero',   # a value that the shader leaves unset is the same on both sides
                        '-w', '-o', str(work / 't'), str(work / 't.cpp')], capture_output=True, text=True)
    if c.returncode:
        return 'error', 'does not compile: ' + '\n'.join(c.stderr.split('\n')[:6])
    try:
        r = subprocess.run([str(work / 't'), str(n), str(seed)], capture_output=True, text=True, timeout=240)
    except subprocess.TimeoutExpired:
        return 'error', 'time'
    if not keep:
        subprocess.run(['rm', '-rf', str(work)])
    if r.returncode not in (0, 1) or not r.stdout.strip():
        return 'error', f'ended with {r.returncode} {r.stderr[:200]}'
    seen = r.stdout.split(None, 7)
    return ('FAIL' if int(seen[0]) else 'PASS'), seen


def run_draw(text, n=60, seed=1, keep=None):
    """The mesh shader text against its kernel and vertex function: ('PASS', 'FAIL' or 'error', what was seen)."""
    sys.path.insert(0, str(HERE.parent))
    from shader_opt import meshdraw
    try:
        kernel, vertex, (vertices, triangles, floats, words) = meshdraw.kernel(text), meshdraw.vertex(text), meshdraw.sizes(text)[:4]
    except meshdraw.NoDraw as e:
        return 'error', f'no compute form: {e}'
    source = preamble() + DRAW + f'enum {{ VERTICES = {vertices}, TRIANGLES = {triangles}, FLOATS = {floats}, WORDS = {words}, AGAIN = {int(meshdraw.form(text) == "again")} }};\n'
    for space, t, draw in (('A', text, None), ('B', kernel, 'kernel'), ('C', vertex, 'vertex')):
        t = re.sub(r'^(?:kernel|vertex) (?=\w+ main0\w*\()', '[[mesh]] ', re.sub(r'^kernel void dm_sizes_.*$', '', t, flags=re.M), flags=re.M)
        source += f'namespace {space} {{\n' + convert(t, space) + '\n' + driver(t, space, draw) + '}\n'
    state, seen = run_cpp(source.replace('dt_word(9998, 0) % 3 * 1024', '0') + DRAW_MAIN, n, seed, keep)
    if not isinstance(seen, list):
        return state, seen
    bad, void, outside, tri, points, unset, first, *why = seen
    return state, f'different {bad}, given up {void}, a number outside the mesh {outside}, triangles {tri}, vertices {points}, corners at a vertex nobody wrote {unset}' + (f', first at seed {first}: {why[0].strip()}' if why else '')


def run_pair(ta, tb, n=60, seed=1, keep=None):
    """The text ta against its rewritten form tb: ('PASS', 'FAIL' or 'error', what was seen)."""
    tb = re.sub(r' == gl_SubgroupInvocationID(?: \+ \d+u)? && ([\w<>()]+) < ', lambda m: ' < ', tb)   # every lane writes, as in the original
    tb = re.sub(r'^(\s*)if \((.*) < (\d+u)\) (\{ dm_vertex_t v;|dm_out\.set_index)', r'\1if (dt_in(\2, \3)) \4', tb, flags=re.M)
    state, seen = run_cpp(preamble() + ''.join(f'namespace {space} {{\n' + convert(t, space) + '\n' + driver(t, space) + '}\n' for space, t in (('A', ta), ('B', tb))) + MAIN, n, seed, keep)
    if not isinstance(seen, list):
        return state, seen
    bad, void, outside, tri, verts, unset, first, *why = seen
    return state, f'different {bad}, given up {void}, a number outside the mesh {outside}, triangles {tri}, vertices {verts}, corners at a vertex nobody wrote {unset}' + (f'; first seed {first}: {why[0].strip()}' if int(bad) else '')


def main():
    p = argparse.ArgumentParser()
    p.add_argument('texts', nargs='*')
    p.add_argument('--set'); p.add_argument('--originals', action='append', default=[]); p.add_argument('--draw', action='store_true')
    p.add_argument('--n', type=int, default=60); p.add_argument('--seed', type=int, default=1); p.add_argument('-j', type=int, default=6)
    p.add_argument('--keep'); p.add_argument('--every', type=int, default=1)
    a = p.parse_args()

    def several(pairs, run):
        count = {}
        with cf.ThreadPoolExecutor(a.j) as pool:
            for name, (k, m) in zip(pairs, pool.map(run, pairs.values())):
                count[k] = count.get(k, 0) + 1
                if k != 'PASS':
                    print(k, name, m[:300], flush=True)
        print('DONE', count)
        return 1 if set(count) != {'PASS'} else 0
    if a.draw and len(a.texts) > 1:
        return several({Path(f).stem: f for f in a.texts[::a.every]}, lambda f: run_draw(Path(f).read_text(), n=a.n, seed=a.seed))
    if a.draw:
        k, m = run_draw(Path(a.texts[0]).read_text(), n=a.n, seed=a.seed, keep=a.keep)
        print(k, m)
        return {'PASS': 0, 'FAIL': 1}.get(k, 2)
    if not a.set:
        k, m = run_pair(*(Path(f).read_text() for f in a.texts), n=a.n, seed=a.seed, keep=a.keep)
        print(k, m)
        return {'PASS': 0, 'FAIL': 1}.get(k, 2)
    names = {}
    for folder in a.originals:
        for f in Path(folder).glob('*.metal'):
            names[hashlib.sha256(f.read_bytes()).hexdigest()[:12]] = f
    pairs = [(names[f.stem[-12:]], f) for f in sorted(Path(a.set).glob('*.metal')) if f.stem[-12:] in names][::a.every]
    return several({f.stem: (o, f) for o, f in pairs}, lambda x: run_pair(*(Path(f).read_text() for f in x), n=a.n, seed=a.seed))


if __name__ == '__main__':
    sys.exit(main())
