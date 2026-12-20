// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 与计算写发布共用着色器、设备、管线和提交夹具。两段测试使用同一组像素及重开读数。
#define PD_FIXTURE
#include "t_cs_publish_split.c"
enum { CLEAN=1, BOTH, DIRTY, COPY, RESOLVE, UPLOAD, SNAP, POOL, SEG, STORE, INSERT, LATE, OVERLAP, DIRECT, COPY_WAR, DRAW_WAR, XFB_WAW };
#ifdef PUBLISH_OBSERVER
unsigned reopens(void) { return __atomic_load_n(&g_pd_bars[1], __ATOMIC_RELAXED); }
int batched(nvn_gpu_cmd c) { return c->tb_active && c->tb_n; }
// 直接调用反馈路径的实际拍照操作，在自动发布快照前用 VS 读这张图。
nvn_gpu_tex snapshot(nvn_gpu_cmd c, nvn_gpu_view src) {
    struct feedback_copy *f=feedback_alloc();
    if (!f) return NULL;
    f->source=src; f->next=c->feedback; c->feedback=f;
    return feedback_make(c,f) ? f->snap : NULL;
}
#else
unsigned reopens(void);
int batched(nvn_gpu_cmd c);
nvn_gpu_tex snapshot(nvn_gpu_cmd c, nvn_gpu_view src);
static const nvn_gpu_stage VS=NVN_GPU_SH_VS, FS=NVN_GPU_SH_FS;
// 让 SyncVal 在第二次提交时仍看得到第一次提交的访问，不在两段之间插入宿主等待。
static _Atomic int hold;
static int hold_fence(VkFence f) { (void)f; return atomic_load(&hold); }
static void submit(nvn_gpu_cmd c, unsigned n) {
    nvn_gpu_err e={0};
    CHECK(OK(nvn_gpu_cmd_commit(c,n,on_done,NULL,&e)), "submit %u %s",n,e.why);
}
static nvn_gpu_cmd next_segment(nvn_gpu_cmd c, int k, nvn_gpu_tex a, nvn_gpu_view av);
static void sample_pass(nvn_gpu_cmd c, nvn_gpu_pipe p, nvn_gpu_view out, nvn_gpu_view av,
                        nvn_gpu_view bv, nvn_gpu_tex target, int k, int pending) {
    nvn_gpu_pass_desc pass={.w=N,.h=N,.layers=1,.ncolor=1};
    pass.color[0].view=out; pass.color[0].load=NVN_GPU_LOAD_CLEAR; pass.color[0].store=NVN_GPU_STORE_STORE;
    nvn_gpu_pass_begin(c,&pass);
    if (k<SEG && exact) CHECK(publish_stamped(c,target),"missing write stamp");
    nvn_gpu_set_pipe(c,p);
    nvn_gpu_bind(c,FS,NULL,0);
    nvn_gpu_pool_table pool=NULL;
    const int clean=k==CLEAN || k==BOTH;
    nvn_gpu_binding b={.cls=NVN_GPU_RES_TEX,.u.view=clean ? bv : av};
    if (use_pool) {
        nvn_gpu_pool_item item={.state=NVN_GPU_POOL_READY,.resource.view=bv};
        nvn_gpu_pool_desc d={.kind=NVN_GPU_POOL_IMAGE,.count=1,.items=&item,.dummy.view=bv};
        nvn_gpu_err e={0};
        CHECK(OK(nvn_gpu_pool_create(&d,&pool,&e)), "pool %s",e.why);
        CHECK(OK(nvn_gpu_pool_bind(c,VS,0,pool,&e)), "pool bind %s",e.why);
    } else nvn_gpu_bind(c,VS,&b,1);
    nvn_gpu_draw_args args={.prim=NVN_DRAW_PRIMITIVE_TRIANGLES,.instances=1,.count=3};
    unsigned r=reopens();
    nvn_gpu_draw(c,&args);
    CHECK(reopens()-r==(unsigned)(pending && !(exact && clean)), "first reopens=%u",reopens()-r);
    if (k==BOTH) {
        b.u.view=av;
        nvn_gpu_bind(c,VS,&b,1);
        nvn_gpu_draw(c,&args);
        CHECK(reopens()-r==1, "second reopens=%u",reopens()-r);
    }
    nvn_gpu_pass_end(c);
    if (pool) nvn_gpu_pool_release(pool);
}
// 直接检查驱动收到的同步域。像素正确不能证明两笔访问之间存在依赖。
static _Atomic unsigned xfb_barriers;
static VKAPI_ATTR void VKAPI_CALL trace_barrier(VkCommandBuffer cb, VkPipelineStageFlags src,
        VkPipelineStageFlags dst, VkDependencyFlags flags, uint32_t nm, const VkMemoryBarrier *mem,
        uint32_t nb, const VkBufferMemoryBarrier *buf, uint32_t ni, const VkImageMemoryBarrier *img) {
    for (uint32_t i=0;i<nm;i++)
        if ((src & VK_PIPELINE_STAGE_TRANSFER_BIT) && (dst & VK_PIPELINE_STAGE_TRANSFORM_FEEDBACK_BIT_EXT) &&
            (mem[i].srcAccessMask & VK_ACCESS_MEMORY_WRITE_BIT) && (mem[i].dstAccessMask & VK_ACCESS_MEMORY_WRITE_BIT))
            atomic_fetch_add(&xfb_barriers,1);
    vkCmdPipelineBarrier(cb,src,dst,flags,nm,mem,nb,buf,ni,img);
}
extern __typeof__(vkGetDeviceProcAddr) __real_vkGetDeviceProcAddr;
VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL __wrap_vkGetDeviceProcAddr(VkDevice device, const char *name) {
    PFN_vkVoidFunction real=__real_vkGetDeviceProcAddr(device,name);
    if (real && !strcmp(name,"vkCmdPipelineBarrier")) return (PFN_vkVoidFunction)trace_barrier;
    return real;
}
static int run_order(const char *dir, int k) {
    const unsigned usage=NVN_GPU_TEX_RENDER|NVN_GPU_TEX_SAMPLED|NVN_GPU_TEX_STORAGE;
    nvn_gpu_tex a=make_tex(N,N,NVN_FORMAT_RGBA8,usage), b=make_tex(N,N,NVN_FORMAT_RGBA8,usage);
    nvn_gpu_tex out=make_tex(N,N,NVN_FORMAT_RGBA8,usage);
    nvn_gpu_view av=make_view(a), bv=make_view(b), ov=make_view(out);
    nvn_gpu_buf rb=make_buf(N*N*4,NVN_GPU_MEM_SHARED,NULL), ctr=make_buf(32,NVN_GPU_MEM_SHARED,NULL);
    const char *green="solid_green.frag";
    nvn_gpu_pipe write=k==XFB_WAW ? graphics_pipe(dir,"publish-capture.vert",green,-1,VS,0,1,0,0)
                                  : graphics_pipe(dir,"publish-store.vert",green,NVN_GPU_RES_IMAGE,VS,1,1,0,0);
    nvn_gpu_pipe read=k==DRAW_WAR ? graphics_pipe(dir,"publish-tex.vert",green,NVN_GPU_RES_TEX,VS,0,1,0,0) : NULL;
    nvn_gpu_cmd c=begin_cmd();
    nvn_gpu_clear_view(c,av,(float[4]){0,1,0,1},NULL,0);
    nvn_gpu_barrier(c,~0u);
    if (k==XFB_WAW) {
        nvn_gpu_fill_buf(c,rb,0,64,0);
        nvn_gpu_barrier(c,0x02);
        CHECK(publish_snapshot(c).pending==NVK_PD_W_XFER,"partial pending");
        nvn_gpu_xfb_desc xd={.buf={rb},.size={64},.ctr=ctr,.fresh=1};
        nvn_gpu_xfb_set(c,&xd);
        draw(c,write,ov,0,VS,NULL,NULL);
        nvn_gpu_xfb_set(c,NULL);
    } else {
        nvn_gpu_binding sample={.cls=NVN_GPU_RES_TEX,.u.view=av};
        nvn_gpu_binding store={.cls=NVN_GPU_RES_IMAGE,.u.view=av};
        if (k==COPY_WAR) nvn_gpu_copy_tex(c,a,0,0,NULL,b,0,0,NULL);
        else draw(c,read,bv,0,VS,&sample,NULL);
        unsigned before=reopens();
        draw(c,write,ov,0,VS,&store,NULL);
        CHECK(reopens()==before+1,"case=%d missing WAR reopen",k);
        nvn_gpu_barrier(c,~0u);
        nvn_gpu_copy_tex_buf(c,a,0,0,NULL,rb,0,N*4,N*N*4);
    }
    submit(c,1);
    wait_done(1);
    CHECK(g_done[0].code==NVN_GPU_OK,"completion");
    unsigned bad=0;
    if (k==XFB_WAW) {
        CHECK(atomic_load(&xfb_barriers)==1,"missing transfer to XFB write dependency");
        const uint8_t *cap=buf_cpu(rb);
        for (int i=0;i<3;i++) bad+=memcmp(cap+16*i,(float[4]){i,7,0,1},16)!=0;
    } else {
        const uint8_t *px=buf_cpu(rb);
        for (int i=0;i<N*N;i++) bad+=memcmp(px+i*4,(uint8_t[4]){i?0:255,i?255:0,0,255},4)!=0;
    }
    printf("pd split=%d inherit=%d exact=%d diag=%d case=%d reopen=%u xfb=%u bad=%u/64 failures=%d\n",
           split,inherit,exact,diag,k,reopens(),atomic_load(&xfb_barriers),bad,g_fail);
    nvn_gpu_view_release(av); nvn_gpu_view_release(bv); nvn_gpu_view_release(ov);
    nvn_gpu_tex_release(a); nvn_gpu_tex_release(b); nvn_gpu_tex_release(out);
    nvn_gpu_buf_release(rb,NULL,NULL); nvn_gpu_buf_release(ctr,NULL,NULL);
    return bad || g_fail;
}
static int run_pd(const char *dir, int k) {
    const unsigned usage=NVN_GPU_TEX_RENDER|NVN_GPU_TEX_SAMPLED;
    nvn_gpu_tex a=make_tex(N,N,NVN_FORMAT_RGBA8,usage), b=make_tex(N,N,NVN_FORMAT_RGBA8,usage);
    nvn_gpu_tex out=make_tex(N,N,NVN_FORMAT_RGBA8,usage), ms=NULL, target=a;
    nvn_gpu_view av=make_view(a), bv=make_view(b), ov=make_view(out), mv=NULL, snap=NULL;
    nvn_gpu_buf rb=make_buf(N*N*4,NVN_GPU_MEM_SHARED,NULL);
    nvn_gpu_buf buf=make_buf(16,NVN_GPU_MEM_SHARED,(uint32_t[4]){0});
    nvn_gpu_binding sb={.cls=NVN_GPU_RES_SSBO,.u.b={.buf=buf,.len=16}};
    const char *green="solid_green.frag", *full="fullscreen.vert";
    nvn_gpu_pipe read=k==STORE ? graphics_pipe(dir,"pass_store_read.vert",green,sb.cls,VS,0,1,0,0)
                               : graphics_pipe(dir,"publish-tex.vert",green,NVN_GPU_RES_TEX,VS,0,1,0,0);
    nvn_gpu_cmd c=begin_cmd();
    nvn_gpu_clear_view(c,bv,(float[4]){0,1,0,1},NULL,0);
    nvn_gpu_barrier(c,~0u);
    switch (k) {
    case COPY: nvn_gpu_copy_tex(c,b,0,0,NULL,a,0,0,NULL); break;
    case RESOLVE: {
        nvn_gpu_tex_desc td={.d={.target=NVN_TEXTURE_TARGET_2D_MULTISAMPLE,.format=NVN_FORMAT_RGBA8,
            .width=N,.height=N,.depth=1,.levels=1,.samples=4},.usage=NVN_GPU_TEX_RENDER};
        nvn_gpu_err e={0};
        CHECK(OK(nvn_gpu_tex_create(&td,&ms,&e)), "msaa %s",e.why);
        mv=make_view(ms);
        nvn_gpu_clear_view(c,mv,(float[4]){0,1,0,1},NULL,0);
        nvn_gpu_barrier(c,~0u);
        NVNcopyRegion rr={0,0,0,N,N,1};
        nvn_gpu_blit(c,mv,&rr,av,&rr,0);
        break;
    }
    case UPLOAD: {
        uint32_t px[N*N];
        for (int i=0;i<N*N;i++) px[i]=0xff00ff00;
        nvn_gpu_tex_upload(c,a,0,0,NULL,px,N*4,sizeof px);
        CHECK(batched(c), "not tex_pool");
        break;
    }
    case SNAP:
        target=snapshot(c,bv);
        CHECK(target, "snapshot");
        snap=make_view(target);
        break;
    case STORE:
        draw(c,graphics_pipe(dir,full,"pass_store_write.frag",sb.cls,FS,1,0,0,0),NULL,0,FS,&sb,NULL);
        break;
    default:
        draw(c,graphics_pipe(dir,full,green,-1,VS,0,1,0,0),av,0,VS,NULL,NULL);
        break;
    }
    if (k>=SEG) c=next_segment(c,k,a,av);
    if (k==STORE) draw(c,read,ov,0,VS,&sb,NULL);
    else {
        const int pending=k<SEG || (inherit && (k==DIRECT || (split && k!=INSERT && k!=OVERLAP)));
        sample_pass(c,read,ov,snap ? snap : av,bv,target,k,pending);
        if (k==CLEAN && exact) CHECK(publish_stamped(c,target),"lost stamp");
    }
    nvn_gpu_copy_tex_buf(c,out,0,0,NULL,rb,0,N*4,N*N*4);
    const unsigned n=k==OVERLAP ? 3 : k>=SEG ? 2 : 1;
    submit(c,n);
    atomic_store(&hold,0);
    wait_done(n);
    for (unsigned i=0;i<n;++i) CHECK(g_done[i].code==NVN_GPU_OK, "completion %u",i);
    const uint8_t *pixels=buf_cpu(rb), expected[4]={0,255,0,255};
    unsigned bad=0;
    for (int i=0;i<N*N;i++) bad+=memcmp(pixels+i*4,expected,4)!=0;
    printf("pd split=%d inherit=%d exact=%d diag=%d case=%d reopen=%u bad=%u/64 failures=%d\n",
           split,inherit,exact,diag,k,reopens(),bad,g_fail);
    if (mv) { nvn_gpu_view_release(mv); nvn_gpu_tex_release(ms); }
    if (snap) nvn_gpu_view_release(snap);
    nvn_gpu_view_release(av); nvn_gpu_view_release(bv); nvn_gpu_view_release(ov);
    nvn_gpu_tex_release(a); nvn_gpu_tex_release(b); nvn_gpu_tex_release(out);
    nvn_gpu_buf_release(rb,NULL,NULL); nvn_gpu_buf_release(buf,NULL,NULL);
    return bad || g_fail;
}
int main(int argc, char **argv) {
    if (argc!=4) return 2;
    int mode=atoi(argv[2]), k=atoi(argv[3]);
    split=mode&1; inherit=!!(mode&2); exact=!!(mode&4); diag=mode&8 ? 0 : 4; use_pool=k==POOL;
    if (k<CLEAN || k>XFB_WAW) return 2;
    char why[256]={0};
    if (s2a_vk_device_create(&g_dev,why,sizeof why)) { fprintf(stderr,"%s\n",why); return 2; }
    g_desc=(nvn_gpu_open_desc){.host_device=&g_dev,.app_label="pd"};
    g_fence_held=hold_fence;
    if (!open_backend()) return 2;
    int bad=k>=COPY_WAR ? run_order(argv[1],k) : run_pd(argv[1],k);
    nvn_gpu_err e={0};
    CHECK(OK(nvn_gpu_close(S2A_TEST_FENCE_NS,&e)), "close %s",e.why);
    CHECK(!s2a_vk_device_destroy(&g_dev,1), "device");
    return bad || g_fail;
}
#endif
