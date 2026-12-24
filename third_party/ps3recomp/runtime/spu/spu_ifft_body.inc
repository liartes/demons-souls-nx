/* spu_ifft_hook.c's body, included twice: with the SPU's float rules (the spu_* helpers) and with plain
 * float arithmetic. IFFT_FN names the copy's functions; FA, FS, FM, FMA, FMS are its float ops. */

/* 0x5230 and its tail 0x4DF8 (stages 2 to 4, 0x4A78, the last stage). */
static void IFFT_FN(ifft_core)(uint8_t* ls)
{
    const uint32_t RE = LD(0x13020)._u32[0], IM = LD(0x13030)._u32[0];

    /* 0x5230: stage 1, quarters 0x400 apart; twiddles at 0x10450 - 0x400 .. + 0x1000 */
    for (uint32_t j = 0; j < 64; j++) {
        const uint32_t t = 0x10450u + 16u * j;
        const u128 w38 = LD(t + 0x800), w22 = LD(t), w36 = LD(t + 0x1000), w34 = LD(t - 0x400),
                   w21 = LD(t + 0x400), w23 = LD(t + 0xC00);
        const uint32_t o6 = j * 16u, o13 = (j + 64u) * 16u, o14 = (j + 128u) * 16u, o15 = (j + 192u) * 16u;
        const u128 r45 = LD(RE + o13), r52 = LD(RE + o14), r46 = LD(RE + o15), r51 = LD(RE + o6);
        const u128 r49 = LD(IM + o13), r50 = LD(IM + o15), r47 = LD(IM + o6), r48 = LD(IM + o14);
        const u128 r20 = FA(r45, r46), r32 = FA(r51, r52), r43 = FS(r51, r52), r44 = FS(r49, r50);
        const u128 r42 = FA(r49, r50), r41 = FA(r47, r48), r39 = FS(r47, r48), r40 = FS(r45, r46);
        const u128 r31 = FS(r32, r20), r37 = FS(r43, r44), r29 = FA(r43, r44), r35 = FS(r41, r42);
        const u128 r4 = FA(r41, r42), r33 = FS(r39, r40);
        const u128 r16 = FM(r31, w38), r30 = FA(r39, r40), r9 = FM(r37, w22), r10 = FM(r29, w36);
        const u128 r17 = FM(r35, w38), r8 = FM(r37, w34);
        ST(IM + o6, r4);
        const u128 r19 = FM(r33, w36);
        const u128 r7 = FMS(r35, w21, r16), r18 = FMS(r30, w34, r9), r5 = FMS(r33, w23, r10);
        const u128 r12 = FA(r32, r20), r11 = FMA(r31, w21, r17), r2 = FMA(r30, w22, r8);
        ST(IM + o13, r7);
        const u128 r3 = FMA(r29, w23, r19);
        ST(IM + o14, r18); ST(IM + o15, r5);
        ST(RE + o6, r12); ST(RE + o13, r11); ST(RE + o14, r2); ST(RE + o15, r3);
    }

    /* 0x4DF8's prologue stores (the link, the back chain): see the caller */

    /* stage 2: 16 x 4, groups 1024 bytes apart, quarters 256; twiddles at 0x11850, 0x100 apart */
    {
        const uint32_t RE2 = LD(0x13020)._u32[0], IM2 = LD(0x13030)._u32[0];
        for (uint32_t j = 0; j < 16; j++) {
            const uint32_t t = 0x11850u + 16u * j;
            const u128 w29 = LD(t), w28 = LD(t + 0x100), w27 = LD(t + 0x200), w26 = LD(t + 0x300),
                       w25 = LD(t + 0x400), w24 = LD(t + 0x500);
            uint32_t r19 = RE2 + j * 16u, r18 = IM2 + j * 16u, r17 = r19 + 256u, r16 = r18 + 256u;
            for (int g = 0; g < 4; g++) {
                const u128 r53 = LD(r19), r55 = LD(r16), r56 = LD(r16 + 0x200), r51 = LD(r17);
                const u128 r54 = LD(r17 + 0x100), r52 = LD(r17 + 0x200), r49 = LD(r18), r50 = LD(r16 + 0x100);
                const u128 r48 = FS(r55, r56), r41 = FA(r55, r56), r47 = FS(r53, r54), r45 = FA(r53, r54);
                const u128 r46 = FA(r51, r52), r43 = FS(r49, r50), r44 = FS(r51, r52), r40 = FA(r49, r50);
                const u128 r32 = FA(r47, r48), r42 = FS(r47, r48), r34 = FS(r45, r46), r7 = FA(r45, r46);
                const u128 r37 = FS(r43, r44), r38 = FS(r40, r41), r35 = FA(r43, r44);
                const u128 r39 = FM(r42, w28), r11 = FM(r34, w26), r13 = FM(r32, w24), r36 = FM(r42, w29);
                const u128 r14 = FM(r38, w26), r15 = FM(r37, w24), r33 = FA(r40, r41);
                const u128 r5 = FMS(r35, w29, r39), r6 = FMS(r38, w27, r11), r8 = FMS(r37, w25, r13);
                const u128 r10 = FMA(r35, w28, r36), r9 = FMA(r34, w27, r14), r12 = FMA(r32, w25, r15);
                ST(r18, r33); ST(r16 + 0x100, r5); r18 += 1024u;
                ST(r16, r6); ST(r16 + 0x200, r8); ST(r19, r7); r16 += 1024u;
                ST(r17, r9); r19 += 1024u; ST(r17 + 0x100, r10); ST(r17 + 0x200, r12); r17 += 1024u;
            }
        }
    }

    /* stage 3: 4 x 16, groups 256 bytes apart, quarters 64; twiddles at 0x11E50, 0x40 apart */
    {
        const uint32_t IM3 = LD(0x13030)._u32[0], RE3 = LD(0x13020)._u32[0];
        for (uint32_t j = 0; j < 4; j++) {
            const uint32_t t = 0x11E50u + 16u * j;
            const u128 w28 = LD(t), w27 = LD(t + 0x40), w26 = LD(t + 0x80), w25 = LD(t + 0xC0),
                       w24 = LD(t + 0x100), w23 = LD(t + 0x140);
            uint32_t r18 = IM3 + j * 16u, r19 = RE3 + j * 16u, r16 = r18 + 64u, r17 = r19 + 64u;
            for (int g = 0; g < 16; g++) {
                const u128 r7 = LD(r19), r10 = LD(r16), r33 = LD(r16 + 0x80), r6 = LD(r17);
                const u128 r5 = LD(r17 + 0x40), r9 = LD(r17 + 0x80), r4 = LD(r18), r8 = LD(r16 + 0x40);
                const u128 r15 = FS(r10, r33), r77 = FA(r10, r33), r2 = FS(r7, r5), r12 = FA(r7, r5);
                const u128 r32 = FA(r6, r9), r79 = FS(r4, r8), r3 = FS(r6, r9), r76 = FA(r4, r8);
                const u128 r58 = FA(r2, r15), r78 = FS(r2, r15), r67 = FS(r12, r32), r62 = FA(r12, r32);
                const u128 r71 = FS(r79, r3), r73 = FS(r76, r77), r69 = FA(r79, r3);
                const u128 r75 = FM(r78, w27), r74 = FM(r67, w25), r72 = FM(r58, w23);
                const u128 r70 = FM(r78, w28), r68 = FM(r73, w25), r59 = FM(r71, w23);
                const u128 r66 = FA(r76, r77), r65 = FMS(r69, w28, r75), r64 = FMS(r73, w26, r74);
                const u128 r63 = FMS(r71, w24, r72), r60 = FMA(r69, w27, r70), r61 = FMA(r67, w26, r68);
                const u128 r57 = FMA(r58, w24, r59);
                ST(r18, r66); r18 += 256u; ST(r16 + 0x40, r65); ST(r16, r64); ST(r16 + 0x80, r63); r16 += 256u;
                ST(r19, r62); r19 += 256u; ST(r17, r61); ST(r17 + 0x40, r60); ST(r17 + 0x80, r57); r17 += 256u;
            }
        }
    }

    /* stage 4: 1 x 64, groups 64 bytes apart, quarters 16; twiddles at 0x11FD0, 0x10 apart */
    {
        const uint32_t IM4 = LD(0x13030)._u32[0], RE4 = LD(0x13020)._u32[0];
        const uint32_t t = 0x11FD0u;
        const u128 w28 = LD(t), w27 = LD(t + 0x10), w26 = LD(t + 0x20), w25 = LD(t + 0x30),
                   w24 = LD(t + 0x40), w23 = LD(t + 0x50);
        uint32_t r19 = RE4, r18 = IM4, r17 = r19 + 16u, r16 = r18 + 16u;
        for (int g = 0; g < 64; g++) {
            const u128 r65 = LD(r19), r67 = LD(r16), r68 = LD(r16 + 0x20), r63 = LD(r17);
            const u128 r66 = LD(r17 + 0x10), r64 = LD(r17 + 0x20), r61 = LD(r18), r62 = LD(r16 + 0x10);
            const u128 r60 = FS(r67, r68), r54 = FA(r67, r68), r59 = FS(r65, r66), r57 = FA(r65, r66);
            const u128 r58 = FA(r63, r64), r56 = FS(r61, r62), r31 = FS(r63, r64), r53 = FA(r61, r62);
            const u128 r37 = FA(r59, r60), r55 = FS(r59, r60), r44 = FS(r57, r58), r39 = FA(r57, r58);
            const u128 r48 = FS(r56, r31), r50 = FS(r53, r54), r46 = FA(r56, r31);
            const u128 r52 = FM(r55, w27), r51 = FM(r44, w25), r49 = FM(r37, w23);
            const u128 r47 = FM(r55, w28), r45 = FM(r50, w25), r38 = FM(r48, w23), r43 = FA(r53, r54);
            const u128 r42 = FMS(r46, w28, r52), r41 = FMS(r50, w26, r51), r40 = FMS(r48, w24, r49);
            const u128 r13 = FMA(r46, w27, r47), r11 = FMA(r44, w26, r45), r36 = FMA(r37, w24, r38);
            ST(r18, r43); ST(r16 + 0x10, r42); r18 += 64u; ST(r16, r41); ST(r16 + 0x20, r40);
            ST(r19, r39); r16 += 64u; ST(r17, r11); r19 += 64u; ST(r17 + 0x10, r13); ST(r17 + 0x20, r36); r17 += 64u;
        }
    }

    /* 0x4A78: the 4x4 transposes of the block pairs listed at 0x12040 (36 pairs of words) */
    {
        const uint32_t IM5 = LD(0x13030)._u32[0], RE5 = LD(0x13020)._u32[0];
        const u128 m33 = LD(0xFFA0), m31 = LD(0xFFB0), m29 = LD(0xFFC0), m28 = LD(0xFFD0);
        for (uint32_t r34 = 0x12040u; r34 != 0x12040u + 288u; r34 += 8u) {
            u128 r34v, r67v;
            r34v._u32[0] = r34; r34v._u32[1] = r34v._u32[2] = r34v._u32[3] = 0;
            r67v._u32[0] = r34 + 4u; r67v._u32[1] = r67v._u32[2] = r67v._u32[3] = 0;
            const uint32_t a = spu_rotqby(LD(r34), r34v)._u32[0] << 4;
            const uint32_t b = spu_rotqby(LD(r34 + 4u), r67v)._u32[0] << 4;
            const uint32_t r45 = IM5 + a, r18 = IM5 + b, r19 = RE5 + b, r11 = RE5 + a;
            const u128 r55 = LD(r45), r63 = LD(r18), r59 = LD(r19);
            const u128 r64 = LD(r18 + 0x800), r61 = LD(r18 + 0x400), r62 = LD(r18 + 0xC00);
            const u128 r60 = LD(r19 + 0x800), r57 = LD(r19 + 0x400), r58 = LD(r19 + 0xC00);
            const u128 r56 = LD(r45 + 0x800), r53 = LD(r45 + 0x400), r54 = LD(r45 + 0xC00);
            const u128 r44 = LD(r11), r24 = LD(r11 + 0x800), r42 = LD(r11 + 0x400), r43 = LD(r11 + 0xC00);
            const u128 r51 = spu_shufb(r63, r64, m33), r52 = spu_shufb(r61, r62, m33);
            const u128 r48 = spu_shufb(r63, r64, m31), r49 = spu_shufb(r61, r62, m31);
            const u128 r40 = spu_shufb(r59, r60, m33), r41 = spu_shufb(r57, r58, m33);
            const u128 r38 = spu_shufb(r59, r60, m31), r15 = spu_shufb(r57, r58, m31);
            const u128 r37 = spu_shufb(r55, r56, m33), r21 = spu_shufb(r53, r54, m33);
            const u128 r50 = spu_shufb(r51, r52, m29), r36 = spu_shufb(r55, r56, m31), r20 = spu_shufb(r53, r54, m31);
            const u128 r47 = spu_shufb(r51, r52, m28), r46 = spu_shufb(r48, r49, m28), r26 = spu_shufb(r48, r49, m29);
            const u128 r17 = spu_shufb(r44, r24, m33), r5 = spu_shufb(r42, r43, m33), r25 = spu_shufb(r40, r41, m29);
            const u128 r8 = spu_shufb(r44, r24, m31), r16 = spu_shufb(r42, r43, m31), r23 = spu_shufb(r40, r41, m28);
            const u128 r22 = spu_shufb(r38, r15, m28), r12 = spu_shufb(r38, r15, m29);
            ST(r45, r50); ST(r45 + 0x800, r47); ST(r45 + 0xC00, r46); ST(r45 + 0x400, r26);
            const u128 r9 = spu_shufb(r37, r21, m29), r14 = spu_shufb(r37, r21, m28);
            const u128 r6 = spu_shufb(r36, r20, m28), r10 = spu_shufb(r36, r20, m29);
            ST(r11, r25); ST(r11 + 0x800, r23); ST(r11 + 0xC00, r22); ST(r11 + 0x400, r12);
            const u128 r3 = spu_shufb(r17, r5, m29), r7 = spu_shufb(r17, r5, m28);
            const u128 r2 = spu_shufb(r8, r16, m28), r13 = spu_shufb(r8, r16, m29);
            ST(r18, r9); ST(r18 + 0x800, r14); ST(r18 + 0xC00, r6); ST(r18 + 0x400, r10);
            ST(r19, r3); ST(r19 + 0x800, r7); ST(r19 + 0xC00, r2); ST(r19 + 0x400, r13);
        }
    }

    /* 0x518C: the last stage, quarters 0x400 apart, no twiddles */
    {
        const uint32_t IM6 = LD(0x13030)._u32[0], RE6 = LD(0x13020)._u32[0];
        for (uint32_t r15 = 0; r15 != 1024u; r15 += 16u) {
            const uint32_t r26 = r15 + IM6, r21 = r15 + RE6;
            const u128 r2 = LD(r26), r78 = LD(r26 + 0x800), r8 = LD(r26 + 0x400), r79 = LD(r26 + 0xC00);
            const u128 r3 = LD(r21), r32 = LD(r21 + 0x800), r12 = LD(r21 + 0x400), r4 = LD(r21 + 0xC00);
            const u128 r76 = FA(r2, r8), r77 = FA(r78, r79), r71 = FS(r2, r8), r25 = FS(r78, r79);
            const u128 r74 = FA(r3, r12), r75 = FA(r32, r4), r72 = FS(r32, r4), r24 = FS(r3, r12);
            const u128 r73 = FA(r76, r77), r69 = FS(r76, r77), r70 = FA(r74, r75), r30 = FS(r74, r75);
            const u128 r29 = FA(r71, r72), r28 = FS(r24, r25);
            ST(r26, r73);
            const u128 r27 = FS(r71, r72), r23 = FA(r24, r25);
            ST(r21, r70); ST(r26 + 0x800, r69); ST(r21 + 0x800, r30); ST(r26 + 0x400, r29);
            ST(r21 + 0x400, r28); ST(r26 + 0xC00, r27); ST(r21 + 0xC00, r23);
        }
    }
}

static int IFFT_FN(ifft_hook)(spu_context* ctx)
{
    if (g_spu_goto_slow || g_yz_lockstep_on || g_pm_flow_ctx || g_spu_trampoline_fn || g_spu_ls_dbg ||
        (ctx->int_enable && (__atomic_load_n(&ctx->event_status, __ATOMIC_RELAXED) & ctx->event_mask)))
        return 0;
    u128* const r = ctx->gpr;
    const uint32_t in = r[3]._u32[0], out = r[4]._u32[0], wk = r[5]._u32[0], ov = r[6]._u32[0];
    const uint32_t sp0 = r[1]._u32[0];
    if (ov == 0xFFFFFFFFu) return 0;
    if ((in | out | wk | ov | sp0) & 15u) return 0;
    if (in > SPU_LS_SIZE - 4112u || out > SPU_LS_SIZE - 2048u || wk > SPU_LS_SIZE - 8192u ||
        ov > SPU_LS_SIZE - 2048u || sp0 < 0x80u || sp0 > SPU_LS_SIZE - 0x20u)
        return 0;
    /* in (with the quadword after it, which 0x58E0's last pass reads), out, the work arrays, the overlap, the two frames, the tables and 0x13020-0x1303F: all apart */
    const uint32_t lo[7] = { in, out, wk, ov, sp0 - 0x80u, 0xFFA0u, 0x13020u };
    const uint32_t hi[7] = { in + 4112u, out + 2048u, wk + 8192u, ov + 2048u, sp0 + 0x20u, 0x12160u, 0x13040u };
    for (int i = 0; i < 7; i++)
        for (int k = i + 1; k < 7; k++)
            if (!ifft_apart(lo[i], hi[i], lo[k], hi[k])) return 0;

    uint8_t* const ls = ctx->ls;
    const u128 r1 = r[1], r3 = r[3], r4 = r[4], r5 = r[5], r6 = r[6], r80 = r[80], r81 = r[81], r0 = r[0];
#ifdef IFFT_ZERO_PATH
    /* SPU_IFFT_ZERO: a silent channel (its spectrum and its overlap all zero) gives zeros: out, the work arrays and
     * the overlap are cleared, and the stores the body makes outside them are made (the frames, 0x13020/0x13030 as
     * the body leaves them: back as the prologue set them). Only the zeros' signs can differ, as mode 2 allows. */
    if (ifft_zero_on() && ifft_is_zero(ls + in, 4112u) && ifft_is_zero(ls + ov, 2048u)) {
        const u128 r1z = spu_ai(r1, -64);
        ST(sp0 - 0x10, r80); ST(sp0 - 0x20, r81); ST(sp0 + 0x10, r0); ST(sp0 - 0x40, r1);
        ST(r1z._u32[0] + 0x10, spu_link(0x59E0)); ST(r1z._u32[0] - 0x20, r1z);
        ST(0x13030, r5); ST(0x13020, spu_a(r5, spu_il(4096)));
        memset(ls + wk, 0, 8192u); memset(ls + out, 0, 2048u); memset(ls + ov, 0, 2048u);
        (void)r3; (void)r4; (void)r6;
        r[1] = r1; r[0] = r0; r[80] = r80; r[81] = r81;
        ctx->steps += 444u;
        ifft_zero_count(1);
        return 1;
    }
    ifft_zero_count(0);
#endif

    /* 0x57F0: the prologue */
    const u128 m19 = LD(0xFFF0), m18 = LD(0x10000);
    const u128 v17 = spu_a(r5, spu_il(4096));
    ST(sp0 - 0x10, r80);
    ST(sp0 - 0x20, r81);
    ST(sp0 + 0x10, r0);
    ST(sp0 - 0x40, r1);
    ST(0x13030, r5);
    const u128 r1a = spu_ai(r1, -64);
    ST(0x13020, v17);
    (void)r4; (void)r6;

    /* 0x583C: the bins' parts to the two arrays */
    {
        const uint32_t p16 = r5._u32[0], p17 = v17._u32[0];
        uint32_t r14 = in;
        for (uint32_t r15 = 0; r15 != 2048u; r15 += 64u) {
            const u128 q28 = LD(r14), q29 = LD(r14 + 0x10), q25 = LD(r14 + 0x20), q12 = LD(r14 + 0x30);
            const u128 q23 = LD(r14 + 0x40), q11 = LD(r14 + 0x50), q21 = LD(r14 + 0x60), q13 = LD(r14 + 0x70);
            r14 += 128u;
            const uint32_t r22 = p16 + r15, r9 = p17 + r15;
            ST(p16 + r15, spu_shufb(q28, q29, m19));
            ST(r22 + 0x10, spu_shufb(q25, q12, m19));
            ST(r22 + 0x20, spu_shufb(q23, q11, m19));
            ST(r22 + 0x30, spu_shufb(q21, q13, m19));
            ST(p17 + r15, spu_shufb(q28, q29, m18));
            ST(r9 + 0x10, spu_shufb(q25, q12, m18));
            ST(r9 + 0x20, spu_shufb(q23, q11, m18));
            ST(r9 + 0x30, spu_shufb(q21, q13, m18));
        }
    }

    /* 0x58E0: the conjugate mirror */
    const uint32_t a18 = LD(0x13030)._u32[0], a17 = LD(0x13020)._u32[0];
    {
        const u128 m25 = LD(0x10010), m23 = LD(0x10020), m22 = LD(0x10030), m21 = LD(0x10040);
        const u128 zero = spu_il(0);
        uint32_t r16 = in;
        for (uint32_t r19 = 4080u; r19 != 2032u; r19 -= 64u) {
            const uint32_t r15 = r19 - 16u, r32 = r19 - 32u, r30 = r19 - 48u;
            const u128 q59 = LD(r16 + 0x10), q58 = LD(r16 + 0x20), q60 = LD(r16), q57 = LD(r16 + 0x30);
            const u128 q56 = LD(r16 + 0x40), q55 = LD(r16 + 0x50), q52 = LD(r16 + 0x60), q53 = LD(r16 + 0x70);
            const u128 q54 = LD(r16 + 0x80);
            r16 += 128u;
            const u128 r50 = spu_shufb(q60, q59, m25), r51 = spu_shufb(q59, q58, m23);
            const u128 r47 = spu_shufb(q58, q57, m25), r48 = spu_shufb(q57, q56, m23);
            const u128 r42 = spu_shufb(q56, q55, m25), r43 = spu_shufb(q55, q52, m23);
            const u128 r39 = spu_shufb(q53, q54, m23), r38 = spu_shufb(q52, q53, m25);
            const u128 r49 = spu_shufb(r50, r51, m21), r46 = spu_shufb(r47, r48, m21), r45 = spu_shufb(r50, r51, m22);
            const u128 r44 = spu_shufb(r42, r43, m21), r41 = spu_shufb(r47, r48, m22);
            const u128 r35 = FS(zero, r49);
            const u128 r40 = spu_shufb(r38, r39, m21);
            const u128 r34 = FS(zero, r46);
            const u128 r37 = spu_shufb(r42, r43, m22);
            const u128 r33 = FS(zero, r44);
            const u128 r36 = spu_shufb(r38, r39, m22);
            ST(a18 + r19, r45); ST(a18 + r15, r41);
            const u128 r31 = FS(zero, r40);
            ST(a18 + r32, r37); ST(a18 + r30, r36);
            ST(a17 + r19, r35); ST(a17 + r15, r34); ST(a17 + r32, r33); ST(a17 + r30, r31);
        }
    }

    /* bin 512 from the last pair; the addresses swapped */
    {
        const u128 r24v = r3;
        const u128 r71 = spu_il(4088);
        const u128 r67 = LD(a18 + 0x800);
        const u128 r62 = spu_ilhu(0x8000);
        const u128 r61 = spu_cwd(r1a, 0);
        const u128 r70 = spu_a(r24v, r71);
        const u128 r69 = LD(r24v._u32[0] + r71._u32[0]);
        const u128 r65 = spu_ai(r70, 4);
        const u128 r68 = spu_rotqby(r69, r70);
        ST(a18 + 0x800, spu_shufb(r68, r67, r61));
        const u128 r64 = LD(r65._u32[0]);
        const u128 r20 = LD(a17 + 0x800);
        const u128 r63 = spu_rotqby(r64, r65);
        ST(a17 + 0x800, spu_shufb(spu_xor(r63, r62), r20, r61));
        const u128 x17 = LD(0x13020), x18 = LD(0x13030);   /* the r17 and r18 of 0x58C0 */
        ST(0x13030, x17);
        ST(0x13020, x18);
    }

    /* 0x5230 / 0x4DF8 */
    {
        const uint32_t sp1 = r1a._u32[0];
        ST(sp1 + 0x10, spu_link(0x59E0));   /* 0x4DF8's prologue: the link of 0x57F0's call */
        ST(sp1 - 0x20, r1a);                /* and the back chain (its r1, all lanes) */
        IFFT_FN(ifft_core)(ls);
    }

    /* 0x59E0: the addresses swapped back; 0x5A10: out = (first half + overlap) / 1024, the overlap kept */
    {
        const u128 x4 = LD(0x13020), x17 = LD(0x13030);
        ST(0x13030, x4);
        ST(0x13020, x17);
        const uint32_t RE = x4._u32[0];
        const u128 r14 = spu_ilhu(0x3A80);
        for (uint32_t r12 = 0; r12 != 2048u; r12 += 64u) {
            const uint32_t r76 = r12 + RE, o = ov + r12, d = out + r12;
            const u128 r6v = LD(r76), r7 = LD(o), r25 = LD(r76 + 0x10), r4v = LD(r76 + 0x20), r22 = LD(r76 + 0x30);
            const u128 r26 = LD(o + 0x10), r23 = LD(o + 0x20);
            const u128 r21 = FA(r6v, r7);
            const u128 r5v = LD(o + 0x30);
            const u128 r3v = FA(r25, r26), r8 = FA(r4v, r23), r9 = FA(r22, r5v);
            ST(d, FM(r21, r14)); ST(d + 0x10, FM(r3v, r14));
            ST(d + 0x20, FM(r8, r14)); ST(d + 0x30, FM(r9, r14));
            const u128 r75 = LD(r76 + 0x800), r74 = LD(r76 + 0x810), r73 = LD(r76 + 0x820), r72 = LD(r76 + 0x830);
            ST(o, r75); ST(o + 0x10, r74); ST(o + 0x20, r73); ST(o + 0x30, r72);
        }
    }

    /* 0x5BF4: the epilogue (r1, r0, r80, r81 back from the stack: as they were) */
    r[1] = spu_ai(r1a, 64);
    r[0] = LD(sp0 + 0x10);
    r[80] = LD(sp0 - 0x10);
    r[81] = LD(sp0 - 0x20);
    ctx->steps += 444u;   /* the region branches the lifted code takes */
    return 1;
}
