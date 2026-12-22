/* Tears of the Kingdom NS2 (GAME_TOTK2): suit auto-equip, as 1.4.3's play-only mod (suit_equip_v143.h). When the player
   equips one armor piece in the pouch screen, the other pieces of the same set that the pouch holds are equipped too.
   TOTK_SUIT_EQUIP=0 turns it off; not on iOS. Included once, by tk2_patches.h.

   The same code as 1.4.3's at the NS2 Edition's own addresses: the pouch screen action handler (main+0x2218b70) calls
   PouchMgr::equip(mgr, cat, idx, -1) main+0x213d1f0 at main+0x221a160; that call goes through a veneer in the patch-area
   tail to tk2_suit_equip(), which calls the original and then equips the rest of the set with equipArmor main+0x2144f28.
   Game data as equipArmor reads it, with the same offsets and keys as 1.4.3: gdm = *(main+0x3c21540); armor handle =
   mgr+8+owner*0xc0+0x40 (owner = *(u32 *)(mgr+0x188)); the PouchActorInfo table = *(*(main+0x3bba520)+0x60), row+0x18
   the next rank's actor path, row+0x68 the part list. Set key: the number of the last actor of the ArmorNextRankActor
   chain; the slot is the name's suffix (Head, Upper, Lower). Multi-slot armors are left to equipArmor. */
#if !TARGET_OS_IPHONE
typedef struct { uint64_t a; uint32_t b; uint8_t c; uint8_t pad[3]; } Tk2SuitHandle;   /* game data handle, zeroed */
enum {
    TK2_SUIT_CALL = 0x221a160, TK2_SUIT_EQUIP = 0x213d1f0, TK2_SUIT_EQUIP_ARMOR = 0x2144f28, TK2_SUIT_COUNT = 0xda30e0,
    TK2_SUIT_ARRAY_ELEM = 0x54f688, TK2_SUIT_GET_STRUCT = 0x3087d0, TK2_SUIT_GET_INT = 0x727528, TK2_SUIT_GET_STRING = 0x864b40,
    TK2_SUIT_ACTOR_INFO = 0x5923d0, TK2_SUIT_LIST_INIT = 0xa876d4, TK2_SUIT_LIST_VALID = 0xaeead0, TK2_SUIT_LIST_COUNT = 0x880f4,
    TK2_SUIT_GDM = 0x3c21540, TK2_SUIT_INFO = 0x3bba520,
    TK2_SUIT_ARMOR_ARRAY = 0x4290322e, TK2_SUIT_NAME = 0x25efa387, TK2_SUIT_EQUIP_STRUCT = 0x7d8b094,
};
static const uint32_t tk2_suit_slot_key[3] = {0x5777012, 0xedb97ebf, 0xeecbbe92};   /* head, upper, lower */
static struct {
    uint8_t *base;
    uint32_t (*equip)(void *mgr, uint32_t cat, int32_t idx, int32_t owner);
    uint32_t (*equip_armor)(void *mgr, int32_t idx, int32_t owner);
    int32_t (*category_count)(void *mgr, uint32_t cat);
    uint32_t (*array_elem)(void *gdm, Tk2SuitHandle *out, Tk2SuitHandle *parent, uint32_t hash, int32_t i);
    uint32_t (*get_struct)(void *gdm, Tk2SuitHandle *out, Tk2SuitHandle *parent, uint32_t hash);
    uint32_t (*get_int)(void *gdm, int32_t *out, Tk2SuitHandle *parent, uint32_t hash);
    uint32_t (*get_string)(void *gdm, const char **out, Tk2SuitHandle *parent, uint32_t hash);
    void *(*actor_info)(void *table, const char **name);
    void (*list_init)(void *list);
    uint32_t (*list_valid)(void *list);
    int32_t (*list_count)(void *list);
} tk2_suit;

static void *tk2_suit_ptr(uint64_t off) { void *p; memcpy(&p, tk2_suit.base + off, sizeof p); return p; }
static const char *tk2_suit_name(void *gdm, Tk2SuitHandle *armor, int32_t i) {
    Tk2SuitHandle h = {0};
    const char *s = "";
    if (i < 0 || !(tk2_suit.array_elem(gdm, &h, armor, TK2_SUIT_ARMOR_ARRAY, i) & 1)) return "";
    if (!(tk2_suit.get_string(gdm, &s, &h, TK2_SUIT_NAME) & 1) || !s) return "";
    return s;
}
/* Set key of an armor name, or -1: not an Armor_NNN_<slot> name, a part-list armor, or no PouchActorInfo row. */
static int tk2_suit_key(void *table, const char *name, int *slot) {
    if (strncmp(name, "Armor_", 6)) return -1;
    const char *suffix = strchr(name + 6, '_');
    if (!suffix) return -1;
    if (!strcmp(suffix, "_Head")) *slot = 0;
    else if (!strcmp(suffix, "_Upper")) *slot = 1;
    else if (!strcmp(suffix, "_Lower")) *slot = 2;
    else return -1;
    char cur[64];
    snprintf(cur, sizeof cur, "%s", name);
    for (int step = 0; step < 8; step++) {
        const char *p = cur;
        uint8_t *row = tk2_suit.actor_info(table, &p);
        if (!row) return -1;
        if (step == 0) {   /* the part list, as equipArmor reads it */
            uint8_t list[16] = {0};
            tk2_suit.list_init(list);
            if (tk2_suit.list_valid(row + 0x68) & 1) { memcpy(list, row + 0x68, 8); memcpy(list + 5, row + 0x68 + 5, 8); }
            if (tk2_suit.list_count(list) > 0) return -1;
        }
        const char *next;
        memcpy(&next, row + 0x18, sizeof next);
        if (!next || strncmp(next, "Work/Actor/", 11)) break;
        const char *dot = strchr(next + 11, '.');
        size_t n = dot ? (size_t)(dot - (next + 11)) : strlen(next + 11);
        if (!n || n >= sizeof cur) break;
        memcpy(cur, next + 11, n); cur[n] = 0;
    }
    int number;
    if (sscanf(cur, "Armor_%d_", &number) != 1) return -1;
    return number;
}
static void tk2_suit_apply(void *mgr, int32_t idx) {
    void *gdm = tk2_suit_ptr(TK2_SUIT_GDM), *info = tk2_suit_ptr(TK2_SUIT_INFO);
    void *table = info ? *(void **)((uint8_t *)info + 0x60) : NULL;
    if (!gdm || !table) return;
    uint32_t owner; memcpy(&owner, (uint8_t *)mgr + 0x188, sizeof owner);
    Tk2SuitHandle *armor = (Tk2SuitHandle *)((uint8_t *)mgr + 8 + (owner < 2 ? owner * 0xc0 : 0) + 0x40);
    Tk2SuitHandle es = {0};
    int32_t worn[3] = {-1, -1, -1};
    if (!(tk2_suit.get_struct(gdm, &es, armor, TK2_SUIT_EQUIP_STRUCT) & 1)) return;
    for (int s = 0; s < 3; s++)
        if (!(tk2_suit.get_int(gdm, &worn[s], &es, tk2_suit_slot_key[s]) & 1)) worn[s] = -1;
    int slot = 0, key = tk2_suit_key(table, tk2_suit_name(gdm, armor, idx), &slot);
    if (key < 0 || worn[slot] != idx) return;   /* not a set piece, or the call took it off */
    int done[3] = {0, 0, 0}, added = 0;
    done[slot] = 1;
    for (int s = 0; s < 3; s++) {   /* slots that already wear a piece of this set */
        int ws = -1;
        if (s != slot && worn[s] >= 0 && tk2_suit_key(table, tk2_suit_name(gdm, armor, worn[s]), &ws) == key && ws == s) done[s] = 1;
    }
    int32_t count = tk2_suit.category_count(mgr, 4);
    for (int32_t i = 0; i < count && !(done[0] && done[1] && done[2]); i++) {
        int s = 0;
        if (i == idx || tk2_suit_key(table, tk2_suit_name(gdm, armor, i), &s) != key || done[s]) continue;
        if (tk2_suit.equip_armor(mgr, i, -1) & 1) { done[s] = 1; added++; }
    }
    if (added) fprintf(stderr, "[totk-mod] suit auto-equip: set %d, %d more piece(s) equipped\n", key, added);
}
static uint32_t tk2_suit_equip(void *mgr, uint32_t cat, int32_t idx, int32_t owner) {
    uint32_t r = tk2_suit.equip(mgr, cat, idx, owner);
    if ((r & 1) && cat == 4 && mgr) tk2_suit_apply(mgr, idx);
    return r;
}
static void patch_suit(Module *m, uint64_t block) {
    const char *e = getenv("TOTK_SUIT_EQUIP");
    if ((e && !strcmp(e, "0")) || getenv("TOTK_EXPORT_IOS")) { fprintf(stderr, "[totk-mod] suit auto-equip off (TOTK_SUIT_EQUIP=0)\n"); return; }
    const uint64_t stub = block + TK2_SUIT;
    /* the call, and the first word of every function the hook calls (equipArmor, the game-data readers and the list
       helpers): the NS2 Edition's own, as found by their shape and checked word by word against 1.4.3's */
    const EditionWord words[] = {
        {TK2_SUIT_CALL, dl_branch(TK2_SUIT_CALL, TK2_SUIT_EQUIP, 1), dl_branch(TK2_SUIT_CALL, stub, 1)},
        {TK2_SUIT_EQUIP, 0xd503237f, 0}, {TK2_SUIT_EQUIP + 4, 0xa9be7bfd, 0}, {TK2_SUIT_EQUIP_ARMOR, 0xd503237f, 0},
        {TK2_SUIT_COUNT, 0xd503237f, 0}, {TK2_SUIT_ARRAY_ELEM, 0x34000563, 0}, {TK2_SUIT_GET_STRUCT, 0x34000823, 0},
        {TK2_SUIT_GET_INT, 0xd503237f, 0}, {TK2_SUIT_GET_STRING, 0xd503237f, 0}, {TK2_SUIT_ACTOR_INFO, 0xd503237f, 0},
        {TK2_SUIT_LIST_INIT, 0xf900001f, 0}, {TK2_SUIT_LIST_VALID, 0x39403008, 0}, {TK2_SUIT_LIST_COUNT, 0x39403008, 0},
    };
    edition_check(m, words, sizeof words / sizeof *words, "Tears of the Kingdom NS2: suit auto-equip code differs from verified 1.4.3");
    uint8_t *b = m->base;
    tk2_suit.base = b;
    tk2_suit.equip = (void *)(b + TK2_SUIT_EQUIP);
    tk2_suit.equip_armor = (void *)(b + TK2_SUIT_EQUIP_ARMOR);
    tk2_suit.category_count = (void *)(b + TK2_SUIT_COUNT);
    tk2_suit.array_elem = (void *)(b + TK2_SUIT_ARRAY_ELEM);
    tk2_suit.get_struct = (void *)(b + TK2_SUIT_GET_STRUCT);
    tk2_suit.get_int = (void *)(b + TK2_SUIT_GET_INT);
    tk2_suit.get_string = (void *)(b + TK2_SUIT_GET_STRING);
    tk2_suit.actor_info = (void *)(b + TK2_SUIT_ACTOR_INFO);
    tk2_suit.list_init = (void *)(b + TK2_SUIT_LIST_INIT);
    tk2_suit.list_valid = (void *)(b + TK2_SUIT_LIST_VALID);
    tk2_suit.list_count = (void *)(b + TK2_SUIT_LIST_COUNT);
    uint32_t code[4] = {0x58000050, 0xd61f0200, 0, 0};   /* ldr x16, #8; br x16; .quad the hook */
    void *hook = runtime_hle_wrap_named((void *)tk2_suit_equip, "suit auto-equip");
    memcpy(code + 2, &hook, sizeof hook);
    edition_place(m, stub, code, sizeof code, "Tears of the Kingdom NS2: suit auto-equip veneer space in use");
    edition_write(m, words, 1);
    fprintf(stderr, "[totk-mod] suit auto-equip hook enabled (main+%#x -> veneer main+%#llx; TOTK_SUIT_EQUIP=0 turns it off)\n",
            TK2_SUIT_CALL, (unsigned long long)stub);
}
_Static_assert(TK2_LEN_SUIT == 16 && TK2_SUIT % 8 == 0, "tk2 suit veneer: size or literal alignment");
#else
static void patch_suit(Module *m, uint64_t block) { (void)m; (void)block; }
#endif
