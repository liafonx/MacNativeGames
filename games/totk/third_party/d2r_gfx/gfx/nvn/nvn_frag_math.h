/* Tears of the Kingdom 1.4.3: which translated shaders compile with relaxed math. One rule for the shaders compiled
   at run time (nvn_mtl.m totk_game_msl_library) and the libraries the build compiles into the app (build_app.py
   frag_math_verdict); tests/frag_math_cases.txt holds the cases that the C and Python tests both check.

   Relaxed math keeps infs and NaNs (MTLMathModeRelaxed) and changes only rounding: reassociation, contraction and
   approximate division. A fragment shader takes it unless it needs exact rounding:
   - depth output ([[depth(...)]]): depth compares against values that other passes wrote;
   - an ulp step on float bits, as_type<int>(x) + (-2): the reciprocal estimate of the translated integer division
     (Maxwell's I2F / RCP / IADD -2 sequence) is exact only when 1.0 / d is correctly rounded.
   Other bit-casts tolerate a changed last bit (Newton seeds such as 0x7EF311C7 - as_type<int>(x), max() of floats as
   uint, constant-buffer bits), so they keep relaxed math. Vertex and compute shaders stay safe: invariant positions,
   and the tile-light vertex shader's integer division.
   TOTK_FRAG_MATH_RULE names this rule in the library stamp (build/shader-libs/compiler.txt): change it whenever the
   rule changes, so that the build and the express update compile every library again.

   Ocarina of Time (Switch 2 Edition) follows oot_frag_math_verdict, the same rule with one difference. Its shaders keep
   integers in float registers and step them after the load: as_type<int>((*spvDescriptorSet0.fp_c3)._m0[1].x) + (-1),
   or an address plus 4, 8 or 16. Bits that come straight out of memory are the same in every math mode, so a step on
   them is no ulp step. Of its 21,655 fragment shaders 110 step a computed reciprocal; the first rule refuses 11,311. */
#ifndef NVN_FRAG_MATH_H
#define NVN_FRAG_MATH_H
#include <stddef.h>
#include <string.h>

#define TOTK_FRAG_MATH_RULE "frag-relaxed-1"
#define OOT_FRAG_MATH_RULE "oot-frag-relaxed-1"

enum { FRAG_MATH_RELAXED, FRAG_MATH_NOT_FRAGMENT, FRAG_MATH_DEPTH, FRAG_MATH_ULP_STEP };

/* The first index >= from where `needle` starts in s[0, n), or n. */
static inline size_t fm_find(const char *s, size_t n, size_t from, const char *needle) {
    size_t k = strlen(needle);
    for (size_t i = from; i + k <= n; i++)
        if (s[i] == needle[0] && !memcmp(s + i, needle, k)) return i;
    return n;
}

/* An entry point of this kind at a line start ("fragment main0_out main0(...)"). */
static inline int fm_entry(const char *s, size_t n, const char *kind) {
    for (size_t i = 0; (i = fm_find(s, n, i, kind)) < n; i++)
        if (i == 0 || s[i - 1] == '\n') return 1;
    return 0;
}

/* t[0, k) is an integer type: [u]int, [u]short, [u]long or [u]char, scalar or with 2-4 lanes. */
static inline int fm_int_type(const char *t, size_t k) {
    static const char *const names[] = {"int", "short", "long", "char"};
    if (k && t[0] == 'u') t++, k--;
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++) {
        size_t m = strlen(names[i]);
        if (k >= m && !memcmp(t, names[i], m) && (k == m || (k == m + 1 && t[m] >= '2' && t[m] <= '4'))) return 1;
    }
    return 0;
}

static inline int fm_word(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_';
}

/* s[i, e) is a value as it lies in a buffer, "(*block)._m0[3].x", or as_type<float>() of one. */
static inline int fm_loaded(const char *s, size_t i, size_t e) {
    static const char cast[] = "as_type<float>(";
    size_t k = sizeof cast - 1;
    if (e - i > k && !memcmp(s + i, cast, k) && s[e - 1] == ')') i += k, e--;
    if (e - i < 4 || s[i] != '(' || s[i + 1] != '*') return 0;
    for (i += 2; i < e && (fm_word(s[i]) || s[i] == '.'); i++) {}
    if (i >= e || s[i++] != ')') return 0;
    while (i < e) {
        if (s[i] == '.') {
            for (i++; i < e && fm_word(s[i]); i++) {}
        } else if (s[i] == '[') {
            int depth = 0;
            for (; i < e; i++) {
                if (s[i] == '[') depth++;
                else if (s[i] == ']' && !--depth) break;
            }
            if (i++ >= e) return 0;
        } else return 0;
    }
    return 1;
}

/* s[i, e) names a local that is declared with a loaded value ("float _12 = as_type<float>((*block)._m0[0]);") and never
   assigned again. */
static inline int fm_loaded_local(const char *s, size_t n, size_t i, size_t e) {
    size_t k = e - i; int declared = 0;
    for (size_t j = i; j < e; j++) if (!fm_word(s[j])) return 0;
    if (!k) return 0;
    for (size_t at = 0; at + k < n; at++) {
        if (s[at] != s[i] || memcmp(s + at, s + i, k) || fm_word(s[at + k]) || (at && fm_word(s[at - 1]))) continue;
        size_t j = at + k;
        while (j < n && s[j] == ' ') j++;
        if (j + 1 < n && s[j] != '=' && s[j + 1] == '=' && strchr("+-*/%&|^", s[j])) return 0;   // "+=" and the like
        if (j + 1 >= n || s[j] != '=' || s[j + 1] == '=') continue;   // a use
        if (declared || at < 6 || memcmp(s + at - 6, "float ", 6)) return 0;
        for (j++; j < n && s[j] == ' '; j++) {}
        size_t end = j;
        while (end < n && s[end] != ';') end++;
        if (!fm_loaded(s, j, end)) return 0;
        declared = 1;
    }
    return declared;
}

/* as_type<integer type>(...) followed by + or - and an integer literal of at most 16: "+ (-2)", "- 1u", "+ 1".
   loaded: a step on a value that comes straight out of a buffer does not count. */
static inline int fm_ulp_step(const char *s, size_t n, int loaded) {
    for (size_t i = 0; (i = fm_find(s, n, i, "as_type<")) < n; i++) {
        size_t t = i + 8, e = t;
        while (e < n && s[e] != '>') e++;
        if (e + 1 >= n || s[e + 1] != '(' || !fm_int_type(s + t, e - t)) continue;
        size_t j = e + 2; int depth = 0;
        for (; j < n; j++) {
            if (s[j] == '(') depth++;
            else if (s[j] == ')') { if (!depth) break; depth--; }
        }
        if (j >= n) return 0;
        size_t a = e + 2, b = j;
        for (j++; j < n && s[j] == ' '; j++) {}
        if (j >= n || (s[j] != '+' && s[j] != '-')) continue;
        for (j++; j < n && s[j] == ' '; j++) {}
        if (j < n && s[j] == '(') j++;
        if (j < n && s[j] == '-') j++;
        size_t d0 = j; unsigned v = 0;
        while (j < n && s[j] >= '0' && s[j] <= '9' && j - d0 < 6) v = v * 10 + (unsigned)(s[j++] - '0');
        if (j == d0 || (j < n && (s[j] == '.' || (s[j] >= '0' && s[j] <= '9')))) continue;
        if (v <= 16 && !(loaded && (fm_loaded(s, a, b) || fm_loaded_local(s, n, a, b)))) return 1;
    }
    return 0;
}

static inline int fm_verdict(const char *msl, size_t n, int loaded) {
    if (!fm_entry(msl, n, "fragment ") || fm_entry(msl, n, "vertex ") || fm_entry(msl, n, "kernel "))
        return FRAG_MATH_NOT_FRAGMENT;
    if (fm_find(msl, n, 0, "[[depth(") < n) return FRAG_MATH_DEPTH;
    if (fm_ulp_step(msl, n, loaded)) return FRAG_MATH_ULP_STEP;
    return FRAG_MATH_RELAXED;
}
/* FRAG_MATH_RELAXED when the MSL of one library may compile with relaxed math, else why it stays safe. */
static inline int frag_math_verdict(const char *msl, size_t n) { return fm_verdict(msl, n, 0); }
static inline int oot_frag_math_verdict(const char *msl, size_t n) { return fm_verdict(msl, n, 1); }
#endif
