/* Tears of the Kingdom NS2 (GAME_TOTK2): a null guard in the game's for-sale list. TOTK_SALE_GUARD=0 turns it off; not
   on iOS. Included once, by tk2_patches.h.

   When the focused interaction's type is 0x17 or 0x32, main+0x611f0c hands its target to main+0x21d8524 with code
   0x17, which rebuilds the target's for-sale list in main+0x21d828c. That function takes the target's "ForSale" link
   node from main+0x21d817c (null when the target has no such link) and counts the node's links with main+0x2be5be0,
   which reads [x1+0xf4] unchecked: a target without the link stops the game with a read of 0xf4 at main+0x2be5be4.
   The count call at main+0x21d8374 goes through a veneer. A node goes on to the count as shipped. Null skips it with a
   count of 0, which takes the game's own exit for a group with no items (cmp w0, #1; b.lt at main+0x21d8378), and the
   host logs the target's name. x22 holds the target's name record (first field: the name) from main+0x21d834c; the
   game holds the target's reference until main+0x21d8508, so the record is live during the call.
   TOTK_SALE_GUARD=0 leaves the call and the veneer as shipped; tk2_pchtxt_sites.h still reserves the six words. */
#if !TARGET_OS_IPHONE
enum {
    TK2_SALE_CALL = 0x21d8374, TK2_SALE_COUNT = 0x2be5be0, TK2_SALE_NAME = 0x21d834c, TK2_SALE_NODE = 0x21d8364,
    TK2_SALE_EXIT = 0x21d8378,
};
static atomic_uint tk2_sale_misses;
/* The null path, from the veneer: x0 = the target's name record. Returns the count: 0. */
static uint32_t tk2_sale_miss(const char *const *record) {
    const char *name = record ? *record : NULL;
    const unsigned n = atomic_fetch_add(&tk2_sale_misses, 1) + 1;
    fprintf(stderr, "[totk] sale-list guard: %.64s (record %p) has no ForSale link; empty list (miss %u)\n",
            name ? name : "?", (const void *)record, n);
    return 0;
}
static void patch_sale_guard(Module *m, uint64_t block) {
    const char *e = getenv("TOTK_SALE_GUARD");
    if ((e && !strcmp(e, "0")) || getenv("TOTK_EXPORT_IOS")) { fprintf(stderr, "[totk] sale-list guard off (TOTK_SALE_GUARD=0)\n"); return; }
    const uint64_t stub = block + TK2_SALE;
    /* the call, the two moves that set its arguments, the count's exit test and the count's first word */
    const EditionWord words[] = {
        {TK2_SALE_CALL, dl_branch(TK2_SALE_CALL, TK2_SALE_COUNT, 1), dl_branch(TK2_SALE_CALL, stub, 1)},
        {TK2_SALE_NAME, 0xaa0003f6 /* mov x22, x0 */, 0}, {TK2_SALE_NODE, 0xaa1503e1 /* mov x1, x21 */, 0},
        {TK2_SALE_EXIT, 0x7100041f /* cmp w0, #1 */, 0}, {TK2_SALE_EXIT + 4, 0x54000c4b /* b.lt main+0x21d8504 */, 0},
        {TK2_SALE_COUNT, 0xaa0003e8 /* mov x8, x0 */, 0},
    };
    edition_check(m, words, sizeof words / sizeof *words, "Tears of the Kingdom NS2: sale-list code differs from the verified program");
    uint32_t code[8] = {
        0xb4000041,                             /* cbz x1, +8: no ForSale node */
        edition_branch(stub + 4, TK2_SALE_COUNT),   /* b the count, as shipped */
        0xaa1603e0,                             /* mov x0, x22: the name record */
        0x58000070, 0xd61f0200, 0xd503201f,     /* ldr x16, #12; br x16; nop */
        0, 0,                                   /* .quad the hook */
    };
    void *hook = runtime_hle_wrap_named((void *)tk2_sale_miss, "sale-list guard");
    memcpy(code + 6, &hook, sizeof hook);
    edition_place(m, stub, code, sizeof code, "Tears of the Kingdom NS2: sale-list guard veneer space in use");
    edition_write(m, words, 1);
    fprintf(stderr, "[totk] sale-list guard enabled (main+%#x -> veneer main+%#llx; TOTK_SALE_GUARD=0 turns it off)\n",
            TK2_SALE_CALL, (unsigned long long)stub);
}
_Static_assert(TK2_LEN_SALE == 32 && TK2_SALE % 8 == 0, "tk2 sale-list veneer: size or literal alignment");
#else
static void patch_sale_guard(Module *m, uint64_t block) { (void)m; (void)block; }
#endif
