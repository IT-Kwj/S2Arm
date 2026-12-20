// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// Parallel Paired GPL PRE + FS Warm-Compile Lavapipe + VVL + SyncVal + TSan E2E verification.
#define main backend_fixture_main
#define nvn_plat_flag backend_fixture_flag
#include "t_backend_vk.c"
#undef nvn_plat_flag
#undef main

#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include <unistd.h>

#include "nvn_vk_gfx_warm.h"

int nvn_plat_flag(const char *name, int dflt) {
    if (!strcmp(name, "nvk_gpl_stage_sets")) {
        const char *value = getenv("debug.s2a.nvk_gpl_stage_sets");
        return value ? atoi(value) : dflt;
    }
    if (!strcmp(name, "nvk_desc_memo")) return 1;
    return dflt;
}

extern int nvn_vk_gpl_stage_sets_on(void);
extern int nvn_vk_gpl_dynrender_on(void);
extern int nvn_vk_gpl_eds_on(void);
extern void nvn_gpu_vk_test_gpl_part_stats(unsigned part, uint64_t out[6]);
extern void nvn_gpu_vk_test_set_max_dyn_ubo(uint32_t limit);
extern void nvn_gpu_vk_test_set_eds_clip_neg1(int on);

enum { PAIR_N = 50, CONC_N = 32 };
// Midflight close: each worker goes round the PAIR_N pairs until close stops it (STOPPED), at most this many calls.
// Repeat calls are cache hits (~0.1 ms), so the cap is a backlog no scheduling delay of the closing thread works off
// first; a close that waited for the backlog instead of refusing new calls is caught by "calls begun at close < cap".
enum { MIDFLIGHT_CALLS = PAIR_N * 2000 };

static uint64_t g_sig;

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ull + (uint64_t)ts.tv_nsec / 1000000ull;
}

static int finish_cmd(nvn_gpu_cmd cmd) {
    nvn_gpu_err err = {0};
    const uint64_t s = ++g_sig;
    const int ok = OK(nvn_gpu_cmd_commit(cmd, s, NULL, NULL, &err)) &&
                   OK(nvn_gpu_fence_wait(s, S2A_TEST_FENCE_NS, &err));
    CHECK(ok, "submit cmd: %s", err.why);
    return ok;
}

static int load_stage_spv(const char *dir, const char *name, nvn_gpu_stage stage,
                          uint32_t id, int ubo_count, nvn_gpu_shader *out, void **mem) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s.spv", dir, name);
    size_t sz = 0;
    *mem = read_file(path, &sz);
    if (!*mem) { CHECK(0, "read shader %s", path); return 0; }
    nvn_gpu_layout_ent ents[4];
    memset(ents, 0, sizeof ents);
    for (int i = 0; i < ubo_count && i < 4; ++i) {
        ents[i] = (nvn_gpu_layout_ent){
            .set = 0, .binding = (uint16_t)i, .cls = NVN_GPU_RES_UBO,
            .access = NVN_GPU_ACC_R, .count = 1, .stages = 1u << (unsigned)stage,
        };
    }
    nvn_gpu_layout lay = {.ent = ubo_count ? ents : NULL, .nent = (uint32_t)ubo_count};
    nvn_gpu_shader_src src = {0};
    src.key[0] = (uint8_t)(id & 0xFFu);
    src.key[1] = (uint8_t)((id >> 8) & 0xFFu);
    src.key[2] = (uint8_t)stage;
    src.stage = stage;
    src.kind = NVN_GPU_BLOB_SPIRV;
    src.entry = "main";
    src.blob = *mem;
    src.bytes = sz;
    src.layout = &lay;
    nvn_gpu_err err = {0};
    if (!OK(nvn_gpu_shader_load(&src, out, &err))) {
        CHECK(0, "load shader %s: %s", name, err.why);
        return 0;
    }
    return 1;
}

static void fill_real_pipe_desc(nvn_gpu_pipe_desc *d, nvn_gpu_shader vs, nvn_gpu_shader fs, unsigned variant) {
    fill_gpipe_desc(d, vs, fs, 0);
    d->prim = NVN_DRAW_PRIMITIVE_TRIANGLES;
    memset(d->attr, 0, sizeof d->attr);
    memset(d->stream, 0, sizeof d->stream);
    // Vary VI (layout A vs B, prim_restart), PRE (cull, front, poly, depth_clamp),
    // DS (off / depth / depth+stencil), MSAA (1x / 4x), Color format & Blend across variants!
    if (variant & 1u) {
        d->attr[0].fmt = NVN_FORMAT_RGB32F; d->attr[0].offset = 0;  d->attr[0].stream = 0;
        d->attr[1].fmt = NVN_FORMAT_RGBA32F; d->attr[1].offset = 12; d->attr[1].stream = 0;
        d->stream[0].stride = 28;
        d->prim_restart = 1;
    } else {
        d->attr[0].fmt = NVN_FORMAT_RGB32F; d->attr[0].offset = 0;  d->attr[0].stream = 0;
        d->attr[1].fmt = NVN_FORMAT_RGBA8;  d->attr[1].offset = 12; d->attr[1].stream = 0;
        d->stream[0].stride = 16;
    }
    d->poly.mode = (variant % 7u == 0u && variant != 0u) ? NVN_POLYGON_MODE_LINE : NVN_POLYGON_MODE_FILL;
    d->poly.cull = (variant == 0u || variant == 27u) ? 0u : (uint8_t)(variant % 3u);
    d->poly.front = (uint8_t)(variant & 1u);
    d->depth_clamp = (uint8_t)((variant % 5u) == 0u);
    d->clip_neg1 = 0;
    d->samples = (variant % 4u == 0u && variant != 0u) ? 4u : 1u;
    d->cfmt[0] = (variant % 3u == 1u) ? NVN_FORMAT_RGBA8_SRGB : NVN_FORMAT_RGBA8;
    d->chmask.mask = 0xFu;
    if (variant == 27u) {
        d->dfmt = NVN_FORMAT_DEPTH32F;
        d->ds.dt = 1; d->ds.dw = 1; d->ds.df = 2; /* LESS */
    } else if (variant % 3u == 2u) {
        d->dfmt = NVN_FORMAT_DEPTH32F_STENCIL8;
        d->sfmt = NVN_FORMAT_DEPTH32F_STENCIL8;
        d->ds.dt = 1; d->ds.dw = 1; d->ds.df = 2; /* LESS */
        d->ds.st = 1; d->ds.sf_f = 8; d->ds.sf_b = 8; /* ALWAYS */
        d->ds.fail_f = d->ds.zfail_f = d->ds.zpass_f = 1; /* KEEP */
        d->ds.fail_b = d->ds.zfail_b = d->ds.zpass_b = 1;
    } else if (variant % 2u == 1u) {
        d->dfmt = NVN_FORMAT_DEPTH32F;
        d->ds.dt = 1; d->ds.dw = 1; d->ds.df = 2; /* LESS */
    }
    if (variant % 5u == 3u) {
        d->color.blend_en = 1;
        d->blend[0] = (blend_st){
            .src_rgb = NVN_BLEND_FUNC_SRC_ALPHA, .dst_rgb = NVN_BLEND_FUNC_ONE_MINUS_SRC_ALPHA,
            .src_a = NVN_BLEND_FUNC_ONE, .dst_a = NVN_BLEND_FUNC_ZERO,
            .eq_rgb = NVN_BLEND_EQUATION_ADD, .eq_a = NVN_BLEND_EQUATION_ADD,
        };
    }
}

static nvn_gpu_tex make_tex_ex(uint32_t w, uint32_t h, uint32_t fmt, uint32_t usage) {
    nvn_gpu_tex_desc td = {0};
    td.d.target = NVN_TEXTURE_TARGET_2D;
    td.d.format = (int)fmt;
    td.d.width = (int)w;
    td.d.height = (int)h;
    td.d.depth = 1;
    td.d.levels = 1;
    td.usage = usage;
    nvn_gpu_tex t = NULL;
    nvn_gpu_err err = {0};
    CHECK(OK(nvn_gpu_tex_create(&td, &t, &err)), "create tex: %s", err.why);
    return t;
}

static nvn_gpu_buf make_vb_tri_a(float z, uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
    struct vtx { float x, y, z; uint8_t c[4]; } verts[3] = {
        {-1.0f, -1.0f, z, {r, g, b, a}},
        { 3.0f, -1.0f, z, {r, g, b, a}},
        {-1.0f,  3.0f, z, {r, g, b, a}},
    };
    return make_buf(sizeof verts, NVN_GPU_MEM_SHARED, verts);
}

static nvn_gpu_buf make_vb_tri_b(float z, float r, float g, float b, float a) {
    struct vtx { float x, y, z; float c[4]; } verts[3] = {
        {-1.0f, -1.0f, z, {r, g, b, a}},
        { 3.0f, -1.0f, z, {r, g, b, a}},
        {-1.0f,  3.0f, z, {r, g, b, a}},
    };
    return make_buf(sizeof verts, NVN_GPU_MEM_SHARED, verts);
}

static int render_check_pipe(nvn_gpu_pipe p, nvn_gpu_buf ubo_vs, nvn_gpu_buf ubo_fs,
                             int layout_b, int use_depth, uint8_t out_px[4]) {
    enum { W = 4, H = 4, RGBA_BYTES = W * H * 4 };
    nvn_gpu_tex rt = make_tex_ex(W, H, NVN_FORMAT_RGBA8, NVN_GPU_TEX_RENDER);
    nvn_gpu_tex dt = use_depth ? make_tex_ex(W, H, NVN_FORMAT_DEPTH32F, NVN_GPU_TEX_RENDER) : NULL;
    nvn_gpu_view vr = make_view(rt);
    nvn_gpu_view vd = dt ? make_view(dt) : NULL;
    nvn_gpu_buf vb = layout_b
        ? make_vb_tri_b(0.5f, 40.0f / 255.0f, 80.0f / 255.0f, 120.0f / 255.0f, 1.0f)
        : make_vb_tri_a(0.5f, 40, 80, 120, 255);
    nvn_gpu_buf rb = make_buf(RGBA_BYTES, NVN_GPU_MEM_SHARED, NULL);
    nvn_gpu_cmd cmd = begin_cmd();
    nvn_gpu_pass_desc pass = {.w = W, .h = H, .layers = 1, .ncolor = 1, .clear_depth = 0.75f};
    pass.color[0] = (nvn_gpu_att){.view = vr, .load = NVN_GPU_LOAD_CLEAR, .store = NVN_GPU_STORE_STORE};
    pass.color[0].clear.f[0] = 0.0f; pass.color[0].clear.f[1] = 0.0f; pass.color[0].clear.f[2] = 0.0f; pass.color[0].clear.f[3] = 1.0f;
    if (vd) pass.depth = (nvn_gpu_att){.view = vd, .load = NVN_GPU_LOAD_CLEAR, .store = NVN_GPU_STORE_STORE};
    nvn_gpu_dyn dyn;
    full_dyn(&dyn);
    dyn.nvp = 1; dyn.vp[0][2] = (float)W; dyn.vp[0][3] = (float)H;
    dyn.has_sc = 1; dyn.sc[2] = W; dyn.sc[3] = H;
    dyn.origin_ll = 1;
    nvn_gpu_pass_begin(cmd, &pass);
    nvn_gpu_set_pipe(cmd, p);
    nvn_gpu_set_dyn(cmd, &dyn);
    nvn_gpu_set_vbuf(cmd, 0, vb, 0);
    if (ubo_vs) {
        nvn_gpu_binding bv = {.ent = 0, .cls = NVN_GPU_RES_UBO, .u.b = {.buf = ubo_vs, .off = 0, .len = 16}};
        nvn_gpu_bind(cmd, NVN_GPU_SH_VS, &bv, 1);
    }
    if (ubo_fs) {
        nvn_gpu_binding bf = {.ent = 0, .cls = NVN_GPU_RES_UBO, .u.b = {.buf = ubo_fs, .off = 0, .len = 16}};
        nvn_gpu_bind(cmd, NVN_GPU_SH_FS, &bf, 1);
    }
    const nvn_gpu_draw_args tri = {.prim = NVN_DRAW_PRIMITIVE_TRIANGLES, .count = 3, .instances = 1};
    nvn_gpu_draw(cmd, &tri);
    nvn_gpu_pass_end(cmd);
    nvn_gpu_copy_tex_buf(cmd, rt, 0, 0, NULL, rb, 0, W * 4, RGBA_BYTES);
    int ok = finish_cmd(cmd);
    if (ok) memcpy(out_px, buf_cpu(rb), 4);
    if (vr) nvn_gpu_view_release(vr);
    if (vd) nvn_gpu_view_release(vd);
    if (rt) nvn_gpu_tex_release(rt);
    if (dt) nvn_gpu_tex_release(dt);
    if (vb) nvn_gpu_buf_release(vb, NULL, NULL);
    if (rb) nvn_gpu_buf_release(rb, NULL, NULL);
    return ok;
}

static void run_key_consistency_50(const char *shader_dir) {
    // Emulate Turnip maxDynUBO=16 (CANON_UBO8) so stage-sets dynamic UBO path is active.
    nvn_gpu_vk_test_set_max_dyn_ubo(16);
    CHECK(nvn_gpu_vk_gpl_warm_supported() == 1, "GPL warm must be supported when GPL+sets+dynrender+eds are ON");
    int clip_seen = -1;
    CHECK(nvn_gpu_vk_gpl_pre_seen(&clip_seen) == 0, "gpl_pre_seen starts at 0 before first on-demand pipe");

    nvn_gpu_shader vs[PAIR_N] = {0}, fs[PAIR_N] = {0};
    void *m_vs[PAIR_N] = {0}, *m_fs[PAIR_N] = {0};
    for (int i = 0; i < PAIR_N; ++i) {
        char vn[32], fn[32];
        snprintf(vn, sizeof vn, "vs_%02d.vert", i);
        snprintf(fn, sizeof fn, "fs_%02d.frag", i);
        // Mix 0-UBO and 1-UBO shaders across the 50 pairs
        const int ubo_n = (i % 3 == 0) ? 1 : 0;
        if (!load_stage_spv(shader_dir, vn, NVN_GPU_SH_VS, (uint32_t)(100 + i), ubo_n, &vs[i], &m_vs[i]) ||
            !load_stage_spv(shader_dir, fn, NVN_GPU_SH_FS, (uint32_t)(200 + i), ubo_n, &fs[i], &m_fs[i]))
            goto cleanup;
    }

    // Warm all 50 pairs via paired VS+FS mode (stages=3) and verify shader_retain/content/release pairing!
    for (int i = 0; i < PAIR_N; ++i) {
        nvn_gpu_err err = {0};
        uint8_t hit[2] = {0, 0};
        uint8_t c_vs[32] = {0}, c_fs[32] = {0};
        CHECK(nvn_gpu_vk_shader_content(vs[i], c_vs) == 1 && nvn_gpu_vk_shader_content(fs[i], c_fs) == 1,
              "shader_content %d", i);
        CHECK(memcmp(c_vs, c_fs, 32) != 0, "vs/fs content distinct %d", i);
        nvn_gpu_vk_shader_retain(vs[i]);
        nvn_gpu_vk_shader_retain(fs[i]);
        nvn_gpu_pipe_desc wd = {0};
        wd.prim = NVN_DRAW_PRIMITIVE_TRIANGLES;
        wd.poly.mode = NVN_POLYGON_MODE_FILL;
        wd.st[NVN_GPU_SH_VS].sh = vs[i];
        wd.st[NVN_GPU_SH_FS].sh = fs[i];
        CHECK(OK(nvn_gpu_vk_gpl_warm_parts(&wd, NVN_GPU_GPL_WARM_PRE | NVN_GPU_GPL_WARM_FS, hit, &err)),
              "warm pair %d: %s", i, err.why);
        CHECK(hit[0] == 0 && hit[1] == 0, "pair %d first warm must miss (got hit=%u/%u)", i, hit[0], hit[1]);
        nvn_gpu_shader_release(vs[i]);
        nvn_gpu_shader_release(fs[i]);
    }

    uint64_t wins[2] = {0}, whit[2] = {0};
    nvn_gpu_vk_gpl_warm_stats(wins, whit);
    CHECK(wins[0] == PAIR_N && wins[1] == PAIR_N, "warm_insert want %d/%d got %llu/%llu",
          PAIR_N, PAIR_N, (unsigned long long)wins[0], (unsigned long long)wins[1]);
    CHECK(whit[0] == 0 && whit[1] == 0, "warm_hit before demand must be 0/0");

    // Now build all 50 REAL pipelines via on-demand nvn_gpu_pipe_get with diverse real states!
    nvn_gpu_pipe pipes[PAIR_N] = {0};
    for (int i = 0; i < PAIR_N; ++i) {
        nvn_gpu_pipe_desc d;
        fill_real_pipe_desc(&d, vs[i], fs[i], (unsigned)i);
        nvn_gpu_err err = {0};
        CHECK(OK(nvn_gpu_pipe_get(&d, NVN_GPU_PIPE_SYNC, &pipes[i], &err)), "demand pipe %d: %s", i, err.why);
    }

    CHECK(nvn_gpu_vk_gpl_pre_seen(&clip_seen) == 1 && clip_seen == 0,
          "gpl_pre_seen must be 1 with clip_neg1=0 after demand pipe (got seen=%d clip=%d)",
          nvn_gpu_vk_gpl_pre_seen(NULL), clip_seen);

    uint64_t pre_st[6] = {0}, fs_st[6] = {0};
    nvn_gpu_vk_test_gpl_part_stats(1, pre_st);
    nvn_gpu_vk_test_gpl_part_stats(2, fs_st);
    nvn_gpu_vk_gpl_warm_stats(wins, whit);
    printf("GPL_WARM_50 warm_ins=%llu/%llu warm_hit=%llu/%llu pre_hit=%llu/%llu(m=%llu) fs_hit=%llu/%llu(m=%llu)\n",
           (unsigned long long)wins[0], (unsigned long long)wins[1],
           (unsigned long long)whit[0], (unsigned long long)whit[1],
           (unsigned long long)pre_st[1], (unsigned long long)pre_st[0], (unsigned long long)pre_st[2],
           (unsigned long long)fs_st[1],  (unsigned long long)fs_st[0],  (unsigned long long)fs_st[2]);
    CHECK(whit[0] == PAIR_N && whit[1] == PAIR_N, "50/50 key consistency failed: warm_hit=%llu/%llu",
          (unsigned long long)whit[0], (unsigned long long)whit[1]);
    CHECK(pre_st[2] == 0 && fs_st[2] == 0, "50/50 demand miss must be 0/0 (got %llu/%llu)",
          (unsigned long long)pre_st[2], (unsigned long long)fs_st[2]);

    // Pixel-exact rendering check on warmed linked pipelines (both UBO pair #0 and standalone-warmed #27)!
    float ubo_vs_data[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    float ubo_fs_data[4] = {0.2f, 0.1f, 0.05f, 0.0f};
    nvn_gpu_buf ubo_vs = make_buf(256, NVN_GPU_MEM_SHARED, ubo_vs_data);
    nvn_gpu_buf ubo_fs = make_buf(256, NVN_GPU_MEM_SHARED, ubo_fs_data);
    uint8_t px0[4] = {0}, px27[4] = {0};
    if (pipes[0] && render_check_pipe(pipes[0], ubo_vs, ubo_fs, 0, 0, px0)) {
        // Pair 0 (ubo_n=1): vcol (40,80,120)/255 + ubo_fs (0.2,0.1,0.05) + const(0) -> (91,106,133,255)
        printf("GPL_WARM_PX0=(%u,%u,%u,%u)\n", px0[0], px0[1], px0[2], px0[3]);
        CHECK(abs((int)px0[0] - 91) <= 3 && abs((int)px0[1] - 106) <= 3 && abs((int)px0[2] - 133) <= 3 && px0[3] == 255,
              "pixel mismatch on warmed pair 0: got (%u,%u,%u,%u)", px0[0], px0[1], px0[2], px0[3]);
    }
    if (pipes[27] && render_check_pipe(pipes[27], ubo_vs, ubo_fs, 1, 1, px27)) {
        // Pair 27 (ubo_n=1, depth_test=1, z=0.5 < clear_depth=0.75 passes):
        // vcol (40,80,120)/255 + ubo_fs (0.2,0.1,0.05) + const(27*0.004 = 0.108 -> +27.5) -> (119,133,160,255)
        printf("GPL_WARM_PX27=(%u,%u,%u,%u)\n", px27[0], px27[1], px27[2], px27[3]);
        CHECK(abs((int)px27[0] - 119) <= 3 && abs((int)px27[1] - 133) <= 3 && abs((int)px27[2] - 160) <= 3 && px27[3] == 255,
              "pixel mismatch on standalone-warmed pair 27: got (%u,%u,%u,%u)", px27[0], px27[1], px27[2], px27[3]);
    }
    if (ubo_vs) nvn_gpu_buf_release(ubo_vs, NULL, NULL);
    if (ubo_fs) nvn_gpu_buf_release(ubo_fs, NULL, NULL);

cleanup:
    for (int i = 0; i < PAIR_N; ++i) {
        if (vs[i]) nvn_gpu_shader_release(vs[i]);
        if (fs[i]) nvn_gpu_shader_release(fs[i]);
        free(m_vs[i]);
        free(m_fs[i]);
    }
}

struct conc_arg {
    int tid;
    int is_demand;
    int count;   // calls to make
    int keys;    // distinct shader pairs (count > keys: go round them again, mostly cache hits)
    nvn_gpu_shader *vs;
    nvn_gpu_shader *fs;
    _Atomic int *started;
    _Atomic int *errors;
    _Atomic int *stopped_cnt;
};

static void *conc_worker(void *raw) {
    struct conc_arg *a = raw;
    for (int step = 0; step < a->count; ++step) {
        // Interleave order per thread so all 4 threads collide heavily on the SAME keys!
        const int k = step % a->keys;
        const int idx = (a->tid & 1) ? (a->keys - 1 - k) : ((k * 7 + a->tid) % a->keys);
        atomic_fetch_add(a->started, 1);
        nvn_gpu_err err = {0};
        if (a->is_demand) {
            nvn_gpu_pipe_desc d;
            fill_real_pipe_desc(&d, a->vs[idx], a->fs[idx], (unsigned)idx);
            nvn_gpu_pipe p = NULL;
            nvn_gpu_rc r = nvn_gpu_pipe_get(&d, NVN_GPU_PIPE_SYNC, &p, &err);
            if (r.code == NVN_GPU_E_STOPPED) { atomic_fetch_add(a->stopped_cnt, 1); break; }
            if (!nvn_gpu_ok(r) || !p) { atomic_fetch_add(a->errors, 1); break; }
        } else {
            nvn_gpu_pipe_desc wd = {0};
            wd.prim = NVN_DRAW_PRIMITIVE_TRIANGLES;
            wd.poly.mode = NVN_POLYGON_MODE_FILL;
            wd.st[NVN_GPU_SH_VS].sh = a->vs[idx];
            wd.st[NVN_GPU_SH_FS].sh = a->fs[idx];
            uint8_t hit[2] = {0, 0};
            nvn_gpu_rc r = nvn_gpu_vk_gpl_warm_parts(&wd, NVN_GPU_GPL_WARM_PRE | NVN_GPU_GPL_WARM_FS, hit, &err);
            if (r.code == NVN_GPU_E_STOPPED) { atomic_fetch_add(a->stopped_cnt, 1); break; }
            if (!nvn_gpu_ok(r)) { atomic_fetch_add(a->errors, 1); break; }
        }
    }
    return NULL;
}

static void run_concurrency(const char *shader_dir) {
    nvn_gpu_vk_test_set_max_dyn_ubo(16);
    nvn_gpu_shader vs[CONC_N] = {0}, fs[CONC_N] = {0};
    void *m_vs[CONC_N] = {0}, *m_fs[CONC_N] = {0};
    for (int i = 0; i < CONC_N; ++i) {
        char vn[32], fn[32];
        snprintf(vn, sizeof vn, "vs_%02d.vert", i);
        snprintf(fn, sizeof fn, "fs_%02d.frag", i);
        const int ubo_n = (i % 3 == 0) ? 1 : 0;
        if (!load_stage_spv(shader_dir, vn, NVN_GPU_SH_VS, (uint32_t)(300 + i), ubo_n, &vs[i], &m_vs[i]) ||
            !load_stage_spv(shader_dir, fn, NVN_GPU_SH_FS, (uint32_t)(400 + i), ubo_n, &fs[i], &m_fs[i]))
            goto cleanup;
    }

    _Atomic int started = 0, errors = 0, stopped_cnt = 0;
    pthread_t th[4];
    struct conc_arg args[4];
    for (int t = 0; t < 4; ++t) {
        args[t] = (struct conc_arg){
            .tid = t, .is_demand = (t == 3), .count = CONC_N, .keys = CONC_N,
            .vs = vs, .fs = fs, .started = &started, .errors = &errors, .stopped_cnt = &stopped_cnt,
        };
        CHECK(pthread_create(&th[t], NULL, conc_worker, &args[t]) == 0, "spawn worker %d", t);
    }
    for (int t = 0; t < 4; ++t) pthread_join(th[t], NULL);

    uint64_t pre_st[6] = {0}, fs_st[6] = {0}, wins[2] = {0}, whit[2] = {0};
    nvn_gpu_vk_test_gpl_part_stats(1, pre_st);
    nvn_gpu_vk_test_gpl_part_stats(2, fs_st);
    nvn_gpu_vk_gpl_warm_stats(wins, whit);
    const uint64_t pre_built = wins[0] + pre_st[2];
    const uint64_t fs_built  = wins[1] + fs_st[2];
    printf("GPL_WARM_CONC errors=%d pre_built=%llu(warm=%llu+dem=%llu) fs_built=%llu(warm=%llu+dem=%llu) warm_hit=%llu/%llu\n",
           atomic_load(&errors),
           (unsigned long long)pre_built, (unsigned long long)wins[0], (unsigned long long)pre_st[2],
           (unsigned long long)fs_built,  (unsigned long long)wins[1], (unsigned long long)fs_st[2],
           (unsigned long long)whit[0], (unsigned long long)whit[1]);
    CHECK(atomic_load(&errors) == 0, "concurrency worker errors=%d", atomic_load(&errors));
    CHECK(pre_built == CONC_N, "each unique PRE key must compile exactly once (got %llu want %d)",
          (unsigned long long)pre_built, CONC_N);
    CHECK(fs_built == CONC_N, "each unique FS key must compile exactly once (got %llu want %d)",
          (unsigned long long)fs_built, CONC_N);

cleanup:
    for (int i = 0; i < CONC_N; ++i) {
        if (vs[i]) nvn_gpu_shader_release(vs[i]);
        if (fs[i]) nvn_gpu_shader_release(fs[i]);
        free(m_vs[i]);
        free(m_fs[i]);
    }
}

static void run_midflight_close(const char *shader_dir) {
    nvn_gpu_vk_test_set_max_dyn_ubo(16);
    nvn_gpu_shader vs[PAIR_N] = {0}, fs[PAIR_N] = {0};
    void *m_vs[PAIR_N] = {0}, *m_fs[PAIR_N] = {0};
    for (int i = 0; i < PAIR_N; ++i) {
        char vn[32], fn[32];
        snprintf(vn, sizeof vn, "vs_%02d.vert", i);
        snprintf(fn, sizeof fn, "fs_%02d.frag", i);
        const int ubo_n = (i % 3 == 0) ? 1 : 0;
        if (!load_stage_spv(shader_dir, vn, NVN_GPU_SH_VS, (uint32_t)(500 + i), ubo_n, &vs[i], &m_vs[i]) ||
            !load_stage_spv(shader_dir, fn, NVN_GPU_SH_FS, (uint32_t)(600 + i), ubo_n, &fs[i], &m_fs[i]))
            goto cleanup;
    }

    _Atomic int started = 0, errors = 0, stopped_cnt = 0;
    pthread_t th[3];
    struct conc_arg args[3];
    for (int t = 0; t < 3; ++t) {
        args[t] = (struct conc_arg){
            .tid = t, .is_demand = 0, .count = MIDFLIGHT_CALLS, .keys = PAIR_N,
            .vs = vs, .fs = fs, .started = &started, .errors = &errors, .stopped_cnt = &stopped_cnt,
        };
        CHECK(pthread_create(&th[t], NULL, conc_worker, &args[t]) == 0, "spawn midflight worker %d", t);
    }
    while (atomic_load(&started) < 3) usleep(500);

    const uint64_t t0 = mono_ms();
    nvn_gpu_err err = {0};
    CHECK(OK(nvn_gpu_close(S2A_TEST_FENCE_NS, &err)), "midflight nvn_gpu_close: %s", err.why);
    const int at_close = atomic_load(&started);   // warm calls begun by the time close returned
    for (int t = 0; t < 3; ++t) pthread_join(th[t], NULL);
    const int at_join = atomic_load(&started);
    const uint64_t dt_ms = mono_ms() - t0;
    printf("GPL_WARM_MIDFLIGHT_CLOSE join_ms=%llu started_at_close=%d started_after_close=%d of %d errors=%d stopped=%d\n",
           (unsigned long long)dt_ms, at_close, at_join - at_close, 3 * MIDFLIGHT_CALLS, atomic_load(&errors),
           atomic_load(&stopped_cnt));
    CHECK(atomic_load(&errors) == 0, "midflight close worker errors=%d", atomic_load(&errors));
    // Judged by counts, not "close + join < 1 s" (load made that go red; join_ms above is only printed):
    //   close refuses new warm calls and waits only for the ones in flight, so it returns long before the
    //   backlog of 3 x MIDFLIGHT_CALLS is worked off, and afterwards each worker starts at most one more call (STOPPED).
    CHECK(at_close < 3 * MIDFLIGHT_CALLS, "close waited for the whole backlog (%d of %d warm calls begun)", at_close, 3 * MIDFLIGHT_CALLS);
    CHECK(at_join - at_close <= 3, "workers kept starting warm calls after close returned (%d more)", at_join - at_close);
    CHECK(nvn_gpu_vk_gpl_pre_seen(NULL) == 0, "gpl_pre_seen must reset to 0 after close");

cleanup:
    for (int i = 0; i < PAIR_N; ++i) {
        free(m_vs[i]);
        free(m_fs[i]);
    }
}

static void run_neg_key_drift(const char *shader_dir, int test_pre_clip) {
    nvn_gpu_vk_test_set_max_dyn_ubo(16);
    if (test_pre_clip) nvn_gpu_vk_test_set_eds_clip_neg1(0);
    nvn_gpu_shader vs = NULL, fs = NULL;
    void *m_vs = NULL, *m_fs = NULL;
    if (!load_stage_spv(shader_dir, "vs_00.vert", NVN_GPU_SH_VS, 700, 1, &vs, &m_vs) ||
        !load_stage_spv(shader_dir, "fs_00.frag", NVN_GPU_SH_FS, 701, 1, &fs, &m_fs))
        return;

    // Warm with default clip_neg1=0, a2c=0
    nvn_gpu_pipe_desc wd = {0};
    wd.prim = NVN_DRAW_PRIMITIVE_TRIANGLES;
    wd.poly.mode = NVN_POLYGON_MODE_FILL;
    wd.st[NVN_GPU_SH_VS].sh = vs;
    wd.st[NVN_GPU_SH_FS].sh = fs;
    uint8_t hit[2] = {0, 0};
    nvn_gpu_err err = {0};
    CHECK(OK(nvn_gpu_vk_gpl_warm_parts(&wd, NVN_GPU_GPL_WARM_PRE | NVN_GPU_GPL_WARM_FS, hit, &err)),
          "neg warm: %s", err.why);

    // Demand with deliberately drifted state:
    //   test_pre_clip=1 -> clip_neg1=1 (with gpl_eds_clip_neg1=0) -> PRE key MUST miss!
    //   test_pre_clip=0 -> ms.a2c=1 (alphaToCoverageEnable=1)     -> FS key MUST miss!
    nvn_gpu_pipe_desc d;
    fill_real_pipe_desc(&d, vs, fs, 0);
    if (test_pre_clip) d.clip_neg1 = 1;
    else d.ms.a2c = 1;
    nvn_gpu_pipe p = NULL;
    CHECK(OK(nvn_gpu_pipe_get(&d, NVN_GPU_PIPE_SYNC, &p, &err)), "neg demand: %s", err.why);

    uint64_t wins[2] = {0}, whit[2] = {0};
    nvn_gpu_vk_gpl_warm_stats(wins, whit);
    printf("NEG_KEY_DRIFT(%s) warm_hit=%llu/%llu\n", test_pre_clip ? "pre_clip" : "fs_a2c",
           (unsigned long long)whit[0], (unsigned long long)whit[1]);
    // Assert 1/1 warm hit so this negative control MUST FAIL RED when key drifts!
    if (test_pre_clip) {
        CHECK(whit[0] == 1, "NEG_KEY_DRIFT_PRE: clip_neg1 mismatch missed warm PRE (warm_hit_pre=%llu)",
              (unsigned long long)whit[0]);
    } else {
        CHECK(whit[1] == 1, "NEG_KEY_DRIFT_FS: a2c mismatch missed warm FS (warm_hit_fs=%llu)",
              (unsigned long long)whit[1]);
    }
    nvn_gpu_shader_release(vs);
    nvn_gpu_shader_release(fs);
    free(m_vs); free(m_fs);
}

static void run_disabled_mode(const char *shader_dir, const char *mode) {
    CHECK(nvn_gpu_vk_gpl_warm_supported() == 0, "%s: gpl_warm_supported must be 0", mode);
    nvn_gpu_shader vs = NULL, fs = NULL;
    void *m_vs = NULL, *m_fs = NULL;
    if (!load_stage_spv(shader_dir, "vs_00.vert", NVN_GPU_SH_VS, 800, 1, &vs, &m_vs) ||
        !load_stage_spv(shader_dir, "fs_00.frag", NVN_GPU_SH_FS, 801, 1, &fs, &m_fs))
        return;
    nvn_gpu_pipe_desc wd = {0};
    wd.prim = NVN_DRAW_PRIMITIVE_TRIANGLES;
    wd.poly.mode = NVN_POLYGON_MODE_FILL;
    wd.st[NVN_GPU_SH_VS].sh = vs;
    wd.st[NVN_GPU_SH_FS].sh = fs;
    nvn_gpu_err err = {0};
    nvn_gpu_rc r = nvn_gpu_vk_gpl_warm_parts(&wd, NVN_GPU_GPL_WARM_PRE | NVN_GPU_GPL_WARM_FS, NULL, &err);
    CHECK(r.code == NVN_GPU_E_UNSUPPORTED, "%s: warm_parts must reject with UNSUPPORTED (got %d)", mode, r.code);
    uint64_t wins[2] = {0}, whit[2] = {0};
    nvn_gpu_vk_gpl_warm_stats(wins, whit);
    CHECK(wins[0] == 0 && wins[1] == 0, "%s: warm_insert must remain 0/0", mode);
    nvn_gpu_shader_release(vs);
    nvn_gpu_shader_release(fs);
    free(m_vs); free(m_fs);
}

int main(int argc, char **argv) {
    if (argc != 3) return 2;
    const char *shader_dir = argv[1];
    const char *mode = argv[2];
    int already_closed = 0;

    const int driver_default = !strcmp(mode, "--driver-default");
    const int no_gpl = !strcmp(mode, "--no-gpl");
    const int no_sets = !strcmp(mode, "--no-sets");
    const int no_dynrender = !strcmp(mode, "--no-dynrender");
    const int no_eds = !strcmp(mode, "--no-eds");
    unsetenv("debug.s2a.nvk_gpl_warm");
    unsetenv("debug.s2a.nvk_pipe_gpl");
    if (driver_default) {
        unsetenv("debug.s2a.nvk_gpl_stage_sets");
        unsetenv("debug.s2a.nvk_gpl_dynrender");
        unsetenv("debug.s2a.nvk_gpl_eds");
    } else {
        // llvmpipe 与其他非 Turnip 驱动均需显式申请。
        if (no_gpl) setenv("debug.s2a.nvk_pipe_gpl", "0", 1);
        setenv("debug.s2a.nvk_gpl_stage_sets", no_sets ? "0" : "1", 1);
        setenv("debug.s2a.nvk_gpl_dynrender", no_dynrender ? "0" : "1", 1);
        setenv("debug.s2a.nvk_gpl_eds", no_eds ? "0" : "1", 1);
    }

    char why[256] = {0};
    if (s2a_vk_device_create(&g_dev, why, sizeof why)) {
        fprintf(stderr, "create device failed: %s\n", why);
        return 2;
    }
    g_desc.host_device = &g_dev;
    g_desc.app_label = "gpl-warm";
    if (!open_backend()) return 2;

    CHECK(g_dev.driver_id == VK_DRIVER_ID_MESA_LLVMPIPE, "expected llvmpipe, got %d", g_dev.driver_id);
    CHECK(g_dev.graphics_pipeline_library_enabled == !no_gpl, "GPL gate %s", mode);
    CHECK(nvn_vk_gpl_stage_sets_on() == !(driver_default || no_gpl || no_sets), "stage sets gate %s", mode);
    CHECK(nvn_vk_gpl_dynrender_on() == !(driver_default || no_gpl || no_dynrender), "dynrender gate %s", mode);
    CHECK(nvn_vk_gpl_eds_on() == !(driver_default || no_gpl || no_eds), "EDS gate %s", mode);

    if (!strcmp(mode, "--key-consistency-50")) run_key_consistency_50(shader_dir);
    else if (!strcmp(mode, "--concurrency"))   run_concurrency(shader_dir);
    else if (!strcmp(mode, "--midflight-close")) { run_midflight_close(shader_dir); already_closed = 1; }
    else if (!strcmp(mode, "--neg-key-drift-fs"))  run_neg_key_drift(shader_dir, 0);
    else if (!strcmp(mode, "--neg-key-drift-pre")) run_neg_key_drift(shader_dir, 1);
    else if (driver_default || no_gpl || no_sets || no_dynrender || no_eds) run_disabled_mode(shader_dir, mode);
    else return 2;

    if (!already_closed) {
        nvn_gpu_err err = {0};
        CHECK(OK(nvn_gpu_close(S2A_TEST_FENCE_NS, &err)), "close backend: %s", err.why);
    }
    CHECK(!s2a_vk_device_destroy(&g_dev, 1), "destroy device");
    printf("gpl-warm %s: failures=%d\n", mode, g_fail);
    return g_fail ? 1 : 0;
}
