/* Character sound banks past the game's 16, with mods (docs/184 stage 6b, docs/185 8.11).
 *
 * The sound module's object (its pointer at TOC-0x7930, then -0x8000) has 16 slots for the characters' sound banks
 * (ds_se_c<ID>): their IDs at +0x14..+0x50 (-1 when free) and use counts at +0x54..+0x90. func_003DF118 loads one: a
 * match adds 1 to its count, else the first free slot k takes it and the bank goes into the sound engine's bank set
 * k + 4. With all 16 taken nothing is loaded, and that character has no sound effects. A mod that adds enemy kinds
 * to an area reaches that soon: 1-3 opens 11 banks with no mods, 13 with a large overhaul.
 *
 * Here the game's code keeps its 16 slots as they are, and the port adds 30 more of its own, used only when the 16
 * are full: slot e loads into bank set 30 + e. A game has 30 bank sets (and uses 4-19 for these slots, 0 and 2 for
 * others, and some from data), so these exist only when des_vram.cpp doubled the sound engine's limits to 60, which
 * it does with mods on (DES_MODS_SOUND=0 keeps the game's, and then this is off too). Five instruction hooks:
 *   0x003DF134  func_003DF118 (load), its first test: an ID that has a slot here adds 1 to its count, and the
 *               function returns (the test made "greater": its own branch to the end);
 *   0x003DF2DC  the same, after the 16 slots: none was free (r27 < 0, r31 the ID): the bank loads into a slot here;
 *   0x003DE9C8  func_003DE9B0 (release), its first test: an ID with a slot here takes 1 off its count, and at 0 its
 *               bank is released as the game releases one (by name), then the game's own walk finds nothing;
 *   0x003DEC20  func_003DEBD8 and func_003DEED0, the object's two teardowns, before their walk over the 16 slots
 *   0x003DEF18  (r31 the object): the slots here are released too.
 * The bank's name is built as the game builds it, in a frame below the caller's: the module's heap (func_00B39FD0),
 * its vtable +0x10 and check (func_00A34C48), a UTF-16 string the game's format writes (func_00028ED8 with the
 * module's TOC-0x7EF0 text), then the loader (func_003D8B40: name, bank set), or the lookup and release
 * (func_003D8520: name -> bank, func_003D8968: bank), then the string's free (its allocator's vtable +0x38).
 *
 * IDs past 8999: func_003DF118 and func_003DE9B0 (release) take only IDs 1 to 8999 (their first test), though a
 * character type's ID goes to 9999 (its caller, 0x002BCFC0, tests that). The disc has no character bank from 9000 up, so with the
 * slots here on, an ID from 9000 to 9999 gets its bank too when one is there for the game to open (sound/
 * ds_se_c<ID>.mowb, a mod's): the load's test (through des_limits.cpp, des_sound_banks_id) and the release's
 * (0x003DE9C8) say "in range" for it. Without the bank the game does what it did (no bank, and des_limits' line).
 *
 * Knob (tests): DES_SOUND_BANKS_FILL=<1-16> puts stand-ins (IDs 10001 up, which the game never loads or releases) in
 * that many of the game's 16 free slots at the first load, so the slots here are used with fewer characters. It
 * works with them off too (DES_MODS_SOUND=0, or no mods), to hear what a full table does without them. */
#include "ps3emu/ppu_lift.h"
#include "des_region.h"   /* DES_AT: the running disc's addresses */
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <mutex>
#include <string>
#include <unordered_map>

#ifndef PS3_GAME_SPLIT   /* DES_SPLIT: the game DLL's (ps3emu/game_split.h) */
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
#endif
extern "C" void ps3_indirect_call(ppu_context* ctx);   /* ppu_loader.cpp: a call to the guest address in CTR */
extern "C" int des_mods_bank_sets(void);                /* des_vram.cpp: the sound engine's bank sets (30 or 60) */
extern "C" const char* ppu_vfs_root;                                /* ps3recomp ppu_fs.cpp: the game folder */
extern "C" void ps3_vfs_ps3game_fallback(char* path, size_t cap);   /* ps3recomp sys_fs.c: the disc layout, mods */

namespace {

constexpr uint32_t kHeapOf   = 0x00B39FD0u;   /* () -> the module's heap */
constexpr uint32_t kHeapOk   = 0x00A34C48u;   /* (the vtable +0x10 call's result) -> byte */
constexpr uint32_t kFormat   = 0x00028ED8u;   /* (string, format, ID): the bank's name */
constexpr uint32_t kLoad     = 0x003D8B40u;   /* (name, bank set) */
constexpr uint32_t kFind     = 0x003D8520u;   /* (name) -> the loaded bank, 0 when none */
constexpr uint32_t kRelease  = 0x003D8968u;   /* (bank) */

constexpr int kSlots = 16;      /* the game's */
constexpr int kExtra = 30;      /* here: bank sets 30-59 */
constexpr int kFirstSet = 30;

struct Slot {
    int32_t id = -1;
    uint32_t count = 0;
};

std::mutex s_mtx;   /* the table; never held across a call into the game */
Slot s_x[kExtra];
uint32_t s_owner = 0;   /* the module's object the slots belong to */
int s_most = 0;         /* the most slots here in use at once, this run */
bool s_filled = false;

bool on() { return des_mods_bank_sets() >= kFirstSet + kExtra; }

/* An ID from 9000 to 9999 whose bank the game would find (sound/ds_se_c<ID>.mowb: the disc's, or a mod's in its
 * place), with the slots here on. Each answer is kept. */
bool id_past_8999(int32_t id)
{
    if (id < 9000 || id > 9999 || !on()) return false;
    static std::mutex mtx;
    static std::unordered_map<int32_t, bool> known;
    std::lock_guard<std::mutex> lock(mtx);
    if (auto it = known.find(id); it != known.end()) return it->second;
    char path[1200];
    std::snprintf(path, sizeof path, "%s/PS3_GAME/USRDIR/sound/ds_se_c%04d.mowb", ppu_vfs_root, int(id));
    for (char* p = path; *p; p++)
        if (*p == '\\') *p = '/';
    ps3_vfs_ps3game_fallback(path, sizeof path);
    std::error_code ec;
    const bool has = std::filesystem::is_regular_file(std::filesystem::u8path(path), ec);
    known.emplace(id, has);
    std::fprintf(stderr, "[sound] bank ds_se_c%04d: an ID past 8999, %s\n", int(id),
                 has ? "and its bank is there, so the game loads it" : "with no bank there (none is loaded)");
    return has;
}

uint32_t module_object(const ppu_context* ctx)
{
    const uint32_t anchor = vm_read32(uint32_t(ctx->gpr[2]) - 0x7930u);
    const uint32_t global = vm_read32(anchor - 0x8000u);
    return global ? vm_read32(global) : 0;
}

/* The game's function at `code` with r3-r5, its TOC in r2, on a frame below the caller's; r3 after. The caller keeps
 * the registers (Regs). */
uint32_t call(ppu_context* ctx, uint32_t code, uint32_t toc, std::initializer_list<uint32_t> a)
{
    ctx->gpr[2] = toc;
    int i = 0;
    for (uint32_t x : a) ctx->gpr[3 + i++] = x;
    ctx->ctr = code;
    ps3_indirect_call(ctx);
    while (g_trampoline_fn) {
        void (*tf)(void*) = g_trampoline_fn;
        g_trampoline_fn = nullptr;
        tf(ctx);
    }
    return uint32_t(ctx->gpr[3]);
}

/* A call through a function descriptor (vtable entries). */
uint32_t call_desc(ppu_context* ctx, uint32_t desc, std::initializer_list<uint32_t> a)
{
    return call(ctx, vm_read32(desc), vm_read32(desc + 4), a);
}

/* All of the thread's registers, put back when it goes. */
struct Regs {
    ppu_context* ctx;
    uint64_t g[32];
    double f[32];
    uint8_t v[32][16];
    uint64_t lr, ctr;
    uint32_t cr, xer;
    explicit Regs(ppu_context* c) : ctx(c)
    {
        std::memcpy(g, c->gpr, sizeof g);
        std::memcpy(f, c->fpr, sizeof f);
        std::memcpy(v, c->vr, sizeof v);
        lr = c->lr;
        ctr = c->ctr;
        cr = ppu_cr_pack(c);
        xer = c->xer;
    }
    ~Regs()
    {
        std::memcpy(ctx->gpr, g, sizeof g);
        std::memcpy(ctx->fpr, f, sizeof f);
        std::memcpy(ctx->vr, v, sizeof v);
        ctx->lr = lr;
        ctx->ctr = ctr;
        ppu_cr_unpack(ctx, cr);
        ctx->xer = xer;
    }
};

/* Loads (set >= 0) or releases (set < 0) bank `id` as the game's own load and release do. False when the module's
 * heap check failed (the game reports that and goes on; here nothing is done). */
bool bank(ppu_context* ctx, int32_t id, int set, bool* there = nullptr)
{
    Regs keep(ctx);
    const uint32_t toc = uint32_t(ctx->gpr[2]);
    const uint32_t anchor = vm_read32(toc - 0x7930u);
    const uint32_t frame = (uint32_t(ctx->gpr[1]) - 0x1000u) & ~0xFu;
    const uint32_t tmp = frame + 0x70u, str = frame + 0x74u;
    ctx->gpr[1] = frame;
    ctx->lr = DES_AT(0x003DF134u);   /* (an address in the module: the callees return to here anyway) */
    const uint32_t heap = call(ctx, DES_AT(kHeapOf), toc, {});
    if (!heap) return false;
    const uint32_t vt = vm_read32(heap);
    call_desc(ctx, vm_read32(vt + 0x10u), {tmp, heap, 0});
    if ((call(ctx, DES_AT(kHeapOk), toc, {tmp}) & 0xFFu) == 0) {
        std::fprintf(stderr, "[sound] bank ds_se_c%04d: the module's heap check failed, left alone\n", int(id));
        return false;
    }
    /* The string, as the game sets it up: allocator, empty text, length 0, room for 7 UTF-16 units, a flag. */
    vm_write32(str + 0x00u, heap);
    vm_write16(str + 0x04u, 0);
    vm_write32(str + 0x14u, 0);
    vm_write32(str + 0x18u, 7);
    vm_write8(str + 0x1Cu, 1);
    call(ctx, DES_AT(kFormat), toc, {str, vm_read32(anchor - 0x7EF0u), uint32_t(id)});
    const bool big = vm_read32(str + 0x18u) > 7u;
    const uint32_t name = big ? vm_read32(str + 0x04u) : str + 0x04u;
    if (set >= 0) {
        call(ctx, DES_AT(kLoad), toc, {name, uint32_t(set)});
        if (there) *there = call(ctx, DES_AT(kFind), toc, {name}) != 0;   /* (the engine has it by name now) */
    } else if (const uint32_t b = call(ctx, DES_AT(kFind), toc, {name})) {
        call(ctx, DES_AT(kRelease), toc, {b});
    }
    if (big) {
        const uint32_t alloc = vm_read32(str + 0x00u);
        call_desc(ctx, vm_read32(vm_read32(alloc) + 0x38u), {alloc, vm_read32(str + 0x04u)});
    }
    return true;
}

/* DES_SOUND_BANKS_FILL: stand-ins in the game's free slots, once. */
void fill(uint32_t obj)
{
    static const int n = [] {
        const char* v = std::getenv("DES_SOUND_BANKS_FILL");
        const int k = v ? std::atoi(v) : 0;
        return k < 0 ? 0 : k > kSlots ? kSlots : k;
    }();
    if (!n || s_filled || !obj) return;
    s_filled = true;
    int put = 0;
    for (int k = 0; k < kSlots && put < n; k++)
        if (int32_t(vm_read32(obj + 0x14u + 4u * k)) < 0) {
            vm_write32(obj + 0x14u + 4u * k, uint32_t(10001 + put));
            vm_write32(obj + 0x54u + 4u * k, 1);
            put++;
        }
    std::fprintf(stderr, "[sound] DES_SOUND_BANKS_FILL: %d of the game's %d slots taken by stand-ins\n", put, kSlots);
}

int find(int32_t id)
{
    for (int e = 0; e < kExtra; e++)
        if (s_x[e].id == id) return e;
    return -1;
}

/* Releases every slot here (the object's teardown). */
void release_all(ppu_context* ctx)
{
    Slot was[kExtra];
    {
        std::lock_guard<std::mutex> lock(s_mtx);
        std::memcpy(was, s_x, sizeof was);
        for (Slot& s : s_x) s = Slot{};
        s_owner = 0;
        s_filled = false;
    }
    int n = 0;
    for (const Slot& s : was)
        if (s.id >= 0) {
            bank(ctx, s.id, -1);
            n++;
        }
    if (n) std::fprintf(stderr, "[sound] the sound module's teardown: %d bank%s past the game's 16 released\n", n,
                        n == 1 ? "" : "s");
}

}  // namespace

/* From des_limit_hook at 0x003DF134 (func_003DF118's first test, r3 the ID past 8999): true when it gets a bank
 * all the same (an ID to 9999 whose bank is there), the test then saying "in range". */
extern "C" bool des_sound_banks_id(ppu_context* ctx)
{
    if (!id_past_8999(int32_t(uint32_t(ctx->gpr[3])))) return false;
    ctx->crf[7] = 8;
    return true;
}

/* From des_limit_hook at 0x003DF134 (func_003DF118's first test, r3 the ID): true when the ID has a slot here, its
 * count now 1 more, and the function made to return. */
extern "C" bool des_sound_banks_entry(ppu_context* ctx)
{
    const bool extra = on();
    const int32_t id = int32_t(uint32_t(ctx->gpr[3]));
    {
        std::lock_guard<std::mutex> lock(s_mtx);
        if (!s_filled) fill(module_object(ctx));   /* (with or without the slots here: a test can hear a full table) */
        if (!extra) return false;
        const int e = find(id);
        if (e < 0 || id < 0) return false;
        s_x[e].count++;
    }
    ctx->crf[7] = 4;   /* "greater": the function's own branch to its end */
    return true;
}

/* From des_limit_hook at 0x003DF2DC (after the 16 slots, r27 < 0: none free, r31 the ID, r11 the object): true when
 * the bank is in a slot here now. */
extern "C" bool des_sound_banks_full(ppu_context* ctx)
{
    if (!on()) return false;
    const int32_t id = int32_t(uint32_t(ctx->gpr[31]));
    const uint32_t obj = uint32_t(ctx->gpr[11]);
    int e = -1;
    {
        std::lock_guard<std::mutex> lock(s_mtx);
        if (s_owner && s_owner != obj) {   /* (a new object with no teardown seen: the old slots are gone with it) */
            std::fprintf(stderr, "[sound] the sound module's object changed: the slots past 16 start empty\n");
            for (Slot& s : s_x) s = Slot{};
        }
        s_owner = obj;
        for (int k = 0; k < kExtra; k++)
            if (s_x[k].id < 0) {
                e = k;
                break;
            }
        if (e < 0) return false;
        s_x[e].id = id;   /* (taken before the load, which calls into the game) */
        s_x[e].count = 1;
        int n = 0;
        for (const Slot& s : s_x) n += s.id >= 0;
        if (n > s_most) s_most = n;
    }
    bool there = false;
    if (!bank(ctx, id, kFirstSet + e, &there)) {
        std::lock_guard<std::mutex> lock(s_mtx);
        s_x[e] = Slot{};
        return false;
    }
    std::fprintf(stderr, "[sound] bank ds_se_c%04d: the game's 16 slots are full, so slot %d past them (bank set %d)%s\n",
                 int(id), kSlots + e, kFirstSet + e, there ? "" : ", but the sound engine doesn't have it after");
    return true;
}

/* Instruction hooks (port/insn_hooks.txt), with the US disc's addresses as keys. */
extern "C" void des_sound_bank_hook(ppu_context* ctx, uint32_t addr)
{
    if (!on()) return;
    switch (addr) {
    case 0x003DE9C8u: {   /* func_003DE9B0, cmplwi r0,8998 (r3 the ID) */
        const int32_t id = int32_t(uint32_t(ctx->gpr[3]));
        if (id_past_8999(id)) ctx->crf[7] = 8;   /* "less": in range, the game's walk looks for it too */
        bool last = false;
        {
            std::lock_guard<std::mutex> lock(s_mtx);
            const int e = id < 0 ? -1 : find(id);
            if (e < 0) return;
            if (s_x[e].count > 1) {
                s_x[e].count--;
                return;
            }
            s_x[e] = Slot{};
            last = true;
        }
        if (last) bank(ctx, id, -1);
        break;
    }
    case 0x003DEC20u:   /* func_003DEBD8, lwz r3,0x14(r31): the teardown's walk (r31 the object) */
    case 0x003DEF18u: { /* func_003DEED0, the same */
        bool mine;
        {
            std::lock_guard<std::mutex> lock(s_mtx);
            mine = s_owner && s_owner == uint32_t(ctx->gpr[31]);
        }
        if (mine) release_all(ctx);
        break;
    }
    default:
        return;
    }
}

/* For des_limits' report line: the most slots past the game's 16 in use at once this run (0: none used). */
extern "C" int des_sound_banks_most(void)
{
    std::lock_guard<std::mutex> lock(s_mtx);
    return s_most;
}
