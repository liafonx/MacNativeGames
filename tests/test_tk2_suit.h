/* The suit hooks (games/totk/runtime/tk2_suit.h) run here on a pouch of six armors. A jump in the image leads each game
   function the hooks call to a stand-in. The caller names a profile folder in TK2_TEST_PROFILE; the use counts go to its
   suit-use/user.txt, which the caller reads. Included by test_tk2_patches.c after test_tk2_fog.h. */
typedef struct { uint64_t a; uint32_t b; uint32_t c; } SuitRef;
static const struct { const char *name, *set; int slot; } suit_pouch[] = {
    {"Armor_043_Lower", "PouchSort_ArmorSeries_OldWear", 2}, {"Armor_043_Upper", "PouchSort_ArmorSeries_OldWear", 1},
    {"Armor_044_Head", "PouchSort_ArmorSeries_Snow", 0}, {"Armor_044_Lower", "PouchSort_ArmorSeries_Snow", 2},
    {"Armor_090_Upper", "PouchSort_ArmorSeries_None", 1}, {"Armor_091_Head", "", 0},
};
enum { SUIT_POUCH = sizeof suit_pouch / sizeof *suit_pouch };
static int suit_worn[3];
static unsigned suit_dressed, suit_changed, suit_order_calls;

static uint32_t suit_equip_armor(void *mgr, int32_t idx, int32_t owner) {   /* as the game: a worn piece comes off */
    (void)mgr; (void)owner;
    int *w = &suit_worn[suit_pouch[idx].slot];
    *w = *w == idx ? -1 : idx;
    return 1;
}
static uint32_t suit_equip(void *mgr, uint32_t cat, int32_t idx, int32_t owner) { return cat == 4 ? suit_equip_armor(mgr, idx, owner) : 1; }
static int32_t suit_count(void *mgr, uint32_t cat) { (void)mgr; (void)cat; return SUIT_POUCH; }
static uint32_t suit_elem(void *gdm, SuitRef *out, SuitRef *parent, uint32_t hash, int32_t i) { (void)gdm; (void)parent; (void)hash; out->a = (uint64_t)i; return i < SUIT_POUCH; }
static uint32_t suit_struct(void *gdm, SuitRef *out, SuitRef *parent, uint32_t hash) { (void)gdm; (void)out; (void)parent; (void)hash; return 1; }
static uint32_t suit_int(void *gdm, int32_t *out, SuitRef *parent, uint32_t hash) {
    (void)gdm; (void)parent;
    *out = suit_worn[hash == 0x5777012 ? 0 : hash == 0xedb97ebf ? 1 : 2];
    return 1;
}
static uint32_t suit_string(void *gdm, const char **out, SuitRef *parent, uint32_t hash) { (void)gdm; (void)hash; *out = suit_pouch[parent->a].name; return 1; }
static void *suit_info(void *table, const char **name) { static uint8_t row[0x80]; (void)table; (void)name; return row; }   /* no next rank, no part list */
static uint32_t suit_zero(void) { return 0; }
/* The set list: a param file of one set whose parent holds the others. */
static struct { uint64_t pad[2]; const void *parent; const char *const *tags; uint32_t cap, count; } suit_lists[2];
static void *suit_series(void *param) { (void)param; return &suit_lists[0]; }
static uint32_t suit_has_tag(const char **name, const char *const *tag) {
    for (unsigned i = 0; i < SUIT_POUCH; i++) if (!strcmp(suit_pouch[i].name, *name)) return !strcmp(suit_pouch[i].set, *tag);
    return 0;
}
static int32_t suit_game_order(void *lists, const uint8_t *a, const uint8_t *b) { (void)lists; suit_order_calls++; return a < b ? -7 : 7; }
static uint32_t suit_dress(void *figure, uint32_t slot) { (void)figure; suit_dressed = suit_dressed << 4 | slot; return slot == 0; }
static uint32_t suit_slot_changed(uint32_t slot) { return suit_changed >> slot & 1; }
static void suit_jump(uint64_t at, uintptr_t to) {
    const uint32_t code[2] = {0x58000050, 0xd61f0200};   /* ldr x16, #8; br x16 */
    uint8_t *page = m.base + (at & ~0x3fffULL);
    CHECK(!mprotect(page, 0x4000, PROT_READ | PROT_WRITE), "main+%#llx: the page does not turn writable", (unsigned long long)at);
    memcpy(m.base + at, code, 8); memcpy(m.base + at + 8, &to, 8);
    CHECK(!mprotect(page, 0x4000, PROT_READ | PROT_EXEC), "main+%#llx: the page does not turn executable", (unsigned long long)at);
    sys_icache_invalidate(m.base + at, 16);
}
static void *suit_hook(uint64_t veneer) { void *p; memcpy(&p, m.base + veneer + 8, 8); return p; }

static void check_suit_hooks(void) {
    static const char *const base_tags[] = {"PouchSort_ArmorSeries_OldWear", "PouchSort_ArmorSeries_None"}, *const own_tags[] = {"PouchSort_ArmorSeries_Snow"};
    static uint8_t mgr[0x1fc28], param[0x158], manager[0x68];
    static const struct { uint64_t at; void *fn; } jumps[] = {
        {0x213d1f0, (void *)suit_equip}, {0x2144f28, (void *)suit_equip_armor}, {0xda30e0, (void *)suit_count}, {0x54f688, (void *)suit_elem},
        {0x3087d0, (void *)suit_struct}, {0x727528, (void *)suit_int}, {0x864b40, (void *)suit_string}, {0x5923d0, (void *)suit_info},
        {0xa876d4, (void *)suit_zero}, {0xaeead0, (void *)suit_zero}, {0x880f4, (void *)suit_zero}, {0x212c0a0, (void *)suit_series},
        {0x2be1bb8, (void *)suit_has_tag}, {0x215ea88, (void *)suit_game_order}, {0x286eaf0, (void *)suit_dress}, {0x286e988, (void *)suit_slot_changed},
    };
    for (unsigned i = 0; i < sizeof jumps / sizeof *jumps; i++) suit_jump(jumps[i].at, (uintptr_t)jumps[i].fn);
    if (failures) return;

    /* the inventory figure: every changed armor slot in the update that dresses the first changed one */
    uint32_t (*dress)(void *, uint32_t) = (uint32_t (*)(void *, uint32_t))suit_hook(SUIT_DRESS_VENEER);
    static const struct { uint32_t first; unsigned changed, want, ret; const char *what; } figure[] = {
        {4, 1 << 4 | 1 << 5, 0x45, 0, "the upper piece picked, the lower added"}, {3, 7 << 3, 0x345, 0, "a set of three"},
        {5, 1 << 5, 0x5, 0, "one piece"}, {3, 1 << 3 | 1 << 5, 0x35, 0, "head and lower"}, {0, 1 << 0 | 1 << 1, 0x0, 1, "a weapon"},
    };
    for (unsigned i = 0; i < sizeof figure / sizeof *figure; i++) {
        suit_dressed = 0; suit_changed = figure[i].changed;
        const uint32_t r = dress(NULL, figure[i].first);
        CHECK(suit_dressed == figure[i].want && r == figure[i].ret, "suit on the figure, %s: slots %#x, returns %u", figure[i].what, suit_dressed, r);
    }

    /* the picks: each one that puts a piece on counts a use of its set, once a pick */
    uint8_t *p = param, *q = manager, *gdm = manager;
    void *lists = suit_lists;
    suit_lists[0].parent = &suit_lists[1]; suit_lists[0].tags = own_tags; suit_lists[0].count = 1;
    suit_lists[1].tags = base_tags; suit_lists[1].count = 2;
    memcpy(mgr + 0x1fc20, &p, 8); memcpy(param + 0x150, &lists, 8);
    memcpy(m.base + 0x3c21540, &gdm, 8); memcpy(m.base + 0x3bba520, &q, 8); memcpy(manager + 0x60, &gdm, 8);
    uint32_t (*equip)(void *, uint32_t, int32_t, int32_t) = (uint32_t (*)(void *, uint32_t, int32_t, int32_t))suit_hook(SUIT_VENEER);
    suit_worn[0] = suit_worn[1] = suit_worn[2] = -1;
    equip(mgr, 4, 1, -1);
    CHECK(suit_worn[0] == -1 && suit_worn[1] == 1 && suit_worn[2] == 0, "suit: the upper piece picked, worn %d %d %d", suit_worn[0], suit_worn[1], suit_worn[2]);
    equip(mgr, 4, 2, -1);
    CHECK(suit_worn[0] == 2 && suit_worn[1] == 1 && suit_worn[2] == 3, "suit: the head piece picked, worn %d %d %d", suit_worn[0], suit_worn[1], suit_worn[2]);
    equip(mgr, 4, 2, -1);   /* off: no use */
    equip(mgr, 4, 2, -1);
    equip(mgr, 4, 4, -1);   /* a piece of the sort's own "None" set, and one of no set */
    equip(mgr, 4, 5, -1);
    equip(mgr, 0, 1, -1);   /* a weapon */

    /* the set sort: the set with more uses first, else as the game */
    int32_t (*order)(void *, const uint8_t *, const uint8_t *) = (int32_t (*)(void *, const uint8_t *, const uint8_t *))suit_hook(SUIT_ORDER_VENEER);
    static uint8_t entry[SUIT_POUCH][0x1c0];
    for (unsigned i = 0; i < SUIT_POUCH; i++) {
        const char *set = *suit_pouch[i].set ? suit_pouch[i].set : "PouchSort_ArmorSeries_None";
        memcpy(entry[i] + 0x168, &set, 8);
    }
    CHECK(order(NULL, entry[0], entry[2]) == 1 && order(NULL, entry[3], entry[1]) == -1, "suit order: the set used twice is not first");
    CHECK(order(NULL, entry[4], entry[0]) == 1 && order(NULL, entry[1], entry[5]) == -1, "suit order: a set in use is not before the pieces of none");
    CHECK(!suit_order_calls, "suit order: the game's order was asked for sets of different use");
    CHECK(order(NULL, entry[0], entry[1]) == -7 && order(NULL, entry[5], entry[4]) == 7 && suit_order_calls == 2, "suit order: equal use does not keep the game's order");
}
