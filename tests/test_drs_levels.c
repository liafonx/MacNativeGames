/* games/totk/runtime/drs_levels_v143.h: the level list rebuild on a model controller (8-node pool, the builder's own clear
   and append), the pool checks that refuse a damaged list without writing, TOTK_DRS_STEPS and the stub's branches. */
#include "../games/totk/runtime/drs_levels_v143.h"
#include <stdio.h>
#include <stdlib.h>

static int fails;
static const uint8_t ladder[DL_MAX_STEPS] = {95, 90, 85, 80, 75, 70};   /* the owner's steps, apart from the header's */
static void expect(int ok, const char *what) {
    if (!ok) { fprintf(stderr, "FAIL %s\n", what); fails++; }
}
static int64_t sext(uint32_t v, unsigned bits) { return (int32_t)(v << (32 - bits)) >> (32 - bits); }

typedef struct { _Alignas(16) uint8_t ctl[0x200]; DlNode pool[DL_POOL]; } Model;
static DlLink *sentinel(Model *m) { return (DlLink *)(void *)(m->ctl + DL_CTL_LIST); }

/* The constructor: all 8 nodes on the free list, the list empty. */
static void construct(Model *m) {
    memset(m, 0, sizeof *m);
    dl_set_i32(m->ctl, DL_CTL_CAP, DL_POOL);
    dl_set_ptr(m->ctl, DL_CTL_POOL, m->pool);
    for (unsigned i = 0; i < DL_POOL; i++) {
        DlNode *next = i + 1 < DL_POOL ? &m->pool[i + 1] : NULL;
        dl_set_free_next(&m->pool[i], next);
    }
    dl_set_ptr(m->ctl, DL_CTL_FREE, &m->pool[0]);
    sentinel(m)->prev = sentinel(m)->next = sentinel(m);
}

/* The builder (main+0x5868c4) with Console_900: clear the list, then append each palette entry. */
static void build_shipped(Model *m) {
    /* Console_900 as the Bootup pack stores it, written out here apart from the header's signature constants */
    static const float stress0[DL_SHIPPED] = {182, 202, 212, 217, 227}, stress1[DL_SHIPPED] = {20, 30, 45, 55, 65};
    static const float scale[DL_SHIPPED] = {1.0f, 0.89778f, 0.8977778f, 0.8f, 0.8f};
    static const uint8_t fsr[DL_SHIPPED] = {0, 1, 0, 1, 0};
    DlLink *s = sentinel(m);
    for (DlLink *l = s->next; l != s;) {
        DlLink *next = l->next;
        l->prev->next = next;
        next->prev = l->prev;
        l->prev = l->next = NULL;
        DlNode *node = dl_node(l), *head = dl_ptr(m->ctl, DL_CTL_FREE);
        dl_set_free_next(node, head);
        dl_set_ptr(m->ctl, DL_CTL_FREE, node);
        dl_set_i32(m->ctl, DL_CTL_COUNT, dl_i32(m->ctl, DL_CTL_COUNT) - 1);
        l = next;
    }
    for (unsigned i = 0; i < DL_SHIPPED; i++) {
        DlNode *node = dl_ptr(m->ctl, DL_CTL_FREE);
        dl_set_ptr(m->ctl, DL_CTL_FREE, dl_free_next(node));
        node->stress0 = stress0[i];
        node->scale = scale[i];
        node->fsr = fsr[i];
        node->fxaa = 1;
        node->stress1 = stress1[i];
        node->id = (int32_t)i;
        node->link.next = s;
        node->link.prev = s->prev;
        s->prev->next = &node->link;
        s->prev = &node->link;
        dl_set_i32(m->ctl, DL_CTL_COUNT, dl_i32(m->ctl, DL_CTL_COUNT) + 1);
    }
}

static void expect_ladder(Model *m, const uint8_t *steps, unsigned n, const char *what) {
    DlNode *list[DL_POOL];
    unsigned count = 0;
    const char *why = "";
    char name[96];
    snprintf(name, sizeof name, "%s: pool checks pass", what);
    if (!dl_walk(m->ctl, list, &count, &why)) { expect(0, name); fprintf(stderr, "%d failure(s), stopped: %s\n", fails, why); exit(1); }
    snprintf(name, sizeof name, "%s: %u levels", what, n);
    if (count != n || dl_i32(m->ctl, DL_CTL_COUNT) != (int32_t)n) { expect(0, name); fprintf(stderr, "%d failure(s), stopped\n", fails); exit(1); }
    for (unsigned i = 0; i < count && i < n; i++) {
        const int hi = steps[i] >= 85;   /* 95, 90, 85 take the 0.8978 FSR level's values; 80, 75, 70 the 0.8 one's */
        snprintf(name, sizeof name, "%s: level %u is %u %% with FSR, id %u, values of the %s level", what, i, steps[i], i, hi ? "0.8978" : "0.8");
        expect(list[i]->scale == (float)steps[i] / 100.0f && list[i]->fsr == 1 && list[i]->fxaa == 1 && list[i]->id == (int32_t)i &&
               list[i]->stress0 == (hi ? 202.0f : 217.0f) && list[i]->stress1 == (hi ? 30.0f : 55.0f), name);
    }
    snprintf(name, sizeof name, "%s: the list's nodes link back", what);
    expect(n == 0 || (sentinel(m)->next == &list[0]->link && sentinel(m)->prev == &list[n - 1]->link && list[0]->link.prev == sentinel(m)), name);
}

/* A damaged pool must fail dl_walk and stay byte for byte as it was. */
static void expect_refused(Model *m, const char *what) {
    Model before;
    memcpy(&before, m, sizeof before);
    DlNode *list[DL_POOL];
    unsigned n = 99;
    const char *why = "";
    char name[96];
    snprintf(name, sizeof name, "%s: refused", what);
    expect(!dl_walk(m->ctl, list, &n, &why) && n == 0 && *why, name);
    snprintf(name, sizeof name, "%s: nothing written", what);
    expect(!memcmp(&before, m, sizeof before), name);
}

int main(void) {
    static Model m;
    DlNode *list[DL_POOL];
    unsigned n = 0;
    const char *why = "";
    uint8_t steps[DL_MAX_STEPS];

    /* TOTK_DRS_STEPS */
    expect(dl_steps_parse(NULL, steps, &n) == DL_LADDER && n == 6 && !memcmp(steps, ladder, 6), "unset: 95 to 70");
    expect(dl_steps_parse("", steps, &n) == DL_LADDER && n == 6, "empty: 95 to 70");
    expect(dl_steps_parse("0", steps, &n) == DL_OFF && n == 0, "0: the game's own levels");
    for (unsigned i = 0; i < DL_MAX_STEPS; i++) {
        char value[4], name[48];
        snprintf(value, sizeof value, "%u", ladder[i]);
        snprintf(name, sizeof name, "%s: that level alone", value);
        expect(dl_steps_parse(value, steps, &n) == DL_SINGLE && n == 1 && steps[0] == ladder[i], name);
    }
    static const char *const bad[] = {"100", "60", "7", "abc", "70 ", "-1", "080", "95,90"};
    for (unsigned i = 0; i < sizeof bad / sizeof *bad; i++) {
        char name[64];
        snprintf(name, sizeof name, "TOTK_DRS_STEPS=%s: refused, default ladder", bad[i]);
        expect(dl_steps_parse(bad[i], steps, &n) == DL_BAD && n == 6 && !memcmp(steps, ladder, 6), name);
    }

    /* The default ladder: 5 shipped levels -> 6, two nodes stay free; the level ids stay. */
    construct(&m);
    build_shipped(&m);
    dl_set_i32(m.ctl, 0x134, 3);
    dl_set_i32(m.ctl, 0x138, 2);
    expect(dl_walk(m.ctl, list, &n, &why) && n == 5, "shipped list passes the pool checks");
    expect(dl_is_shipped(list, n), "shipped list is Console_900");
    dl_rebuild(m.ctl, list, ladder, 6);
    expect_ladder(&m, ladder, 6, "default ladder");
    expect(dl_i32(m.ctl, 0x134) == 3 && dl_i32(m.ctl, 0x138) == 2, "current and previous level ids untouched");

    /* The game builds again (mode setup): its clear and append work on the rebuilt pool, and the rebuild repeats. */
    build_shipped(&m);
    expect(dl_walk(m.ctl, list, &n, &why) && dl_is_shipped(list, n), "second build: Console_900 again");
    dl_rebuild(m.ctl, list, ladder, 6);
    expect_ladder(&m, ladder, 6, "second rebuild");

    /* One forced level: 5 -> 1, seven nodes free. */
    static const uint8_t seventy[1] = {70};
    build_shipped(&m);
    expect(dl_walk(m.ctl, list, &n, &why) && dl_is_shipped(list, n), "third build: Console_900");
    dl_rebuild(m.ctl, list, seventy, 1);
    expect_ladder(&m, seventy, 1, "forced 70 %");
    build_shipped(&m);
    expect(dl_walk(m.ctl, list, &n, &why) && dl_is_shipped(list, n), "build after a forced level: Console_900");

    /* A list that is not exactly Console_900 stays. */
    {
        uint32_t bits = dl_bits(list[2]->scale) + 1;
        memcpy(&list[2]->scale, &bits, 4);
        expect(!dl_is_shipped(list, n), "one scale bit off: not Console_900");
        bits--;
        memcpy(&list[2]->scale, &bits, 4);
        list[1]->fsr = 0;
        expect(!dl_is_shipped(list, n), "an FSR flag off: not Console_900");
        list[1]->fsr = 1;
        list[4]->id = 5;
        expect(!dl_is_shipped(list, n), "an id off: not Console_900");
        list[4]->id = 4;
        expect(dl_is_shipped(list, n), "restored: Console_900");
        expect(!dl_is_shipped(list, 4), "four levels: not Console_900");
    }

    /* Damaged pools: refused, nothing written. */
    construct(&m);
    build_shipped(&m);
    {
        DlNode *head = dl_ptr(m.ctl, DL_CTL_FREE);
        dl_set_ptr(m.ctl, DL_CTL_FREE, dl_free_next(head));
        expect_refused(&m, "a free node lost");
        dl_set_ptr(m.ctl, DL_CTL_FREE, head);
    }
    {
        DlNode *head = dl_ptr(m.ctl, DL_CTL_FREE), *in_list = dl_node(sentinel(&m)->next);
        DlNode *saved = dl_free_next(head);
        dl_set_free_next(head, in_list);
        expect_refused(&m, "a free node points into the list");
        dl_set_free_next(head, saved);
    }
    {
        static DlNode outside;
        DlLink *first = sentinel(&m)->next;
        outside.link.prev = sentinel(&m);
        outside.link.next = first->next;
        sentinel(&m)->next = &outside.link;
        expect_refused(&m, "a list node outside the pool");
        sentinel(&m)->next = first;
    }
    {
        DlLink *second = sentinel(&m)->next->next, *saved = second->prev;
        second->prev = sentinel(&m);
        expect_refused(&m, "a broken back link");
        second->prev = saved;
    }
    dl_set_i32(m.ctl, DL_CTL_COUNT, 4);
    expect_refused(&m, "a wrong count");
    dl_set_i32(m.ctl, DL_CTL_COUNT, 5);
    dl_set_i32(m.ctl, DL_CTL_CAP, 7);
    expect_refused(&m, "a pool of 7");
    dl_set_i32(m.ctl, DL_CTL_CAP, 8);
    {
        DlLink *second = sentinel(&m)->next->next;
        DlLink *saved = second->next;
        second->next = sentinel(&m)->next;   /* a loop back to the first node */
        expect_refused(&m, "a loop in the list");
        second->next = saved;
    }
    expect(dl_walk(m.ctl, list, &n, &why) && dl_is_shipped(list, n), "repaired pool passes again");

    /* The stub and the two call sites. */
    {
        const uint64_t stub = 0x2a00000 + 1368, host = 0x1122334455667788ull;
        uint32_t w[DL_STUB_WORDS];
        expect(dl_stub(w, stub, DL_BUILDER, host), "stub written");
        expect(w[1] == 0x14000002u && (sext(w[1], 26) * 4 + 4) == 0x0c, "entry +0 branches to the common part at +0x0c");
        expect((w[8] & 0xfc000000u) == 0x94000000u && stub + 0x20 + (uint64_t)(sext(w[8], 26) * 4) == DL_BUILDER, "bl at +0x20 calls the builder");
        expect((w[12] & 0xff00001fu) == 0x58000010u && 0x30 + sext((w[12] >> 5) & 0x7ffff, 19) * 4 == 0x48, "ldr x16 reads the literal at +0x48");
        uint64_t lit;
        memcpy(&lit, w + 18, 8);
        expect(lit == host, "literal holds the host function");
        const uint32_t setup = dl_branch(DL_SITE_SETUP, stub, 1), start = dl_branch(DL_SITE_START, stub + DL_STUB_ENTRY_START, 0);
        expect((setup & 0xfc000000u) == 0x94000000u && DL_SITE_SETUP + (uint64_t)(sext(setup, 26) * 4) == stub, "mode setup: bl to entry +0");
        expect((start & 0xfc000000u) == 0x14000000u && DL_SITE_START + (uint64_t)(sext(start, 26) * 4) == stub + 8, "controller start: b to entry +8");
        expect(dl_branch(DL_BUILDER, DL_BUILDER + (1ull << 27), 1) == 0 && dl_branch(DL_BUILDER, DL_BUILDER + 2, 0) == 0, "out of range or unaligned: no branch");
        expect(!dl_stub(w, stub + 4, DL_BUILDER, host), "unaligned stub refused");
        expect(!dl_stub(w, DL_BUILDER + (1ull << 27), DL_BUILDER, host), "builder out of range refused");
    }

    if (fails) { fprintf(stderr, "%d failure(s)\n", fails); return 1; }
    puts("drs_levels: ok");
    return 0;
}
