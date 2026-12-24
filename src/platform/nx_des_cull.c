/* nx_des_cull.c -- the models the game draws, looked at before HighGraphics makes their commands.
 *
 * func_000F4488(entity, context, subset) draws one subset of a model; tools/thread_patch.py has it ask desnx_cull
 * first, and return at once on a 1, as it does itself for a pass the entity is not in. A draw left out here costs
 * nothing further: not to HighGraphics, nor to SPU image 2, nor to the RSX thread.
 *
 *   entity  +0x10 the passes it is in, +0x70 / +0x80 its box in the world (min, max: func_005E5BE8 compares them with
 *           the lights' boxes)
 *   context +0x10 the pass, +0x84 the camera: matrices at +0x10, +0x50 and +0x90 (func_000F2FD8 gives the shaders
 *           the product of the last two)
 *
 * DES_CULL_OCC (1 unless set to 0): a mesh of the scene's opaque passes is left out when it is out of the view, or when it
 * stood behind what a picture two or three images old shows (its depth, read back small: rsxc_occ.inc), three images
 * running. Characters' and effects' passes are drawn whole; of the shadow map's, what is out of the light's view, which
 * writes nothing. DES_CULL_CHECK=1 only judges: with RSX_DRAW_CENSUS=2, RSX_RF_THREAD=0 and RSX_CENSUS_LATE=1 (the draws
 * judged hidden drawn last of their run: counted before what hides them, they would show samples all the same) the log
 * then has how many draws judged hidden showed a pixel ("cull: wrong" by mesh, and the depth of the worst in depth_*.bin:
 * tools/profondeur_png.py). At the Palace's courtyard, 2026-12-15: none in 13 500 images, 27 an image left out.
 *
 * DES_CULL_STATS=1: nothing is left out; every 10 s the log has the subsets by pass, their boxes' sizes on the screen,
 * and at first each pass's matrices. */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "nx_des_cull.h"
#include "nx_log.h"
#include "nx_paths.h"

#include <stdio.h>

extern uint8_t *vm_base;
unsigned nx_port_images(void);
extern int (*g_rsx_census_what)(const float (*constants)[4], uint32_t vdata);
extern int (*g_rsx_scene_matrix)(const float (*constants)[4], uint32_t vdata, float m[20]);
extern void (*g_rsx_scene_depth)(const float *depth, uint32_t pitch, uint32_t w, uint32_t h, const float m[20]);

static int g_stats, g_occ, g_check, g_jumps;    /* DES_CULL_STATS, _OCC, _CHECK, _JUMPS */
static float g_turn = 1000;                     /* DES_CULL_TURN */
#define BONES 40
static uint32_t g_bone_at[BONES];
static int g_nbone;
static float g_bone_near;   /* (DES_CULL_BONES=near:<m>: every opaque mesh within m of the eye, as it comes) */
   /* (DES_CULL_BONES, below) */
static float g_eye[3], g_wat[4];   /* (DES_CULL_WATCH_AT, below) */
static int g_wat_on, g_near_rows;   /* (g_near_rows: DES_CULL_WATCH_ROWS=1, the constants' other rows too) */
static void draw_watch(const float (*c)[4], uint32_t at, uint32_t frame, uint32_t pass);
extern void (*g_rsx_draw_watch)(const float (*constants)[4], uint32_t vdata, uint32_t frame, uint32_t pass);

#define PASSES 12
enum { N_ALL, N_NOBOX, N_NEAR, N_OUT, N_2, N_4, N_8, N_16, N_BIG, N_KINDS };
typedef struct { uint32_t flags, camera; unsigned n[N_KINDS]; } Pass;

static uint32_t be32(uint32_t ea)
{
    uint32_t v;
    memcpy(&v, vm_base + ea, 4);
    return __builtin_bswap32(v);
}

static float bef(uint32_t ea)
{
    const uint32_t v = be32(ea);
    float f;
    memcpy(&f, &v, 4);
    return f;
}

static CullMat mat_at(uint32_t ea)
{
    CullMat m;
    for (int i = 0; i < 16; i++)
        m.m[i / 4][i % 4] = bef(ea + 4u * (uint32_t)i);
    return m;
}

static void mat_log(const char *name, const CullMat *m)
{
    for (int i = 0; i < 4; i++)
        nx_log("cull:   %s %d: %12.5f %12.5f %12.5f %12.5f\n", name, i, m->m[i][0], m->m[i][1], m->m[i][2], m->m[i][3]);
}

/* HighGraphics only. */
static void stats(uint32_t entity, uint32_t context)
{
    static Pass pass[PASSES];
    static unsigned npass, first_image, lost, boxes;
    static int begun;
    const unsigned image = nx_port_images();
    if (!begun) { begun = 1; first_image = image; }
    if (image - first_image >= 300) {
        const float im = (float)(image - first_image);
        for (unsigned i = 0; i < npass; i++) {
            const unsigned *n = pass[i].n;
            nx_log("cull: pass %08x camera %08x: %.1f subsets an image; no box %.1f, near %.1f, outside %.1f, "
                   "under 2 px %.1f, 4 px %.1f, 8 px %.1f, 16 px %.1f, larger %.1f\n", pass[i].flags, pass[i].camera,
                   n[N_ALL] / im, n[N_NOBOX] / im, n[N_NEAR] / im, n[N_OUT] / im, n[N_2] / im, n[N_4] / im, n[N_8] / im,
                   n[N_16] / im, n[N_BIG] / im);
            memset(pass[i].n, 0, sizeof pass[i].n);
        }
        if (lost) nx_log("cull: %u subsets in passes past the first %u\n", lost, PASSES);
        npass = 0;
        lost = 0;
        first_image = image;
    }
    const uint32_t flags = be32(context + 0x10), camera = be32(context + 0x84);
    if (!(be32(entity + 0x10) & flags)) return;   /* (the game leaves this one out itself) */
    unsigned p = 0;
    while (p < npass && (pass[p].flags != flags || pass[p].camera != camera)) p++;
    if (p == npass) {
        if (npass == PASSES) { lost++; return; }
        memset(&pass[p], 0, sizeof pass[p]);
        pass[p].flags = flags;
        pass[p].camera = camera;
        npass++;
        static struct { uint32_t flags, camera; } told[PASSES];
        static unsigned ntold;
        unsigned t = 0;
        while (t < ntold && (told[t].flags != flags || told[t].camera != camera)) t++;
        if (t == ntold && ntold < PASSES && camera) {
            told[ntold].flags = flags;
            told[ntold++].camera = camera;
            nx_log("cull: pass %08x, camera %08x\n", flags, camera);
            const CullMat a = mat_at(camera + 0x10), b = mat_at(camera + 0x50), c = mat_at(camera + 0x90);
            mat_log("+10", &a);
            mat_log("+50", &b);
            mat_log("+90", &c);
        }
    }
    unsigned *n = pass[p].n;
    n[N_ALL]++;
    CullBox b;
    for (int i = 0; i < 3; i++) {
        b.lo[i] = bef(entity + 0x70 + 4u * (uint32_t)i);
        b.hi[i] = bef(entity + 0x80 + 4u * (uint32_t)i);
    }
    if (boxes < 40 && image > 1500 && image % 50 == 0) {   /* a few, to hold against a picture */
        boxes++;
        nx_log("cull: box %08x in %08x: %.2f %.2f %.2f to %.2f %.2f %.2f\n", entity, flags, b.lo[0], b.lo[1], b.lo[2],
               b.hi[0], b.hi[1], b.hi[2]);
    }
    if (!camera || !cull_box_ok(&b)) { n[N_NOBOX]++; return; }
    const CullMat m50 = mat_at(camera + 0x50), m90 = mat_at(camera + 0x90), vp = cull_mul(&m50, &m90);
    const CullRect r = cull_project(&vp, &b, 1280.0f, 720.0f);
    if (r.near_plane) { n[N_NEAR]++; return; }
    if (cull_outside(&r, 1280.0f, 720.0f)) { n[N_OUT]++; return; }
    const float px = cull_size(&r);
    n[px < 2 ? N_2 : px < 4 ? N_4 : px < 8 ? N_8 : px < 16 ? N_16 : N_BIG]++;
}

/* A model's subset is drawn mesh by mesh (func_000F98C8), and an entity's box is often the whole of a piece of the map:
 * the box that says something is the mesh's. The game has none; it is made here once, from the vertices, in the space of
 * the mesh's bones, and placed by them at each draw. A vertex is at a mean of where its bones put it, so the union of
 * the box placed by each of them holds it.
 *
 *   sp      func_000F98C8's frame: +0xB4 the parameters (+0x04 a table of bones: count +4, 16-bit entries +8; +0x88 one
 *           more matrix), +0xB8 / +0xBC the bones (+0x0C their 3x4 matrices) for a mesh whose +0x08 is 0 / is not
 *   mesh    +0x00 its vertex set's handle, +0x14 base vertex, +0x18 first vertex, +0x1C how many, +0x34 up to 28 bones,
 *           16 bits each, ended by a negative one (func_0006ED48)
 *   set     +0x10 the buffer (+0x1C its address), +0x14 the stride; the position is three floats at the start of a
 *           vertex, which the check against the entity's box confirms or not */
#define MESHES 4096
typedef struct { uint32_t mesh, data, stride, count, sum[4]; CullBox box; int ok; } MeshBox;

static uint32_t t_flags, t_camera, t_entity;    /* HighGraphics only: the subset being drawn */

static int heap(uint32_t ea) { return ea >= 0x10000u && ea < 0x4A500000u; }

static const MeshBox *mesh_box(uint32_t context, uint32_t mesh)
{
    static MeshBox *table;
    static unsigned used;
    if (!table && !(table = calloc(MESHES, sizeof *table))) return NULL;
    const uint32_t h = be32(mesh), count = be32(mesh + 0x1C), first = be32(mesh + 0x14) + be32(mesh + 0x18);
    if (!(h >> 31) || !count || count > 0x10000u || first > 0x100000u) return NULL;
    const uint32_t mgr = be32(context + 4), list = heap(mgr) ? be32(mgr + 0x18) : 0, sets = heap(list) ? be32(list + 4) : 0;
    const uint32_t set = heap(sets) ? be32(sets + ((h << 7) & 0x7FFFFF80u)) : 0, buffer = heap(set) ? be32(set + 0x10) : 0;
    const uint32_t stride = buffer ? be32(set + 0x14) : 0, base = heap(buffer) ? be32(buffer + 0x1C) : 0;
    if (stride < 12 || stride > 256 || base < 0xC0000000u || base >= 0xCFF00000u) return NULL;
    const uint32_t data = base + first * stride;
    if (data + count * stride > 0xD0000000u || data < base) return NULL;
    const uint32_t mid = data + count / 2 * stride, last = data + (count - 1) * stride;
    const uint32_t sum[4] = {be32(data), be32(data + 8), be32(mid), be32(last + 4)};   /* (an area loaded in its place) */
    unsigned i = (mesh >> 2) * 2654435761u >> 20;
    while (table[i].mesh && table[i].mesh != mesh) i = (i + 1) % MESHES;
    MeshBox *e = &table[i];
    if (e->mesh == mesh && e->data == data && e->stride == stride && e->count == count && !memcmp(e->sum, sum, sizeof sum))
        return e;
    if (!e->mesh && ++used > MESHES * 3 / 4) {
        memset(table, 0, MESHES * sizeof *table);
        used = 1;
        e = &table[(mesh >> 2) * 2654435761u >> 20];
    }
    *e = (MeshBox){mesh, data, stride, count, {sum[0], sum[1], sum[2], sum[3]}, {{1e30f, 1e30f, 1e30f}, {-1e30f, -1e30f, -1e30f}}, 1};
    for (uint32_t v = 0; v < count; v++)
        for (int k = 0; k < 3; k++) {
            const float f = bef(data + v * stride + 4u * (uint32_t)k);
            if (!isfinite(f)) e->ok = 0;
            if (f < e->box.lo[k]) e->box.lo[k] = f;
            if (f > e->box.hi[k]) e->box.hi[k] = f;
        }
    e->ok = e->ok && cull_box_ok(&e->box);
    return e;
}

/* A box placed by each of a mesh's bones (`mats`, nmats of them; remap: a table of them, or 0): the union, in the world. 0
 * when it cannot be told. A row takes the box's centre to the centre and, its numbers without their signs, the box's
 * half to the half. */
static int box_world(const CullBox *box, uint32_t mesh, uint32_t remap, uint32_t mats, uint32_t nmats, CullBox *out)
{
    int n = 0;
#if defined(__aarch64__)
    float32x4_t c = vdupq_n_f32(1), h = vdupq_n_f32(0), lo = vdupq_n_f32(1e30f), hi = vdupq_n_f32(-1e30f);
    {
        float a[4] = {0, 0, 0, 1}, b[4] = {0, 0, 0, 0};
        for (int k = 0; k < 3; k++) { a[k] = (box->lo[k] + box->hi[k]) * 0.5f; b[k] = (box->hi[k] - box->lo[k]) * 0.5f; }
        c = vld1q_f32(a); h = vld1q_f32(b);
    }
#else
    *out = (CullBox){{1e30f, 1e30f, 1e30f}, {-1e30f, -1e30f, -1e30f}};
#endif
    for (; n < 28; n++) {
        int bone = (int16_t)(be32((mesh + 0x34 + 2u * (uint32_t)n) & ~3u) >> (n & 1 ? 0 : 16));
        if (bone < 0) break;
        if (remap) {
            if (bone >= (int)be32(remap + 4)) break;
            const uint32_t at = be32(remap + 8) + 2u * (uint32_t)bone;
            bone = (int16_t)(be32(at & ~3u) >> (at & 2 ? 0 : 16));
            if (bone < 0) break;
        }
        if ((uint32_t)bone >= nmats) return 0;
        const uint32_t row = mats + 48u * (uint32_t)bone;
#if defined(__aarch64__)
        float32x4_t r[3], a[3];
        for (int i = 0; i < 3; i++) {
            const float32x4_t v = vreinterpretq_f32_u8(vrev32q_u8(vld1q_u8(vm_base + row + 16u * (uint32_t)i)));
            r[i] = vmulq_f32(v, c); a[i] = vmulq_f32(vabsq_f32(v), h);
        }
        const float32x4_t rc = vpaddq_f32(vpaddq_f32(r[0], r[1]), vpaddq_f32(r[2], r[2]));
        const float32x4_t rh = vpaddq_f32(vpaddq_f32(a[0], a[1]), vpaddq_f32(a[2], a[2]));
        lo = vminq_f32(lo, vsubq_f32(rc, rh)); hi = vmaxq_f32(hi, vaddq_f32(rc, rh));   /* (a NaN stays, and is refused below) */
#else
        for (uint32_t i = 0; i < 3; i++) {
            float l = bef(row + 16 * i + 12), u = l;
            for (uint32_t k = 0; k < 3; k++) {
                const float m = bef(row + 16 * i + 4 * k), x = m * box->lo[k], y = m * box->hi[k];
                l += x < y ? x : y;
                u += x < y ? y : x;
            }
            if (l < out->lo[i]) out->lo[i] = l;
            if (u > out->hi[i]) out->hi[i] = u;
        }
#endif
    }
#if defined(__aarch64__)
    { float a[4], b[4]; vst1q_f32(a, lo); vst1q_f32(b, hi); for (int k = 0; k < 3; k++) { out->lo[k] = a[k]; out->hi[k] = b[k]; } }
#endif
    return n && cull_box_ok(out);
}

/* The mesh's box in the world; 0 when it cannot be told. */
static int mesh_world(uint32_t params, uint32_t bones, uint32_t context, uint32_t mesh, CullBox *out)
{
    if (be32(params + 0x88) || !heap(bones)) return 0;
    const uint32_t mats = be32(bones + 0xC);
    const MeshBox *e = mesh_box(context, mesh);
    return e && e->ok && heap(mats) && box_world(&e->box, mesh, be32(params + 4), mats, be32(bones + 8), out);
}

/* Where the mesh whose vertices are at an offset in video memory stands, when it has not moved for `still` images: for
 * scene_matrix. Written by HighGraphics, read by the RSX thread. */
#define SAID 8192
static struct { uint32_t at, image; int still; uint32_t t[12]; } g_said[SAID];   /* (t: as the game has it, big-endian) */
/* DES_CULL_CHECK: what was said of each mesh in each of the last images: 1 judged hidden, 2 out of the view, 3 in it. One
 * mesh may stand in several places and be drawn for several cameras (the scene's, the four of the shadow map), and the RSX
 * thread is an image or two behind: a draw is known by where it has the mesh's first bone from the eye, and by its
 * camera's first row. */
#define VERDICTS 2048
static struct { uint32_t image, at; int what; float from_eye[3], row[3]; } g_verdict[8][VERDICTS];

static unsigned said_at(uint32_t at)
{
    unsigned i = (at >> 4) * 2654435761u >> 19, n = 0;
    while (g_said[i].at && g_said[i].at != at && n++ < 64) i = (i + 1) % SAID;
    return i;
}

static int said_what(const float (*c)[4], uint32_t at)
{
    const unsigned now = nx_port_images();
    float best = 0.02f;
    int what = 0;
    for (unsigned back = 0; at && back < 6; back++)
        for (unsigned k = (at >> 4) * 2654435761u >> 21, n = 0; n < 96; k = (k + 1) % VERDICTS, n++) {
            if (__atomic_load_n(&g_verdict[(now - back) % 8][k].image, __ATOMIC_ACQUIRE) != now - back) break;
            if (g_verdict[(now - back) % 8][k].at != at) continue;
            float d = 0;
            for (int r = 0; r < 3; r++)
                d += fabsf(g_verdict[(now - back) % 8][k].from_eye[r] - c[8 + r][3]) + 10 * fabsf(g_verdict[(now - back) % 8][k].row[r] - c[r][0]);
            if (d < best) { best = d; what = g_verdict[(now - back) % 8][k].what; }
        }
    return what;
}

static void verdict(uint32_t params, uint32_t bones, uint32_t mesh, uint32_t at, uint32_t camera, int what)
{
    const uint32_t remap = be32(params + 4), mats = be32(bones + 0xC), image = nx_port_images();
    uint32_t bone = be32(mesh + 0x34) >> 16;
    if (remap) {
        const uint32_t entry = be32(remap + 8) + 2 * bone;
        bone = be32(entry & ~3u) >> (entry & 2 ? 0 : 16) & 0xFFFF;
    }
    if (!heap(mats) || bone >= be32(bones + 8)) return;
    const CullMat m50 = mat_at(camera + 0x50), m90 = mat_at(camera + 0x90), vp = cull_mul(&m50, &m90);
    for (unsigned k = (at >> 4) * 2654435761u >> 21, n = 0; n < 96; k = (k + 1) % VERDICTS, n++) {
        if (g_verdict[image % 8][k].image == image) continue;
        for (uint32_t r = 0; r < 3; r++) {
            g_verdict[image % 8][k].from_eye[r] = bef(mats + 48 * bone + 16 * r + 12) - bef(camera + 0x40 + 4 * r);
            g_verdict[image % 8][k].row[r] = vp.m[r][0];
        }
        g_verdict[image % 8][k].at = at;
        g_verdict[image % 8][k].what = what;
        __atomic_store_n(&g_verdict[image % 8][k].image, image, __ATOMIC_RELEASE);
        return;
    }
}

static void say(uint32_t params, uint32_t bones, uint32_t mesh, uint32_t at)
{
    const unsigned i = said_at(at), image = nx_port_images();
    const uint32_t two = be32(mesh + 0x34), mats = be32(bones + 0xC);
    const int one = (two & 0x8000u) && !(two >> 31) && !be32(params + 4) && !be32(params + 0x88) && heap(mats);
    /* (a single bone, no table of them, no matrix before it) */
    const uint8_t *const t = vm_base + mats + 48 * (two >> 16);
    if (one && g_said[i].at == at && !memcmp(t, g_said[i].t, sizeof g_said[i].t)) {
        if (g_said[i].image != image) g_said[i].still++;
    } else {
        __atomic_store_n(&g_said[i].still, 0, __ATOMIC_SEQ_CST);
        if (one) memcpy(g_said[i].t, t, sizeof g_said[i].t);
    }
    g_said[i].at = at;
    g_said[i].image = image;
}

/* RSX thread. The game gives its shaders the view turned but not moved (c0 to c3, the rows of the product of the
 * camera's matrices without the eye) and the bones relative to the eye (c8 to c10 the first one's): with a mesh that
 * has not moved, the eye is where the mesh stands less where the draw has it. m[16..18]: the eye. */
static int scene_matrix(const float (*c)[4], uint32_t vdata, float m[20])
{
    const unsigned i = said_at(vdata);
    if (!vdata || g_said[i].at != vdata || __atomic_load_n(&g_said[i].still, __ATOMIC_SEQ_CST) < 30) return 0;
    float t[12], off = 0, eye[3];
    for (int k = 0; k < 12; k++) { const uint32_t v = __builtin_bswap32(g_said[i].t[k]); memcpy(&t[k], &v, 4); }
    if (__atomic_load_n(&g_said[i].still, __ATOMIC_SEQ_CST) < 30) return 0;
    for (int r = 0; r < 3; r++) {
        for (int k = 0; k < 3; k++) off += fabsf(t[4 * r + k] - c[8 + r][k]);
        eye[r] = t[4 * r + 3] - c[8 + r][3];
    }
    if (!(off < 1e-3f)) return 0;
    for (int k = 0; k < 4; k++) {
        for (int r = 0; r < 3; r++) m[4 * r + k] = c[r][k];
        m[12 + k] = c[3][k] - eye[0] * c[0][k] - eye[1] * c[1][k] - eye[2] * c[2][k];
    }
    for (int r = 0; r < 3; r++) m[16 + r] = eye[r];
    m[19] = 0;
    return 1;
}

/* The last pictures' depths: scene_depth writes the next one (RSX thread), HighGraphics takes the newest at the start of
 * an image and has done with it long before it comes round again. */
#define DEPTHS 4
#define DEPTH_W 160
#define DEPTH_H 90
static struct { float d[DEPTH_W * DEPTH_H], m[20]; unsigned image; } g_depth[DEPTHS];
static unsigned g_depths;    /* how many have been written */

static void scene_depth(const float *depth, uint32_t pitch, uint32_t w, uint32_t h, const float m[20])
{
    if (w != DEPTH_W || h != DEPTH_H) return;
    const unsigned n = g_depths;
    for (uint32_t y = 0; y < h; y++) memcpy(g_depth[n % DEPTHS].d + y * w, depth + y * pitch, w * sizeof *depth);
    memcpy(g_depth[n % DEPTHS].m, m, sizeof g_depth[0].m);
    g_depth[n % DEPTHS].image = nx_port_images();
    __atomic_store_n(&g_depths, n + 1, __ATOMIC_RELEASE);
}

/* DES_CULL_CHECK: why each mesh was last judged hidden (HighGraphics writes, the RSX thread reads: a diagnosis, no lock),
 * and the opaque draws judged hidden that showed samples all the same (g_rsx_census_wrong, RSX thread), by mesh. Every
 * 300 images the log has the worst ones: "cull: wrong ..." with what the judgement saw. */
extern void (*g_rsx_census_wrong)(uint32_t vdata, uint64_t samples);
#define WHY 1024
static struct {
    uint32_t at, image, depth_image, entity, flags;
    CullBox box, ebox;       /* the mesh's box in the world, and its entity's (+0x70 / +0x80) */
    CullRect then, now;      /* the box in the small depth's picture, and in this image's view (160 x 90 both) */
    float far, moved;        /* the farthest depth over the rectangle; how far the camera went since that picture */
    int edges;
} g_why[WHY];
static struct { uint32_t at; unsigned n; uint64_t samples; } g_wrong[WHY];
/* The worst mesh of the last report: the next time HighGraphics judges it hidden, it writes the small depth it judged with
 * to SD_LOG/depth_<n>_<mesh>.bin (tools/profondeur_png.py), at most 8 files. */
static volatile uint32_t g_dump_at;
static unsigned g_dumps;

static void why_hidden(uint32_t at, const CullBox *b, const CullDepth *d, const CullMat *vp, unsigned depth_image,
                       float moved, int edges)
{
    unsigned i = (at >> 4) * 2654435761u >> 22, n = 0;
    while (g_why[i].at && g_why[i].at != at && n++ < 32) i = (i + 1) % WHY;
    g_why[i].at = at;
    g_why[i].image = nx_port_images();
    g_why[i].depth_image = depth_image;
    g_why[i].entity = t_entity;
    g_why[i].flags = t_flags;
    g_why[i].box = *b;
    for (uint32_t k = 0; k < 3; k++) {
        g_why[i].ebox.lo[k] = bef(t_entity + 0x70 + 4 * k);
        g_why[i].ebox.hi[k] = bef(t_entity + 0x80 + 4 * k);
    }
    g_why[i].then = cull_project(&d->vp, b, (float)d->w, (float)d->h);
    g_why[i].now = cull_project(vp, b, (float)d->w, (float)d->h);
    g_why[i].moved = moved;
    g_why[i].edges = edges;
    float far = 0;
    const CullRect *r = &g_why[i].then;
    if (!r->near_plane)
        for (int y = (int)floorf(r->y0) - 1; y <= (int)floorf(r->y1) + 1; y++)
            for (int x = (int)floorf(r->x0) - 1; x <= (int)floorf(r->x1) + 1; x++)
                if (x >= 0 && y >= 0 && x < d->w && y < d->h && d->d[y * d->pitch + x] > far) far = d->d[y * d->pitch + x];
    g_why[i].far = far;
    if (at && at == g_dump_at && g_dumps < 8) {
        g_dump_at = 0;
        char path[96];
        snprintf(path, sizeof path, NX_LOG_DIR "/depth_%u_%08x.bin", g_dumps++, (unsigned)at);
        FILE *f = fopen(path, "wb");
        if (f) {
            /* "DEP1", w, h, the depth's image, the judging image; then floats: the rectangle then (x0 x1 y0 y1 z), the farthest
             * there, the box (lo hi), the entity's box (lo hi), the depth's matrix (20); then w x h depths, rows top down. */
            const uint32_t head[5] = {0x31504544u, (uint32_t)d->w, (uint32_t)d->h, g_why[i].depth_image, g_why[i].image};
            const float more[5 + 1 + 6 + 6] = {r->x0, r->x1, r->y0, r->y1, r->z, far, b->lo[0], b->lo[1], b->lo[2], b->hi[0], b->hi[1],
                                               b->hi[2], g_why[i].ebox.lo[0], g_why[i].ebox.lo[1], g_why[i].ebox.lo[2],
                                               g_why[i].ebox.hi[0], g_why[i].ebox.hi[1], g_why[i].ebox.hi[2]};
            fwrite(head, sizeof head, 1, f);
            fwrite(more, sizeof more, 1, f);
            fwrite(&d->vp, sizeof(float), 16, f);
            for (int y = 0; y < d->h; y++) fwrite(d->d + y * d->pitch, sizeof(float), (size_t)d->w, f);
            fclose(f);
            nx_log("cull: wrote %s\n", path);
        }
    }
}

static void census_wrong(uint32_t at, uint64_t samples)
{
    static unsigned since;
    unsigned i = (at >> 4) * 2654435761u >> 22, n = 0;
    while (g_wrong[i].at && g_wrong[i].at != at && n++ < 32) i = (i + 1) % WHY;
    if (g_wrong[i].at && g_wrong[i].at != at) return;
    g_wrong[i].at = at;
    g_wrong[i].n++;
    g_wrong[i].samples += samples;
    const unsigned now = nx_port_images();
    if (!since) since = now;
    if (now - since < 300) return;
    since = now;
    for (int told = 0; told < 10; told++) {
        unsigned best = WHY;
        for (unsigned k = 0; k < WHY; k++)
            if (g_wrong[k].n && (best == WHY || g_wrong[k].n > g_wrong[best].n)) best = k;
        if (best == WHY) break;
        const uint32_t a = g_wrong[best].at;
        if (!told) g_dump_at = a;
        unsigned w = (a >> 4) * 2654435761u >> 22, m = 0;
        while (g_why[w].at && g_why[w].at != a && m++ < 32) w = (w + 1) % WHY;
        if (g_why[w].at != a) {
            nx_log("cull: wrong %08x: %u draws, %.0f samples each; no judgement kept\n", a, g_wrong[best].n,
                   (double)g_wrong[best].samples / g_wrong[best].n);
        } else {
            const CullBox *b = &g_why[w].box, *eb = &g_why[w].ebox;
            int inside = 1;
            for (int k = 0; k < 3; k++) inside &= b->lo[k] >= eb->lo[k] - 0.1f && b->hi[k] <= eb->hi[k] + 0.1f;
            const CullRect *t = &g_why[w].then, *c = &g_why[w].now;
            nx_log("cull: wrong %08x: %u draws, %.0f samples each; entity %08x pass %08x, box %.2f %.2f %.2f to %.2f %.2f %.2f; "
                   "in the depth of image %u (judged at %u): x %.1f-%.1f y %.1f-%.1f z %.6f, farthest there %.6f; now x %.1f-%.1f "
                   "y %.1f-%.1f z %.6f; moved %.2f%s; entity box %.2f %.2f %.2f to %.2f %.2f %.2f, the mesh %s\n", a, g_wrong[best].n, (double)g_wrong[best].samples / g_wrong[best].n,
                   g_why[w].entity, g_why[w].flags, b->lo[0], b->lo[1], b->lo[2], b->hi[0], b->hi[1], b->hi[2],
                   g_why[w].depth_image, g_why[w].image, t->x0, t->x1, t->y0, t->y1, t->z, g_why[w].far, c->x0, c->x1, c->y0,
                   c->y1, c->z, g_why[w].moved, g_why[w].edges ? ", still" : "", eb->lo[0], eb->lo[1], eb->lo[2], eb->hi[0],
                   eb->hi[1], eb->hi[2], inside ? "inside" : "OUTSIDE");
        }
        g_wrong[best].n = 0;
    }
    memset(g_wrong, 0, sizeof g_wrong);
}

/* A mesh drawn by an object, from one image to the next. */
#define JUDGED 8192
/* A cache line each. mesh_box follows five pointers from the mesh to its vertices and reads four of them, nearly always to
 * find what it found the image before, and three quarters of its time was waiting for memory (profile k94): what it said
 * is kept here, and it is asked again when the mesh names other vertices, every eighth image otherwise, and every image
 * once its vertices have been seen to change under the same name (`moving`). */
typedef struct {
    uint32_t mesh, mats, image, asked;
    uint32_t handle, first, count, at;      /* (at: its vertices' offset in video memory, 0 none) */
    CullBox box;                            /* (in the space of its bones) */
    uint8_t ok, what, behind, moving;
    uint32_t spare;
} __attribute__((aligned(64))) Judged;
static Judged g_judged[JUDGED];
static struct { unsigned hidden, out, in, unsure, nodepth, jumps, images, shadow_out, shadow_in, shadow_unsure, small; float small_near, small_side; } g_count;
static float g_small, g_small_from;   /* DES_CULL_SMALL, DES_CULL_SMALL_FROM */

/* DES_CULL_WHY=1: what kept each mesh in, in cull_hidden's own order. */
enum { W_HIDDEN, W_NEAR, W_PART, W_OUT, W_SEEN, W_FRONT, W_FAST, W_MARGIN, W_NOTYET, W_N };
static struct { unsigned n[W_N], images, age; double moved; } g_wn;
static int g_whynot;
static int why_kept(const CullDepth *s, const CullBox *b, float moved, int edges)
{
    if (cull_hidden(s, b, moved, edges)) return W_HIDDEN;
    const CullRect r = cull_project(&s->vp, b, (float)s->w, (float)s->h);
    if (r.near_plane) return W_NEAR;
    if (r.x1 < 0 || r.y1 < 0 || r.x0 > (float)s->w || r.y0 > (float)s->h) return W_OUT;
    if (!cull_hidden(s, b, 0, 1)) {                     /* (as if the eye had not moved, and what is outside counted for nothing) */
        const CullDepth c = *s;
        int x0 = (int)floorf(r.x0) - 1, x1 = (int)floorf(r.x1) + 1, y0 = (int)floorf(r.y0) - 1, y1 = (int)floorf(r.y1) + 1;
        x0 = x0 < 0 ? 0 : x0; y0 = y0 < 0 ? 0 : y0; x1 = x1 >= c.w ? c.w - 1 : x1; y1 = y1 >= c.h ? c.h - 1 : y1;
        for (int y = y0; y <= y1; y++) for (int x = x0; x <= x1; x++) if (!(c.d[y * c.pitch + x] < r.z)) return W_SEEN;
        return W_FRONT;
    }
    if (!edges && (r.x0 < 0 || r.y0 < 0 || r.x1 > (float)s->w || r.y1 > (float)s->h)) return W_PART;
    return cull_hidden(s, b, 0.05f, edges) ? W_MARGIN : W_FAST;   /* (the margin; W_FAST: even five centimetres are too much) */
}

/* HighGraphics, in a pass of the scene: 1 hidden, 2 out of the view, 3 in it, 0 cannot be told. *said: what is kept of the
 * mesh, or NULL. */
static int judge(uint32_t params, uint32_t bones, uint32_t context, uint32_t mesh, const Judged **said)
{
    static unsigned image = ~0u;
    static uint32_t camera;
    static CullMat vp;
    static CullDepth depth;
    static float moved;
    static int usable, edges;
    const unsigned now = nx_port_images();
    if (now != image || camera != t_camera) {
        if (now != image) g_count.images++;
        image = now;
        camera = t_camera;
        const CullMat m50 = mat_at(camera + 0x50), m90 = mat_at(camera + 0x90);
        vp = cull_mul(&m50, &m90);
        const unsigned n = __atomic_load_n(&g_depths, __ATOMIC_ACQUIRE), k = (n - 1) % DEPTHS;
        usable = n > 0 && now - g_depth[k].image <= 4;
        if (!usable) g_count.nodepth++;
        else {
            const float *m = g_depth[k].m;
            depth = (CullDepth){g_depth[k].d, DEPTH_W, DEPTH_W, DEPTH_H, {{{0}}}};
            memcpy(&depth.vp, m, sizeof depth.vp);
            float turn = 0, far = 0;
            for (int r = 0; r < 3; r++) {
                const float e = bef(camera + 0x40 + 4u * (uint32_t)r) - m[16 + r];
                far += e * e;
                for (int c = 0; c < 4; c++) turn += fabsf(vp.m[r][c] - depth.vp.m[r][c]);
            }
            moved = sqrtf(far);
            edges = turn < 0.01f && moved < 0.01f;
            if (edges) moved = 0;
            /* Another place altogether: no answer. How far the camera has turned does not matter: each box is judged in the
             * depth's own picture, from the depth's own eye, and a part of it outside that picture is not known. Until
             * 2026-12-22 a turn of more than 1.5 (about four degrees an image: the stick held) gave no answer either, one image
             * in two, and nothing was left out while the camera turned (DES_CULL_TURN=1.5: as before). */
            if (!(moved < 2.0f) || !(turn < g_turn)) { usable = 0; g_count.jumps++; }
            if (g_whynot) { g_wn.images++; g_wn.moved += (double)sqrtf(far); g_wn.age += now - g_depth[k].image; }
        }
    }
    *said = NULL;
    if (!camera || !heap(bones)) { g_count.unsure++; return 0; }
    const uint32_t mats = be32(bones + 0xC);
    unsigned i = ((mesh >> 2) ^ (mats >> 4) * 31u) * 2654435761u >> 19, tries = 0;
    while (g_judged[i].mesh && (g_judged[i].mesh != mesh || g_judged[i].mats != mats)) {
        if (image - g_judged[i].image > 60 || ++tries > 32) {   /* (not drawn for two seconds: its place is taken) */
            g_judged[i].mesh = 0;
            break;
        }
        i = (i + 1) % JUDGED;
    }
    Judged *const e = &g_judged[i];
    const uint32_t handle = be32(mesh), first = be32(mesh + 0x14) + be32(mesh + 0x18), count = be32(mesh + 0x1C);
    const int fresh = !e->mesh, other = fresh || e->handle != handle || e->first != first || e->count != count;
    if (fresh || image - e->image > 1) {
        e->behind = 0;
        e->what = 3;
        e->mesh = mesh;
        e->mats = mats;
        e->image = image - 1;
    }
    if (other || e->moving || image - e->asked >= 8) {
        const MeshBox *const m = mesh_box(context, mesh);
        const uint32_t at = m ? m->data - 0xC0000000u : 0;
        if (other) { e->handle = handle; e->first = first; e->count = count; e->moving = 0; }
        else if (e->ok && (!m || at != e->at || memcmp(&e->box, &m->box, sizeof e->box))) e->moving = 1;
        e->at = at;
        e->ok = m && m->ok;
        if (m) e->box = m->box;
        e->asked = other ? image - (i & 7) : image;   /* (an eighth of them an image) */
    }
    *said = e;
    CullBox b;
    if (be32(params + 0x88) || !e->ok || !heap(mats) || !box_world(&e->box, mesh, be32(params + 4), mats, be32(bones + 8), &b)) {
        g_count.unsure++;
        return 0;
    }
    for (int k = 0; k < 3; k++) { b.lo[k] -= 0.1f; b.hi[k] += 0.1f; }   /* (leaves move in their vertex program) */
    if (cull_beyond(&vp, &b)) { g_count.out++; return 2; }
    if (e->image != image) {    /* (once an image: the other passes have the same answer) */
        const int hidden = usable && cull_hidden(&depth, &b, moved, edges);
        e->image = image;
        e->behind = !hidden ? 0 : e->behind < 100 ? e->behind + 1 : 100;
        if (g_whynot && usable) {
            const int w = why_kept(&depth, &b, moved, edges);
            g_wn.n[w == W_HIDDEN && e->behind < 3 ? W_NOTYET : w]++;
        }
        if (g_check && e->behind)
            why_hidden(e->at, &b, &depth, &vp, g_depth[(__atomic_load_n(&g_depths, __ATOMIC_ACQUIRE) - 1) % DEPTHS].image, moved, edges);
        const int was = e->what;
        e->what = e->behind >= 3 ? 1 : 3;
        if (g_small > 0 && e->what == 3) {   /* (a quarter larger to come back, or one at the edge would flicker) */
            CullBox s = b;
            for (int k = 0; k < 3; k++) { s.lo[k] += 0.1f; s.hi[k] -= 0.1f; }
            const float d = cull_distance(&vp, &s);
            if (d > (was == 4 ? g_small_from * 0.9f : g_small_from)) {
                const CullRect r = cull_project(&vp, &s, 1280.0f, 720.0f);
                if (!r.near_plane && cull_size(&r) < (was == 4 ? g_small * 1.25f : g_small)) {
                    e->what = 4;
                    if (!g_count.small_near || d < g_count.small_near) g_count.small_near = d;
                    for (int k = 0; k < 3; k++)
                        if (s.hi[k] - s.lo[k] > g_count.small_side) g_count.small_side = s.hi[k] - s.lo[k];
                }
            }
        }
    }
    if (e->what == 4) g_count.small++;
    else if (e->what == 1) g_count.hidden++;
    else g_count.in++;
    return e->what;
}

static void mesh_stats(uint32_t params, uint32_t bones, uint32_t context, uint32_t mesh)
{
    enum { M_ALL, M_NOBOX, M_STRAY, M_NEAR, M_OUT, M_2, M_4, M_8, M_16, M_BIG, M_KINDS };
    static struct { uint32_t flags, camera; unsigned n[M_KINDS]; } pass[PASSES];
    static unsigned npass, first_image, told;
    const unsigned image = nx_port_images();
    if (image - first_image >= 300) {
        const float im = (float)(image - first_image);
        for (unsigned i = 0; i < npass; i++) {
            const unsigned *n = pass[i].n;
            nx_log("cull: meshes in %08x camera %08x: %.1f an image; no box %.1f, not in the entity's %.1f, near %.1f, "
                   "outside %.1f, under 2 px %.1f, 4 px %.1f, 8 px %.1f, 16 px %.1f, larger %.1f\n", pass[i].flags,
                   pass[i].camera, n[M_ALL] / im, n[M_NOBOX] / im, n[M_STRAY] / im, n[M_NEAR] / im, n[M_OUT] / im,
                   n[M_2] / im, n[M_4] / im, n[M_8] / im, n[M_16] / im, n[M_BIG] / im);
        }
        npass = 0;
        first_image = image;
    }
    unsigned p = 0;
    while (p < npass && (pass[p].flags != t_flags || pass[p].camera != t_camera)) p++;
    if (p == npass) {
        if (npass == PASSES) return;
        memset(&pass[p], 0, sizeof pass[p]);
        pass[p].flags = t_flags;
        pass[p].camera = t_camera;
        npass++;
    }
    unsigned *n = pass[p].n;
    CullBox b;
    n[M_ALL]++;
    if (!t_camera || !mesh_world(params, bones, context, mesh, &b)) { n[M_NOBOX]++; return; }
    int in = 1;
    for (int i = 0; i < 3; i++)
        in &= b.lo[i] >= bef(t_entity + 0x70 + 4u * (uint32_t)i) - 0.1f && b.hi[i] <= bef(t_entity + 0x80 + 4u * (uint32_t)i) + 0.1f;
    if (!in) {
        n[M_STRAY]++;
        if (told < 12 && image > 1500 && t_flags == 0x100 && image % 20 == 0) {
            told++;
            nx_log("cull: mesh %08x in %08x: %.2f %.2f %.2f to %.2f %.2f %.2f, the entity %.2f %.2f %.2f to %.2f %.2f %.2f\n",
                   mesh, t_flags, b.lo[0], b.lo[1], b.lo[2], b.hi[0], b.hi[1], b.hi[2], bef(t_entity + 0x70),
                   bef(t_entity + 0x74), bef(t_entity + 0x78), bef(t_entity + 0x80), bef(t_entity + 0x84), bef(t_entity + 0x88));
        }
    }
    const CullMat m50 = mat_at(t_camera + 0x50), m90 = mat_at(t_camera + 0x90), vp = cull_mul(&m50, &m90);
    const int beyond = cull_beyond(&vp, &b);
    if (beyond) { n[M_OUT]++; return; }
    const CullRect r = cull_project(&vp, &b, 1280.0f, 720.0f);
    if (r.near_plane) { n[M_NEAR]++; return; }
    const float px = cull_size(&r);
    n[px < 2 ? M_2 : px < 4 ? M_4 : px < 8 ? M_8 : px < 16 ? M_16 : M_BIG]++;
}

static void settings(void)
{
    static int read;
    if (read) return;
    read = 1;
    const char *st = getenv("DES_CULL_STATS"), *occ = getenv("DES_CULL_OCC"), *check = getenv("DES_CULL_CHECK");
    g_stats = st && atoi(st) > 0;
    /* DES_CULL_SMALL=<pixels> (0, the default: none): a mesh of the scene's opaque passes whose box is smaller than that on a
     * 1280x720 picture, both ways, is left out. What stands far, seen as a few pixels, costs as much CPU as what stands near.
     * DES_CULL_SMALL_FROM=<m> (20): none nearer than that. By the size alone a splinter under 7 cm went at 5 m, at the
     * player's feet, and what is broken would have lost its small pieces at once (the user's remark, 2026-12-23). */
    { const char *s = getenv("DES_CULL_SMALL"); g_small = s ? (float)atof(s) : 0; }
    { const char *s = getenv("DES_CULL_SMALL_FROM"); g_small_from = s ? (float)atof(s) : 20.0f; }
    g_check = check && atoi(check) > 0;
    g_occ = g_check || !occ || atoi(occ) > 0;   /* (on unless DES_CULL_OCC=0) */
    { const char *j = getenv("DES_CULL_JUMPS"); g_jumps = j && atoi(j) > 0; }
    { const char *j = getenv("DES_CULL_WHY"); g_whynot = j && atoi(j) > 0; }
    { const char *j = getenv("DES_CULL_TURN"); if (j && atof(j) > 0) g_turn = (float)atof(j); }
    if (g_jumps) nx_log("cull: meshes that go and come back are told (DES_CULL_JUMPS)\n");
    if (g_jumps) g_rsx_draw_watch = draw_watch;
    { const char *w = getenv("DES_CULL_WATCH_AT");
      g_wat_on = w && (sscanf(w, "%f,%f,%f,%f", &g_wat[0], &g_wat[1], &g_wat[2], &g_wat[3]) == 4 ||
                       sscanf(w, "%f/%f/%f/%f", &g_wat[0], &g_wat[1], &g_wat[2], &g_wat[3]) == 4);   /* (x/y/z/r too) */
      { const char *r = getenv("DES_CULL_WATCH_ROWS"); g_near_rows = r && atoi(r) > 0; }
      { const char *b = getenv("DES_CULL_BONES");
        if (b && !strncmp(b, "near:", 5)) g_bone_near = (float)atof(b + 5); }
      for (const char *b = getenv("DES_CULL_BONES"); b && *b && strncmp(b, "near:", 5) && g_nbone < BONES;) {
          char *e;
          const unsigned long v = strtoul(b, &e, 16);
          if (e == b) break;
          g_bone_at[g_nbone++] = (uint32_t)v;
          b = *e ? e + 1 : e;
      }
      if (g_nbone || g_bone_near > 0) nx_log("cull: the bones of %d meshes are followed, and of those within %.1f m (DES_CULL_BONES)\n", g_nbone, g_bone_near);
      if (g_wat_on) nx_log("cull: the draws within %.1f of %.2f %.2f %.2f are followed (DES_CULL_WATCH_AT)\n", g_wat[3], g_wat[0], g_wat[1], g_wat[2]); }
    if (g_stats) nx_log("cull: the models' subsets and meshes counted by pass (DES_CULL_STATS)\n");
    if (!g_occ) return;
    nx_log("cull: the meshes hidden or out of the view are %s\n", g_check ? "judged, and drawn (DES_CULL_CHECK)" : "left out (DES_CULL_OCC)");
    g_rsx_census_what = said_what;
    g_rsx_scene_matrix = scene_matrix;
    g_rsx_scene_depth = scene_depth;
    if (g_check) g_rsx_census_wrong = census_wrong;
}

/* DES_CULL_JUMPS=1 (a diagnostic, any pass): a mesh whose box goes somewhere and comes back the next image (A, B, A),
 * as the matrices HighGraphics reads give it: the log says which, where, and how often. The broken objects' pieces at the
 * Palace's stairs show now standing, now lying on the console, not on a fast PC (2026-12-15): are the matrices the game
 * hands the draw what flickers, or what the draw makes of them? */
#define JUMPS 4096
static struct { uint32_t mesh, entity, mats[3], at; unsigned image; float c[3][3]; int n; unsigned moves, told; float far; } g_jump[JUMPS];

/* With DES_CULL_JUMPS: the draws (RSX thread) of the meshes near the eye, by their vertices' offset: does what a draw is
 * given (its vertex constants' rows 8-10, the first bone from the eye) change from one frame to the next? */
#define WATCH 64
static uint32_t g_watch_at[WATCH];
static int g_nwatch;
static struct { uint32_t at, frame, pass; int k; float r[12], cam[3]; unsigned draws, frames, changes, counts; int last_n, n; } g_ws[WATCH * 4 * 4];
extern void (*g_rsx_draw_watch)(const float (*constants)[4], uint32_t vdata, uint32_t frame, uint32_t pass);

/* DES_CULL_WATCH_AT="x,y,z,r" or "x/y/z/r" (with DES_CULL_JUMPS): every draw whose bone stands within r of that point of the world (the
 * eye from HighGraphics, the bone from the eye in the draw's rows 8-10), frame by frame: what comes, goes or moves there. */
#define NEAR_ROWS 468
extern uint32_t g_rsx_draw_watch_count;
typedef struct { uint32_t at, pass, n; float p[3], r[3]; uint32_t row[NEAR_ROWS]; } Near;   /* (n: its indices or vertices) */   /* (row: each constant row's hash) */
static Near g_near[2][256];
static int g_nnear[2];
static uint32_t g_near_frame;
static unsigned g_near_told, g_near_frames, g_near_diff;

static int near_same(const Near *a, const Near *b)
{
    float d = 0;
    for (int i = 0; i < 3; i++) d += fabsf(a->p[i] - b->p[i]) + fabsf(a->r[i] - b->r[i]);
    return a->at == b->at && a->pass == b->pass && a->n == b->n && d < 0.3f;   /* (a character's breath is not a jump) */
}

/* The rows whose constants differ between two draws of a mesh, as "first-last (n)". */
static void near_rows(const Near *a, const Near *b, char *out, int size)
{
    int lo = -1, hi = -1, n = 0;
    for (int i = 0; i < NEAR_ROWS; i++)
        if (a->row[i] != b->row[i]) { if (lo < 0) lo = i; hi = i; n++; }
    snprintf(out, (size_t)size, lo < 0 ? "none" : "%d-%d (%d)", lo, hi, n);
}

static void near_frame_done(void)
{
    const Near *was = g_near[(g_near_frame + 1) & 1], *now = g_near[g_near_frame & 1];
    const int nw = g_nnear[(g_near_frame + 1) & 1], nn = g_nnear[g_near_frame & 1];
    g_near_frames++;
    int diff = 0;
    for (int i = 0; i < nn; i++) { int m = 0; for (int j = 0; j < nw && !m; j++) m = near_same(&now[i], &was[j]); diff += !m; }
    for (int j = 0; j < nw; j++) { int m = 0; for (int i = 0; i < nn && !m; i++) m = near_same(&now[i], &was[j]); diff += !m; }
    /* Matched, but other constants differ: the rows (the camera's 0-7 aside) */
    for (int i = 0; i < nn; i++)
        for (int j = 0; j < nw; j++)
            if (near_same(&now[i], &was[j])) {
                int other = 0, still = 1;   /* (a mesh that does not move, whose other constants change) */
                for (int r = 8; r < 11; r++) still &= now[i].row[r] == was[j].row[r];
                for (int r = 11; r < NEAR_ROWS && still && g_near_rows; r++) other |= now[i].row[r] != was[j].row[r];
                if (other) {
                    diff++;
                    if (g_near_told++ < 60) {
                        char rows[48];
                        near_rows(&now[i], &was[j], rows, sizeof rows);
                        nx_log("cull: near, frame %u: %08x at %.2f %.2f %.2f, its constants changed, rows %s\n", g_near_frame,
                               now[i].at, now[i].p[0], now[i].p[1], now[i].p[2], rows);
                    }
                }
                break;
            }
    if (!diff) return;
    g_near_diff++;
    if (g_near_told >= 60) return;
    for (int i = 0; i < nn; i++) {
        int m = 0;
        for (int j = 0; j < nw && !m; j++) m = near_same(&now[i], &was[j]);
        if (!m && g_near_told++ < 60)
            nx_log("cull: near, frame %u: came %08x (%u) pass %u at %.2f %.2f %.2f, rows %.2f %.2f %.2f (%d draws there, %d before)\n",
                   g_near_frame, now[i].at, now[i].n, now[i].pass, now[i].p[0], now[i].p[1], now[i].p[2], now[i].r[0], now[i].r[1], now[i].r[2],
                   nn, nw);
    }
    for (int j = 0; j < nw; j++) {
        int m = 0;
        for (int i = 0; i < nn && !m; i++) m = near_same(&now[i], &was[j]);
        if (!m && g_near_told++ < 60)
            nx_log("cull: near, frame %u: went %08x (%u) pass %u at %.2f %.2f %.2f, rows %.2f %.2f %.2f\n", g_near_frame,
                   was[j].at, was[j].n, was[j].pass, was[j].p[0], was[j].p[1], was[j].p[2], was[j].r[0], was[j].r[1], was[j].r[2]);
    }
}

static void near_watch(const float (*c)[4], uint32_t at, uint32_t frame, uint32_t pass)
{
    if (frame != g_near_frame) {
        if (g_near_frame + 1 == frame) near_frame_done();
        if (g_near_frames >= 300) {
            nx_log("cull: near %.2f %.2f %.2f: %u frames, %u differ from the one before\n", g_wat[0], g_wat[1], g_wat[2],
                   g_near_frames, g_near_diff);
            g_near_frames = g_near_diff = 0;
            g_near_told = 0;   /* (each window has its own lines: the first ones go while the camera is put in place) */
        }
        g_near_frame = frame;
        g_nnear[frame & 1] = 0;
    }
    if (pass != 1 && pass != 2) return;   /* (opaque and blended: not the shadow map) */
    if (fabsf(c[8][3]) + fabsf(c[9][3]) + fabsf(c[10][3]) < 0.1f) return;   /* (what is drawn at the eye: effects, the screen) */
    float p[3], d = 0;
    const int at_eye = !g_wat[0] && !g_wat[1] && !g_wat[2];   /* (0/0/0/r: around the eye) */
    for (int i = 0; i < 3; i++) {
        p[i] = g_eye[i] + c[8 + i][3];
        const float o = at_eye ? g_eye[i] : g_wat[i];
        d += (p[i] - o) * (p[i] - o);
    }
    if (d > g_wat[3] * g_wat[3] || g_nnear[frame & 1] >= 256) return;
    Near *n = &g_near[frame & 1][g_nnear[frame & 1]++];
    n->at = at; n->pass = pass; n->n = g_rsx_draw_watch_count;
    for (int i = 0; i < 3; i++) { n->p[i] = p[i]; n->r[i] = c[8][i]; }
    for (int r = 0; r < NEAR_ROWS; r++) {
        uint32_t h = 2166136261u, w[4];
        memcpy(w, c[r], sizeof w);
        for (int k = 0; k < 4; k++) h = (h ^ w[k]) * 16777619u;
        n->row[r] = h;
    }
}

/* DES_CULL_BONES="at/at/..." (with DES_CULL_JUMPS): those meshes' constant rows 11-199 (their bones), frame by frame, for the
 * first two draws of each in the opaque pass: how far they move from one frame to the next, and whether a frame's values
 * leave and come back the frame after (A-B-A: a palette stale or half written for one frame). */
#define BONE_LO 11
#define BONE_HI 200
static struct {
    uint32_t frame[3];
    int n, seen;
    float v[3][BONE_HI - BONE_LO][4];
    unsigned frames, moved, big, aba, told;
    float most;
} g_bone[BONES][4];
static uint32_t g_bone_frame[BONES];
static int g_bone_k[BONES];

static float bone_diff(const float (*a)[4], const float (*b)[4], int *row)
{
    float m = 0;
    for (int r = 0; r < BONE_HI - BONE_LO; r++)
        for (int i = 0; i < 4; i++) {
            const float d = fabsf(a[r][i] - b[r][i]);
            if (d > m || d != d) { m = d != d ? 1e9f : d; *row = r + BONE_LO; }
        }
    return m;
}

/* DES_CULL_BONES_FIND=<n> (with DES_CULL_BONES): the first n times a followed mesh's bones move more than 0.05 in a frame,
 * the row that moved most, as this frame and the frame before had it, is looked for in every mapped page of guest memory,
 * as 16 bytes (four floats) big- and little-endian, then 12 (the first three): where the game keeps the palette that goes
 * into the command buffer, for a write watch on it (PPU_WWATCH, SPU_PUT_WATCH, SPU_DMA_WATCH). Each search reads up to
 * 4 GB: a frame or more of the RSX thread. */
extern unsigned char g_vm_page_bitmap[65536 / 8];   /* runtime/spu/spu_vm_pagemap.c */
static int g_bone_find = -1;
static void bone_find(const float *v, int row, uint32_t frame, const char *which)
{
    for (int len = 16; len >= 12; len -= 4)
        for (int be = 1; be >= 0; be--) {
            uint8_t pat[16];
            for (int i = 0; i < len / 4; i++) {
                uint32_t w; memcpy(&w, &v[i], 4);
                if (be) w = __builtin_bswap32(w);
                memcpy(pat + i * 4, &w, 4);
            }
            unsigned hits = 0;
            for (uint32_t pg = 1; pg < 0x10000u; pg++) {
                if (!((g_vm_page_bitmap[pg >> 3] >> (pg & 7)) & 1)) continue;
                const uint8_t *const page = vm_base + ((size_t)pg << 16);
                const uint8_t *a = page;
                while ((a = memmem(a, (size_t)(page + 0x10000 - a), pat, (size_t)len)) != NULL) {
                    const uint32_t ea = (uint32_t)(a - vm_base);
                    if (hits++ < 24) nx_log("cull: bones find frame %u row %d (%s) %d bytes %s: at %08x\n", frame, row, which, len,
                                            be ? "BE" : "LE", ea);
                    a += 4;
                    if (a >= page + 0x10000) break;
                }
            }
            nx_log("cull: bones find frame %u row %d (%s, %.4f %.4f %.4f %.4f) %d bytes %s: %u places\n", frame, row, which,
                   v[0], v[1], v[2], v[3], len, be ? "BE" : "LE", hits);
            if (hits && len == 16) return;
        }
}

static void bone_watch(const float (*c)[4], uint32_t at, uint32_t frame, uint32_t pass)
{
    if (pass != 1) return;
    int w = -1;
    for (int i = 0; i < g_nbone; i++) if (g_bone_at[i] == at) { w = i; break; }
    if (w < 0 && g_bone_near > 0 && g_nbone < BONES && at >= 0x01000000u) {
        float d = 0;
        for (int i = 0; i < 3; i++) d += c[8 + i][3] * c[8 + i][3];
        if (d < g_bone_near * g_bone_near && d > 0.01f) {
            w = g_nbone;
            g_bone_at[w] = at;
            __atomic_store_n(&g_nbone, g_nbone + 1, __ATOMIC_RELEASE);
            nx_log("cull: bones: %08x followed, %.2f %.2f %.2f from the eye\n", at, c[8][3], c[9][3], c[10][3]);
        }
    }
    if (w < 0) return;
    if (g_bone_frame[w] != frame) { g_bone_frame[w] = frame; g_bone_k[w] = 0; }
    const int k = g_bone_k[w]++;
    if (k >= 4) return;
    typeof(g_bone[0][0]) *b = &g_bone[w][k];
    const int now = (int)(frame % 3), was = (int)((frame + 2) % 3), before = (int)((frame + 1) % 3);
    memcpy(b->v[now], c[BONE_LO], sizeof b->v[now]);
    b->frame[now] = frame;
    if (b->frame[was] + 1 == frame) {
        int row = 0, row2 = 0;
        const float d1 = bone_diff((const float (*)[4])b->v[now], (const float (*)[4])b->v[was], &row);
        b->frames++;
        if (d1 > 1e-4f) b->moved++;
        if (d1 > b->most) b->most = d1;
        if (d1 > 0.05f) {
            b->big++;
            const int two = b->frame[before] + 2 == frame;
            const float d2 = two ? bone_diff((const float (*)[4])b->v[now], (const float (*)[4])b->v[before], &row2) : -1;
            if (two && d2 < 1e-3f) b->aba++;
            if (g_bone_find < 0) { const char *e = getenv("DES_CULL_BONES_FIND"); g_bone_find = e ? atoi(e) : 0; }
            if (g_bone_find > 0 && k == 0 && frame > 60) {
                g_bone_find--;
                bone_find(b->v[now][row - BONE_LO], row, frame, "this frame");
                bone_find(b->v[was][row - BONE_LO], row, frame, "the frame before");
            }
            if (b->told++ < 40) {
                const float *o = b->v[was][row - BONE_LO], *n = b->v[now][row - BONE_LO];
                nx_log("cull: bones %08x #%d frame %u: moved %.3f at row %d (%.3f %.3f %.3f %.3f -> %.3f %.3f %.3f %.3f), "
                       "%.4f from two frames before%s\n", at, k, frame, d1, row, o[0], o[1], o[2], o[3], n[0], n[1], n[2], n[3], d2,
                       two && d2 < 1e-3f ? " (A-B-A)" : "");
            }
        }
    }
    if (b->frames >= 300) {
        /* DES_CULL_BONES_DUMP=1: with each summary, the whole bank as this draw had it (rows 0-199, the zero rows left
         * out), to set the console beside Ryujinx once the scene has settled (tools/os_compare.py) */
        static int dump = -1;
        if (dump < 0) { const char *e = getenv("DES_CULL_BONES_DUMP"); dump = e && atoi(e) > 0; }
        if (dump)
            for (int r = 0; r < BONE_HI; r++)
                if (c[r][0] != 0 || c[r][1] != 0 || c[r][2] != 0 || c[r][3] != 0)
                    nx_log("cull: dump %08x #%d frame %u row %d: %.5f %.5f %.5f %.5f\n", at, k, frame, r, c[r][0], c[r][1], c[r][2],
                           c[r][3]);
        nx_log("cull: bones %08x #%d: %u frames, %u moved, %u moved more than 0.05 (%u came back the frame after), most %.4f\n", at,
               k, b->frames, b->moved, b->big, b->aba, b->most);
        b->frames = b->moved = b->big = b->aba = b->told = 0;
        b->most = 0;
    }
}

static void draw_watch(const float (*c)[4], uint32_t at, uint32_t frame, uint32_t pass)
{
    if (g_wat_on) near_watch(c, at, frame, pass);
    if (g_nbone || g_bone_near > 0) bone_watch(c, at, frame, pass);
    int w = -1;
    const int nw = __atomic_load_n(&g_nwatch, __ATOMIC_ACQUIRE);
    for (int i = 0; i < nw; i++) if (g_watch_at[i] == at) { w = i; break; }
    if (w < 0 || pass > 3) return;
    /* (one state by mesh and pass; the n-th draw of it in a frame is told apart by n) */
    static struct { uint32_t frame; int n; } occ[WATCH][4];
    if (occ[w][pass].frame != frame) { occ[w][pass].frame = frame; occ[w][pass].n = 0; }
    const int k = occ[w][pass].n++;
    if (k >= 4) return;
    /* (each of the first four draws of a mesh in a pass and a frame followed on its own; the first's state counts them) */
    typeof(g_ws[0]) *e = &g_ws[((w * 4 + (int)pass) * 4 + k) % (WATCH * 4 * 4)];
    if (k) { typeof(g_ws[0]) *f = &g_ws[((w * 4 + (int)pass) * 4) % (WATCH * 4 * 4)]; if (f->frame == frame) f->n = k + 1; }
    float r[12], cam[3];
    for (int i = 0; i < 12; i++) r[i] = c[8 + i / 4][i % 4];
    for (int i = 0; i < 3; i++) cam[i] = c[i][0];
    if (e->at == at && e->frame + 1 == frame) {
        e->frames++;
        if (e->last_n != e->n) e->counts++;
        float d = 0, dc = 0;
        for (int i = 0; i < 12; i++) d += fabsf(r[i] - e->r[i]);
        for (int i = 0; i < 3; i++) dc += fabsf(cam[i] - e->cam[i]);
        if (d > 0.01f && dc < 0.001f) {
            if (e->changes++ < 6 || (at >= 0x06831000u && at <= 0x06844000u && e->changes < 60))
                nx_log("cull: draw of %08x (pass %u, #%d) changed at frame %u, camera still: from the eye %.2f %.2f %.2f -> %.2f %.2f %.2f; "
                       "rows 8-10 %.3f %.3f %.3f / %.3f %.3f %.3f -> %.3f %.3f %.3f / %.3f %.3f %.3f; draws a frame %d then %d\n",
                       at, pass, k, frame, e->r[3], e->r[7], e->r[11], r[3], r[7], r[11], e->r[0], e->r[1], e->r[2], e->r[4],
                       e->r[5], e->r[6], r[0], r[1], r[2], r[4], r[5], r[6], e->last_n, e->n);
        }
    } else if (e->at != at) { e->changes = e->frames = e->counts = 0; }
    else if (e->frame + 1 != frame && at >= 0x06831000u && at <= 0x06844000u && e->frame + 1 < frame && e->changes < 60) {
        e->changes++;   /* (the debris of the Palace's stairs, 2026-12-15: a draw that was missing) */
        nx_log("cull: draw of %08x (pass %u, #%d) missing in frames %u to %u, back at %.2f %.2f %.2f from the eye (was %.2f %.2f %.2f)\n",
               at, pass, k, e->frame + 1, frame - 1, r[3], r[7], r[11], e->r[3], e->r[7], e->r[11]);
    }
    e->at = at; e->frame = frame; e->pass = pass;
    e->last_n = e->n; e->n = 1;
    memcpy(e->r, r, sizeof r); memcpy(e->cam, cam, sizeof cam);
    if (frame % 300 == 0)
        nx_log("cull: watch %08x pass %u #%d: %u frames followed, %u changed with the camera still, %u changed their number of "
               "draws; at %.2f %.2f %.2f from the eye\n", at, pass, k, e->frames, e->changes, e->counts, r[3], r[7], r[11]);
}
static struct { unsigned images, seen, back, told; } g_jc;

static void jumps(uint32_t params, uint32_t bones, uint32_t context, uint32_t mesh)
{
    CullBox b;
    if (!mesh_world(params, bones, context, mesh, &b)) return;
    const unsigned now = nx_port_images();
    static unsigned last;
    if (t_camera) for (int r = 0; r < 3; r++) g_eye[r] = bef(t_camera + 0x40 + 4u * (uint32_t)r);
    if (now != last) {
        last = now;
        if (++g_jc.images >= 300) {
            nx_log("cull: jumps: %u meshes followed, %u went and came back (A B A) in %u images\n", g_jc.seen, g_jc.back, g_jc.images);
            /* The meshes that moved in more than a tenth of the images: what jitters (the camera aside, a still scene's
             * meshes do not move). */
            for (unsigned k = 0, said = 0; k < JUMPS; k++)
                if (g_jump[k].mesh && g_jump[k].moves * 10 > g_jc.images && said++ < 20)
                    nx_log("cull: moving %08x entity %08x: %u moves of up to %.2f in %u images, now at %.2f %.2f %.2f (mats %08x)\n",
                           g_jump[k].mesh, g_jump[k].entity, g_jump[k].moves, g_jump[k].far, g_jc.images, g_jump[k].c[0][0],
                           g_jump[k].c[0][1], g_jump[k].c[0][2], g_jump[k].mats[0]);
            if (t_camera) {   /* the eye, and what is near it: the pieces at the player's feet */
                float eye[3];
                for (int r = 0; r < 3; r++) eye[r] = bef(t_camera + 0x40 + 4u * (uint32_t)r);
                nx_log("cull: near the eye %.2f %.2f %.2f (8 m):\n", eye[0], eye[1], eye[2]);
                for (unsigned k = 0, said = 0; k < JUMPS; k++) {
                    if (!g_jump[k].mesh || nx_port_images() - g_jump[k].image > 2) continue;
                    float d = 0;
                    for (int r = 0; r < 3; r++) d += (g_jump[k].c[0][r] - eye[r]) * (g_jump[k].c[0][r] - eye[r]);
                    if (d < 36.0f && g_jump[k].at && g_nwatch < WATCH) {
                        int have = 0;
                        for (int w = 0; w < g_nwatch; w++) have |= g_watch_at[w] == g_jump[k].at;
                        if (!have) { g_watch_at[g_nwatch] = g_jump[k].at; __atomic_store_n(&g_nwatch, g_nwatch + 1, __ATOMIC_RELEASE); }
                    }
                    if (d < 64.0f && said++ < 60)
                        nx_log("cull:   %08x entity %08x at %.2f %.2f %.2f, %.1f m: %u moves of up to %.2f (mats %08x, vertices %08x)\n",
                               g_jump[k].mesh, g_jump[k].entity, g_jump[k].c[0][0], g_jump[k].c[0][1], g_jump[k].c[0][2],
                               sqrtf(d), g_jump[k].moves, g_jump[k].far, g_jump[k].mats[0], g_jump[k].at);
                }
            }
            for (unsigned k = 0; k < JUMPS; k++) { g_jump[k].moves = 0; g_jump[k].far = 0; }
            g_jc.images = g_jc.seen = g_jc.back = 0;
        }
    }
    const uint32_t mats = be32(bones + 0xC);   /* (a mesh is known by its entity: the matrices may be in turn in two places) */
    unsigned i = ((mesh >> 2) ^ (t_entity >> 4) * 31u) * 2654435761u >> 20, tries = 0;
    while (g_jump[i].mesh && (g_jump[i].mesh != mesh || g_jump[i].entity != t_entity)) {
        if (now - g_jump[i].image > 60 || ++tries > 32) { g_jump[i].mesh = 0; break; }
        i = (i + 1) % JUMPS;
    }
    if (!g_jump[i].mesh) {
        g_jump[i].mesh = mesh; g_jump[i].entity = t_entity; g_jump[i].n = 0; g_jump[i].image = now - 2;
        g_jump[i].moves = 0; g_jump[i].far = 0;
        { const MeshBox *e = mesh_box(context, mesh); g_jump[i].at = e ? e->data - 0xC0000000u : 0; }
        g_jc.seen++;
    }
    if (g_jump[i].image == now) return;   /* (once an image) */
    if (now - g_jump[i].image > 1) g_jump[i].n = 0;
    g_jump[i].image = now;
    memmove(g_jump[i].c[1], g_jump[i].c[0], sizeof g_jump[i].c[0] * 2);
    memmove(&g_jump[i].mats[1], &g_jump[i].mats[0], sizeof g_jump[i].mats[0] * 2);
    g_jump[i].mats[0] = mats;
    for (int k = 0; k < 3; k++) g_jump[i].c[0][k] = (b.lo[k] + b.hi[k]) * 0.5f;
    if (g_jump[i].n < 3) g_jump[i].n++;
    if (g_jump[i].n < 2) return;
    float ab = 0, ac = 0;
    for (int k = 0; k < 3; k++) {
        ab += fabsf(g_jump[i].c[0][k] - g_jump[i].c[1][k]);
        ac += fabsf(g_jump[i].c[0][k] - g_jump[i].c[2][k]);
    }
    if (ab > 0.02f) { g_jump[i].moves++; if (ab > g_jump[i].far) g_jump[i].far = ab; }
    if (g_jump[i].n < 3) return;
    if (!(ab > 0.3f && ac < 0.05f)) return;
    g_jc.back++;
    if (g_jc.told++ < 200) {
        const uint32_t bone = be32(mesh + 0x34) >> 16;
        nx_log("cull: jump %u: mesh %08x (bone %u of %u) entity %08x pass %08x: %.2f %.2f %.2f (mats %08x), then %.2f %.2f %.2f "
               "(%08x), then back (%08x)\n", now, mesh, bone, be32(bones + 8), t_entity, t_flags, g_jump[i].c[2][0],
               g_jump[i].c[2][1], g_jump[i].c[2][2], g_jump[i].mats[2], g_jump[i].c[1][0], g_jump[i].c[1][1], g_jump[i].c[1][2],
               g_jump[i].mats[1], g_jump[i].mats[0]);
    }
}

/* DES_CULL_WATCH_AT with DES_CULL_JUMPS, on the game's side: the meshes HighGraphics hands over within r of the point (or of
 * the eye for 0/0/0/r), image by image, with this patch's answer (0 not asked, 1 hidden, 2 out of the view, 3 drawn): which
 * come and go, and whether the game or the patch made them. */
typedef struct { uint32_t mesh, entity, flags, at; int what; float c[3]; } GNear;
#define GNEARS 512
static GNear g_gnear[2][GNEARS];
static int g_ngnear[2];
static unsigned g_gnear_image, g_gnear_told, g_gnear_images, g_gnear_diff;

static int gnear_same(const GNear *a, const GNear *b)
{
    return a->mesh == b->mesh && a->entity == b->entity && a->flags == b->flags && a->what == b->what;
}

static void gnear_image_done(void)
{
    const GNear *was = g_gnear[(g_gnear_image + 1) & 1], *now = g_gnear[g_gnear_image & 1];
    const int nw = g_ngnear[(g_gnear_image + 1) & 1], nn = g_ngnear[g_gnear_image & 1];
    int diff = 0;
    g_gnear_images++;
    for (int pass = 0; pass < 2; pass++) {
        const GNear *x = pass ? was : now, *y = pass ? now : was;
        const int nx = pass ? nw : nn, ny = pass ? nn : nw;
        for (int i = 0; i < nx; i++) {
            int m = 0;
            for (int j = 0; j < ny && !m; j++) m = gnear_same(&x[i], &y[j]);
            if (m) continue;
            diff++;
            if (g_gnear_told++ < 60)
                nx_log("cull: game near, image %u: %s mesh %08x entity %08x pass %08x vertices %08x at %.2f %.2f %.2f, answer %d "
                       "(%d there, %d before)\n", g_gnear_image, pass ? "went" : "came", x[i].mesh, x[i].entity, x[i].flags,
                       x[i].at, x[i].c[0], x[i].c[1], x[i].c[2], x[i].what, nn, nw);
        }
    }
    if (diff) g_gnear_diff++;
}

static void game_near(uint32_t params, uint32_t bones, uint32_t context, uint32_t mesh, int what)
{
    if (!g_wat_on) return;   /* (every pass: the map's pieces come with their own flags) */
    const unsigned image = nx_port_images();
    if (image != g_gnear_image) {
        if (g_gnear_image + 1 == image) gnear_image_done();
        if (g_gnear_images >= 300) {
            nx_log("cull: game near: %u images, %u differ from the one before\n", g_gnear_images, g_gnear_diff);
            g_gnear_images = g_gnear_diff = g_gnear_told = 0;
        }
        g_gnear_image = image;
        g_ngnear[image & 1] = 0;
    }
    CullBox b;
    if (!mesh_world(params, bones, context, mesh, &b)) return;
    /* (a point within 1 m of the world's origin, the draws there on the RSX's side, is the eye on this side: the game's boxes
     * are where the meshes stand; DES_CULL_GAME_R its radius, 6 m by default) */
    float c[3], d = 0;
    const int at_eye = fabsf(g_wat[0]) + fabsf(g_wat[1]) + fabsf(g_wat[2]) < 1.0f;
    for (int k = 0; k < 3; k++) {
        c[k] = (b.lo[k] + b.hi[k]) * 0.5f;
        const float o = at_eye ? g_eye[k] : g_wat[k];
        d += (c[k] - o) * (c[k] - o);
    }
    static float r = -1;
    if (r < 0) { const char *e = getenv("DES_CULL_GAME_R"); r = e ? (float)atof(e) : 6.0f; }
    if (d > r * r || g_ngnear[image & 1] >= GNEARS) return;
    GNear *n = &g_gnear[image & 1][g_ngnear[image & 1]++];
    n->mesh = mesh; n->entity = t_entity; n->flags = t_flags; n->what = what;
    memcpy(n->c, c, sizeof c);
    { const MeshBox *e = mesh_box(context, mesh); n->at = e ? e->data - 0xC0000000u : 0; }
}

/* What judge will read first of a mesh the loop comes to soon (src/game/ppu_native_draw.inc), asked of the memory now: its
 * Judged, and the matrix of its first bone. Each was waited for, one after the other: 0.2 ms an image on HighGraphics
 * (Palace, 2026-12-23). Only prefetches, and reads of what the loop is about to read. */
void desnx_cull_ahead(uint32_t params, uint32_t bones, uint32_t mesh)
{
    if (!g_occ || (t_flags != 0x00000100u && t_flags != 0x00010000u) || !heap(bones)) return;
    const uint32_t mats = be32(bones + 0xC), nmats = be32(bones + 8), remap = be32(params + 4);
    __builtin_prefetch(&g_judged[((mesh >> 2) ^ (mats >> 4) * 31u) * 2654435761u >> 19], 0, 3);
    int bone = (int16_t)(be32((mesh + 0x34) & ~3u) >> 16);
    if (bone >= 0 && remap) {
        if (bone >= (int)be32(remap + 4)) return;
        const uint32_t at = be32(remap + 8) + 2u * (uint32_t)bone;
        bone = (int16_t)(be32(at & ~3u) >> (at & 2 ? 0 : 16));
    }
    if (bone < 0 || (uint32_t)bone >= nmats) return;
    __builtin_prefetch(vm_base + mats + 48u * (uint32_t)bone, 0, 3);
    __builtin_prefetch(vm_base + mats + 48u * (uint32_t)bone + 47u, 0, 3);
}
/* `bones`: the matrices of the skeleton the mesh is on (src/game/ppu_native_draw.inc; the lift's loop: desnx_cull_mesh). */
int desnx_cull_mesh_of(uint32_t params, uint32_t bones, uint32_t context, uint32_t mesh)
{
    if (!g_stats && !g_occ && !g_jumps) return 0;
    if (g_stats) mesh_stats(params, bones, context, mesh);
    if (g_jumps) jumps(params, bones, context, mesh);
    if (!g_occ || (t_flags != 0x00000100u && t_flags != 0x00010000u)) { if (g_jumps) game_near(params, bones, context, mesh, 0); return 0; }
    /* (an answer of 0: not asked, this pass is not judged) */
    const Judged *e;
    const int what = judge(params, bones, context, mesh, &e);
    if (g_jumps) game_near(params, bones, context, mesh, what);
    if (e && e->at) {
        if (what != 1 && what != 2 && what != 4) say(params, bones, mesh, e->at);   /* (the RSX thread only asks of what it draws) */
        if (g_check) verdict(params, bones, mesh, e->at, t_camera, what);
    }
    if (g_count.images >= 300) {
        const float im = (float)g_count.images;
        nx_log("cull: an image: %.1f meshes hidden, %.1f out of the view, %.1f in it, %.1f without a box; no depth for "
               "%u images of %u, another view for %u; shadows: %.1f out of the light's view, %.1f in it, %.1f without a box; too small: %.1f, the nearest at %.1f m, the largest %.2f m\n",
               g_count.hidden / im, g_count.out / im, g_count.in / im, g_count.unsure / im, g_count.nodepth, g_count.images,
               g_count.jumps, g_count.shadow_out / im, g_count.shadow_in / im, g_count.shadow_unsure / im, g_count.small / im,
               (double)g_count.small_near, (double)g_count.small_side);
        memset(&g_count, 0, sizeof g_count);
        if (g_whynot && g_wn.images) {
            const float n = (float)g_wn.images;
            nx_log("cull: why, an image: hidden %.1f, behind for less than three images %.1f; kept: across the near plane %.1f, partly outside the "
                   "old picture %.1f, wholly %.1f, not behind anything %.1f, behind something too close %.1f, the eye's move %.1f (%.1f at five "
                   "centimetres); the picture %.2f images old, the eye %.2f m further\n", g_wn.n[W_HIDDEN] / n, g_wn.n[W_NOTYET] / n, g_wn.n[W_NEAR] / n,
                   g_wn.n[W_PART] / n, g_wn.n[W_OUT] / n, g_wn.n[W_SEEN] / n, g_wn.n[W_FRONT] / n, (g_wn.n[W_MARGIN] + g_wn.n[W_FAST]) / n,
                   g_wn.n[W_FAST] / n, g_wn.age / n, g_wn.moved / n);
            memset(&g_wn, 0, sizeof g_wn);
        }
    }
    return !g_check && (what == 1 || what == 2 || what == 4);
}
int desnx_cull_mesh(uint32_t sp, uint32_t context, uint32_t mesh)
{
    return desnx_cull_mesh_of(be32(sp + 0xB4), be32(sp + (be32(mesh + 8) >> 24 ? 0xBC : 0xB8)), context, mesh);
}

/* The shadow map's meshes (func_000F87F8, for each of its four cameras): one that is past a side of the light's view, or
 * beyond its far end, writes nothing. Of one before its near end nothing is said: it may be drawn flat against it.
 * `params` as func_000F98C8's, `bones` and `bones2` the matrices of a mesh whose +0x08 is 0 and is not. */
int desnx_cull_shadow(uint32_t params, uint32_t bones, uint32_t bones2, uint32_t context, uint32_t mesh)
{
    settings();
    if (!g_occ || !(be32(context + 0x10) & 0xC0000000u)) return 0;
    const uint32_t camera = be32(context + 0x84);
    if (be32(mesh + 8) >> 24) bones = bones2;
    CullBox b;
    if (!camera || !mesh_world(params, bones, context, mesh, &b)) { g_count.shadow_unsure++; return 0; }
    for (int i = 0; i < 3; i++) { b.lo[i] -= 0.1f; b.hi[i] += 0.1f; }
    const CullMat m50 = mat_at(camera + 0x50), m90 = mat_at(camera + 0x90), vp = cull_mul(&m50, &m90);
    const int out = cull_unlit(&vp, &b);
    if (out) g_count.shadow_out++;
    else g_count.shadow_in++;
    if (g_check) {
        const MeshBox *e = mesh_box(context, mesh);
        if (e) verdict(params, bones, mesh, e->data - 0xC0000000u, camera, out ? 2 : 3);
    }
    return out && !g_check;
}

int desnx_cull(uint32_t entity, uint32_t context, uint32_t subset)
{
    (void)subset;
    settings();
    t_flags = be32(context + 0x10);
    t_camera = be32(context + 0x84);
    t_entity = entity;
    if (g_stats) stats(entity, context);
    return 0;
}
