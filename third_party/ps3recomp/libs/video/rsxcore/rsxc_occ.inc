/* The scene's depth, small, handed to the title: what it may use to leave out
 * what stands behind it (g_rsx_scene_depth, rsx_commands.c; nothing is made
 * without that hook). At the end of a batch the depth surface its main draws
 * used is reduced to OCC_W x OCC_H, each texel the farthest depth of its
 * block, and copied to a buffer the CPU reads when the batch's parity half
 * comes round again, two batches later. With it goes the matrix from the
 * title's world to the clip space of that very picture, which the title makes
 * from the constants of one of the batch's own draws (g_rsx_scene_matrix), so
 * depth and matrix cannot be of different pictures. The last 4 floats of m are
 * the title's own. */
#define OCC_W     160
#define OCC_H     90
#define OCC_PITCH 768    /* (OCC_W floats, and a multiple of 256) */

extern int  (*g_rsx_scene_matrix)(const float (*constants)[4], u32 vdata, float m[20]);
extern void (*g_rsx_scene_depth)(const float* depth, u32 pitch, u32 w, u32 h, const float m[20]);
extern void (*g_rsx_draw_watch)(const float (*constants)[4], u32 vdata, u32 frame, u32 pass);
extern u32 g_rsx_draw_watch_count;
static int draw_census_pass(const D3D12DrawRecord* r);   /* rsxc_frame.inc */

typedef struct { int have; u32 zeta; float m[20]; } OccScene;
static OccScene s_occ_now;        /* the batch being recorded */
static struct {
    int state;                    /* 0 not made yet, 1 ready, -1 failed */
    gpu_layout layout;
    gpu_pipeline pso;
    gpu_table_pool pool;
    gpu_texture tex;
    gpu_view rtv;
    gpu_buffer buf[2];
    int full[2];                  /* buf[par] holds a batch's, with m[par] */
    float m[2][20];
} s_occ;

/* A draw recorded: the first main opaque one the title can place gives the batch's matrix. */
static inline void occ_record(const rsx_state* st, D3D12DrawRecord* dr)
{
    dr->what = 0;
    dr->census_at = 0;
    if (g_rsx_draw_watch && st) g_rsx_draw_watch_count = dr->index_count ? dr->index_count : dr->vertex_count;
    if (g_rsx_draw_watch && st)
        g_rsx_draw_watch((const float (*)[4])st->vertex_constants, st->vertex_attribs[0].offset & 0x7FFFFFFFu,
                         (u32)s_d3d.frame_count, (u32)draw_census_pass(dr));
    if (!g_rsx_scene_matrix || !st || (s_occ_now.have && s_draw_census < 2)) return;
    if (s_draw_census >= 2 && g_rsx_census_what) {
        dr->census_at = st->vertex_attribs[0].offset & 0x7FFFFFFFu;
        dr->what = (u32)g_rsx_census_what((const float (*)[4])st->vertex_constants, dr->census_at);
    }
    if (s_occ_now.have || dr->blend || !(dr->depth & 1u) || dr->rt_w != s_d3d.width || !dr->zeta) return;
    const float (*const constants)[4] = (const float (*)[4])st->vertex_constants;
    const u32 vdata = st->vertex_attribs[0].offset & 0x7FFFFFFFu;
    if (!g_rsx_scene_matrix(constants, vdata, s_occ_now.m)) return;
    s_occ_now.zeta = dr->zeta;
    s_occ_now.have = 1;
}

static int occ_make(void)
{
    if (s_occ.state) return s_occ.state > 0;
    s_occ.state = -1;
    static const char vs[] =
        "struct O { float4 p : SV_POSITION; float2 uv : TEXCOORD; };\n"
        "O main(uint id : SV_VertexID) { O o; float2 t = float2((id << 1) & 2, id & 2);\n"
        "  o.uv = t; o.p = float4(t * float2(2, -2) + float2(-1, 1), 0, 1); return o; }\n";
    static const char ps[] =   /* (deko3D's is src/gpu/shaders/depthfar_fsh.glsl) */
        "Texture2D<float> t : register(t0); SamplerState s : register(s0);\n"
        "float4 main(float4 p : SV_POSITION, float2 uv : TEXCOORD) : SV_TARGET {\n"
        "  int w, h; t.GetDimensions(w, h); int2 size = int2(w, h), small = int2(160, 90);\n"
        "  int2 at = clamp(int2(uv * small), 0, small - 1);\n"
        "  int2 from = at * size / small, to = min((at + 1) * size / small + 1, size);\n"
        "  float far = 0;\n"
        "  [loop] for (int y = from.y; y < to.y; y++) [loop] for (int x = from.x; x < to.x; x++)\n"
        "    far = max(far, t.Load(int3(x, y, 0)));\n"
        "  return far; }\n";
    gpu_layout_desc ld;
    memset(&ld, 0, sizeof ld);
    ld.nslots = 1;
    ld.slot[0] = lay_slot(GPU_SLOT_TABLE_TEX, 0, 1, GPU_VIS_PIXEL);
    ld.nstatic = 1;
    ld.statics[0] = pass_sampler(GPU_FILTER(0, 0, 0, 0), 0);
    gpu_shader vb = sc_shader_for(&ld, GPU_SC_VS, vs, sizeof vs - 1, "blit_vs", NULL, GPU_SC_NO_CACHE), pb = {0};
    if (GPU_VALID(vb)) pb = sc_shader_for(&ld, GPU_SC_PS, ps, sizeof ps - 1, "depthfar_ps", NULL, GPU_SC_NO_CACHE);
    if (GPU_VALID(pb)) {
        s_occ.layout = lay_make(&ld);
        gpu_pipeline_desc pd;
        pass_desc(&pd, s_occ.layout, vb, pb, GPU_FORMAT_R32_FLOAT, GPU_WRITE_ALL, 1);
        if (GPU_VALID(s_occ.layout)) s_occ.pso = rc_pipeline(&pd, NULL);
    }
    sc_shader_drop(&vb);
    sc_shader_drop(&pb);
    gpu_table_pool_desc tp;
    memset(&tp, 0, sizeof tp);
    tp.kind = GPU_TABLE_TEX;
    tp.count = 2;
    tp.nregions = 1;
    tp.region[0].first = 0; tp.region[0].tables = 2; tp.region[0].size = 1;
    s_occ.pool = gpu_table_pool_create(s_rc_dev, &tp);
    gpu_texture_desc td;
    memset(&td, 0, sizeof td);
    td.width = OCC_W; td.height = OCC_H;
    td.layers = 1; td.mips = 1; td.samples = 1;
    td.format = td.clear_format = GPU_FORMAT_R32_FLOAT;
    td.use = GPU_USE_RT;
    td.state = GPU_STATE_COPY_SOURCE;
    s_occ.tex = gpu_texture_create(s_rc_dev, &td);
    if (GPU_VALID(s_occ.tex)) s_occ.rtv = rc_target_view(s_occ.tex, GPU_VIEW_RTV, 0, GPU_FORMAT_R32_FLOAT);
    int ok = s_occ.pso.v && GPU_VALID(s_occ.pool) && GPU_VALID(s_occ.tex);
    for (int i = 0; i < 2; i++)
        ok = rc_buf_make((u64)OCC_PITCH * OCC_H, GPU_USE_COPY_DST, GPU_MEM_READBACK, &s_occ.buf[i], NULL) && ok;
    if (ok) s_occ.state = 1;
    printf("[occ] the scene's depth at %ux%u for the title: %s%c", OCC_W, OCC_H, ok ? "ready" : "could not be made", 10);
    return ok;
}

/* render_frame's start, the GPU past the batch that last used half `par`. */
static void occ_deliver(u32 par)
{
    if (!s_occ.full[par]) return;
    s_occ.full[par] = 0;
    if (!g_rsx_scene_depth) return;
    const void* p = gpu_buffer_map(s_rc_dev, s_occ.buf[par], 0, (u64)OCC_PITCH * OCC_H);
    if (!p) return;
    g_rsx_scene_depth((const float*)p, OCC_PITCH / 4, OCC_W, OCC_H, s_occ.m[par]);
    gpu_buffer_unmap(s_rc_dev, s_occ.buf[par], 0, 0);
}

/* The batch's end, on the thread that records it: the reduction and its copy. */
static void occ_reduce(gpu_cmd* c, const OccScene* sc, u32 par)
{
    if (!sc->have || !g_rsx_scene_depth || !occ_make()) return;
    const int z = zeta_find(sc->zeta);
    if (z < 0) return;
    const gpu_state was = s_zeta[z].st;
    zeta_transition(z, GPU_STATE_PIXEL_SHADER_RESOURCE);
    gpu_cmd_barrier(c, s_occ.tex, GPU_STATE_COPY_SOURCE, GPU_STATE_RENDER_TARGET);
    gpu_view_desc v;
    memset(&v, 0, sizeof v);
    v.kind = GPU_VIEW_SRV;
    v.dim = GPU_DIM_2D;
    v.mips = 1;
    v.texture = s_zeta[z].tex;
    v.format = rc_ds_depth_srv();
    gpu_table_write_tex(s_rc_dev, s_occ.pool, par, &v);
    gpu_pass pass;
    memset(&pass, 0, sizeof pass);
    pass.nrt = 1;
    pass.rt[0] = s_occ.rtv;
    gpu_cmd_pass_begin(c, &pass);
    gpu_cmd_set_layout(c, s_occ.layout);
    gpu_cmd_set_pipeline(c, s_occ.pso);
    const gpu_table_pool no_pool = {0};
    gpu_cmd_set_table_pools(c, s_occ.pool, no_pool);
    gpu_cmd_bind_table(c, 0, gpu_table_ref(s_rc_dev, s_occ.pool, par));
    const gpu_viewport vp = {0, 0, OCC_W, OCC_H, 0.0f, 1.0f};
    const gpu_rect rect = {0, 0, OCC_W, OCC_H};
    gpu_cmd_set_viewport(c, &vp);
    gpu_cmd_set_scissor(c, &rect);
    gpu_cmd_set_topology(c, GPU_TOPO_TRIANGLELIST);
    gpu_cmd_draw(c, 3, 1, 0, 0);
    gpu_cmd_barrier(c, s_occ.tex, GPU_STATE_RENDER_TARGET, GPU_STATE_COPY_SOURCE);
    gpu_footprint fp;
    memset(&fp, 0, sizeof fp);
    fp.format = GPU_FORMAT_R32_FLOAT;
    fp.width = OCC_W; fp.height = OCC_H; fp.depth = 1;
    fp.row_pitch = OCC_PITCH;
    gpu_cmd_copy_tex_to_buf(c, s_occ.buf[par], &fp, s_occ.tex, 0, NULL);
    zeta_transition(z, was);
    memcpy(s_occ.m[par], sc->m, sizeof sc->m);
    s_occ.full[par] = 1;
}
