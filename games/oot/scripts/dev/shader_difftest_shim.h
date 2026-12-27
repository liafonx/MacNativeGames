// shader_difftest_shim.h: just enough of Metal Shading Language on the CPU (clang ext vectors) to run SPIRV-Cross pixel shaders.
// Included by the translation unit that shader_difftest.py writes. Names that clash with libc/libm get an mt_ prefix in the text.
#pragma once
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <cmath>
#include <type_traits>
#include <limits>

typedef unsigned int uint;
typedef unsigned short ushort;
typedef _Float16 half;
#define VEC(E, N) E __attribute__((ext_vector_type(N)))
typedef VEC(float, 2) float2; typedef VEC(float, 3) float3; typedef VEC(float, 4) float4;
typedef VEC(int, 2) int2; typedef VEC(int, 3) int3; typedef VEC(int, 4) int4;
typedef VEC(unsigned, 2) uint2; typedef VEC(unsigned, 3) uint3; typedef VEC(unsigned, 4) uint4;
typedef VEC(_Float16, 2) half2; typedef VEC(_Float16, 3) half3; typedef VEC(_Float16, 4) half4;
typedef VEC(unsigned short, 2) ushort2; typedef VEC(unsigned short, 3) ushort3; typedef VEC(unsigned short, 4) ushort4;
typedef VEC(int, 2) bool2; typedef VEC(int, 3) bool3; typedef VEC(int, 4) bool4;

namespace mtd {
template <class V, class = void> struct is_vec : std::false_type {};
template <class V> struct is_vec<V, std::void_t<decltype(std::declval<V>()[0])>> : std::true_type {};
template <class V> using elem_t = std::remove_cv_t<std::remove_reference_t<decltype(std::declval<V>()[0])>>;
template <class V> constexpr int nel() { if constexpr (is_vec<V>::value) return (int)__builtin_vectorelements(V); else return 1; }
template <class U> constexpr bool isflt() { return (U)0.5f != (U)0; }
template <class T> constexpr bool issgn() { return (T)-1 < (T)0; }

// scalar conversion as Metal does it on Apple GPUs: float to integer saturates, NaN is 0
template <class T, class U> static inline T cvt1(U x) {
    if constexpr (isflt<U>() && !isflt<T>()) {
        float f = (float)x;
        if (f != f) return 0;
        if constexpr (sizeof(T) == 4 && issgn<T>()) { return f >= 2147483648.0f ? (T)2147483647 : f <= -2147483648.0f ? (T)(-2147483647 - 1) : (T)f; }
        else if constexpr (sizeof(T) == 4) { return f >= 4294967296.0f ? (T)4294967295u : f <= 0.0f ? (T)0 : (T)f; }
        else if constexpr (issgn<T>()) { return f >= 32767.0f ? (T)32767 : f <= -32768.0f ? (T)-32768 : (T)f; }
        else { return f >= 65535.0f ? (T)65535 : f <= 0.0f ? (T)0 : (T)f; }
    } else return (T)x;
}
template <class T, class A> static inline T cvt(A a) {
    if constexpr (is_vec<A>::value) {
        static_assert(is_vec<T>::value, "vector to scalar");
        T r = {}; for (int i = 0; i < nel<T>(); i++) r[i] = cvt1<elem_t<T>, elem_t<A>>(a[i]); return r;
    } else if constexpr (is_vec<T>::value) {
        T r = {}; elem_t<T> x = cvt1<elem_t<T>, A>(a); for (int i = 0; i < nel<T>(); i++) r[i] = x; return r;
    } else return cvt1<T, A>(a);
}
template <class E> static inline void put(E*, int&) {}
template <class E, class A, class... R> static inline void put(E* o, int& k, A a, R... r) {
    if constexpr (is_vec<A>::value) { for (int i = 0; i < nel<A>(); i++) o[k++] = cvt1<E, elem_t<A>>(a[i]); }
    else o[k++] = cvt1<E, A>(a);
    put<E>(o, k, r...);
}
template <class V, class... A> static inline V mk(A... a) {
    if constexpr (sizeof...(A) == 0) return V{};
    else if constexpr (sizeof...(A) == 1) return cvt<V, A...>(a...);
    else { elem_t<V> t[nel<V>()]; int k = 0; put<elem_t<V>>(t, k, a...); V r = {}; for (int i = 0; i < nel<V>(); i++) r[i] = t[i]; return r; }
}
template <class T, class U> static inline T as_type(U x) { static_assert(sizeof(T) == sizeof(U), "as_type size"); return __builtin_bit_cast(T, x); }

// elementwise helpers
template <class F, class V> static inline V map1(V a, F f) { if constexpr (is_vec<V>::value) { V r = {}; for (int i = 0; i < nel<V>(); i++) r[i] = f(a[i]); return r; } else return f(a); }
template <class F, class V> static inline V map2(V a, V b, F f) { if constexpr (is_vec<V>::value) { V r = {}; for (int i = 0; i < nel<V>(); i++) r[i] = f(a[i], b[i]); return r; } else return f(a, b); }
template <class F, class V> static inline V map3(V a, V b, V c, F f) { if constexpr (is_vec<V>::value) { V r = {}; for (int i = 0; i < nel<V>(); i++) r[i] = f(a[i], b[i], c[i]); return r; } else return f(a, b, c); }
// scalar argument next to a vector argument (Metal allows min(float3, float))
template <class V, class S> using vs_t = std::enable_if_t<is_vec<V>::value && !is_vec<S>::value, V>;

template <class T> static inline T smin(T a, T b) { if constexpr (isflt<T>()) return __builtin_fminf((float)a, (float)b); else return a < b ? a : b; }
template <class T> static inline T smax(T a, T b) { if constexpr (isflt<T>()) return __builtin_fmaxf((float)a, (float)b); else return a > b ? a : b; }
} // namespace mtd

// libm calls stay calls: -O1 would otherwise fold them with a different rounding or merge sin and cos into one sincos call
namespace mtd { __attribute__((noinline)) static float ni_sin(float x) { return __builtin_sinf(x); } __attribute__((noinline)) static float ni_cos(float x) { return __builtin_cosf(x); } __attribute__((noinline)) static float ni_exp2(float x) { return __builtin_exp2f(x); } __attribute__((noinline)) static float ni_log2(float x) { return __builtin_log2f(x); } }
#define MT_UN(name, expr) template <class V> static inline V name(V a) { return mtd::map1(a, [](auto x) { return (decltype(x))(expr); }); }
MT_UN(mt_floor, __builtin_floorf(x)) MT_UN(mt_trunc, __builtin_truncf(x)) MT_UN(mt_ceil, __builtin_ceilf(x)) MT_UN(mt_rint, __builtin_rintf(x))
MT_UN(mt_sqrt, __builtin_sqrtf(x)) MT_UN(mt_rsqrt, 1.0f / __builtin_sqrtf(x)) MT_UN(mt_exp2, mtd::ni_exp2(x)) MT_UN(mt_log2, mtd::ni_log2(x))
MT_UN(mt_sin, mtd::ni_sin(x)) MT_UN(mt_cos, mtd::ni_cos(x))
template <class V> static inline V mt_abs(V a) {
    return mtd::map1(a, [](auto x) { using T = decltype(x); if constexpr (mtd::isflt<T>()) return (T)__builtin_fabsf((float)x); else return (T)(x < 0 ? (T)(0 - (std::make_unsigned_t<T>)x) : x); });
}
template <class V> static inline V mt_min(V a, V b) { return mtd::map2(a, b, [](auto x, auto y) { return mtd::smin(x, y); }); }
template <class V> static inline V mt_max(V a, V b) { return mtd::map2(a, b, [](auto x, auto y) { return mtd::smax(x, y); }); }
template <class V, class S, class = mtd::vs_t<V, S>> static inline V mt_min(V a, S b) { return mt_min(a, mtd::cvt<V>(b)); }
template <class V, class S, class = mtd::vs_t<V, S>> static inline V mt_max(V a, S b) { return mt_max(a, mtd::cvt<V>(b)); }
template <class V> static inline V mt_clamp(V x, V lo, V hi) { return mt_min(mt_max(x, lo), hi); }
using ulong = uint64_t;
template <class V> static inline bool all(V a) { for (int i = 0; i < mtd::nel<V>(); i++) if (!a[i]) return false; return true; }
template <class V> static inline bool any(V a) { return !all(a == V{}); }
static inline uint clz(uint x) { return x ? (uint)__builtin_clz(x) : 32u; }
static inline int clz(int x) { return (int)clz((uint)x); }
static inline float fwidth(float x) { return fabs(sin(x)) * 0.01f + 0.001f; }   // a sample has no neighbours: any smooth function of x
template <class V, class S, class = mtd::vs_t<V, S>> static inline V mt_clamp(V x, S lo, S hi) { return mt_clamp(x, mtd::cvt<V>(lo), mtd::cvt<V>(hi)); }
template <class V> static inline V mt_fma(V a, V b, V c) { return mtd::map3(a, b, c, [](auto x, auto y, auto z) { return __builtin_fmaf(x, y, z); }); }
template <class V> static inline auto mt_isnan(V a) { return a != a; }
template <class V> static inline V spvFAdd(V a, V b) { return a + b; }  // the text has fma(1, a, b), which is a + b exactly
template <class V, class C> static inline V mt_select(V a, V b, C c) {
    if constexpr (mtd::is_vec<C>::value) { V r = {}; for (int i = 0; i < mtd::nel<V>(); i++) r[i] = c[i] ? b[i] : a[i]; return r; }
    else return c ? b : a;
}
template <class T> static inline T extract_bits(T x, uint off, uint bits) {
    uint v = (uint)x; if (bits == 0u) return (T)0; if (off > 31u) off = 31u; v >>= off;
    if (bits >= 32u) return (T)v;
    v &= (1u << bits) - 1u;
    if constexpr (mtd::issgn<T>()) { if ((v >> (bits - 1u)) & 1u) v |= ~0u << bits; }
    return (T)v;
}
template <class T> static inline T simd_shuffle(T v, unsigned) { return v; }
template <class T> static inline T spvSubgroupShuffle(T v, unsigned) { return v; }
template <class T> static inline T quad_broadcast(T v, unsigned) { return v; }
static inline bool simd_any(bool b) { return b; }
template <class T, class U> static inline T as_type(U x) { return mtd::as_type<T, U>(x); }

// constructors (a macro expands only before a parenthesis, so the type names stay usable)
#define float2(...) mtd::mk<float2>(__VA_ARGS__)
#define float3(...) mtd::mk<float3>(__VA_ARGS__)
#define float4(...) mtd::mk<float4>(__VA_ARGS__)
#define int2(...) mtd::mk<int2>(__VA_ARGS__)
#define int3(...) mtd::mk<int3>(__VA_ARGS__)
#define int4(...) mtd::mk<int4>(__VA_ARGS__)
#define uint2(...) mtd::mk<uint2>(__VA_ARGS__)
#define uint3(...) mtd::mk<uint3>(__VA_ARGS__)
#define uint4(...) mtd::mk<uint4>(__VA_ARGS__)
#define half2(...) mtd::mk<half2>(__VA_ARGS__)
#define half3(...) mtd::mk<half3>(__VA_ARGS__)
#define half4(...) mtd::mk<half4>(__VA_ARGS__)
#define ushort3(...) mtd::mk<ushort3>(__VA_ARGS__)
#define float(...) mtd::cvt<float>(__VA_ARGS__)
#define int(...) mtd::cvt<int>(__VA_ARGS__)
#define uint(...) mtd::cvt<uint>(__VA_ARGS__)
#define half(...) mtd::cvt<half>(__VA_ARGS__)
#define ushort(...) mtd::cvt<ushort>(__VA_ARGS__)

// ---------------------------------------------------------------- textures: a deterministic hash of everything that reaches the call
extern int g_texq;  // low mantissa bits of coordinates that are ignored in the hash (0 = exact)
struct MtHash {
    uint64_t h;
    static uint64_t mix(uint64_t x) { x ^= x >> 33; x *= 0xff51afd7ed558ccdULL; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ULL; x ^= x >> 33; return x; }
    void w(uint32_t v) { h = mix(h ^ (v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2))); }
    void a(float f) { uint32_t b; std::memcpy(&b, &f, 4); if (g_texq && (b & 0x7fffffffu) < 0x7f800000u) b = (uint32_t)(((uint64_t)b + (1ull << (g_texq - 1))) >> g_texq << g_texq); w(b); }
    void a(uint32_t v) { w(v); }
    void a(int v) { w((uint32_t)v); }
    template <class V, class = std::enable_if_t<mtd::is_vec<V>::value>> void a(V v) { for (int i = 0; i < mtd::nel<V>(); i++) a(v[i]); }
};
struct level_t { float v; }; struct bias_t { float v; }; struct gradient2d_t { float2 dx, dy; }; struct comp_t { int v; };
static inline level_t level(float v) { return {v}; }
static inline bias_t bias(float v) { return {v}; }
static inline gradient2d_t gradient2d(float2 a, float2 b) { return {a, b}; }
namespace component { static constexpr comp_t x{0}, y{1}, z{2}, w{3}; }
static inline void ha(MtHash& h, level_t l) { h.w(1); h.a(l.v); }
static inline void ha(MtHash& h, bias_t l) { h.w(2); h.a(l.v); }
static inline void ha(MtHash& h, gradient2d_t l) { h.w(3); h.a(l.dx); h.a(l.dy); }
static inline void ha(MtHash& h, comp_t l) { h.w(4); h.w((uint32_t)l.v); }
template <class T> static inline void ha(MtHash& h, T v) { h.a(v); }
static inline void has(MtHash&) {}
template <class T, class... R> static inline void has(MtHash& h, T v, R... r) { ha(h, v); has(h, r...); }
static inline float h2f(uint64_t x) {  // 0 and 1 are common (masks, alpha tests); else uniform in 0..1
    uint32_t k = (uint32_t)((x >> 32) % 100); if (k < 12) return 0.0f; if (k < 24) return 1.0f;
    return (float)((x >> 8) & 0xffffff) * (1.0f / 16777216.0f);
}
static inline float h2c(uint64_t x) {  // compare result
    uint32_t k = (uint32_t)((x >> 32) % 100); if (k < 35) return 0.0f; if (k < 70) return 1.0f;
    return (float)((x >> 8) & 0xffffff) * (1.0f / 16777216.0f);
}

struct sampler { uint32_t id = 0; };
struct tex_base {
    uint32_t id = 0;
    template <class... A> float4 sample(sampler s, A... a) const {
        MtHash h{0x5a1ull ^ id}; h.w(s.id); h.w(10); has(h, a...);
        float4 r = {h2f(MtHash::mix(h.h + 1)), h2f(MtHash::mix(h.h + 2)), h2f(MtHash::mix(h.h + 3)), h2f(MtHash::mix(h.h + 4))}; return r;
    }
    template <class... A> float4 gather(sampler s, A... a) const {
        MtHash h{0x6a2ull ^ id}; h.w(s.id); h.w(11); has(h, a...);
        float4 r = {h2f(MtHash::mix(h.h + 1)), h2f(MtHash::mix(h.h + 2)), h2f(MtHash::mix(h.h + 3)), h2f(MtHash::mix(h.h + 4))}; return r;
    }
    template <class... A> float sample_compare(sampler s, A... a) const {
        MtHash h{0x7a3ull ^ id}; h.w(s.id); h.w(12); has(h, a...); return h2c(MtHash::mix(h.h + 1));
    }
    template <class... A> float4 gather_compare(sampler s, A... a) const {
        MtHash h{0xba7ull ^ id}; h.w(s.id); h.w(14); has(h, a...);
        float4 r = {h2c(MtHash::mix(h.h + 1)), h2c(MtHash::mix(h.h + 2)), h2c(MtHash::mix(h.h + 3)), h2c(MtHash::mix(h.h + 4))}; return r;
    }
    template <class... A> float4 read(A... a) const {
        MtHash h{0x8a4ull ^ id}; h.w(13); has(h, a...);
        float4 r = {h2f(MtHash::mix(h.h + 1)), h2f(MtHash::mix(h.h + 2)), h2f(MtHash::mix(h.h + 3)), h2f(MtHash::mix(h.h + 4))}; return r;
    }
    uint get_width(uint = 0) const { return 16u + (uint)(MtHash::mix(id * 3ull + 1) % 2048); }
    uint get_height(uint = 0) const { return 16u + (uint)(MtHash::mix(id * 3ull + 2) % 2048); }
    uint get_depth(uint = 0) const { return 1u + (uint)(MtHash::mix(id * 3ull + 4) % 64); }
    uint get_array_size() const { return 1u + (uint)(MtHash::mix(id * 3ull + 3) % 16); }
    template <class... A> float calculate_clamped_lod(sampler s, A... a) const { MtHash h{0x9a5ull ^ id}; h.w(s.id); has(h, a...); return h2f(MtHash::mix(h.h)) * 8.0f; }
    template <class... A> float calculate_unclamped_lod(sampler s, A... a) const { MtHash h{0xaa6ull ^ id}; h.w(s.id); has(h, a...); return h2f(MtHash::mix(h.h)) * 8.0f - 2.0f; }
};
template <class T> struct texture2d : tex_base {};
template <class T> struct texture2d_array : tex_base {};
template <class T> struct texture3d : tex_base {};
template <class T> struct texturecube : tex_base {};
template <class T> struct texturecube_array : tex_base {};
template <class T> struct depth2d : tex_base {};
template <class T> struct depth2d_array : tex_base {};
template <class T> struct depthcube : tex_base {};
template <class T> struct depthcube_array : tex_base {};
template <class T> static inline depth2d<T> spvDepthCast(texture2d<T> t) { depth2d<T> d; d.id = t.id; return d; }
template <class T> static inline depth2d_array<T> spvDepthCast(texture2d_array<T> t) { depth2d_array<T> d; d.id = t.id; return d; }
template <class T> static inline depthcube<T> spvDepthCast(texturecube<T> t) { depthcube<T> d; d.id = t.id; return d; }
template <class T> static inline depthcube_array<T> spvDepthCast(texturecube_array<T> t) { depthcube_array<T> d; d.id = t.id; return d; }
/* an index from a random constant stays in the array, as the clamp of a real scene would keep it */
template <class T, size_t N> struct array { T e[N]; T& operator[](size_t i) { return e[i % N]; } const T& operator[](size_t i) const { return e[i % N]; } };

// arrays in buffer structs: the index wraps, so a data-dependent or negative index stays inside the table. Each read with a
// computed index is logged with the index as the text computed it.
struct MtRead { const void* table; int64_t index; bool operator<(const MtRead& o) const { return table != o.table ? table < o.table : index < o.index; } };
extern std::vector<MtRead>* g_reads;
template <class T, size_t N> struct wa {
    T a[N];
    template <class I> T& operator[](I i) { g_reads->push_back({a, (int64_t)i}); return a[(size_t)((uint64_t)(int64_t)i % N)]; }
    template <class I> const T& operator[](I i) const { g_reads->push_back({a, (int64_t)i}); return a[(size_t)((uint64_t)(int64_t)i % N)]; }
};
template <class T, size_t N> struct spvUnsafeArray {
    T elements[N ? N : 1];
    template <class I> T& operator[](I i) { return elements[(size_t)((uint64_t)(int64_t)i % (N ? N : 1))]; }
    template <class I> const T& operator[](I i) const { return elements[(size_t)((uint64_t)(int64_t)i % (N ? N : 1))]; }
};

// run state
struct GaveUp {};
extern bool g_discard, g_gave_up; extern int g_gave_loop;
/* one step of the last bit up or down, or none, at random */
extern uint64_t g_noise; extern bool g_over;
template <class V> static inline V mt_noise(V v) {
    auto one = [](float x) { if (!(__builtin_fabsf(x) <= 1e18f)) g_over = true; g_noise = g_noise * 6364136223846793005ull + 1442695040888963407ull; int d = (int)(g_noise >> 33 & 3) - 1; return d == 2 || x == 0.0f || !(x - x == 0.0f) ? x : __builtin_bit_cast(float, __builtin_bit_cast(int, x) + d); };
    if constexpr (mtd::is_vec<V>::value) { if constexpr (mtd::isflt<mtd::elem_t<V>>()) for (int i = 0; i < mtd::nel<V>(); i++) v[i] = one(v[i]); return v; }
    else if constexpr (std::is_same_v<V, float>) return one(v); else return v;
}
static inline void discard_fragment() { g_discard = true; }
[[noreturn]] static inline void mt_gu(int id) { g_gave_up = true; g_gave_loop = id; throw GaveUp{}; }
