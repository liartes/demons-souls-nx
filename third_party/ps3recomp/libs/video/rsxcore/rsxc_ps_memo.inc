/* A draw's pixel shader without its program's text, on a backend that knows its compiled shaders by what a text is made
 * of (RC_BE_PS_MEMO: rc_be_ps_known, rc_be_ps_learn in the instance file, before the core). vp_get_fp_pso made the text
 * of every new program, 1 to 3 ms on a console, to find a shader that was in the cache already.
 *
 * ps_known: the shader, or none: the text is then made as ever, and ps_learn tells the backend what came of it. A draw with
 * the sprite-edge clamp in its vertex shader (step V5) gets that shader in *vsb and key->vs4 too, as the text's way does. */
#ifdef RC_BE_PS_MEMO
static gpu_shader ps_known(const u8* ucode, int exp32, u32 cube_mask, u32 d2c_mask, int no_alpha, u32 uvclamp, u32 hdrv,
                           int vs_idx, gpu_shader* vsb, VPFPEntry* key)
{
    const gpu_shader none = {0};
    if (hdrv || s_gm_on || (uvclamp && !s_uvc_vs)) return none;
    const gpu_shader v4 = uvclamp ? uvc_vs4(vs_idx) : none;
    const int clamp = uvclamp && GPU_VALID(v4);
    gpu_sc_blob b;
    if (!rc_be_ps_known(rsxc_ps_text_id(ucode, RSX_FP_MAX_BYTES, exp32, cube_mask, d2c_mask, no_alpha, clamp), &b)) return none;
    const gpu_shader ps = sc_shader_from(GPU_SC_PS, &b);
    if (clamp && GPU_VALID(ps)) { *vsb = v4; key->vs4 = 1; }
    return ps;
}
static void ps_learn(const u8* ucode, int exp32, u32 cube_mask, u32 d2c_mask, int no_alpha, int clamp, u32 hdrv,
                     const char* hlsl)
{
    if (hdrv || rsxc_fp_baked()) return;   /* (its constants are in the text: another draw's are others) */
    rc_be_ps_learn(rsxc_ps_text_id(ucode, RSX_FP_MAX_BYTES, exp32, cube_mask, d2c_mask, no_alpha, clamp), hlsl);
}
#else
#define ps_known(ucode, exp32, cube, d2c, no_alpha, uvclamp, hdrv, vs_idx, vsb, key) ((gpu_shader){0})
#define ps_learn(ucode, exp32, cube, d2c, no_alpha, clamp, hdrv, hlsl) ((void)0)
#endif
