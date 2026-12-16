// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// Production draw / rw-image dispatch, public CPU writes, normal texture binding,
// then independent Metal readback. Expected colors are hand-written constants.
#include "nvn_mtl_view.h"   // nvn_mtl.m 的声明视图（tools/nvn_mtl_view.py）：nvn_mtl.m 编一次、各单测共用，链 $(NVN_MTL_VIEW_LIB)
#include "../gfx/nvn/nvn_protos.h"
#include <signal.h>
#include <sys/mman.h>
extern void *h_nvnBootstrapLoader(const char *name);
int s2a_direct_fault(void *addr, int is_write, void *uctx);
static unsigned checks, failures;
#define REQUIRE(c) do { if (!(c)) { fprintf(stderr,"SETUP FAIL %s:%d %s\n",__FILE__,__LINE__,#c); exit(2); } } while (0)
#define CHECK(c, ...) do { checks++; int ok=!!(c); failures+=!ok; printf("%s ",ok?"PASS":"FAIL"); printf(__VA_ARGS__); putchar('\n'); fflush(stdout); } while (0)
static void *api(const char *name) { void *p=h_nvnBootstrapLoader(name); REQUIRE(p); return p; }
#define API(name) ((NVNT_##name)api(#name))
enum { W=256, H=256, POOL_SIZE=16<<20, TEX_OFF=5<<20, OUT_OFF=4<<20, TID=7 };
static NVNdevice device; static NVNqueue queue; static NVNmemoryPool pool;
static uint8_t *memory; static prog_t graphics, writer, reader;
static void fault(int s, siginfo_t *si, void *uc) { if (s2a_direct_fault(si->si_addr,1,uc)) return; signal(s,SIG_DFL); }
static void finish(void) { uint64_t f=nvn_be_sub_commit(); REQUIRE(nvn_be_wait(f,10000000000ull)); REQUIRE(!mtl_last_commit_error()); }
static NSString *const source=@"#include <metal_stdlib>\nusing namespace metal;\n"
"vertex float4 tri(uint i [[vertex_id]]) { const float2 p[3]={float2(-1,-1),float2(3,-1),float2(-1,3)}; return float4(p[i],0,1); }\n"
"fragment float4 red() { return float4(1,0,0,1); }\n"
"struct Write { texture2d<float,access::write> image [[id(0)]]; };\n"
"kernel void wr(constant Write &a [[buffer(0)]],uint2 p [[thread_position_in_grid]]) { a.image.write(float4(1,0,0,1),p); }\n"
"struct Read { texture2d<float,access::read> image [[id(0)]]; device float4 *out [[id(1)]]; };\n"
"kernel void rd(constant Read &a [[buffer(0)]]) { a.out[0]=a.image.read(uint2(0)); a.out[1]=a.image.read(uint2(255)); }\n";
static NvShader *shader(id<MTLLibrary> lib, NSString *name, int stage, NSDictionary *reflection) {
    NvShader *s=[NvShader new]; s->stage=stage; s->fn=[lib newFunctionWithName:name]; REQUIRE(s->fn);
    strlcpy(s->key,stage==0?"aaaaaaaaaaaaaaaa_b":stage==1?"bbbbbbbbbbbbbbbb_b":[name isEqualToString:@"wr"]?"cccccccccccccccc_b":"dddddddddddddddd_b",sizeof s->key); s->rf.pos_attr=-1; s->rf.has_user=1;
    if (reflection) { char error[512]; REQUIRE(!nvn_refl_from_json(reflection,&s->rf,error,sizeof error));
        s->ae=[s->fn newArgumentEncoderWithBufferIndex:0]; REQUIRE(s->ae); s->arg_len=s->ae.encodedLength; }
    return s;
}
static void program(prog_t *p, NvProg *np) { *p=(prog_t){.magic=MAGIC('P','R','O','G'),.serial=nvn_new_serial()}; serial_put(p->serial,np); }
static void read_bound(void) {
    nvn_be_sub_begin(); state_reset(); S.tex_base=0; S.cprog=&reader; S.tex[5][0]=TID;
    S.ssbo[5][0]=(p_bind_buf){.addr=(uint64_t)(uintptr_t)(memory+OUT_OFF),.size=32}; args_dirty_all();
    p_dispatch d={.x=1,.y=1,.z=1}; dispatch(&d); finish();
}
static void pixels(const char *kind, const char *step, id<MTLTexture> image, int changed) {
    id<MTLBuffer> b=[g_dev newBufferWithLength:W*H*4 options:MTLResourceStorageModeShared]; REQUIRE(b);
    id<MTLCommandQueue> q=[g_dev newCommandQueue]; REQUIRE(q); id<MTLCommandBuffer> cb=[q commandBuffer];
    id<MTLBlitCommandEncoder> enc=[cb blitCommandEncoder]; REQUIRE(enc);
    [enc copyFromTexture:image sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0) sourceSize:MTLSizeMake(W,H,1)
        toBuffer:b destinationOffset:0 destinationBytesPerRow:W*4 destinationBytesPerImage:W*H*4];
    [enc endEncoding]; [cb commit]; [cb waitUntilCompleted]; REQUIRE(cb.status==MTLCommandBufferStatusCompleted);
    const uint8_t *a=b.contents, *z=a+(W*H-1)*4;
    CHECK(a[0]==(changed?0:255) && a[1]==(changed?255:0) && a[2]==0 && a[3]==255,
        "%s %s CPU-page (0,0) expected=(%d,%d,0,255), actual=(%u,%u,%u,%u)",kind,step,changed?0:255,changed?255:0,a[0],a[1],a[2],a[3]);
    CHECK(z[0]==255 && z[1]==0 && z[2]==0 && z[3]==255,
        "%s %s untouched-page (255,255) expected=(255,0,0,255), actual=(%u,%u,%u,%u)",kind,step,z[0],z[1],z[2],z[3]);
}
// Exercise a later alias that covers 16 KiB starting at the 64 KiB boundary.
// A page fingerprint computed for the complete range cannot describe this partial writeback.
static alias_key overlap;
static id<MTLTexture> overlap_texture;
static int64_t target_off;
static unsigned overlaps;
static void insert_overlap(const alias_key *key, uint64_t off) {
    if (off || overlaps || key->pool != (uint64_t)(uintptr_t)&pool || key->off != target_off) return;
    pthread_mutex_lock(&g_smu);
    overlap = *key;
    overlap.d.width = overlap.d.height = 64;
    overlap.off += 65536;
    REQUIRE(!nvn_hm_get(&g_alias, &overlap));
    alias_put_locked(&overlap, overlap_texture);
    nvn_hm_put(&g_alias_wrote, &overlap, (void *)(uintptr_t)UINT64_MAX);
    pthread_mutex_unlock(&g_smu);
    overlaps++;
}
static void run(id<MTLLibrary> lib, int compute, int restore) {
    const char *kind=compute?"rw-image dispatch":"color-attachment draw";
    NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b,&device);
    API(nvnTextureBuilderSetTarget)(&b,NVN_TEXTURE_TARGET_2D); API(nvnTextureBuilderSetSize2D)(&b,W,H);
    API(nvnTextureBuilderSetFormat)(&b,NVN_FORMAT_RGBA8); API(nvnTextureBuilderSetLevels)(&b,1);
    API(nvnTextureBuilderSetFlags)(&b,NVN_TEXTURE_FLAGS_IMAGE); API(nvnTextureBuilderSetStorage)(&b,&pool,TEX_OFF+(compute+restore*2)*(1<<20));
    NVNtexture texture={0}; REQUIRE(API(nvnTextureInitialize)(&texture,&b)); tex_t *t=(tex_t *)&texture;
    uint8_t *blue=malloc(W*H*4); REQUIRE(blue); for (int i=0;i<W*H;i++) { blue[4*i]=0; blue[4*i+1]=0; blue[4*i+2]=255; blue[4*i+3]=255; }
    NVNcopyRegion full={0,0,0,W,H,1}; API(nvnTextureWriteTexels)(&texture,NULL,&full,blue); free(blue);
    nvn_be_reg_tex(TID,t,NULL); read_bound();
    REQUIRE([tex_get(t->serial) isKindOfClass:[NvPkg class]]);
    const float *out=(float *)(memory+OUT_OFF); REQUIRE(out[2]==1 && out[6]==1);
    REQUIRE(tex_mtl(t));
    // Separate host pages are essential: current tracking promises page granularity.
    printf("CASE %s: initialized packed blue texture; host page size=%d\n",kind,getpagesize());
    nvn_be_sub_begin(); state_reset(); args_dirty_all();
    if (compute) { S.cprog=&writer; S.img[5][0]=TID; p_dispatch d={.x=W,.y=H,.z=1}; dispatch(&d); }
    else { S.prog=&graphics; rp_flush(); memset(&R.rt,0,sizeof R.rt); R.rt.n=1; R.rt.color[0]=t; R.has_rt=1; R.has_sc=0; g_pso_dirty=1;
        p_draw d={.prim=NVN_DRAW_PRIMITIVE_TRIANGLES,.count=3,.instances=1}; draw(&d,NULL); }
    finish();
    // Attachment binding may upgrade the packed image to render-target usage.
    // Read that live resource without invoking another texture resolution.
    REQUIRE([tex_get(t->serial) isKindOfClass:[NvPkg class]]);
    NvPkg *packed=tex_get(t->serial); REQUIRE(packed->tex);
    pixels(kind,"GPU writer",packed->tex,0);
    REQUIRE([tex_get(t->serial) isKindOfClass:[NvPkg class]]);
    // GPU 画红后后台回写，允许 CPU 读。下一次绑定同一张贴图不应把红色再传回原处。
    nvn_be_land_drain();
    if (restore == 2) {
        target_off=t->off; overlaps=0;
        overlap_texture=[g_dev newTextureWithDescriptor:[MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatRGBA8Unorm width:64 height:64 mipmapped:NO]];
        REQUIRE(overlap_texture);
        g_land_before_piece=insert_overlap;
    }
    gpu_land_x(t,1); nvn_be_land_drain();
    if (restore == 2) {
        g_land_before_piece=NULL;
        REQUIRE(overlaps==1);
        pthread_mutex_lock(&g_smu);
        CFRelease(alias_del_locked(&overlap));
        int published=packed->landed!=NULL;
        pthread_mutex_unlock(&g_smu);
        overlap_texture=nil;
        size_t wrong=0;
        for(size_t i=0;i<W*H*4;i+=4) {
            int blue=i>=65536 && i<81920;
            wrong += t->mem[i] != (blue?0:255) || t->mem[i+1] || t->mem[i+2] != (blue?255:0) || t->mem[i+3]!=255;
        }
        CHECK(!published && !wrong, "%s partial writeback: bad texels %zu, published full-range hash %d (expected 0/0)",kind,wrong,published);
        API(nvnTextureFinalize)(&texture);
        return;
    }
    CHECK(t->mem[0]==255 && t->mem[1]==0 && t->mem[2]==0 && t->mem[3]==255,
          "%s CPU sees the GPU color after writeback",kind);
    if (restore) {
        // 第一半改回初次上传的蓝色。它与旧页哈希相符，却与刚落回的红色不符。
        uint8_t *top=malloc(W*H*2); REQUIRE(top);
        for (int i=0;i<W*H/2;i++) { top[4*i]=0; top[4*i+1]=0; top[4*i+2]=255; top[4*i+3]=255; }
        NVNcopyRegion half={0,0,0,W,H/2,1};
        API(nvnTextureWriteTexels)(&texture,NULL,&half,top); free(top);
        uint64_t bytes=g_bp_up_bytes;
        read_bound();
        CHECK(out[0]==0 && out[1]==0 && out[2]==1 && out[3]==1 &&
              out[4]==1 && out[5]==0 && out[6]==0 && out[7]==1,
              "%s CPU restored original blue and untouched half stayed red (%.1f,%.1f,%.1f)/(%.1f,%.1f,%.1f)",
              kind,out[0],out[1],out[2],out[4],out[5],out[6]);
        CHECK(g_bp_up_bytes-bytes==W*H*2,
              "%s upload only changed half: %llu bytes (expected %u)",kind,(unsigned long long)(g_bp_up_bytes-bytes),W*H*2);
        API(nvnTextureFinalize)(&texture);
        return;
    }
    uint64_t before=g_pkg_partial, before_up=g_pkg_reuploads;
    read_bound();
    CHECK(before==g_pkg_partial && before_up==g_pkg_reuploads,
          "%s unmodified GPU writeback: extra partial uploads=%llu full=%llu (expected 0/0)",
          kind,(unsigned long long)(g_pkg_partial-before),(unsigned long long)(g_pkg_reuploads-before_up));
    CHECK(out[0]==1 && out[1]==0 && out[2]==0 && out[3]==1 && out[4]==1 && out[5]==0 && out[6]==0 && out[7]==1,
          "%s original binding still reads red after writeback",kind);

    const uint8_t green[4]={0,255,0,255}; NVNcopyRegion one={0,0,0,1,1,1}; API(nvnTextureWriteTexels)(&texture,NULL,&one,green);
    read_bound(); out=(float *)(memory+OUT_OFF);
    CHECK(out[0]==0 && out[1]==1 && out[2]==0 && out[3]==1,"%s normal sampled CPU pixel expected green, actual=(%.1f,%.1f,%.1f,%.1f)",kind,out[0],out[1],out[2],out[3]);
    CHECK(out[4]==1 && out[5]==0 && out[6]==0 && out[7]==1,"%s normal sampled untouched page expected red, actual=(%.1f,%.1f,%.1f,%.1f)",kind,out[4],out[5],out[6],out[7]);
    pixels(kind,"after CPU write / normal binding",tex_mtl(t),1);
    API(nvnTextureFinalize)(&texture);
}
static void run_scaled(void) {
    enum { SH=192 };
    NVNtextureBuilder b; API(nvnTextureBuilderSetDefaults)(&b); API(nvnTextureBuilderSetDevice)(&b,&device);
    API(nvnTextureBuilderSetTarget)(&b,NVN_TEXTURE_TARGET_2D); API(nvnTextureBuilderSetSize2D)(&b,W,SH);
    API(nvnTextureBuilderSetFormat)(&b,NVN_FORMAT_RGBA8); API(nvnTextureBuilderSetLevels)(&b,1);
    API(nvnTextureBuilderSetFlags)(&b,NVN_TEXTURE_FLAGS_COMPRESSIBLE); API(nvnTextureBuilderSetStorage)(&b,&pool,TEX_OFF);
    NVNtexture texture={0}; REQUIRE(API(nvnTextureInitialize)(&texture,&b)); tex_t *t=(tex_t *)&texture;
    uint8_t *blue=malloc(W*SH*4); REQUIRE(blue); for (int i=0;i<W*SH;i++) { blue[4*i]=0; blue[4*i+1]=0; blue[4*i+2]=255; blue[4*i+3]=255; }
    NVNcopyRegion full={0,0,0,W,SH,1}; API(nvnTextureWriteTexels)(&texture,NULL,&full,blue); free(blue);
    nvn_be_sub_begin(); state_reset(); args_dirty_all(); S.prog=&graphics;
    rp_flush(); memset(&R.rt,0,sizeof R.rt); R.rt.n=1; R.rt.color[0]=t; R.has_rt=1; R.has_sc=0; g_pso_dirty=1;
    p_draw d={.prim=NVN_DRAW_PRIMITIVE_TRIANGLES,.count=3,.instances=1}; draw(&d,NULL); finish();
    REQUIRE([tex_get(t->serial) isKindOfClass:[NvPkg class]]); NvPkg *pk=tex_get(t->serial);
    REQUIRE(pk->tex.width==W/2 && pk->tex.height==SH/2 && rs_state(pk->tex)==RS_SCALED);
    REQUIRE(pk->pgpu);   // The production attachment write must reach the partial-upload branch.
    printf("CASE scaled packed attachment: GPU storage=%lux%lu, game=%dx%d\n",(unsigned long)pk->tex.width,(unsigned long)pk->tex.height,W,SH);
    const uint8_t green[4]={0,255,0,255}; NVNcopyRegion one={0,0,0,1,1,1}; API(nvnTextureWriteTexels)(&texture,NULL,&one,green);
    nvn_be_sub_begin(); state_reset(); id<MTLTexture> image=tex_mtl(t); REQUIRE(image); finish();
    int full_size=image.width==W && image.height==SH;
    CHECK(full_size,"scaled CPU update rebuilds game-size storage expected=%dx%d actual=%lux%lu",W,SH,(unsigned long)image.width,(unsigned long)image.height);
    if (full_size) {
        id<MTLBuffer> buf=[g_dev newBufferWithLength:W*SH*4 options:MTLResourceStorageModeShared]; REQUIRE(buf);
        id<MTLCommandQueue> q=[g_dev newCommandQueue]; id<MTLCommandBuffer> cb=[q commandBuffer]; id<MTLBlitCommandEncoder> enc=[cb blitCommandEncoder]; REQUIRE(enc);
        [enc copyFromTexture:image sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0,0,0) sourceSize:MTLSizeMake(W,SH,1)
            toBuffer:buf destinationOffset:0 destinationBytesPerRow:W*4 destinationBytesPerImage:W*SH*4];
        [enc endEncoding]; [cb commit]; [cb waitUntilCompleted]; REQUIRE(cb.status==MTLCommandBufferStatusCompleted);
        const uint8_t *p=buf.contents, *z=p+(W*SH-1)*4;
        CHECK(p[0]==0 && p[1]==255 && p[2]==0 && p[3]==255,"scaled CPU-page expected green actual=(%u,%u,%u,%u)",p[0],p[1],p[2],p[3]);
        // NVN semantics (by hand): the draw wrote the whole texture red, the CPU then wrote texel (0,0) green, so the far texel is red, as in run()'s untouched page.
        //   The whole re-upload reads guest memory, which holds the red since gpu_land draws a reduced storage back to the game's size first (D-AE6B; before that it was the blue from WriteTexels)
        CHECK(z[0]==255 && z[1]==0 && z[2]==0 && z[3]==255,"scaled whole re-upload takes the GPU-written texels landed in guest memory expected red actual=(%u,%u,%u,%u)",z[0],z[1],z[2],z[3]);
    }
    nvn_be_sub_begin(); state_reset(); args_dirty_all(); S.prog=&graphics;
    rp_flush(); memset(&R.rt,0,sizeof R.rt); R.rt.n=1; R.rt.color[0]=t; R.has_rt=1; R.has_sc=0; g_pso_dirty=1;
    draw(&d,NULL); finish(); pk=tex_get(t->serial);
    CHECK(pk->tex.width==W/2 && pk->tex.height==SH/2,"rebuilt packed attachment scales on next pass expected=%dx%d actual=%lux%lu",W/2,SH/2,(unsigned long)pk->tex.width,(unsigned long)pk->tex.height);
    API(nvnTextureFinalize)(&texture);
}
// One source image, one destination. Adjacent/overlapping fragments of a row
// may join. A hole, another level or a different layer must never join.
static void check_rect_union(void) {
    rect_list l = {0};
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 32; x++)
            rect_add(&l, 0, 0, x * 16, y * 8, x < 31 ? 32 : 16, 8);
    CHECK(l.n == 1 && l.r[0].w == 512 && l.r[0].h == 64, "overlapping page runs: %d copies (expected 1)", l.n);
    free(l.r); l = (rect_list){0};
    rect_add(&l, 0, 0, 0, 0, 8, 8); rect_add(&l, 0, 0, 9, 0, 7, 8);
    rect_add(&l, 0, 1, 9, 0, 7, 8); rect_add(&l, 1, 1, 9, 0, 7, 8);
    rect_add(&l, 1, 1, 9, 8, 6, 8);
    CHECK(l.n == 5, "hole, layer, level and L-shaped union remain separate: %d copies", l.n);
    free(l.r); l = (rect_list){0};
    uint32_t seed = 123;
    unsigned wrong = 0;
    for (int it = 0; it < 128; it++) {
        uint8_t want[16][32] = {{0}}, got[16][32] = {{0}};
        l.n = 0;
        for (int row = 0; row < 16; row++) for (int col = 0; col < 32; col++) {
            seed = 1664525u * seed + 1013904223u;
            if ((seed >> 24) < 144) continue;
            int len = col + 1 < 32 && (seed & 4) ? 2 : 1;
            memset(&want[row][col], 1, len); rect_add(&l, 1, 2, col, row, len, 1);
        }
        for (int i = 0; i < l.n; i++) {
            up_rect r = l.r[i];
            REQUIRE(r.level == 1 && r.layer == 2 && r.x < 32 && r.y < 16 && r.w <= 32-r.x && r.h <= 16-r.y);
            for (unsigned k = r.y; k < r.y + r.h; k++) memset(&got[k][r.x], 1, r.w);
        }
        wrong += memcmp(want, got, sizeof got) != 0;
    }
    CHECK(!wrong, "holes in 128 dirty-page maps: %u differences", wrong);
    free(l.r);
}
// 和贴图的脏页检查一样，从头向后查。不能跨过未映射或不可读的中间页，
// 下次检查要重新看权限。用查询次数衡量连续大块，避免依赖测试机时钟频率。
static void test_ph_window(void) {
    const size_t pg = nvn_dirty_page_size(), size = pg * 96;
    uint8_t *p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    REQUIRE(p != MAP_FAILED);
    ph_window win = {0};
    int ok_pages = 1;
    for (size_t i = 0; i < size; i += pg)
        ok_pages &= ph_readable(&win, p + i, pg, size - i);
    CHECK(ok_pages && win.queries <= 12, "96 个连续可读页，权限查询 %zu 次（期望 ≤12）", win.queries);
    REQUIRE(!mprotect(p + pg * 6, pg, PROT_NONE));
    REQUIRE(!munmap(p + pg * 9, pg));
    win = (ph_window){0}; ok_pages = 1;
    for (size_t i = 0; i < 12; i++) {
        size_t off = i * pg + (i == 0 ? 3 : 0), end = (i + 1) * pg - (i == 11 ? 7 : 0);
        int v = ph_readable(&win, p + off, end - off, 12 * pg - 7 - off);
        ok_pages &= v == (i != 6 && i != 9);
    }
    CHECK(ok_pages, "逐页权限保留开头、尾部、不可读页、空洞和后续可读页");
    REQUIRE(!mprotect(p + pg * 6, pg, PROT_READ));
    win = (ph_window){0};
    CHECK(ph_readable(&win, p + pg * 6, 7, 7), "下一轮重查恢复的权限");
    REQUIRE(!munmap(p, pg * 9)); REQUIRE(!munmap(p + pg * 10, size - pg * 10));
}

int main(int argc, char **argv) { @autoreleasepool {
    test_ph_window();
    check_rect_union();
    REQUIRE(argc==1 || (argc==2 && !strcmp(argv[1],"scaled"))); int scaled=argc==2;
    setenv("S2A_RES_SCALE",scaled?"0.5":"1",1);
    setvbuf(stdout,NULL,_IOLBF,0); setenv("DM_PSO_ARCHIVE","0",1);
    struct sigaction sa={0}; sa.sa_sigaction=fault; sa.sa_flags=SA_SIGINFO; sigaction(SIGBUS,&sa,NULL); sigaction(SIGSEGV,&sa,NULL);
    NVNdeviceBuilder db; API(nvnDeviceBuilderSetDefaults)(&db); REQUIRE(API(nvnDeviceInitialize)(&device,&db));
    NVNqueueBuilder qb; API(nvnQueueBuilderSetDefaults)(&qb); API(nvnQueueBuilderSetDevice)(&qb,&device); REQUIRE(API(nvnQueueInitialize)(&queue,&qb));
    REQUIRE(!posix_memalign((void **)&memory,65536,POOL_SIZE)); memset(memory,0,POOL_SIZE);
    NVNmemoryPoolBuilder pb; API(nvnMemoryPoolBuilderSetDefaults)(&pb); API(nvnMemoryPoolBuilderSetDevice)(&pb,&device);
    API(nvnMemoryPoolBuilderSetStorage)(&pb,memory,POOL_SIZE); API(nvnMemoryPoolBuilderSetFlags)(&pb,NVN_MEMORY_POOL_FLAGS_CPU_UNCACHED|NVN_MEMORY_POOL_FLAGS_GPU_CACHED); REQUIRE(API(nvnMemoryPoolInitialize)(&pool,&pb));
    const op_hdr empty={OP_END,sizeof(op_hdr)}; nvn_be_exec((const uint8_t *)&empty); printf("BACKEND Metal%d\n",g_m3?3:4);
    NSError *error=nil; id<MTLLibrary> lib=[g_dev newLibraryWithSource:source options:nil error:&error]; if(!lib) fprintf(stderr,"MSL %s\n",error.localizedDescription.UTF8String); REQUIRE(lib);
    NvProg *gp=[NvProg new]; gp->sh[0]=shader(lib,@"tri",0,nil); gp->sh[1]=shader(lib,@"red",1,nil); gp->sh[1]->rf.color_known=1; gp->sh[1]->rf.color_mask=1; program(&graphics,gp);
    NvProg *wp=[NvProg new]; wp->sh[5]=shader(lib,@"wr",5,@{@"route":@"B",@"threadgroup_size":@[@1,@1,@1],@"bindings":@[@{@"kind":@"img",@"reg":@0,@"arg_id":@0,@"rw":@YES,@"msl_type":@"texture2d<float, access::write>"}]}); program(&writer,wp);
    NvProg *rp=[NvProg new]; rp->sh[5]=shader(lib,@"rd",5,@{@"route":@"B",@"threadgroup_size":@[@1,@1,@1],@"bindings":@[@{@"kind":@"tex",@"reg":@0,@"arg_id":@0,@"msl_type":@"texture2d<float>"},@{@"kind":@"sbuf",@"reg":@0,@"arg_id":@1,@"rw":@YES}]}); program(&reader,rp);
    if (scaled) run_scaled(); else { run(lib,0,0); run(lib,1,0); run(lib,0,1); run(lib,1,1); run(lib,0,2); run(lib,1,2); }
    printf("%s t_nvn_pkg_gpu_write%s: %u checks, %u failures\n",failures?"✗":"✓",scaled?" scaled":"",checks,failures); return failures?1:0;
} }
