/* ---------------------------------------------------------------------------
 * RSX backend callbacks
 * -----------------------------------------------------------------------*/

static int d3d12_init(void* ud, u32 width, u32 height)
{
    (void)ud;
    printf("[D3D12] Backend init(%ux%u)\n", width, height);
    return 0;
}

static void d3d12_shutdown(void* ud)
{
    (void)ud;
    printf("[D3D12] Backend shutdown\n");
}

/* RSX_SHADOW_EVERY=N (default 1, live): a study of the shadow map's cost (2026-12-10). Draws and clears into a
 * 2048x2048 depth-only target (Demon's Souls' shadow map: no colour target) are made only every N-th frame; the other
 * frames leave them out, and the lighting reads the map the last kept frame drew -- drawn with that frame's light
 * matrix, so a moving camera may see the shadows lag. 2 = 15 Hz at 30 i/s; 0 = never (the upper bound of the saving:
 * no shadows at all). The skipped draws are counted ("shadow:" line of the log, every 10 s). */
__attribute__((weak)) unsigned g_rsx_shadow_st[2];   /* left out, kept: one array for every instance of the core */
static int shadow_skip(void)
{
    static int every = -1;
    PS3_KNOB(every, ps3_env_int("RSX_SHADOW_EVERY", 1));
    if (every == 1) return 0;
    const rsx_state* st = s_d3d.current_rsx_state;
    if (!st || st->color_target != 0 || st->surface_clip_w != 2048 || st->surface_clip_h != 2048) return 0;
    if (every > 1 && s_d3d.frame_count % (u32)every == 0) { g_rsx_shadow_st[1]++; return 0; }
    g_rsx_shadow_st[0]++;
    return 1;
}

/* Studies of the post passes (2026-12-11, both off by default), called where shadow_skip is:
 *   RSX_POST_LOG=<s>: the draws of the two flips (an image and its skip frame) after <s> seconds of the backend, run by run (a run =
 *     the draws in a row with the same target and fragment program): target, size, depth, the fragment program's
 *     guest hash (fp_hash_at) and the textures read (unit: offset, size). For tracing which pass reads what.
 *   RSX_SKIP_FP=<hash>[@<w>x<h>][!][?][,...] (hex hash): draws with one of these fragment programs left out (with @: only
 *     into a target of that size; 0 = none). With !, the draw's colour target is cleared to black in its place: for a
 *     pass whose result a later pass still reads (the bloom's last blur, which the tone map adds), so that it reads
 *     nothing rather than a stale image. With ?, the draw is kept while the title says that the screen's edges are
 *     blurred (des_screen_blur_on): for the depth of field's blur, which the aim view uses too.
 *   RSX_SKIP_ALT=<s>: RSX_SKIP_FP's cuts on for <s> seconds, off for <s>, by turns, from the backend's start (each turn
 *     logged, "[post] cuts on/off"): an A/B at the same place in one run, where a walk to a place is not the same twice. */
static void d3d12_clear(void* ud, u32 flags, u32 color, float depth, u8 stencil);
extern unsigned nx_port_flips(void) __attribute__((weak));   /* the port's flips (a skip frame's too) */
extern int des_screen_blur_on(void) __attribute__((weak));
static u32 post_flips(void) { return nx_port_flips ? nx_port_flips() : 0; }
static u32 post_fp_hash(const rsx_state* st)
{
    extern u32 cellGcmResolveLocated(int, u32);
    if (!st->shader_program) return 0;
    const u32 off = cellGcmResolveLocated((st->shader_program & 0x3u) == 1, st->shader_program & ~0x3u);
    if (off == 0xFFFFFFFFu) return 0;
    u32 usz;
    return fp_hash_at(off, &usz);
}
static int post_skip(void)
{
    static int log_s = -2, nskip = -1, alt_s = 0, alt_on = -1;
    static u32 skip[16], skip_wh[16];
    static u8 skip_clear[16], skip_unless[16];
    static u32 log_at = 0xFFFFFFFFu, last_t = 0, last_fp = 0, run = 0;
    static u64 t0;
    const rsx_state* st = s_d3d.current_rsx_state;
    if (log_s == -2) {
        const char* e = getenv("RSX_POST_LOG");
        log_s = e ? atoi(e) : -1;
        t0 = (u64)time(NULL);
        e = getenv("RSX_SKIP_FP");
        nskip = 0;
        while (e && *e && nskip < 16) {
            char* end;
            const unsigned long v = strtoul(e, &end, 16);
            if (end == e) break;
            u32 wh = 0;
            if (*end == '@') {
                const unsigned long w = strtoul(end + 1, &end, 10);
                const unsigned long h = *end == 'x' ? strtoul(end + 1, &end, 10) : 0;
                wh = (u32)(w << 16 | h);
            }
            skip_wh[nskip] = wh;
            skip_clear[nskip] = *end == '!';
            if (*end == '!') end++;
            skip_unless[nskip] = *end == '?';
            if (v) skip[nskip++] = (u32)v;   /* (0 = none: RSX_SKIP_FP=0 turns off a default) */
            while (*end && *end != ',') end++;
            e = *end == ',' ? end + 1 : end;
        }
        if (nskip) printf("[post] RSX_SKIP_FP: %d fragment programs left out\n", nskip);
        e = getenv("RSX_SKIP_ALT");
        alt_s = e ? atoi(e) : 0;
    }
    if (!st || (log_s < 0 && !nskip)) return 0;
    /* The post passes draw with no depth surface; the scene's draws have one, and with no log their program's hash (a
     * memo lookup with a compare of its bytes) is not needed: 2.5 % of a core in the Initiation's tunnel. */
    if (log_s < 0 && st->surface_zeta_offset != 0) return 0;
    const u32 fp = post_fp_hash(st);
    if (log_s >= 0) {
        if (log_at == 0xFFFFFFFFu && (u64)time(NULL) >= t0 + (u64)log_s) {
            log_at = post_flips() + 1;
            printf("[post] flips %u and %u: their draws, run by run (RSX_POST_LOG)\n", log_at, log_at + 1);
        }
        const u32 fl = post_flips();
        if (log_at < 0xFFFFFFFEu && fl >= log_at && fl < log_at + 2) {
            const u32 t = st->surface_color_offset[0];
            if (t == last_t && fp == last_fp) run++;
            else {
                char tex[400];
                int n = 0;
                tex[0] = 0;
                for (int u = 0; u < RSX_MAX_TEXTURES && n < (int)sizeof tex - 40; u++)
                    if (st->textures[u].control0 >> 31)
                        n += snprintf(tex + n, sizeof tex - (size_t)n, " t%d:%08x %ux%u", u, st->textures[u].offset,
                                      st->textures[u].image_rect >> 16, st->textures[u].image_rect & 0xFFFFu);
                printf("[post] run (%u before) target %08x(%u) %ux%u depth %08x fp %08x blend %d mask %08x:%s\n", run,
                       t, st->color_target, st->surface_clip_w, st->surface_clip_h, st->surface_zeta_offset, fp,
                       st->blend_enable, st->color_mask, tex);
                last_t = t; last_fp = fp; run = 1;
            }
        } else if (log_at < 0xFFFFFFFEu && fl >= log_at + 2) {
            printf("[post] (%u in the last run) end\n", run);
            log_at = 0xFFFFFFFEu;   /* done */
        }
    }
    if (alt_s > 0 && nskip) {
        const int on = (int)((((u64)time(NULL) - t0) / (u64)alt_s) & 1u);
        if (on != alt_on) {
            alt_on = on;
            printf("[post] cuts %s (RSX_SKIP_ALT)\n", on ? "on" : "off");
        }
        if (!on) return 0;
    }
    for (int i = 0; i < nskip; i++)
        if (fp == skip[i] && (!skip_wh[i] || skip_wh[i] == (st->surface_clip_w << 16 | st->surface_clip_h))) {
            if (skip_unless[i] && des_screen_blur_on && des_screen_blur_on()) return 0;
            if (skip_clear[i]) d3d12_clear(NULL, 0xF0u, 0u, 1.0f, 0);   /* RGBA, black */
            return 1;
        }
    return 0;
}

static void d3d12_begin_frame(void* ud)
{
    (void)ud;
}

static void d3d12_end_frame(void* ud)
{
    (void)ud;
}

static u32 s_dbg_clears_since_present = 0;   /* CELLMARK_BLINKDBG */
static u32 s_clear_presents = 0;   /* presents issued at clear (frame boundary) */

/* FRAME_BUDGET=1: how much geometry a guest frame actually asks for, versus
 * what the per-frame vertex buffer can hold. A frame that overflows is silently
 * truncated -- the tail of the scene never renders -- which reads as "the object
 * is missing" rather than "the batch is too small". */

static int blink_dbg(void)
{
    static int v = -1;
    PS3_KNOB(v, getenv("CELLMARK_BLINKDBG") ? 1 : 0);
    return v;
}

/* A flip whose batch has no display draw keeps the batch until the composite
 * that ends it arrives (below). A batch that has run out of room never gets
 * it: the full draw table or vertex buffer drops the display copy as well,
 * render_frame (the only place that empties the batch and grows the buffer)
 * never runs again, and the picture stops for good while the game plays on
 * (the symptom of DemonsSoulsRecomp#205). Such a batch is drawn at the flip
 * without a present, as the ticker draws offscreen-only work, so the next
 * frame starts empty. */
static u32 s_nodisp_run;   /* flips in a row with draws but no display draw */
static void flip_without_display(void)
{
    if (!s_d3d.initialized || !s_d3d.draw_count) return;
    { static u32 said = 0;
      if (++s_nodisp_run == 300 && said < 10 && ++said)
          fprintf(stderr, "[D3D12] 300 flips in a row with no display draw (%u draws, %llu of %u vertices)%c",
                  s_d3d.draw_count, (unsigned long long)s_vp_want, s_vp_cap, 10); }
    if (s_d3d.draw_count < MAX_DRAWS && s_vp_want <= s_vp_cap
        && s_d3d.vb_offset + 6 * VERTEX_STRIDE <= MAX_VERTICES * VERTEX_STRIDE) return;
    { static int n = 0;
      if (n < 20 && ++n)
          fprintf(stderr, "[D3D12] a batch with no display draw is full (%u draws, %llu of %u vertices):"
                  " drawn without a present%c", s_d3d.draw_count, (unsigned long long)s_vp_want, s_vp_cap, 10); }
    s_present_this_frame = 0;
    render_frame();
    s_present_this_frame = 1;
}

static void d3d12_present(void* ud, u32 buffer_id)
{
    (void)ud;
    (void)buffer_id;

    if (blink_dbg())
        printf("[PRESENT] draws=%u clears_since_last=%u\n",
               s_d3d.draw_count, s_dbg_clears_since_present);
    s_dbg_clears_since_present = 0;

    /* An accumulated batch with draws but NONE targeting a display buffer is
     * offscreen pass work only (demosaic flips once per effect pass): showing
     * it would strobe the bare backbuffer clear. Keep accumulating -- the
     * composite draw that targets the display presents the whole chain, in
     * order, in one command list. Empty batches still present (boot/idle). */
    int flip_has_display = (s_d3d.draw_count == 0);
    for (u32 _i = 0; _i < s_d3d.draw_count && _i < MAX_DRAWS; _i++)
        if (!s_d3d.draws[_i].is_clear && s_d3d.draws[_i].rt_off == 0) {
            flip_has_display = 1;
            break;
        }

    if (s_d3d.initialized && flip_has_display) {
        s_nodisp_run = 0;
        render_frame();
    }
    else if (!flip_has_display) flip_without_display();
    if (flip_has_display) s_pc_flip_render++; else s_pc_flip_nodisp++;

    /* FPS tracking */
    ULONGLONG now = GetTickCount64();
    if (now - s_d3d.last_fps_time >= 1000) {
        s_d3d.fps = (u32)s_d3d.frame_count; /* rough estimate */
        s_d3d.last_fps_time = now;
        s_d3d.frame_count = 0;
    }
}

static void d3d12_clear_display(const float cc[4]);

/* Guest depth clear value in 0..1 for the current zeta format: Z24S8 keeps
 * depth in the top 24 bits, Z16 in the low 16 (rsx_commands assumes Z24S8). */
static float clear_depth_value(const rsx_state* st, float z24)
{
    if (st && ((st->surface_format >> 5) & 7u) == 1u)
        return (float)(st->zstencil_clear_value & 0xFFFFu) / 65535.0f;
    return z24;
}

static void d3d12_clear(void* ud, u32 flags, u32 color, float depth, u8 stencil)
{
    (void)ud;
    if (shadow_skip()) return;

    /* Convert RSX ARGB u32 to float[4] RGBA */
    float cc[4];
    cc[0] = ((color >> 16) & 0xFF) / 255.0f; /* R */
    cc[1] = ((color >> 8) & 0xFF) / 255.0f;  /* G */
    cc[2] = (color & 0xFF) / 255.0f;          /* B */
    cc[3] = ((color >> 24) & 0xFF) / 255.0f;  /* A */
    /* CLEAR_RGB=r,g,b: override the guest clear colour. Black holes (geometry
     * that never rasterized) and black pixels a shader really wrote look
     * identical against a black clear; this separates them in one run. */
    { static int _cinit = 0; static float _co[3]; static int _con = 0;
      if (!_cinit) { _cinit = 1; const char* e = getenv("CLEAR_RGB");
          if (e && sscanf(e, "%f,%f,%f", &_co[0], &_co[1], &_co[2]) == 3) _con = 1; }
      if (_con) { cc[0] = _co[0]; cc[1] = _co[1]; cc[2] = _co[2]; } }

    u32 rt_w = 0, rt_h = 0, mrt[3] = {0, 0, 0};
    u32 rt = current_rt_off(&rt_w, &rt_h, mrt);

    /* An OFFSCREEN clear is just an ordered op in the current frame's pass
     * chain (demosaic clears each effect pass's surface) -- record it, don't
     * touch the frame boundary. */
    if (rt != 0) {
        if (draw_room()) {
            D3D12DrawRecord* dr = &s_d3d.draws[s_d3d.draw_count++];
            memset(dr, 0, sizeof(*dr));
            dr->is_vp = 1; dr->is_clear = 1; dr->tex_slot = -1;
            dr->rt_off = rt; memcpy(dr->rt_mrt, mrt, sizeof(mrt));
            dr->rt_w = rt_w; dr->rt_h = rt_h;
            dr->rt_fmt = s_d3d.current_rsx_state ? s_d3d.current_rsx_state->surface_format : 0;
            rt_pitch_record(dr);
            memcpy(dr->cc, cc, sizeof(cc));
            dr->clr_flags = flags;
            dr->clr_z = clear_depth_value(s_d3d.current_rsx_state, depth);
            dr->clr_s = stencil;
        }
        return;
    }

    d3d12_clear_display(cc);
    /* The display path above may close the frame; a Z/S clear belongs to
     * whatever frame follows it, so it is recorded after. */
    if ((flags & 3u) && draw_room()) {
        D3D12DrawRecord* dr = &s_d3d.draws[s_d3d.draw_count++];
        memset(dr, 0, sizeof(*dr));
        dr->is_vp = 1; dr->is_clear = 1; dr->tex_slot = -1;
        rt_pitch_record(dr);
        dr->clr_flags = flags & 3u;
        dr->clr_z = clear_depth_value(s_d3d.current_rsx_state, depth);
        dr->clr_s = stencil;
    }
}

/* Frames end at the title's flips once the command stream carries them
 * (cellGcmSys calls d3d12_fifo_flip when the walker reaches one), which is
 * where the RSX ends a frame. Until then -- and for a title that flips
 * outside the stream, or with RSX_PRESENT_AT_FLIP=0 -- display clears are
 * the boundary, with the heuristics in d3d12_clear_display. Those depended
 * on when the PPU's immediate flip landed relative to the walker: whenever
 * Demon's Souls hitched, a frame went out without its post chain and HUD. */
static int s_fifo_flip_present;
static u32 s_fifo_flip_req;   /* cellGcm_flip_request_count() at the last flip in the stream */
static int s_flips_outside;   /* display clears present: the flips are outside the stream */

static int present_at_flip_on(void)
{
    static int v = -1;
    PS3_KNOB(v, ps3_env_int("RSX_PRESENT_AT_FLIP", 1));
    return v;
}

static void d3d12_fifo_flip(void)
{
    if (!present_at_flip_on() || !s_d3d.initialized) { s_fifo_flip_present = 0; return; }
    s_fifo_flip_present = 1;
    { extern unsigned cellGcm_flip_request_count(void); s_fifo_flip_req = cellGcm_flip_request_count(); }
    if (s_flips_outside) {
        s_flips_outside = 0;
        static int n = 0;
        if (n < 10 && ++n) fprintf(stderr, "[D3D12] flips are in the command stream again%c", 10);
    }
    /* Same display gate as the other presents: offscreen pass work alone
     * keeps accumulating until its composite arrives, unless the batch is
     * full (flip_without_display). */
    int has_display = 0;
    for (u32 i = 0; i < s_d3d.draw_count && i < MAX_DRAWS; i++)
        if (!s_d3d.draws[i].is_clear && s_d3d.draws[i].rt_off == 0) { has_display = 1; break; }
    if (!has_display) { s_pc_flip_nodisp++; flip_without_display(); return; }
    if (blink_dbg())
        printf("[FLIP] presenting %u draws at the title's flip%c", s_d3d.draw_count, 10);
    s_nodisp_run = 0;
#ifdef __SWITCH__
    { extern void nx_port_present(unsigned draws); nx_port_present(s_d3d.draw_count); }
#endif
    s_rf_at_flip = 1;
    render_frame();
    s_rf_at_flip = 0;
    s_pc_flip_render++;
    s_clear_presents++;   /* framed presents are on: the ticker stays out */
    { extern void cellGcm_rcap_cut(void); cellGcm_rcap_cut(); }
    s_dbg_clears_since_present = 0;
    s_d3d.draw_count   = 0;
    s_d3d.vb_offset    = 0;
    s_d3d.vp_vb_offset = 0;
}

static void d3d12_clear_display(const float cc[4])
{
    memcpy(s_d3d.clear_color, cc, 4 * sizeof(float));
    /* The flip ends the frame, while the title's flips are in the command
     * stream. A flip made outside it (an immediate cellGcmSetFlipCommand, or
     * one with no room in the buffer) never reaches d3d12_fifo_flip, and with
     * only those nothing would present again: the picture would stop while
     * the game plays on. From three such flips in a row, display clears end
     * the frame again, until a flip in the stream arrives. */
    if (s_fifo_flip_present && present_at_flip_on()) {
        extern unsigned cellGcm_flip_request_count(void);
        if (cellGcm_flip_request_count() - s_fifo_flip_req < 3) return;
        if (!s_flips_outside) {
            s_flips_outside = 1;
            static int n = 0;
            if (n < 10 && ++n)
                fprintf(stderr, "[D3D12] %u flips outside the command stream since the last one in it:"
                        " presenting at display clears%c", cellGcm_flip_request_count() - s_fifo_flip_req, 10);
        }
    }

    /* A DISPLAY clear marks the start of a new visible frame. If a completed
     * frame is still accumulated (the drain gulped across a frame boundary --
     * guaranteed at the FIFO ring wrap, where rest-of-frame-N + clear-N+1
     * arrive in one batch), PRESENT it now instead of discarding it. Only a
     * batch that actually contains DISPLAY draws is a completed frame: a
     * batch of offscreen pass work (render-to-texture) must keep accumulating
     * until its composite draw arrives, or the screen strobes intermediates. */
    int have_display_draws = 0;
    for (u32 i = 0; i < s_d3d.draw_count && i < MAX_DRAWS; i++)
        if (!s_d3d.draws[i].is_clear && s_d3d.draws[i].rt_off == 0) {
            have_display_draws = 1;
            break;
        }
    if (!have_display_draws) {
        s_pc_clear_nodisp++;
        return;   /* keep accumulating the in-progress frame */
    }

    /* A title that DOUBLE-BUFFERS the display (DeferredShading clears both
     * 0x0 and 0x440000 per frame, plus a HUD pass) issues several display
     * clears per real frame -- treating each as a boundary presented the
     * 1-2-draw intermediates, strobing black between the full 146-draw
     * frames. Anchor the boundary to the FLIP instead: only present once a
     * cellGcmSetFlip has landed since the last present. Titles that flip once
     * per frame (wave/cellmark/gcmcube) are unaffected -- their single
     * display clear still follows their single flip. Fall back to the old
     * clear-only heuristic for titles that never flip (fc stays 0). */
    static u32 s_frame_draws_max = 0;   /* running max frame size (typical full frame) */
    if (s_d3d.draw_count > s_frame_draws_max) s_frame_draws_max = s_d3d.draw_count;
    {
        extern unsigned cellGcm_flip_request_count(void);
        static unsigned s_last_present_flip = 0;
        unsigned fc = cellGcm_flip_request_count();
        if (fc != 0) {
            if (fc == s_last_present_flip) {
                s_pc_clear_sameflip++;
                return;   /* no flip since last present -> not a real boundary */
            }
            /* A double-buffered title issues several display clears per flip
             * (DeferredShading: clear back-buffer, HUD pass, ...). They can
             * arrive in either order, so a small batch here may be an
             * intermediate that precedes the full frame's clear. Don't present
             * (or consume the flip) until the batch is a substantial fraction
             * of a full frame -- keep accumulating so the complete frame lands
             * in one present. Gauged against the running MAX frame size (not
             * the last, which a leaked tiny batch would poison), so it
             * self-scales per title with no fixed threshold. */
            /* A max that is stale: no present for RSX_STALE_FLIPS flips
             * (default 4; 0 = never) means the scene got lighter, not that
             * these are intermediates -- a full frame arrives at least every
             * other flip where the rule above is needed (the Demon's Souls
             * level). Start over from this batch. Without it the whole-run
             * max made every frame of a light scene "small": movie frames of
             * 5-10 draws after 1,700-draw loading or level frames were merged
             * two to a present (15 fps) or hardly presented at all (1 fps). */
            if (s_frame_draws_max > 16 && s_d3d.draw_count < s_frame_draws_max / 4) {
                static int stale = -1;
                PS3_KNOB(stale, ps3_env_int("RSX_STALE_FLIPS", 4));
                if (stale <= 0 || fc - s_last_present_flip < (unsigned)stale) {
                    s_pc_clear_small++;
                    return;   /* intermediate: keep accumulating, flip stays pending */
                }
                s_frame_draws_max = s_d3d.draw_count;
            }
            /* The other face of a stale max: every present merges two or more
             * flips and is still light (under half the max) -- a 5-draw movie
             * frame is "small" against a max of 30, two of them are not, so
             * the movie ran at 15 fps. Three such presents in a row halve the
             * max. A full level frame is never under half, so the level is
             * untouched. */
            { static int light_merges;
              if (fc - s_last_present_flip >= 2 && s_d3d.draw_count * 2 < s_frame_draws_max) {
                  if (++light_merges >= 3) { s_frame_draws_max /= 2; light_merges = 0; }
              } else light_merges = 0; }
            s_last_present_flip = fc;
        }
    }

    /* RSX_ACCUM_FRAME=1: never present at a clear boundary, so every draw in a
     * guest frame accumulates into one image. A title that clears several times
     * per frame (render-to-texture passes) otherwise gets presented mid-scene,
     * and each captured frame holds only a slice of the geometry -- the floor in
     * one, a wall in the next -- which makes a single model impossible to see. */
    { static int accum = -1;
      PS3_KNOB(accum, ps3_env_int("RSX_ACCUM_FRAME", 0));
      if (accum) return; }
    if (s_d3d.initialized) {
        if (blink_dbg())
            printf("[CLEAR] presenting %u accumulated draws at frame boundary\n",
                   s_d3d.draw_count);
        render_frame();
        s_clear_presents++;
        { extern void cellGcm_rcap_cut(void); cellGcm_rcap_cut(); }   /* frame capture boundary */
    }
    s_dbg_clears_since_present++;
    s_d3d.draw_count   = 0;
    s_d3d.vb_offset    = 0;
    s_d3d.vp_vb_offset = 0;
}

static void d3d12_set_render_target(void* ud, const rsx_state* state)
{
    (void)ud;
    s_d3d.current_rsx_state = state;
    /* Log only the first few; set_render_target is called every frame and
     * floods the log otherwise. */
    static int s_count = 0;
    if (s_count < 5) {
        printf("[D3D12] set_render_target(%ux%u)\n",
               state->surface_clip_w, state->surface_clip_h);
        s_count++;
    }
}

static void d3d12_set_viewport(void* ud, const rsx_state* state)
{
    (void)ud;
    /* TODO: update D3D12 viewport from RSX state */
    (void)state;
}

