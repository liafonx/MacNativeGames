/* The relaxed-math rules of nvn_frag_math.h against tests/frag_math_cases.txt, the cases that tests/test_frag_math.py
   checks against build_app.py's copy of the rules. A case names the verdict; "oot=relaxed" behind it is Ocarina of Time's
   where that differs. Run from the repository root (make check-c). */
#include "../games/totk/third_party/d2r_gfx/gfx/nvn/nvn_frag_math.h"
#include <stdio.h>
#include <stdlib.h>

static int verdict_of(const char *word, size_t n) {
    static const char *const names[] = {"relaxed", "not-fragment", "depth", "ulp-step"};
    for (int i = 0; i < 4; i++)
        if (strlen(names[i]) == n && !memcmp(word, names[i], n)) return i;
    return -1;
}

int main(void) {
    FILE *f = fopen("tests/frag_math_cases.txt", "rb");
    if (!f) { perror("tests/frag_math_cases.txt"); return 1; }
    static char text[1 << 16];
    size_t len = fread(text, 1, sizeof text - 1, f);
    fclose(f);
    if (len == 0 || len == sizeof text - 1) { fprintf(stderr, "cases file empty or too large\n"); return 1; }
    int cases = 0, bad = 0;
    for (size_t at = fm_find(text, len, 0, "@@ "); at < len;) {
        size_t line_end = at;
        while (line_end < len && text[line_end] != '\n') line_end++;
        size_t word = at + 3, word_end = word;
        while (word_end < line_end && text[word_end] != ' ') word_end++;
        int want = verdict_of(text + word, word_end - word);
        int own = word_end + 13 <= line_end && !memcmp(text + word_end, " oot=relaxed ", 13);
        size_t body = line_end + 1 < len ? line_end + 1 : len;
        size_t next = fm_find(text, len, body, "\n@@ ");
        size_t body_end = next < len ? next + 1 : len;
        int got = frag_math_verdict(text + body, body_end - body), oot = oot_frag_math_verdict(text + body, body_end - body);
        if (want < 0 || got != want || oot != (own ? FRAG_MATH_RELAXED : want)) {
            fprintf(stderr, "FAIL %.*s: got %d, Ocarina of Time %d\n", (int)(line_end - at), text + at, got, oot);
            bad++;
        }
        cases++;
        at = next < len ? next + 1 : len;
    }
    if (cases < 10) { fprintf(stderr, "only %d cases read\n", cases); return 1; }
    if (strlen(TOTK_FRAG_MATH_RULE) == 0 || !strcmp(TOTK_FRAG_MATH_RULE, OOT_FRAG_MATH_RULE)) { fprintf(stderr, "empty or equal rule ids\n"); return 1; }
    printf("frag math rule %s: %d cases, %d failed\n", TOTK_FRAG_MATH_RULE, cases, bad);
    return bad != 0;
}
