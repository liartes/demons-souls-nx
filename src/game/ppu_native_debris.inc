/* ppu_native_debris.inc -- the bodies as they are added to the physics world (2026-12-23), for the breakable objects' pieces.
 *
 * func_011C1A48 is hkpWorld::addEntityBatch(world r3, bodies r4, count r5, activation r6), called by the physics' command
 * queue (func_001E8F80) with up to 64 bodies. A body's collidable is at +0x10: the shape +0x10 (its type +0xC), "collide on
 * the PPU" +0x21, the shape's size for the SPU +0x22 (16 bits), the quality +0x2A (16 bits), the filter word +0x2C (the
 * layer in its low 5 bits). The quality decides, as the pairs are made, how each is collided: a "moving" body gets the
 * continuous collision (LtTOI, 30 % of the Havok thread as the Palace's cart breaks) and the predictive one, a "debris" body
 * the plain one, once a step. The bodies are seen here before any pair is made.
 *
 * DESNX_PHYS_LOG=1: each batch, its bodies by layer, quality and shape.
 * DES_DEBRIS_LAYERS=<hex mask of layers>, with DES_DEBRIS_QUALITY=<n>: the moving bodies of those layers get this quality
 * (this Havok's: 0 not chosen, 1 fixed, 2 keyframed, 3 debris, 4 debris with a simple TOI, 5 moving, 6 critical, 7 bullet,
 * 9 character; func_011ADE58, the body's constructor, gives 1, 2 or 3 by the motion's type when none is asked). 3 by default.
 * On for the pieces by default (mask C000, the user's choice of 2026-12-23; 0: the game's own). The lift does the adding: this returns 0.
 *
 * The pieces are layers 14 and 15 (the big barrels' go to one and the other by turns), and one 10 kg box at the cart. They do
 * collide with one another: the game's own filter (vtable 0x01858CF0, the second of the world's hkpCollisionFilterList) keeps
 * 64 bits of layers a layer from +0x30, and layer 14's are 0, 8-14, 19, 21, 36 and 37 (debris_apart, at the end). */
NATIVE(011C1A48)
{
    static int log = 0, mask = 0xC000, quality = 3;
    static int read_once = 0;
    if (!read_once) {
        const char* e = getenv("DES_DEBRIS_LAYERS");
        if (e && *e) mask = (int)strtoul(e, NULL, 16);
        read_once = 1;
    }
    PS3_KNOB(log, ps3_env_int("DESNX_PHYS_LOG", 0));
    PS3_KNOB(quality, ps3_env_int("DES_DEBRIS_QUALITY", 3));
    if (!log && !mask) return 0;
    const uint32_t list = (uint32_t)ctx->gpr[4], n = (uint32_t)ctx->gpr[5];
    if (!list || n > 4096) return 0; extern unsigned g_phys_bodies; __atomic_fetch_add(&g_phys_bodies, n, __ATOMIC_RELAXED);
    unsigned set = 0; { extern void debris_apart(uint32_t); debris_apart((uint32_t)ctx->gpr[3]); }
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t b = vm_read32(list + 4 * i);
        if (!b) continue;
        const uint32_t shape = vm_read32(b + 0x10), spu = vm_read32(b + 0x20), type = vm_read32(b + 0x28);
        const uint32_t filter = vm_read32(b + 0x2C), q = type & 0xFFFFu;
        if (log && i < 6)
            fprintf(stderr, "[phys] added %u of %u: body %08X layer %u filter %08X quality %u (%08X) spu %08X shape %08X type %d, 1/mass %08X\n",
                    i + 1, n, b, filter & 31u, filter, q, type, spu, shape, shape ? (int)vm_read32(shape + 0xC) : -1,
                    vm_read32(b + 0x19C));
        if (!((uint32_t)mask >> (filter & 31u) & 1u) || q <= 2 || q == (uint32_t)quality) continue;   /* fixed, keyframed: as they are */
        vm_write16(b + 0x2A, (uint16_t)quality);
        set++;
    }
    { extern void debris_spare(uint32_t, uint32_t); debris_spare(list, n); }
    if (log && set) fprintf(stderr, "[phys] %u of %u bodies given quality %d\n", set, n, quality);
    return 0;
}

/* DES_DEBRIS_APART (1 by default, the user's choice of 2026-12-24; 0: the game's own): the pieces no longer collide with one
 * another (they still do with the ground, the walls and the characters). As the Palace's shelves break, 1,406 of the 1,685 new
 * pairs are a piece against a piece: on the Lite, 9 images over 40 ms in 26 s with them, 1 without (one pass and two: image 8's
 * work 15 ms, then 2, in the heaviest images). A piece can then rest inside another. The bits of layers 14 and 15 leave the
 * game's filter, in both layers' words, as the first bodies are added. */
static int s_spare_ok = 0;
static void debris_spare_row(uint32_t f);
extern "C" void debris_apart(uint32_t world)
{
    static int done = 0;
    if (done || !world) return;
    if (!ps3_env_int("DES_DEBRIS_APART", 1)) { done = 1; return; }
    const uint32_t list = vm_read32(world + 0x70), filters = vm_read32(list + 0x30), n = vm_read32(list + 0x34);
    for (uint32_t k = 0; k < n && k < 8; k++) {
        const uint32_t f = vm_read32(filters + 4 * k);
        if (vm_read32(f) != 0x01858CF0u) continue;
        for (uint32_t l = 14; l <= 15; l++) {
            const uint64_t row = vm_read64(f + 0x30 + 8 * l);
            if (ps3_env_int("DESNX_PHYS_LOG", 0)) fprintf(stderr, "[phys] layer %u collides with the layers %016llX\n", l, (unsigned long long)row);
            vm_write64(f + 0x30 + 8 * l, row & ~(3ull << 14));
        }
        done = 1;
        fprintf(stderr, "[phys] a broken object's pieces do not collide with one another\n");
        debris_spare_row(f);
    }
}

/* DES_DEBRIS_KEEP=<n> (64 by default, the user's choice of 2026-12-24 on pictures; 0: all are kept): of many pieces at once, the ones past n go through the scenery,
 * and the game takes them away as they fall. n pieces, and half as many more each second after; of a batch past that, one in
 * eight is kept, so that something of each object stays on the ground. Going through is a layer of its own, 62, which the
 * game does not use (the filter reads 6 bits of the word, func_001CBC00): 14's row without the fixed scenery and without the
 * other pieces. The scenery is not one layer: of those a piece collides with, 12, 13, 19 and 21 are of quality 1, fixed (0 has
 * no body there; 8 to 11 are what moves). A dozen explosive barrels in the Palace are 237 pieces: 57 images over 34 ms in 26 s
 * and 321 ms lost with all of them, 48 and 83 with 64, 6 and 6 with none, but nothing is left on the ground then (Erista, one
 * pass each: e_to7_0, e_to11_64, e_to8_C000). The Palace's shelves (36 to 59 pieces each) lose none. */
enum { DEBRIS_KEEP = 64 };
static void debris_spare_row(uint32_t f)
{
    if (ps3_env_int("DES_DEBRIS_KEEP", DEBRIS_KEEP) <= 0) return;
    const uint32_t L = 62;
    const uint64_t scenery = 1ull << 0 | 1ull << 12 | 1ull << 13 | 1ull << 19 | 1ull << 21, bit = 1ull << L;
    if (vm_read64(f + 0x30 + 8 * L) & ~1ull) {
        fprintf(stderr, "[phys] layer %u is in use (%016llX): every piece is kept\n", L, (unsigned long long)vm_read64(f + 0x30 + 8 * L));
        return;
    }
    for (uint32_t l = 0; l < 64; l++) {
        const uint64_t row = vm_read64(f + 0x30 + 8 * l);
        const int meets = l != L && !(scenery >> l & 1u) && (row >> 14 & 1u);
        vm_write64(f + 0x30 + 8 * l, meets ? row | bit : row & ~bit);
    }
    vm_write64(f + 0x30 + 8 * L, vm_read64(f + 0x30 + 8 * 14) & ~scenery & ~(3ull << 14));
    s_spare_ok = 1;
    fprintf(stderr, "[phys] the pieces past %d go through the scenery (layer %u: %016llX)\n", ps3_env_int("DES_DEBRIS_KEEP", DEBRIS_KEEP), L,
            (unsigned long long)vm_read64(f + 0x30 + 8 * L));
}
extern "C" int debris_far(uint32_t list, uint32_t n);        /* ppu_native_hitfx.inc */
extern "C" void debris_spare(uint32_t list, uint32_t n)      /* a batch of bodies about to be added */
{
    if (!s_spare_ok) return;
    static float rooms[2] = {-1.0f, -1.0f}; static struct timespec wases[2];
    const int away = debris_far(list, n);
    float& room = rooms[away]; struct timespec& was = wases[away];
    const float most = (float)ps3_env_int("DES_DEBRIS_KEEP", DEBRIS_KEEP) * (away ? 0.25f : 1.0f);
    uint32_t pieces = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t b = vm_read32(list + 4 * i), l = b ? vm_read32(b + 0x2C) & 63u : 0u;
        pieces += (l == 14 || l == 15) && (vm_read32(b + 0x28) & 0xFFFFu) > 2;
    }
    if (!pieces) return;
    struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
    if (room < 0.0f) room = most;
    else room += most * 0.5f * ((float)(now.tv_sec - was.tv_sec) + 1e-9f * (float)(now.tv_nsec - was.tv_nsec));
    if (room > most) room = most;
    was = now;
    uint32_t keep = (uint32_t)room;
    if (keep > pieces) keep = pieces;
    if (keep < (pieces + 7) / 8) keep = (pieces + 7) / 8;
    room = room > (float)keep ? room - (float)keep : 0.0f;
    if (keep == pieces) return;
    for (uint32_t i = 0, k = 0; i < n; i++) {                /* the kept ones spread over the batch */
        const uint32_t b = vm_read32(list + 4 * i), w = b ? vm_read32(b + 0x2C) : 0u, l = w & 63u;
        if (!((l == 14 || l == 15) && (vm_read32(b + 0x28) & 0xFFFFu) > 2)) continue;
        const uint32_t at = k++;
        if ((at + 1) * keep / pieces == at * keep / pieces) vm_write32(b + 0x2C, (w & ~63u) | 62u);
    }
    if (ps3_env_int("DESNX_PHYS_LOG", 0)) fprintf(stderr, "[phys] %u pieces, %u kept%s\n", pieces, keep, away ? " (far away)" : "");
}
