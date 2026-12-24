/* nx_des_cull.h -- the arithmetic of nx_des_cull.c, apart from the game so that a PC can test it
 * (src/platform/tests/test_des_cull.c). */
#ifndef NX_DES_CULL_H
#define NX_DES_CULL_H

#include <math.h>
#if defined(__aarch64__)
#include <arm_neon.h>
#endif

typedef struct { float m[4][4]; } CullMat;
typedef struct { float lo[3], hi[3]; } CullBox;

/* What a box covers of a width x height target. `near` is set when a corner is at or behind the camera's plane: the
 * rectangle means nothing then and the box must be taken as visible. `z` is the depth of its closest corner. */
typedef struct { float x0, y0, x1, y1, z; int near_plane; } CullRect;

static inline CullMat cull_mul(const CullMat *a, const CullMat *b)
{
    CullMat r;
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            r.m[i][j] = a->m[i][0] * b->m[0][j] + a->m[i][1] * b->m[1][j] + a->m[i][2] * b->m[2][j] +
                        a->m[i][3] * b->m[3][j];
    return r;
}

static inline int cull_box_ok(const CullBox *b)
{
    for (int i = 0; i < 3; i++)
        if (!(b->lo[i] <= b->hi[i]) || !isfinite(b->lo[i]) || !isfinite(b->hi[i]))
            return 0;
    return 1;
}

/* A box's eight corners in clip space, four at a time (the near four, the far four): x, y, z, w each a vector. */
typedef float CullV __attribute__((vector_size(16)));
typedef int CullI __attribute__((vector_size(16)));
typedef struct { CullV v[2][4]; } CullClip;
static inline CullClip cull_clip(const CullMat *vp, const CullBox *b)
{
    const CullV x = {b->lo[0], b->hi[0], b->lo[0], b->hi[0]}, y = {b->lo[1], b->lo[1], b->hi[1], b->hi[1]};
    CullClip r;
    for (int i = 0; i < 4; i++) {
        const CullV at = x * vp->m[0][i] + y * vp->m[1][i];
        r.v[0][i] = at + (b->lo[2] * vp->m[2][i] + vp->m[3][i]);
        r.v[1][i] = at + (b->hi[2] * vp->m[2][i] + vp->m[3][i]);
    }
    return r;
}
static inline int cull_all(CullI a)
{
#if defined(__aarch64__)
    return vminvq_u32((uint32x4_t)a) != 0;
#else
    return a[0] && a[1] && a[2] && a[3];
#endif
}
static inline float cull_least(CullV a)
{
#if defined(__aarch64__)
    return vminvq_f32((float32x4_t)a);
#else
    float m = a[0];
    for (int i = 1; i < 4; i++) m = a[i] < m ? a[i] : m;
    return m;
#endif
}

/* 1 when every corner is beyond one same side of the view (left, right, bottom, top, behind): nothing of it shows. */
static inline int cull_beyond(const CullMat *vp, const CullBox *b)
{
    const CullClip c = cull_clip(vp, b);
    const CullV *const n = c.v[0], *const f = c.v[1];
    return cull_all((n[0] < -n[3]) & (f[0] < -f[3])) || cull_all((n[0] > n[3]) & (f[0] > f[3])) ||
           cull_all((n[1] < -n[3]) & (f[1] < -f[3])) || cull_all((n[1] > n[3]) & (f[1] > f[3])) ||
           cull_all((n[2] < 0) & (f[2] < 0));
}

/* The same for a light's view, where what is before the near end still counts: left, right, bottom, top, past the far end. */
static inline int cull_unlit(const CullMat *vp, const CullBox *b)
{
    int all = 31;
    for (int c = 0; c < 8 && all; c++) {
        const float p[3] = {c & 1 ? b->hi[0] : b->lo[0], c & 2 ? b->hi[1] : b->lo[1], c & 4 ? b->hi[2] : b->lo[2]};
        float v[4];
        for (int i = 0; i < 4; i++)
            v[i] = p[0] * vp->m[0][i] + p[1] * vp->m[1][i] + p[2] * vp->m[2][i] + vp->m[3][i];
        all &= (v[0] < -v[3] ? 1 : 0) | (v[0] > v[3] ? 2 : 0) | (v[1] < -v[3] ? 4 : 0) | (v[1] > v[3] ? 8 : 0) | (v[2] > v[3] ? 16 : 0);
    }
    return all != 0;
}

/* vp: the game's convention, a point as a row vector on its left, clip = (x, y, z, 1) * vp (the translation is the last
 * row); clip x and y within -w..w, y up. */
static inline CullRect cull_project(const CullMat *vp, const CullBox *b, float width, float height)
{
    CullRect r = {1e30f, 1e30f, -1e30f, -1e30f, 1e30f, 0};
    const CullClip c = cull_clip(vp, b);
    if (!cull_all((c.v[0][3] > 1e-3f) & (c.v[1][3] > 1e-3f))) {
        r.near_plane = 1;
        return r;
    }
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[2] = {1e30f, 1e30f};   /* (hi: of the opposite, so that one search does) */
    for (int k = 0; k < 2; k++) {
        const CullV w = 1.0f / c.v[k][3];
        for (int i = 0; i < 3; i++) {
            const CullV at = c.v[k][i] * w;
            const float l = cull_least(at);
            lo[i] = l < lo[i] ? l : lo[i];
            if (i == 2) break;
            const float h = cull_least(-at);
            hi[i] = h < hi[i] ? h : hi[i];
        }
    }
    r.x0 = (lo[0] * 0.5f + 0.5f) * width;  r.x1 = (0.5f - hi[0] * 0.5f) * width;
    r.y0 = (0.5f + hi[1] * 0.5f) * height; r.y1 = (0.5f - lo[1] * 0.5f) * height;
    r.z = lo[2];
    return r;
}

/* How far in front of the camera the box's closest corner is, in the world's units (metres); 0 or less: at it or behind. */
static inline float cull_distance(const CullMat *vp, const CullBox *b)
{
    const CullClip c = cull_clip(vp, b);
    const float n = cull_least(c.v[0][3]), f = cull_least(c.v[1][3]);
    return n < f ? n : f;
}

static inline int cull_outside(const CullRect *r, float width, float height)
{
    return !r->near_plane && (r->x1 < 0 || r->y1 < 0 || r->x0 > width || r->y0 > height);
}

/* The box's larger side on the screen, in pixels. */
static inline float cull_size(const CullRect *r)
{
    const float w = r->x1 - r->x0, h = r->y1 - r->y0;
    return w > h ? w : h;
}

/* A picture's depth, small: each texel the farthest of its block of pixels, rows top down; with the matrix it was drawn
 * with. */
typedef struct { const float *d; int pitch, w, h; CullMat vp; } CullDepth;

/* What stands closer than this hides nothing: at that distance it is a character, who walks off faster than the pictures
 * follow. In the world's units, metres. */
#define CULL_FRONT 2.5f

/* 1 when the box stood behind what that picture shows everywhere it would have covered, and around it: `moved` is how
 * far the camera has gone since, which shifts what is in front by so many texels more than what is behind. A part of
 * the box outside the picture is not known, and hidden only with `edges`: the camera has not moved. */
static inline int cull_hidden(const CullDepth *s, const CullBox *b, float moved, int edges)
{
    const CullRect r = cull_project(&s->vp, b, (float)s->w, (float)s->h);
    if (r.near_plane) return 0;
    if (!edges && (r.x0 < 0 || r.y0 < 0 || r.x1 > (float)s->w || r.y1 > (float)s->h)) return 0;
    if (r.x1 < 0 || r.y1 < 0 || r.x0 > (float)s->w || r.y0 > (float)s->h) return 0;
    int x0 = (int)floorf(r.x0) - 1, x1 = (int)floorf(r.x1) + 1, y0 = (int)floorf(r.y0) - 1, y1 = (int)floorf(r.y1) + 1;
    float front = 1;
    for (int pass = 0; pass < 2; pass++) {
        if (x0 < 0) x0 = 0;
        if (y0 < 0) y0 = 0;
        if (x1 >= s->w) x1 = s->w - 1;
        if (y1 >= s->h) y1 = s->h - 1;
        for (int y = y0; y <= y1; y++) {
            const float *const row = s->d + y * s->pitch;
            float far = 0, near = 1;
            int x = x0;
#if defined(__aarch64__)
            /* four at a time: maxnm/minnm keep the number against a NaN, as the comparisons below do (the scalar loop
             * was nearly half of judge, profile k29) */
            if (x1 - x0 >= 7) {
                float32x4_t vf = vdupq_n_f32(0), vn = vdupq_n_f32(1);
                for (; x + 3 <= x1; x += 4) {
                    const float32x4_t v = vld1q_f32(row + x);
                    vf = vmaxnmq_f32(vf, v);
                    vn = vminnmq_f32(vn, v);
                }
                far = vmaxnmvq_f32(vf);
                near = vminnmvq_f32(vn);
            }
#endif
            for (; x <= x1; x++) {
                far = row[x] > far ? row[x] : far;
                near = row[x] < near ? row[x] : near;
            }
            if (!(far < r.z)) return 0;
            if (near < front) front = near;
        }
        /* z = a + b / w (column 2 is a times column 3, and b in the last row): how far off the closest thing in front is, in the
         * world's units: it is the one that shifts most */
        int k = 0;
        for (int i = 1; i < 3; i++) if (fabsf(s->vp.m[i][3]) > fabsf(s->vp.m[k][3])) k = i;
        const float a = s->vp.m[k][2] / s->vp.m[k][3], bb = s->vp.m[3][2] - a * s->vp.m[3][3], w = bb / (front - a);
        if (w < CULL_FRONT) return 0;
        if (moved <= 0 || pass) break;
        const float fx = sqrtf(s->vp.m[0][0] * s->vp.m[0][0] + s->vp.m[1][0] * s->vp.m[1][0] + s->vp.m[2][0] * s->vp.m[2][0]);
        const float px = fx * 0.5f * (float)s->w * moved / w;
        if (!(px < 0.15f * (float)s->w)) return 0;
        const int more = (int)ceilf(px);
        if (!more) break;
        x0 -= more; x1 += more; y0 -= more; y1 += more;
    }
    return 1;
}

#endif
