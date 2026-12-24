/*
 * ps3recomp - SET_TRANSFORM_CONSTANT window test
 *
 * NV4097_SET_TRANSFORM_CONSTANT is a 32-dword window, 0x1F00..0x1F7C (eight
 * vec4s starting at TRANSFORM_CONSTANT_LOAD). The methods after it are
 * registers, not more constants: 0x1FD8 INVALIDATE_L2, 0x1FF0
 * VERTEX_ATTRIB_INPUT_MASK, 0x1FF8 TRANSFORM_BRANCH_BITS. Taking the window as
 * 64 dwords made each of those overwrite a constant c(load+8..15).
 *
 * Build (standalone):
 *   cc -std=c11 -I include -I libs/video libs/video/tests/test_rsx_transform_constants.c \
 *      libs/video/rsx_commands.c -o /tmp/test_rsx_transform_constants
 */
#include "rsx_commands.h"

#include <stdio.h>
#include <string.h>

/* rsx_commands.c reaches the guest VM (semaphore labels), the boot
 * milestone log and the trace-mark hook; nothing here uses them, so stubs
 * are enough to link. */
uint32_t ppu_hle_inject_base;
void vm_write32(uint32_t addr, uint32_t value) { (void)addr; (void)value; }
void ps3_ms(const char* key) { (void)key; }
void (*volatile g_rsx_trace_mark)(const char* name, uint32_t a, uint32_t b) = 0;

static int g_fail;

static void check(int ok, const char* what)
{
    printf("[%s] %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) g_fail = 1;
}

static u32 fbits(float f)
{
    u32 b;
    memcpy(&b, &f, 4);
    return b;
}

/* rsx_process_method_run against rsx_process_method, a word at a time: random runs of program words and of constants,
 * whole and cut anywhere, many of them of what is there already; the state after each must be the same. */
extern u32 g_rsx_vp_ucode_ver;
static u32 rnd(void)
{
    static u32 s = 2463534242u;
    s ^= s << 13; s ^= s >> 17; s ^= s << 5;
    return s;
}
static void runs(int cases)
{
    static rsx_state a, b;
    static u8 src[80 * 4 + 1];
    rsx_state_init(&a); rsx_state_init(&b);
    int bad = 0;
    u32 took = 0, blocks = 0;
    for (int k = 0; k < cases && !bad; k++) {
        const int prog = rnd() & 1;
        u32 method, count = 1 + rnd() % 40;
        if (prog) {
            method = NV4097_SET_TRANSFORM_PROGRAM + 4 * (rnd() & 3 ? 0 : rnd() % 32);
            if (!(rnd() & 7)) a.vp_ucode_write = b.vp_ucode_write = 4 * (rnd() % (sizeof a.vp_ucode / 4 + 1));
            else if (!(rnd() & 3)) a.vp_ucode_write = b.vp_ucode_write = 16 * (rnd() % 64);
        } else {
            method = rnd() & 1 ? NV4097_SET_TRANSFORM_CONSTANT_LOAD : NV4097_SET_TRANSFORM_CONSTANT + 4 * (rnd() & 3 ? 0 : rnd() % 32);
            if (!(rnd() & 7)) a.vertex_constants_dirty = b.vertex_constants_dirty = 0;   /* as the backend does */
        }
        u8* const w = src + (rnd() & 1);   /* (any alignment) */
        const u32 kind = rnd() & 3;        /* what is there already, all but a word, or new */
        for (u32 i = 0; i < count; i++) {
            u32 v = rnd();
            if (method == NV4097_SET_TRANSFORM_CONSTANT_LOAD && !i) v = rnd() & 15 ? rnd() % 520 : 0xFFFFFFF8u + (v & 15);
            else if (kind && !(kind == 1 && rnd() % 9 == 0)) {
                if (prog) { const u32 at = a.vp_ucode_write + 4 * i; if (at + 4 <= sizeof a.vp_ucode) memcpy(&v, a.vp_ucode + at, 4); }
                else {
                    const u32 m = method + 4 * i, ro = (m - NV4097_SET_TRANSFORM_CONSTANT) / 4;
                    const u32 load = method == NV4097_SET_TRANSFORM_CONSTANT_LOAD ?
                        (u32)w[0] << 24 | (u32)w[1] << 16 | (u32)w[2] << 8 | w[3] : a.transform_constant_load;
                    if (load + (ro >> 2) < RSX_MAX_VERTEX_CONSTANTS) memcpy(&v, &a.vertex_constants[load + (ro >> 2)][ro & 3], 4);
                }
            }
            w[4 * i] = (u8)(v >> 24); w[4 * i + 1] = (u8)(v >> 16); w[4 * i + 2] = (u8)(v >> 8); w[4 * i + 3] = (u8)v;
        }
        const u32 v0 = g_rsx_vp_ucode_ver;
        const u32 n = rsx_process_method_run(&a, method, w, count);
        const u32 va = g_rsx_vp_ucode_ver - v0;
        for (u32 i = 0; i < n; i++)
            rsx_process_method(&b, method + 4 * i, (u32)w[4 * i] << 24 | (u32)w[4 * i + 1] << 16 | (u32)w[4 * i + 2] << 8 | w[4 * i + 3]);
        const u32 vb = g_rsx_vp_ucode_ver - v0 - va;
        took += n; blocks++;
        if (memcmp(&a, &b, sizeof a) || !va != !vb) {   /* (the program's version: moved or not) */
            printf("case %d: method 0x%X, %u words of %u, kind %u, version +%u and +%u\n", k, method, n, count, kind, va, vb);
            bad = 1;
        }
    }
    printf("%u runs, %u words\n", blocks, took);
    check(!bad, "a run leaves the state its words leave one by one");
}

int main(void)
{
    runs(200000);
    rsx_state st;
    rsx_state_init(&st);

    const float k269 = 3.5f, k271 = -7.25f, w263 = 42.0f;

    rsx_process_method(&st, NV4097_SET_TRANSFORM_CONSTANT_LOAD, 269);
    rsx_process_method(&st, NV4097_SET_TRANSFORM_CONSTANT + 2 * 4, fbits(k269));   /* c269.z */
    rsx_process_method(&st, NV4097_SET_TRANSFORM_CONSTANT_LOAD, 271);
    rsx_process_method(&st, NV4097_SET_TRANSFORM_CONSTANT + 0 * 4, fbits(k271));   /* c271.x */
    check(st.vertex_constants[269][2] == k269 && st.vertex_constants[271][0] == k271,
          "constants seeded through the 0x1F00 window");

    /* load = 256: the old 64-dword window put 0x1FD8 on c269.z and 0x1FF0 on c271.x */
    rsx_process_method(&st, NV4097_SET_TRANSFORM_CONSTANT_LOAD, 256);
    check(rsx_process_method(&st, NV4097_INVALIDATE_L2, 0x12345678u) == 0,
          "INVALIDATE_L2 (0x1FD8) accepted");
    check(rsx_process_method(&st, NV4097_SET_VERTEX_ATTRIB_INPUT_MASK, 0x0000FFFFu) == 0,
          "VERTEX_ATTRIB_INPUT_MASK (0x1FF0) accepted");
    check(st.vertex_constants[269][2] == k269, "0x1FD8 with load=256 leaves c269.z alone");
    check(st.vertex_constants[271][0] == k271, "0x1FF0 with load=256 leaves c271.x alone");
    check(st.vertex_attrib_input_mask == 0x0000FFFFu, "0x1FF0 lands in vertex_attrib_input_mask");

    rsx_process_method(&st, 0x00001FC0u, 0x3u);
    rsx_process_method(&st, NV4097_SET_TRANSFORM_BRANCH_BITS, 0x81u);
    check(st.frequency_divider_op == 0x3u && st.transform_branch_bits == 0x81u,
          "0x1FC0/0x1FF8 land in their registers");

    rsx_process_method(&st, NV4097_SET_TRANSFORM_CONSTANT + 31 * 4, fbits(w263));  /* 0x1F7C */
    check(st.vertex_constants[263][3] == w263, "0x1F7C (last dword) still writes c263.w");

    printf("%s\n", g_fail ? "test_rsx_transform_constants: FAIL" : "test_rsx_transform_constants: PASS");
    return g_fail;
}
