/* -------------------------------------------------------------------------
 * Occlusion queries (NV4097 ZPASS pixel counts)
 *
 * A title counts the samples an object would cover -- the sun's probe quad,
 * say -- between CLEAR_REPORT_VALUE and GET_REPORT, with
 * SET_ZPASS_PIXEL_COUNT_ENABLE on, and reads the count back with
 * cellGcmGetReport. Answering "visible" every time drew Demon's Souls's sun
 * flare through walls. Each draw made while counting is on gets a D3D12
 * occlusion query; once the GPU has finished the frame the counts are summed
 * between the clear and the report, in stream order, and stored in the report.
 * The answer lands a frame later than on hardware, which a flare fading in
 * and out does not notice.
 *
 * Events are recorded with the record index they precede (draw_count at the
 * time), and draws are matched by cb_slot, their record index, so the debug
 * passes that reorder records do not move a query. RSX_ZPASS=0 goes back to
 * reporting "visible" (read at init).
 * -----------------------------------------------------------------------*/
extern void (*g_rsx_report_hook)(u32 method, u32 data);
#define ZQ_MAX     2048   /* counted draws per batch (256 are enough but for RSX_DRAW_CENSUS=2) */
#define ZQ_EV_MAX  256    /* report events per batch */
enum { ZQ_OFF = 0, ZQ_ON = 1, ZQ_CLEAR = 2, ZQ_REPORT = 3 };
/* The query pool and its readback buffer are the GPU layer's (step C5b), kept
 * for the device's life, and bound by their handles (step C7). s_zq_made:
 * both are made (step C8a: in place of the native pointers' test). */
static gpu_query_pool   s_zq_pool;
static gpu_buffer       s_zq_rb_buf;
static int              s_zq_made;
static int  s_zq_on;                       /* counting enabled, as of the stream */
static int  s_zq_on_start;                 /* ... when the current batch began */
typedef struct { u32 at, kind, idx; } RcZqEv;
static RcZqEv s_zq_ev[ZQ_EV_MAX];
static int  s_zq_nev;
static u32  s_zq_rec[ZQ_MAX];              /* cb_slot of each query issued */
static float s_zq_area[ZQ_MAX];            /* its target's host/guest pixel ratio (RSX_SCALE) */
static int  s_zq_n;                        /* queries issued this batch */
static u8   s_zq_census[ZQ_MAX];           /* RSX_DRAW_CENSUS=2: 1 + the draw's pass when the title did not ask for it */
static u32  s_zq_cen[4][5], s_zq_cen_n;    /* by pass: draws, with no sample, 1 to 16, 17 to 64, 65 to 256; batches */
static u8   s_zq_what[ZQ_MAX];             /* what g_rsx_census_what said of the draw's mesh */
static u32  s_zq_by[4][4][2];              /* by pass and that: draws with no sample, with some */
static u32  s_zq_at[ZQ_MAX];               /* the offset of the draw's vertices */
static u32  s_zq_zeta[ZQ_MAX];             /* its depth surface */
static u8   s_zq_depth[ZQ_MAX];            /* its depth state (rsx_depth_key) */
/* Opaque draws by what was said and whether they showed samples: their place among the batch's opaque draws (0 the first,
 * 1 the last), and how many were on another depth surface than most, or did not write depth. A draw judged hidden that
 * shows samples because what hides it is drawn after it stands early. */
static double s_zq_place[4][2];
static u32  s_zq_placen[4][2], s_zq_other[4][2], s_zq_nowrite[4][2];
extern int (*g_rsx_census_what)(const float (*constants)[4], u32 vdata);
/* DES_CULL_CHECK: told of each opaque draw judged hidden that showed samples (its vertices' offset, how many). */
extern void (*g_rsx_census_wrong)(u32 vdata, u64 samples);
static int zq_cap(void)    /* what a batch may count: 256 without the census, as before it */
{
    static int cap = 0;
    if (!cap) cap = ps3_env_int("RSX_DRAW_CENSUS", 0) >= 2 ? ZQ_MAX : 256;
    return cap;
}
static int  s_draw_census;                 /* draw_census, rsxc_frame.inc */

/* RSX_PROBE="x0,y0,x1,y1" (debug; with RSX_DRAW_CENSUS=2 and RSX_RF_THREAD=0): the opaque and blended draws on a target of
 * the guest's size are cut to that rectangle (guest pixels: the picture is black elsewhere), so each one's count is what it
 * drew there. Picture by picture, the draws that drew there and did not the picture before, or the other way:
 * "[probe] came/went <vertices> (<indices>) pass <p>: <samples>". What flickers in the rectangle is among them. */
static int  s_probe_on = -1;
static u32  s_probe_z;   /* RSX_PROBE_Z=<hex>: the draws on that depth surface too, whatever their pass */
static int  s_probe[4];
static u32  s_zq_cnt[ZQ_MAX];              /* the draw's indices (or vertices) */
static u32  s_zq_seq[ZQ_MAX];              /* its place among the batch's draws */
/* What the GPU was given for it: vertex program, constant bank and a hash of it, fetch kind, descriptor, a hash of the
 * descriptor's records and of the indices it reads, its first index. */
static u32  s_zq_vs[ZQ_MAX], s_zq_bank[ZQ_MAX], s_zq_bh[ZQ_MAX], s_zq_fetch[ZQ_MAX], s_zq_fdesc[ZQ_MAX], s_zq_rh[ZQ_MAX],
            s_zq_ih[ZQ_MAX], s_zq_ib[ZQ_MAX];
/* RSX_PROBE: the vertex spans each record's ranges copied (the first two ranges, each attribute): where in vf_buf, from
 * where in guest memory, how long; compared again when the record is drawn (s_zq_vbad: the spans that differ). */
#define PROBE_RECS 8192u
typedef struct { u32 ring, ga, len; } ProbeSpan;
static ProbeSpan (*s_pvt)[2][16];
static u8 s_pvt_n[PROBE_RECS][2];
static ProbeSpan s_pv[16];
static u32 s_pv_n;
static u32 s_zq_vbad[ZQ_MAX], s_zq_vfirst[ZQ_MAX];
static u8  s_zq_cbok[ZQ_MAX];   /* 1: its bank holds the constants it was recorded with, 0: not, 2: not known */
/* RSX_PROBE_AT=<hex>: that model's banks (its first 4 draws a frame), the rows that moved since the frame before. */
static u32 s_pat = ~0u;
static float (*s_pat_rows)[4][RSX_MAX_VERTEX_CONSTANTS][4];   /* [2 frames][4 draws] */
static u64 s_pat_frame[2][4];
static u32 s_pat_k, s_pat_told;
static u64 s_pat_cur = ~0ull;
/* The RSX_PROBE_AT draws' vertex bytes as the shader fetches them (rsx_vp_decompiler.c, vf_fetch: each attribute at
 * d.x + vid * d.y in the chunk bound at t20), a hash each, told when it is not the frame before's. */
static u64 s_paf_h[2][4][16];
static u64 s_paf_frame[2][4];
static u32 s_paf_k, s_paf_told;
static u64 s_paf_cur = ~0ull;
static void probe_at_fetch(const D3D12DrawRecord* dr, u32 par)
{
    const u64 f = s_d3d.frame_count;
    if (s_paf_cur != f) { s_paf_cur = f; s_paf_k = 0; }
    const u32 k = s_paf_k++;
    if (k >= 4) return;
    const int now = (int)(f & 1), was = !now;
    const u32 vf_lo = dr->fdesc >> s_vf_shift << s_vf_shift;
    const u8* base = rc_arena_ptr_par(&s_vf, vf_lo, par);
    const u32* rec = (const u32*)(base + (dr->fdesc - vf_lo));
    const u32* ix = (const u32*)s_d3d.vp_ib_mapped + (u64)par * s_vp_icap + dr->ib_first;
    u32 vlo = ~0u, vhi = 0, amax = 0, restarts = 0;
    for (u32 i = 0; i < dr->index_count; i++) {
        const u32 v = ix[i];
        if (v >= 0xFFFF0000u) { restarts++; continue; }
        if (v < vlo) vlo = v;
        if (v > vhi) vhi = v;
    }
    int moved = 0;
    for (u32 a = 0; a < 16; a++) {
        const u32 x = rec[a * 8], y = rec[a * 8 + 1], z = rec[a * 8 + 2], w = rec[a * 8 + 3];
        const u32 type = z & 15u, n = (z >> 4) & 7u, dv = (z >> 8) & 3u;
        u64 h = 1469598103934665603ull;
        if (type && n) {
            const u32 sz = type == 2u ? 4u : (type == 1u || type == 3u || type == 5u) ? 2u : 1u;
            for (u32 i = 0; i < dr->index_count; i++) {
                const u32 v = ix[i];
                if (v >= 0xFFFF0000u) continue;
                const u32 ei = dv == 1u && w ? v / w : dv == 2u && w ? v % w : v;
                const u32 ad = x + ei * y;
                if (ad + n * sz > amax) amax = ad + n * sz;
                if ((u64)ad + n * sz > s_vf_cap) { h ^= 0xBADull; continue; }
                for (u32 b = 0; b < n * sz; b++) h = (h ^ base[ad + b]) * 1099511628211ull;
            }
        }
        s_paf_h[now][k][a] = h;
        if (s_paf_frame[was][k] + 1 == f && s_paf_h[was][k][a] != h) moved |= 1 << a;
    }
    s_paf_frame[now][k] = f;
    if (s_paf_told < 400 && (moved || s_paf_told < 8)) {
        s_paf_told++;
        fprintf(stderr, "[probe] fetch frame %llu #%u (%u): vids %u-%u, %u restarts, last byte %u of %u, desc %08X, attributes "
                "changed %04X%c", (unsigned long long)f, k, dr->index_count, vlo, vhi, restarts, amax, (u32)s_vf_cap, dr->fdesc,
                moved, 10);
    }
}
/* The RSX_PROBE_AT draws' state (fragment program, tests, pipeline, viewport, textures), told when it is not the frame
 * before's. */
typedef struct { u32 v[24]; } ProbeState;
static ProbeState s_pas[2][4];
static u64 s_pas_frame[2][4];
static u32 s_pas_k, s_pas_told;
static u64 s_pas_cur = ~0ull;
static void probe_at_state(const D3D12DrawRecord* dr, u32 zq, u32 par)
{
    static const char* name[24] = {"fp", "exp32", "alpha", "cull", "cmask", "blend", "blendkey", "depth", "pso", "psoser",
                                   "vpx", "vpy", "vpw", "vph", "rt", "zeta", "tex0", "tex1", "tex2", "tex3", "fpcb", "ctgt",
                                   "fmt", "uvc"};
    const u64 f = s_d3d.frame_count;
    if (s_pas_cur != f) { s_pas_cur = f; s_pas_k = 0; }
    const u32 k = s_pas_k++;
    if (k >= 4) return;
    const int now = (int)(f & 1), was = !now;
    ProbeState* p = &s_pas[now][k];
    const u32 v[24] = {dr->fp_addr, (u32)dr->fp_exp32, dr->alpha_ctl, dr->cull, dr->cmask, (u32)dr->blend, dr->blend_key,
                       dr->depth, (u32)dr->pso.v, dr->pso_serial, dr->vp_x, dr->vp_y, dr->vp_w, dr->vp_h, dr->rt_off, dr->zeta,
                       dr->tex[0].raw, dr->tex[1].raw, dr->tex[2].raw, dr->tex[3].raw,
                       (dr->cb_slot >> VP_FPCB_CHUNK_SHIFT) < s_rc_fpcb.n
                           ? (u32)probe_hash64(fpcb_ptr(dr->cb_slot, par), VP_FPCB_STRIDE) : 0,
                       dr->ctgt, dr->rt_fmt, dr->uvc};
    memcpy(p->v, v, sizeof v);
    s_pas_frame[now][k] = f;
    if (s_pas_told >= 600) return;
    if (s_pas_told < 4) {
        s_pas_told++;
        fprintf(stderr, "[probe] state frame %llu #%u:", (unsigned long long)f, k);
        for (int i = 0; i < 24; i++) fprintf(stderr, " %s %X", name[i], v[i]);
        fprintf(stderr, " (census %u)%c", zq, 10);
        return;
    }
    if (s_pas_frame[was][k] + 1 != f) return;
    char line[512];
    int n = 0;
    for (int i = 0; i < 24 && n < 480; i++)
        if (s_pas[was][k].v[i] != v[i])
            n += snprintf(line + n, sizeof line - (size_t)n, " %s %X -> %X", name[i], s_pas[was][k].v[i], v[i]);
    if (n) {
        s_pas_told++;
        fprintf(stderr, "[probe] state frame %llu #%u:%s%c", (unsigned long long)f, k, line, 10);
    }
}
static void probe_at_bank(u32 at, const float (*c)[4], u32 bank, u32 cnt)
{
    if (s_pat == ~0u) { const char* e = getenv("RSX_PROBE_AT"); s_pat = e ? (u32)strtoul(e, NULL, 16) : 0; }
    if (!s_pat || at != s_pat) return;
    if (!s_pat_rows) s_pat_rows = calloc(2, sizeof *s_pat_rows);
    if (!s_pat_rows) return;
    const u64 f = s_d3d.frame_count;
    if (s_pat_cur != f) { s_pat_cur = f; s_pat_k = 0; }
    const u32 k = s_pat_k++;
    if (k >= 4) return;
    const int now = (int)(f & 1), was = !now;
    memcpy(s_pat_rows[now][k], c, sizeof s_pat_rows[now][k]);
    s_pat_frame[now][k] = f;
    if (s_pat_frame[was][k] + 1 != f) return;
    int lo = -1, hi = -1, at_r = -1;
    float most = 0;
    for (int r = 0; r < RSX_MAX_VERTEX_CONSTANTS; r++)
        for (int i = 0; i < 4; i++) {
            const float d = fabsf(s_pat_rows[now][k][r][i] - s_pat_rows[was][k][r][i]);
            if (d > 1e-5f) { if (lo < 0) lo = r; hi = r; }
            if (d > most) { most = d; at_r = r; }
        }
    if (s_pat_told++ >= 1500) return;
    if (most <= 0.02f) {
        fprintf(stderr, "[probe] at frame %llu #%u (%u): bank %u, rows %d-%d moved, most %.4f%c", (unsigned long long)f, k, cnt,
                bank, lo, hi, most, 10);
        return;
    }
    const float *o = s_pat_rows[was][k][at_r], *n = s_pat_rows[now][k][at_r];
    fprintf(stderr, "[probe] at frame %llu #%u (%u): bank %u, rows %d-%d moved, most %.3f at row %d (%.3f %.3f %.3f %.3f -> "
            "%.3f %.3f %.3f %.3f)%c", (unsigned long long)f, k, cnt, bank, lo, hi, most, at_r, o[0], o[1], o[2], o[3], n[0], n[1],
            n[2], n[3], 10);
    int told = 0;   /* the other rows that moved much */
    for (int r = 0; r < RSX_MAX_VERTEX_CONSTANTS && told < 12; r++) {
        float m = 0;
        for (int i = 0; i < 4; i++) { const float d = fabsf(s_pat_rows[now][k][r][i] - s_pat_rows[was][k][r][i]); if (d > m) m = d; }
        if (m > 0.02f && r != at_r) {
            told++;
            o = s_pat_rows[was][k][r]; n = s_pat_rows[now][k][r];
            fprintf(stderr, "[probe]   row %d: %.3f %.3f %.3f %.3f -> %.3f %.3f %.3f %.3f%c", r, o[0], o[1], o[2], o[3], n[0], n[1],
                    n[2], n[3], 10);
        }
    }
}
static void probe_vtx_commit(u32 rec, int fresh)
{
    if (!s_pv_n || rec >= PROBE_RECS) return;
    if (!s_pvt) s_pvt = calloc(PROBE_RECS, sizeof *s_pvt);
    if (!s_pvt) return;
    if (fresh) s_pvt_n[rec][0] = s_pvt_n[rec][1] = 0;
    const int r = s_pvt_n[rec][0] ? 1 : 0;
    if (r && s_pvt_n[rec][1]) { s_pv_n = 0; return; }
    memcpy(s_pvt[rec][r], s_pv, sizeof s_pv);
    s_pvt_n[rec][r] = (u8)s_pv_n;
    s_pv_n = 0;
}
static u32 probe_hash(const u8* p, u32 len)
{
    u32 h = 2166136261u;
    for (u32 i = 0; i < len; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}
/* RSX_PROBE_FILE=<path>: only while that file is there (looked for every 30 frames), so the picture is whole until a
 * series has put the camera in place. The rectangle may be given as x0/y0/x1/y1 too. */
static int probe_on(void)
{
    if (s_probe_on < 0) {
        { const char* z = getenv("RSX_PROBE_Z"); s_probe_z = z ? (u32)strtoul(z, NULL, 16) : 0; }
        const char* e = getenv("RSX_PROBE");
        s_probe_on = e && (sscanf(e, "%d,%d,%d,%d", &s_probe[0], &s_probe[1], &s_probe[2], &s_probe[3]) == 4 ||
                           sscanf(e, "%d/%d/%d/%d", &s_probe[0], &s_probe[1], &s_probe[2], &s_probe[3]) == 4);
        if (s_probe_on) fprintf(stderr, "[probe] the draws in %d,%d - %d,%d (RSX_PROBE)%c", s_probe[0], s_probe[1],
                                s_probe[2], s_probe[3], 10);
    }
    if (!s_probe_on) return 0;
    static const char* f = (const char*)1;
    static int there;
    static u64 looked = ~0ull;
    if (f == (const char*)1) f = getenv("RSX_PROBE_FILE");
    if (!f) return 1;
    if (looked == ~0ull || s_d3d.frame_count - looked >= 30) {
        looked = s_d3d.frame_count;
        FILE* t = fopen(f, "rb");
        const int was = there;
        there = t != NULL;
        if (t) fclose(t);
        if (there != was) fprintf(stderr, "[probe] %s at frame %llu%c", there ? "on" : "off", (unsigned long long)s_d3d.frame_count, 10);
    }
    return there;
}
typedef struct { u32 at, cnt, pass, seq, z; u64 n; } ProbeHit;   /* (z: its census slot) */
static ProbeHit s_ph[2][512];
static int s_nph[2], s_ph_cur;
static u32 s_ph_pictures, s_ph_diff, s_ph_told;
static int probe_same(const ProbeHit* a, const ProbeHit* b) { return a->at == b->at && a->cnt == b->cnt && a->pass == b->pass; }
static void probe_add(const u64* cnt)
{
    if (!probe_on()) return;
    ProbeHit* now = s_ph[s_ph_cur];
    int nn = 0;
    for (int i = 0; i < s_zq_n && nn < 512; i++)
        if ((s_zq_census[i] == 2 || s_zq_census[i] == 3 || (s_probe_z && s_zq_census[i] && s_zq_zeta[i] == s_probe_z)) &&
            cnt[i]) {
            ProbeHit* h = &now[nn++];
            h->at = s_zq_at[i]; h->cnt = s_zq_cnt[i]; h->pass = s_zq_census[i] - 1u; h->seq = s_zq_seq[i]; h->n = cnt[i];
            h->z = (u32)i;
        }
    if (!nn) return;   /* (a batch that drew nothing there: not the scene's) */
    s_nph[s_ph_cur] = nn;
    const ProbeHit* was = s_ph[!s_ph_cur];
    const int nw = s_nph[!s_ph_cur];
    s_ph_pictures++;
    int diff = 0;
    for (int side = 0; side < 2 && nw; side++) {
        const ProbeHit* x = side ? was : now; const ProbeHit* y = side ? now : was;
        const int nx = side ? nw : nn, ny = side ? nn : nw;
        for (int i = 0; i < nx; i++) {
            int m = 0;
            for (int j = 0; j < ny && !m; j++) m = probe_same(&x[i], &y[j]);
            if (m) continue;
            diff++;
            if (s_ph_told++ < 600)
                fprintf(stderr, "[probe] picture %u: %s %08X (%u) pass %u, draw %u of the batch: %llu samples (%d draws there, %d before)%c",
                        s_ph_pictures, side ? "went" : "came", x[i].at, x[i].cnt, x[i].pass, x[i].seq,
                        (unsigned long long)x[i].n, nn, nw, 10);
        }
    }
    /* The same draw (vertices, indices, pass, and its place among the same) with a count that moved by more than a
     * twentieth: what it drew there changed. */
    for (int i = 0; i < nn && nw; i++) {
        int k = 0;
        for (int j = 0; j < i; j++) k += probe_same(&now[j], &now[i]);
        for (int j = 0; j < nw; j++)
            if (probe_same(&was[j], &now[i]) && !k--) {
                const u64 a = was[j].n, b = now[i].n, d = a > b ? a - b : b - a;
                if (d > 64 && d * 20 > (a > b ? a : b)) {
                    diff++;
                    if (s_ph_told++ < 600) {
                        const u32 z = now[i].z;
                        fprintf(stderr, "[probe] picture %u: %08X (%u) pass %u, draw %u of the batch: %llu samples, %llu before; "
                                "vs %u bank %u (%08X) fetch %u desc %08X (%08X) ib %u (%08X); vertex spans unlike the guest's %u "
                                "(first %d); bank as recorded %u; frame %llu%c",
                                s_ph_pictures, now[i].at, now[i].cnt, now[i].pass, now[i].seq, (unsigned long long)b,
                                (unsigned long long)a, s_zq_vs[z], s_zq_bank[z], s_zq_bh[z], s_zq_fetch[z], s_zq_fdesc[z],
                                s_zq_rh[z], s_zq_ib[z], s_zq_ih[z], s_zq_vbad[z], (int)s_zq_vfirst[z], s_zq_cbok[z],
                                (unsigned long long)s_d3d.frame_count, 10);
                    }
                }
                break;
            }
    }
    if (diff) s_ph_diff++;
    if (s_ph_pictures % 300u == 0) {
        fprintf(stderr, "[probe] %u pictures, %u differ from the one before (%d draws there now)%c", s_ph_pictures, s_ph_diff, nn, 10);
        s_ph_diff = 0; s_ph_told = 0;
    }
    s_ph_cur = !s_ph_cur;
}

static void zq_census_add(const u64* cnt)
{
    static const char* const name[4] = { "shadow map", "opaque", "blended", "other" };
    if (s_zq_n < 50) return;
    {   u32 nop = 0, zeta = 0, zn = 0;
        for (int i = 0; i < s_zq_n; i++)            /* (the depth surface most opaque draws use: a majority vote) */
            if (s_zq_census[i] == 2) {
                nop++;
                if (!zn || s_zq_zeta[i] == zeta) { zeta = s_zq_zeta[i]; zn++; } else zn--;
            }
        for (int i = 0, k = 0; i < s_zq_n && nop > 1; i++)
            if (s_zq_census[i] == 2) {
                const int w = s_zq_what[i] & 3, seen = cnt[i] != 0;
                s_zq_place[w][seen] += (double)k++ / (nop - 1);
                s_zq_placen[w][seen]++;
                s_zq_other[w][seen] += s_zq_zeta[i] != zeta;
                s_zq_nowrite[w][seen] += !(s_zq_depth[i] & 2);
            } }
    for (int i = 0; i < s_zq_n; i++) {
        if (!s_zq_census[i]) continue;
        u32* const c = s_zq_cen[s_zq_census[i] - 1];
        c[0]++;
        s_zq_by[s_zq_census[i] - 1][s_zq_what[i] & 3][cnt[i] != 0]++;
        if (g_rsx_census_wrong && s_zq_census[i] == 2 && (s_zq_what[i] & 3) == 1 && cnt[i]) g_rsx_census_wrong(s_zq_at[i], cnt[i]);
        if (cnt[i] <= 256) c[!cnt[i] ? 1 : cnt[i] <= 16 ? 2 : cnt[i] <= 64 ? 3 : 4]++;
    }
    if (++s_zq_cen_n < 150) return;
    for (int i = 0; i < 4; i++)
        printf("[census] %s: %.1f draws counted a picture; no pixel %.1f, to 16 %.1f, to 64 %.1f, to 256 %.1f\n", name[i],
               s_zq_cen[i][0] / 150.0, s_zq_cen[i][1] / 150.0, s_zq_cen[i][2] / 150.0, s_zq_cen[i][3] / 150.0,
               s_zq_cen[i][4] / 150.0);
    if (g_rsx_census_what)
        for (int i = 0; i < 3; i++)
            printf("[census] %s, hidden and seen: unknown %.1f %.1f, judged hidden %.1f %.1f, out of the view %.1f %.1f, in it %.1f %.1f\n",
                   name[i], s_zq_by[i][0][0] / 150.0, s_zq_by[i][0][1] / 150.0, s_zq_by[i][1][0] / 150.0,
                   s_zq_by[i][1][1] / 150.0, s_zq_by[i][2][0] / 150.0, s_zq_by[i][2][1] / 150.0, s_zq_by[i][3][0] / 150.0,
                   s_zq_by[i][3][1] / 150.0);
    if (g_rsx_census_what) {
        static const char* const said[4] = { "unknown", "judged hidden", "out of the view", "in it" };
        for (int w = 0; w < 4; w++)
            for (int seen = 0; seen < 2; seen++)
                if (s_zq_placen[w][seen])
                    printf("[census] opaque, %s, %s: %.1f a picture, at %.2f of the batch's opaque draws; on another depth %.1f, "
                           "not writing depth %.1f\n", said[w], seen ? "seen" : "no pixel", s_zq_placen[w][seen] / 150.0,
                           s_zq_place[w][seen] / s_zq_placen[w][seen], s_zq_other[w][seen] / 150.0, s_zq_nowrite[w][seen] / 150.0);
    }
    memset(s_zq_place, 0, sizeof s_zq_place);
    memset(s_zq_placen, 0, sizeof s_zq_placen);
    memset(s_zq_other, 0, sizeof s_zq_other);
    memset(s_zq_nowrite, 0, sizeof s_zq_nowrite);
    memset(s_zq_by, 0, sizeof s_zq_by);
    memset(s_zq_cen, 0, sizeof s_zq_cen);
    s_zq_cen_n = 0;
}
static u64  s_zq_acc;                      /* samples since the last clear */
static int  s_zq_pend;                     /* the last batch's counts, not stored yet */
static int  s_zq_pend_nev;                 /* ... its events, s_zq_ev's first ones */
static int  s_zq_pend_on;                  /* ... and counting at its end */

/* RSX_ZPASS_DEFER (default 1): a batch with counted draws stores its reports
 * when the stream reaches the next batch's first ZPASS GET_REPORT (or the next
 * batch starts, if it has none), once the GPU has finished, instead of waiting
 * for the GPU right after the batch's submit. That wait held up the FIFO drain
 * on this thread for the GPU's frame time on every frame that probes the sun.
 * The next batch's other events queue behind the pending ones meanwhile:
 * Demon's Souls turns counting off at the start of each frame and probes near
 * its end, so waiting at its first ZPASS method was hardly later than waiting
 * after the submit. The game reads the count after a semaphore released right
 * after the probe's GET_REPORT, and both stores land before that, so either
 * way it reads the previous probe's count. 0 restores the wait after submit. */
static int zq_defer_on(void)
{
    static int on = -1;
    PS3_KNOB(on, ps3_env_int("RSX_ZPASS_DEFER", 1));
    return on;
}

static void zq_finish(int nev, int on_after);

static void zq_hook(u32 method, u32 data)
{
    u32 kind, idx = 0;
    if (method == 0x17CC) { s_zq_on = data != 0; kind = s_zq_on ? ZQ_ON : ZQ_OFF; }
    else if (method == 0x17C8) { if (data != 1) return; kind = ZQ_CLEAR; }
    else { if ((data >> 24) != 1) return; kind = ZQ_REPORT; idx = (data & 0xFFFFFFu) / 16u; }
    /* A report the title can read next: the last batch's are stored first, once
     * its GPU work is done. */
    if (kind == ZQ_REPORT && s_zq_pend) {
        s_zq_pend = 0;
        wait_for_gpu();
        zq_finish(s_zq_pend_nev, s_zq_pend_on);
    }
    if (s_zq_nev < ZQ_EV_MAX) {
        s_zq_ev[s_zq_nev].at = s_d3d.draw_count;
        s_zq_ev[s_zq_nev].kind = kind;
        s_zq_ev[s_zq_nev].idx = idx;
        s_zq_nev++;
    }
}

/* Was counting on when record `slot` was made, by events ev[0..nev)? */
static int zq_counted_in(const RcZqEv* ev, int nev, int on_start, u32 slot)
{
    int on = on_start;
    for (int i = 0; i < nev && ev[i].at <= slot; i++)
        if (ev[i].kind <= ZQ_ON) on = (int)ev[i].kind;
    return on;
}

static int zq_ready(void)
{
    if (s_zq_made) return 1;
    /* Today's: an OCCLUSION heap of ZQ_MAX, and a READBACK buffer of ZQ_MAX
     * counts in COPY_DEST. Either failing is tried again next time (the pool
     * made is kept: pools live as long as the device). */
    if (!GPU_VALID(s_zq_pool)) s_zq_pool = gpu_query_pool_create(s_rc_dev, GPU_QUERY_OCCLUSION, (u32)zq_cap());
    if (!GPU_VALID(s_zq_pool)) return 0;
    if (!GPU_VALID(s_zq_rb_buf)) {
        gpu_buffer_desc bd;
        memset(&bd, 0, sizeof bd);
        bd.size = (u64)zq_cap() * sizeof(u64);
        bd.use = GPU_USE_QUERY | GPU_USE_COPY_DST;
        bd.memory = GPU_MEM_READBACK;
        bd.state = GPU_STATE_COPY_DEST;
        s_zq_rb_buf = gpu_buffer_create(s_rc_dev, &bd);
        if (!GPU_VALID(s_zq_rb_buf)) return 0;
    }
    s_zq_made = 1;
    return 1;
}

/* After the batch's GPU work is complete: sum the counts in stream order and
 * store each report. The batch's events are s_zq_ev's first nev; any after
 * them are the next batch's (deferred, RSX_ZPASS_DEFER), which move up, and
 * on_after is counting at the batch's end. ZPASS_LOG=<n> prints the first n
 * stored values. */
static void zq_finish(int nev, int on_after)
{
    if (!nev && !s_zq_n) { s_zq_on_start = on_after; return; }
    u64 cnt[ZQ_MAX];
    memset(cnt, 0, (size_t)s_zq_n * sizeof cnt[0]);   /* (none past s_zq_n is read) */
    if (s_zq_n) {
        /* The GPU layer's map and unmap (step C5b): today's Map(0, {0, n})
         * and Unmap(0, {0, 0}). */
        const void* mp = gpu_buffer_map(s_rc_dev, s_zq_rb_buf, 0, (u64)s_zq_n * sizeof(u64));
        if (mp) {
            memcpy(cnt, mp, (size_t)s_zq_n * sizeof(u64));
            gpu_buffer_unmap(s_rc_dev, s_zq_rb_buf, 0, 0);
        }
        /* A target scaled up covers more samples, and one scaled down (RSX_SCALE
         * below 100) fewer: report what the guest's size would, rounded up so a
         * sliver that showed is never reported as hidden. */
        for (int i = 0; i < s_zq_n; i++)
            if (s_zq_area[i] > 0.0f && s_zq_area[i] != 1.0f && cnt[i])
                cnt[i] = (u64)ceil((double)cnt[i] / s_zq_area[i]);
    }
    if (s_draw_census >= 2) {
        probe_add(cnt);
        zq_census_add(cnt);
        for (int i = 0; i < s_zq_n; i++) if (s_zq_census[i]) cnt[i] = 0;   /* (not the title's) */
    }
    extern void cellGcm_report_store(u32 index, u32 value);
    static int logn = -1, logged = 0;
    PS3_KNOB(logn, ps3_env_int("ZPASS_LOG", 0));
    int qi = 0;
    for (int e = 0; e < nev; e++) {
        for (; qi < s_zq_n && s_zq_rec[qi] < s_zq_ev[e].at; qi++) s_zq_acc += cnt[qi];
        if (s_zq_ev[e].kind == ZQ_CLEAR) s_zq_acc = 0;
        else if (s_zq_ev[e].kind == ZQ_REPORT) {
            const u32 v = s_zq_acc > 0xFFFFFFFFull ? 0xFFFFFFFFu : (u32)s_zq_acc;
            cellGcm_report_store(s_zq_ev[e].idx, v);
            if (logged < logn) { logged++;
                fprintf(stderr, "[ZPASS] report %u = %u (%d queries this batch)%c",
                        s_zq_ev[e].idx, v, s_zq_n, 10); }
        }
    }
    for (; qi < s_zq_n; qi++) s_zq_acc += cnt[qi];
    s_zq_nev -= nev;
    if (s_zq_nev) memmove(s_zq_ev, s_zq_ev + nev, (size_t)s_zq_nev * sizeof s_zq_ev[0]);
    s_zq_n = 0;
    s_zq_on_start = on_after;
}

