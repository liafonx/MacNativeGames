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
   rule changes, so that the build and the express update compile every library again. */
#ifndef NVN_FRAG_MATH_H
#define NVN_FRAG_MATH_H
#include <stddef.h>
#include <string.h>

#define TOTK_FRAG_MATH_RULE "frag-relaxed-1"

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

/* as_type<integer type>(...) followed by + or - and an integer literal of at most 16: "+ (-2)", "- 1u", "+ 1". */
static inline int fm_ulp_step(const char *s, size_t n) {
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
        for (j++; j < n && s[j] == ' '; j++) {}
        if (j >= n || (s[j] != '+' && s[j] != '-')) continue;
        for (j++; j < n && s[j] == ' '; j++) {}
        if (j < n && s[j] == '(') j++;
        if (j < n && s[j] == '-') j++;
        size_t d0 = j; unsigned v = 0;
        while (j < n && s[j] >= '0' && s[j] <= '9' && j - d0 < 6) v = v * 10 + (unsigned)(s[j++] - '0');
        if (j == d0 || (j < n && (s[j] == '.' || (s[j] >= '0' && s[j] <= '9')))) continue;
        if (v <= 16) return 1;
    }
    return 0;
}

/* FRAG_MATH_RELAXED when the MSL of one library may compile with relaxed math, else why it stays safe. */
static inline int frag_math_verdict(const char *msl, size_t n) {
    if (!fm_entry(msl, n, "fragment ") || fm_entry(msl, n, "vertex ") || fm_entry(msl, n, "kernel "))
        return FRAG_MATH_NOT_FRAGMENT;
    if (fm_find(msl, n, 0, "[[depth(") < n) return FRAG_MATH_DEPTH;
    if (fm_ulp_step(msl, n)) return FRAG_MATH_ULP_STEP;
    return FRAG_MATH_RELAXED;
}
#endif
