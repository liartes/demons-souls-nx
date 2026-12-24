/* cc -O1 -Wall -I src/platform src/platform/tests/test_des_cull.c -lm -o /tmp/t && /tmp/t */
#include <stdio.h>
#include "nx_des_cull.h"
static int bad;
#define OK(c) do { if (!(c)) { bad++; printf("line %d: %s\n", __LINE__, #c); } } while (0)
int main(void)
{
    /* a camera at 0 that looks along +z: 90 degrees up and down, 16:9, near 0.1, far 1000 */
    const float n = 0.1f, f = 1000.0f;
    const CullMat p = {{{9.0f / 16, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, f / (f - n), 1}, {0, 0, -n * f / (f - n), 0}}};
    const CullMat id = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}}}, vp = cull_mul(&p, &id);
    CullRect r = cull_project(&vp, &(CullBox){{-1, -1, 10}, {1, 1, 12}}, 1280, 720);
    OK(!r.near_plane && !cull_outside(&r, 1280, 720));
    OK(fabsf(r.x0 - 604) < 0.1f && fabsf(r.x1 - 676) < 0.1f && fabsf(r.y0 - 324) < 0.1f && fabsf(r.y1 - 396) < 0.1f);
    OK(r.z > 0.98f && r.z < 0.9902f && fabsf(cull_size(&r) - 72) < 0.1f);
    r = cull_project(&vp, &(CullBox){{-1, -1, -1}, {1, 1, 12}}, 1280, 720);   OK(r.near_plane && !cull_outside(&r, 1280, 720));
    r = cull_project(&vp, &(CullBox){{-1, -1, -9}, {1, 1, -5}}, 1280, 720);   OK(r.near_plane);
    r = cull_project(&vp, &(CullBox){{50, -1, 10}, {52, 1, 12}}, 1280, 720);  OK(cull_outside(&r, 1280, 720));
    r = cull_project(&vp, &(CullBox){{17, -1, 10}, {52, 1, 12}}, 1280, 720);  OK(!cull_outside(&r, 1280, 720));
    OK(fabsf(cull_distance(&vp, &(CullBox){{-1, -1, 10}, {1, 1, 12}}) - 10) < 0.01f);   /* the closest corner, in metres */
    OK(fabsf(cull_distance(&vp, &(CullBox){{30, -1, 25}, {31, 1, 27}}) - 25) < 0.01f && cull_distance(&vp, &(CullBox){{-1, -1, -1}, {1, 1, 12}}) < 0);
    OK(cull_box_ok(&(CullBox){{0, 0, 0}, {0, 1, 1}}) && !cull_box_ok(&(CullBox){{2, 0, 0}, {0, 1, 1}}));
    OK(!cull_box_ok(&(CullBox){{NAN, 0, 0}, {0, 1, 1}}) && !cull_box_ok(&(CullBox){{-INFINITY, 0, 0}, {0, 1, 1}}));
    /* the camera at (100, 0, 0): its view's last row takes that away, and comes first in the product */
    const CullMat view = {{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {-100, 0, 0, 1}}}, vp2 = cull_mul(&view, &p);
    r = cull_project(&vp2, &(CullBox){{99, -1, 10}, {101, 1, 12}}, 1280, 720);
    OK(fabsf(r.x0 - 604) < 0.1f && fabsf(r.x1 - 676) < 0.1f);
    OK(cull_beyond(&p, &(CullBox){{-5, -5, -9}, {5, 5, -1}}));      /* behind */
    OK(cull_beyond(&p, &(CullBox){{20, -1, -2}, {30, 1, 10}}));     /* right, and across the near plane */
    OK(!cull_beyond(&p, &(CullBox){{-50, -50, -50}, {50, 50, 50}})); /* the camera in it */
    OK(!cull_beyond(&p, &(CullBox){{-1, -1, 10}, {1, 1, 12}}));
    /* a wall 10 units away over the left half of a 160 x 90 picture, nothing in the right one */
    static float d[90 * 160];
    for (int i = 0; i < 90 * 160; i++) d[i] = i % 160 < 80 ? cull_project(&p, &(CullBox){{0, 0, 10}, {0, 0, 10}}, 2, 2).z : 1.0f;
    const CullDepth s = {d, 160, 160, 90, p};
    OK(cull_hidden(&s, &(CullBox){{-10, -1, 20}, {-8, 1, 22}}, 0, 0));      /* behind the wall */
    OK(!cull_hidden(&s, &(CullBox){{-5, -1, 8}, {-4, 1, 9}}, 0, 0));        /* before it */
    OK(!cull_hidden(&s, &(CullBox){{-4, -1, 9}, {-3, 1, 11}}, 0, 0));       /* across it */
    OK(!cull_hidden(&s, &(CullBox){{-1, -1, 20}, {1, 1, 22}}, 0, 0));       /* past its edge */
    OK(!cull_hidden(&s, &(CullBox){{8, -1, 20}, {10, 1, 22}}, 0, 0));       /* beside it */
    OK(!cull_hidden(&s, &(CullBox){{-0.6f, -1, 20}, {-0.3f, 1, 22}}, 1, 0)); /* near its edge, the camera moving */
    OK(cull_hidden(&s, &(CullBox){{-10, -1, 20}, {-8, 1, 22}}, 0.2f, 0));
    OK(!cull_hidden(&s, &(CullBox){{-40, -1, 20}, {-8, 1, 22}}, 0, 0));     /* partly out of the picture */
    OK(cull_hidden(&s, &(CullBox){{-40, -1, 20}, {-8, 1, 22}}, 0, 1));
    /* a light's view: 10 wide, 10 high, 0 to 10 deep, w 1 everywhere */
    const CullMat l = {{{0.2f, 0, 0, 0}, {0, 0.2f, 0, 0}, {0, 0, 0.1f, 0}, {0, 0, 0, 1}}};
    OK(!cull_unlit(&l, &(CullBox){{-1, -1, 2}, {1, 1, 3}}));
    OK(!cull_unlit(&l, &(CullBox){{-1, -1, -9}, {1, 1, -8}}));   /* before its near end */
    OK(cull_unlit(&l, &(CullBox){{6, -1, 2}, {7, 1, 3}}));
    OK(cull_unlit(&l, &(CullBox){{-1, -1, 11}, {1, 1, 12}}));
    OK(!cull_unlit(&l, &(CullBox){{4, -1, 2}, {7, 1, 3}}));
    printf(bad ? "%d failed\n" : "ok\n", bad);
    return bad != 0;
}
