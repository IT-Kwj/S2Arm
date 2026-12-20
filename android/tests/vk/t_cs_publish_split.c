// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 同一文件分两个翻译单元。后端侧只读实际下发计数和待同步表，用例侧经公开录制接口跑像素。
#include "nvn_vk_pass_dep.h"
struct publish_state { unsigned pending, owed, barriers; };
#ifdef PUBLISH_OBSERVER
#include "backend_vulkan.c"
struct publish_state publish_snapshot(nvn_gpu_cmd c) {
    return (struct publish_state){pd_get(c->cb), c->cs_owed, nvn_vk_dbg_dq_opcnt("vkCmdPipelineBarrier")};
}
int publish_stamped(nvn_gpu_cmd c, nvn_gpu_tex t) {
    return c->pd_gen && atomic_load(&t->pd_wr_gen) == c->pd_gen;
}
#else
#define main backend_fixture_main
#define nvn_plat_flag base_flag
#include "t_backend_vk.c"
#undef nvn_plat_flag
#undef main
struct publish_state publish_snapshot(nvn_gpu_cmd c);
int publish_stamped(nvn_gpu_cmd c, nvn_gpu_tex t);
static int split;
#ifdef PD_FIXTURE
static int inherit, exact, diag, use_pool;
#endif
int nvn_plat_flag(const char *name, int dflt) {
    // 非安卓共享后端必须缺省走保守路径。下方仅对本次测试显式打开。
    if (!strcmp(name, "nvk_barrier_opt") || !strcmp(name, "nvk_barrier_dedup") ||
        !strcmp(name, "nvk_cs_publish_split") || !strcmp(name, "nvk_pd_seg_inherit") ||
        !strcmp(name, "nvk_pd_reopen_exact")) {
        CHECK(dflt == 0, "host default %s=%d", name, dflt);
        if (!strcmp(name, "nvk_cs_publish_split")) return split;
        if (!strcmp(name, "nvk_barrier_opt") || !strcmp(name, "nvk_barrier_dedup")) return 1;
    }
#ifdef PD_FIXTURE
    if (!strcmp(name, "nvk_pd_seg_inherit")) return inherit;
    if (!strcmp(name, "nvk_pd_reopen_exact")) return exact;
    if (!strcmp(name, "nvk_diag")) return diag;
    if (!strcmp(name, "nvk_pass_overlap")) return 0;
#else
    if (!strcmp(name, "nvk_diag")) return 4;
    if (!strcmp(name, "nvk_pd_reopen_exact")) return 1;
    if (!strcmp(name, "nvk_pass_overlap")) return 2;
#endif
    return base_flag(name, dflt);
}

enum { ATTR = 1, UBO, LOAD, FIRST, HIGH, GSTORE, WAR, ATTACH, N = 8 };
static nvn_gpu_pipe graphics_pipe(const char *dir, const char *vn, const char *fn,
                                  int cls, int stage, int write, int color, int attr, int red_only) {
    nvn_gpu_layout_ent ent = {.cls=cls, .count=1, .access=write ? NVN_GPU_ACC_W : NVN_GPU_ACC_R, .stages=1u << stage};
#ifdef PD_FIXTURE
    if (use_pool && cls == NVN_GPU_RES_TEX) { ent.count=2; ent.src_kind=NVN_RB_TEXP; }
#endif
    const nvn_gpu_layout layout = {.nent=1, .ent=&ent};
    nvn_gpu_shader vs=NULL, fs=NULL;
    void *vm=NULL, *fm=NULL;
    int ok = load_shader_pair(dir, vn, fn, cls >= 0 && stage == NVN_GPU_SH_VS ? &layout : NULL,
                              cls >= 0 && stage == NVN_GPU_SH_FS ? &layout : NULL, &vs, &fs, &vm, &fm);
    free(vm); free(fm);
    CHECK(ok, "load %s %s", vn, fn);
    if (!ok) return NULL;
    nvn_gpu_pipe_desc pd = {
        .st = {[NVN_GPU_SH_VS].sh=vs, [NVN_GPU_SH_FS].sh=fs},
        .cfmt={color ? NVN_FORMAT_RGBA8 : 0}, .chmask.mask=color ? (red_only ? 1 : 15) : 0,
        .color.logic_op=NVN_LOGIC_OP_COPY, .poly.mode=NVN_POLYGON_MODE_FILL,
        .samples=1, .prim=NVN_DRAW_PRIMITIVE_TRIANGLES,
    };
    if (attr) { pd.attr[0].fmt=NVN_FORMAT_R32UI; pd.stream[0].stride=4; }
    nvn_gpu_pipe p=NULL;
    nvn_gpu_err e={0};
    CHECK(OK(nvn_gpu_pipe_get(&pd, NVN_GPU_PIPE_SYNC, &p, &e)), "graphics: %s", e.why);
    nvn_gpu_shader_release(vs); nvn_gpu_shader_release(fs);
    return p;
}

static void draw(nvn_gpu_cmd c, nvn_gpu_pipe pipe, nvn_gpu_view view, int load, int stage,
                 nvn_gpu_binding *binding, nvn_gpu_buf args) {
    nvn_gpu_pass_desc pass={.w=view ? N : 1, .h=view ? N : 1, .layers=1, .ncolor=view ? 1 : 0};
    if (view) {
        pass.color[0].view=view;
        pass.color[0].load=load ? NVN_GPU_LOAD_LOAD : NVN_GPU_LOAD_CLEAR;
        pass.color[0].store=NVN_GPU_STORE_STORE;
    }
    nvn_gpu_pass_begin(c, &pass);
    nvn_gpu_set_pipe(c, pipe);
    if (stage != NVN_GPU_SH_FS) nvn_gpu_bind(c,NVN_GPU_SH_FS,NULL,0);
    if (binding) nvn_gpu_bind(c, stage, binding, 1);
    if (args) nvn_gpu_set_vbuf(c, 0, args, 0);
    nvn_gpu_draw_args a={.prim=NVN_DRAW_PRIMITIVE_TRIANGLES, .instances=1, .count=3, .ind=args};
    nvn_gpu_draw(c, &a);
    nvn_gpu_pass_end(c);
}

#ifndef PD_FIXTURE
static void dispatch(nvn_gpu_cmd c, const char *dir, nvn_gpu_binding *b, int image) {
    nvn_gpu_layout_ent ent={.count=1, .cls=b->cls, .access=NVN_GPU_ACC_W, .stages=1u << NVN_GPU_SH_CS};
    nvn_gpu_layout layout={.nent=1, .ent=&ent};
    nvn_gpu_shader sh=NULL;
    nvn_gpu_pipe pipe=mk_cpipe(dir, image ? "publish-img.comp" : "publish.comp", &layout, &sh);
    CHECK(pipe != NULL, "publish cs");
    if (!pipe) return;
    nvn_gpu_set_pipe(c, pipe);
    nvn_gpu_bind(c, NVN_GPU_SH_CS, b, 1);
    nvn_gpu_dispatch(c, pipe, image ? N : 1, image ? N : 1, 1, NULL, 0);
    nvn_gpu_shader_release(sh);
}

static int run_case(const char *dir, int k) {
    const uint32_t want[4]={3,1,0,0}, zero[4]={0};
    nvn_gpu_buf buf=make_buf(16, NVN_GPU_MEM_SHARED, k == WAR ? want : zero);
    nvn_gpu_buf rb=make_buf(N*N*4, NVN_GPU_MEM_SHARED, NULL);
    nvn_gpu_tex tex=make_tex(N,N,NVN_FORMAT_RGBA8,NVN_GPU_TEX_RENDER|NVN_GPU_TEX_STORAGE);
    nvn_gpu_view view=make_view(tex);
    nvn_gpu_tex src=k == ATTACH ? make_tex(N,N,NVN_FORMAT_RGBA8,NVN_GPU_TEX_RENDER|NVN_GPU_TEX_SAMPLED) : NULL;
    nvn_gpu_view sv=src ? make_view(src) : NULL;
    if (!buf || !rb || !view || (k == ATTACH && !sv)) return 1;
    nvn_gpu_binding b={.cls=NVN_GPU_RES_SSBO, .u.b={.buf=buf, .len=16}};
    nvn_gpu_binding image={.cls=NVN_GPU_RES_IMAGE, .u.view=view};
    nvn_gpu_binding sample={.cls=NVN_GPU_RES_TEX, .u.view=sv};
    const int vs=NVN_GPU_SH_VS, fs=NVN_GPU_SH_FS, ssbo=NVN_GPU_RES_SSBO;
    const char *green="solid_green.frag", *full="fullscreen.vert";
    nvn_gpu_cmd c=begin_cmd();
    if (k != FIRST) nvn_gpu_barrier(c, ~0u);
    switch (k) {
    case ATTR: case HIGH: dispatch(c,dir,&b,0); break;
    case UBO: b.cls=NVN_GPU_RES_UBO; nvn_gpu_buf_write(c,buf,0,want,16); break;
    case LOAD:
        nvn_gpu_clear_view(c,view,(float[4]){0},NULL,0);
        CHECK(publish_stamped(c,tex), "missing transfer stamp");
        nvn_gpu_barrier(c, ~0u);
        CHECK(!publish_stamped(c,tex), "stale transfer stamp");
        dispatch(c,dir,&image,1);
        break;
    case GSTORE:
        draw(c,graphics_pipe(dir,full,"pass_store_write.frag",ssbo,fs,1,0,0,0),NULL,0,fs,&b,NULL);
        break;
    case WAR:
        draw(c,graphics_pipe(dir,"pass_store_read.vert",green,ssbo,vs,0,1,0,0),view,0,vs,&b,NULL);
        break;
    case ATTACH:
        draw(c,graphics_pipe(dir,full,green,-1,vs,0,1,0,0),sv,0,vs,NULL,NULL);
        break;
    }
    if (k == ATTACH) CHECK(publish_stamped(c,src), "missing attachment stamp");
    struct publish_state pre=publish_snapshot(c);
    nvn_gpu_barrier(c,k == HIGH ? 0x132 : k == UBO ? 0x28 : 0x32);
    struct publish_state post=publish_snapshot(c);
    const int publish=split && k!=FIRST && k!=GSTORE && k!=HIGH;
    const unsigned bars=post.barriers-pre.barriers;
    // LOAD 配对两臂都撤去片元发布，只保留计算/传输发布供同步校验辨别。
    const int isolated_load=k==LOAD && getenv("PUBLISH_ISOLATE");
    CHECK(bars == 1u+publish-isolated_load && post.owed == (unsigned)publish,
          "route case=%d barriers=%u owed=%u", k,bars,post.owed);
    if (k == ATTACH && split) CHECK((pre.pending & post.pending & NVK_PD_W_ATTACH), "lost ATTACH");
    switch (k) {
    case ATTR: case HIGH:
        draw(c,graphics_pipe(dir,"publish.vert","pass_store_read.frag",ssbo,fs,0,1,1,0),view,0,fs,&b,buf);
        break;
    case UBO:
        draw(c,graphics_pipe(dir,"publish-ubo.vert",green,b.cls,vs,0,1,0,0),view,0,vs,&b,NULL);
        break;
    case LOAD: case FIRST:
        // imageStore 写黄，LOAD 后只写红通道为 0。丢失 LOAD 会使绿色和 alpha 不符。
        draw(c,graphics_pipe(dir,full,green,-1,vs,0,1,0,k==LOAD),view,k==LOAD,vs,NULL,NULL);
        break;
    case GSTORE:
        draw(c,graphics_pipe(dir,"pass_store_read.vert",green,ssbo,vs,0,1,0,0),view,0,vs,&b,NULL);
        break;
    case WAR: dispatch(c,dir,&b,0); break;
    case ATTACH:
        draw(c,graphics_pipe(dir,"publish-tex.vert",green,sample.cls,vs,0,1,0,0),view,0,vs,&sample,NULL);
        break;
    }
    nvn_gpu_copy_tex_buf(c,tex,0,0,NULL,rb,0,N*4,N*N*4);
    nvn_gpu_err e={0};
    if (!OK(nvn_gpu_cmd_commit(c,1,on_done,NULL,&e))) { fprintf(stderr,"commit %s\n",e.why); return 1; }
    wait_done(1);
    CHECK(g_done[0].code==NVN_GPU_OK, "completion %d",g_done[0].code);
    const uint8_t *pixels=buf_cpu(rb), expected[4]={0,255,0,255};
    unsigned bad=0;
    for (int i=0; i<N*N; i++) bad+=memcmp(pixels+i*4,expected,4)!=0;
    printf("publish split=%d case=%d barriers=%u owed=%u bad=%u/%d failures=%d\n",split,k,
           bars,post.owed,bad,N*N,g_fail);
    if (sv) nvn_gpu_view_release(sv);
    if (src) nvn_gpu_tex_release(src);
    nvn_gpu_view_release(view); nvn_gpu_tex_release(tex);
    nvn_gpu_buf_release(rb,NULL,NULL); nvn_gpu_buf_release(buf,NULL,NULL);
    return bad || g_fail;
}
int main(int argc, char **argv) {
    if (argc != 4) return 2;
    split=atoi(argv[2]);
    const int k=atoi(argv[3]);
    if (k<ATTR || k>ATTACH) return 2;
    char why[256]={0};
    if (s2a_vk_device_create(&g_dev,why,sizeof why)) { fprintf(stderr,"%s\n",why); return 2; }
    g_desc=(nvn_gpu_open_desc){.host_device=&g_dev,.app_label="cs-publish"};
    if (!open_backend()) return 2;
    const int bad=run_case(argv[1],k);
    nvn_gpu_err e={0};
    CHECK(OK(nvn_gpu_close(S2A_TEST_FENCE_NS,&e)), "close %s", e.why);
    CHECK(!s2a_vk_device_destroy(&g_dev,1), "device");
    return bad || g_fail;
}
#endif
#endif
