/* Character types past the game's 64, with mods (docs/184 stage 6a, docs/183 section 2.3).
 *
 * Each kind of character in an area (one model: its chrbnd, textures and animations) has a type object, 0x48 bytes.
 * The manager of these (EneDatMan, 0x11C bytes, its pointer at TOC-0x7ABC, then -0x7FD0) finds them by ID in a tree
 * at +0x04 and keeps them in 64 slots at +0x18 too. Nine functions of the game use the 64 slots:
 *   func_002BE008  makes a type (character creation 0x002AA594 and player setup 0x00174F98, through func_002BE190):
 *                  a new one goes into the first free slot. With all 64 taken the game reports "no free enemy data
 *                  index" (EneDatMan.cpp line 117) and writes the type over the field before slot 0;
 *   func_002BE458  takes a type out (the five callers at 0x00174B4C and 0x002A9970-0x002A9BC8): its slot is cleared;
 *   func_002BE330  walks the slots and asks each type whether its files have loaded (func_002BA760, which keeps the
 *                  answer at +0x3C). A type that is never asked never reads as loaded, so its characters never come;
 *   func_002BE3A0  makes the manager (0x00574480) with its 64 slots empty;
 *   func_002BDBE0, func_002BDF08, func_002BE1E8, func_002BDE70, func_002BE250: a free slot's index, a take-out, a
 *                  walk and two more ways to set up a manager. Nothing in the game calls them (no branch to them, and
 *                  no function pointer to them anywhere in the program), so nothing here changes them.
 *
 * Here the game's 64 slots stay its own, and the port adds 64 more of its own, with mods on (and the game's heaps at
 * their mods sizes, des_vram.cpp: the types' files go in them). The slot table is small (4 bytes a type); what bounds
 * the count is the memory of the types' files. Four instruction hooks:
 *   0x002BE118  func_002BE008's walk, its test of a slot (r31 the slot, r0 what is in it): at the last of the 64,
 *               taken, the type in it moves to a slot here and the test says "free", so the new type takes the
 *               game's slot as if it had been free;
 *   0x002BE380  func_002BE330, after its walk (r29 the manager): each type here is asked too, as the game asks;
 *   0x002BE4E4  func_002BE458, after its walk (r28 the type): a type here leaves its slot;
 *   0x002BE430  func_002BE3A0, after it emptied the new manager's 64 slots (r31 the manager): the slots here empty too.
 * With the 64 here full too, the game does what it did: its error report, and des_limits.cpp's line.
 *
 * Knob (tests): DES_CHR_TYPES_FILL=<1-63> makes that many of the game's 64 slots (the last ones) count as taken, so
 * the slots here are used with fewer kinds of character. It works with them off too (no mods), to see what a full
 * table does without them: the game's error report and the limit's line. With it, each type that moves is logged
 * (without it, the first 8 and then every 50th). */
#include "ps3emu/ppu_lift.h"
#include "des_region.h"   /* DES_AT: the running disc's addresses */
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

#ifndef PS3_GAME_SPLIT   /* DES_SPLIT: the game DLL's (ps3emu/game_split.h) */
extern "C" PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
#endif
extern "C" void ps3_indirect_call(ppu_context* ctx);   /* ppu_loader.cpp: a call to the guest address in CTR */
extern "C" int des_mods_heaps(void);                    /* des_vram.cpp: the game's heaps at their mods sizes */

/* The name func_002BE008 is given (its r28: a UTF-16 string, "c2300" and the like), for the log here and
 * des_limits.cpp's; "?" if it doesn't read as one. */
extern "C" void des_chr_types_name(uint32_t key, char* out, unsigned n)
{
    if (!n) return;
    unsigned i = 0;
    for (; key && i + 1 < n; i++) {
        const uint16_t c = vm_read16(key + 2u * i);
        if (!c) break;
        if (c < 0x20 || c > 0x7E) {
            i = 0;
            break;
        }
        out[i] = char(c);
    }
    if (!i && n > 1) out[i++] = '?';
    out[i] = 0;
}

namespace {

constexpr uint32_t kLoadedAsk = 0x002BA760u;   /* (type) -> whether its files have loaded; kept at +0x3C. A leaf */

constexpr int kSlots = 64;   /* the game's */
constexpr int kExtra = 64;   /* here */

std::mutex s_mtx;           /* the table; never held across a call into the game */
uint32_t s_x[kExtra];       /* the types here (guest addresses), 0 when free */
uint32_t s_owner = 0;       /* the manager they belong to */
int s_most = 0;             /* the most slots here in use at once, this run */
unsigned s_moves = 0;       /* types moved here, this run (for the log's pace) */

bool on()
{
    static const bool v = des_mods_heaps() != 0;
    return v;
}

/* DES_CHR_TYPES_FILL: how many of the game's slots count as taken. */
int fill()
{
    static const int n = [] {
        const char* v = std::getenv("DES_CHR_TYPES_FILL");
        int k = v ? std::atoi(v) : 0;
        k = k < 0 ? 0 : k > kSlots - 1 ? kSlots - 1 : k;
        if (k)
            std::fprintf(stderr, "[chrtypes] DES_CHR_TYPES_FILL: the game's last %d character type slots count as "
                         "taken, %d left\n", k, kSlots - k);
        return k;
    }();
    return n;
}

/* The game's function at `code` with r3, its TOC in r2; r3 after. The caller keeps the registers (Regs). */
uint32_t call(ppu_context* ctx, uint32_t code, uint32_t toc, uint32_t a)
{
    ctx->gpr[2] = toc;
    ctx->gpr[3] = a;
    ctx->ctr = code;
    ps3_indirect_call(ctx);
    while (g_trampoline_fn) {
        void (*tf)(void*) = g_trampoline_fn;
        g_trampoline_fn = nullptr;
        tf(ctx);
    }
    return uint32_t(ctx->gpr[3]);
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

/* (s_mtx held) A manager the slots here don't belong to, or a new one (`fresh`, maybe at the old one's address):
 * they start empty for it. */
void own(uint32_t mgr, bool fresh = false)
{
    if (s_owner == mgr && !fresh) return;
    int n = 0;
    for (uint32_t& t : s_x) {
        n += t != 0;
        t = 0;
    }
    if (s_owner && n)
        std::fprintf(stderr, "[chrtypes] a new character type manager: the %d type%s past the game's 64 are gone\n",
                     n, n == 1 ? "" : "s");
    s_owner = mgr;
}

/* func_002BE008's test of slot k (r31), at the game's last slot or past it. */
void at_slot(ppu_context* ctx)
{
    const int k = int(int32_t(uint32_t(ctx->gpr[31])));
    const int last = kSlots - 1 - fill();   /* the last slot the game may use */
    if (k < last) return;
    const uint32_t in = uint32_t(ctx->gpr[0]);
    if (k > last) {   /* (a slot DES_CHR_TYPES_FILL counts as taken) */
        if (!in) ctx->crf[7] = 4;   /* "greater": taken, the walk goes on */
        return;
    }
    if (!in || !on()) return;
    const uint32_t mgr = uint32_t(ctx->gpr[26]);
    int e = -1, used = 0;
    unsigned moves;
    {
        std::lock_guard<std::mutex> lock(s_mtx);
        own(mgr);
        for (int i = 0; i < kExtra; i++)
            if (!s_x[i]) {
                e = i;
                break;
            }
        if (e < 0) return;   /* (the 64 here are full too: the game's error report, and des_limits' line) */
        s_x[e] = in;
        for (uint32_t t : s_x) used += t != 0;
        if (used > s_most) s_most = used;
        moves = ++s_moves;
    }
    ctx->crf[7] = 2;   /* "equal": free (the game writes the new type over the moved one next) */
    if (moves <= 8 || moves % 50 == 0 || fill()) {   /* (each one with the test knob) */
        char name[16];
        des_chr_types_name(uint32_t(ctx->gpr[28]), name, sizeof name);
        std::fprintf(stderr, "[chrtypes] character type %s: the game's slots are full (%d of them%s), so a type moves "
                     "to slot %d past them (%d in use there)\n", name, last + 1, fill() ? " with DES_CHR_TYPES_FILL" : "",
                     kSlots + e, used);
    }
}

/* func_002BE330, after its walk (r29 the manager): the types here are asked whether their files have loaded. */
void ask_all(ppu_context* ctx)
{
    uint32_t t[kExtra];
    int n = 0;
    {
        std::lock_guard<std::mutex> lock(s_mtx);
        if (s_owner != uint32_t(ctx->gpr[29])) return;
        for (uint32_t x : s_x)
            if (x) t[n++] = x;
    }
    if (!n) return;
    Regs keep(ctx);
    const uint32_t toc = uint32_t(ctx->gpr[2]);
    ctx->lr = DES_AT(0x002BE380u);   /* (an address in the walk: the callee returns to here anyway) */
    for (int i = 0; i < n; i++) call(ctx, DES_AT(kLoadedAsk), toc, t[i]);
}

}  // namespace

/* Instruction hooks (port/insn_hooks.txt), with the US disc's addresses as keys. */
extern "C" void des_chr_types_hook(ppu_context* ctx, uint32_t addr)
{
    switch (addr) {
    case 0x002BE118u:   /* func_002BE008, cmpwi cr7,r0,0: a slot's test (r31 the slot, r26 the manager) */
        at_slot(ctx);
        break;
    case 0x002BE380u:   /* func_002BE330, bne cr7: its walk is over (r29 the manager) */
        if (on()) ask_all(ctx);
        break;
    case 0x002BE4E4u: { /* func_002BE458, cmpwi cr7,r28,0: after its walk (r28 the type) */
        const uint32_t t = uint32_t(ctx->gpr[28]);
        if (!t) return;
        std::lock_guard<std::mutex> lock(s_mtx);
        for (uint32_t& x : s_x)
            if (x == t) x = 0;
        break;
    }
    case 0x002BE430u: { /* func_002BE3A0, bdnz: the new manager's 64 slots are empty (r31 the manager) */
        std::lock_guard<std::mutex> lock(s_mtx);
        own(uint32_t(ctx->gpr[31]), true);
        break;
    }
    default:
        return;
    }
}

/* For des_limits' report line: the most slots past the game's 64 in use at once this run (0: none used). */
extern "C" int des_chr_types_most(void)
{
    std::lock_guard<std::mutex> lock(s_mtx);
    return s_most;
}
