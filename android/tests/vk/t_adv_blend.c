// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 安卓 NVN 高级混合（片元自算）lavapipe 夹具：真编译器（DirectAdvancedBlend 后处理）出的片元 SPIR-V 在真 Vulkan 驱动上画，结果对独立参照。
//   一个 4×4 RGBA32F 附件先清成目标色 (0.3, 0.6, 0.15, 0.75)（预乘），片元写常量源色 (1, 0.5, 0, 0.5)；目标快照按程序结果的 set / binding
//   绑附件 0 自己的视图（同回放 rp_draw.c NVN_RB_FBC），后端反馈快照在画前拷出「本笔之前」的内容；管线对目标 0 不混合（同 replay_pipe_desc）。
//   16 个像素都必须等于 fs_<事实>.want（graphics/nvn/tests/nv_blend_advanced_ref.py 算，android/tests/vk/adv_blend_want.py 写），|差| < 1e-5。
//   反证：同一夹具画不带事实的 fs_0（片元原样写源色），像素必须不等于 OVERLAY 的期望（夹具读到的确是混合结果，不是源色本身）。
// 用法：t_adv_blend <着色器目录（fullscreen.vert.spv）> <料目录> <事实十六进制>|neg
#include "nvn_backend.h"
#include "vk_die.h"
#include "nvn_plat_vk.h"
#include "vk_device.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static nvn_gpu_err err;
#define REQUIRE(x) do { if(!(x)){fprintf(stderr,"fixture failed line %d: %s rc=%d why=%s\n",__LINE__,#x,err.rc.code,err.why);s2a_vk_die(2);} } while(0)
#define GPU(x) REQUIRE(nvn_gpu_ok(x))
const char *const *nvn_plat_vk_instance_exts(uint32_t *n){*n=0;return NULL;}
VkResult nvn_plat_vk_surface_create(VkInstance i,void *w,VkSurfaceKHR *s){(void)i;(void)w;*s=VK_NULL_HANDLE;return VK_ERROR_EXTENSION_NOT_PRESENT;}
int nvn_plat_window_size(void *w,uint32_t *x,uint32_t *y){(void)w;(void)x;(void)y;return 0;}
void nvn_plat_safepoint(void){}
int nvn_plat_flag(const char *n,int d){(void)n;return d;}
#include "../s2a_test_log.h"   // 一行一次 write：长行不被别的线程劈开（12-18 main android-vk 偶发红）
void nvn_plat_log(int l,const char *c,const char *s){(void)l;s2a_test_logf("[%s] %s\n",c?c:"",s?s:"");}
static void done(void *u,const nvn_gpu_done *d){(void)u;REQUIRE(d->status==NVN_GPU_DONE_OK);}
static void *slurp(const char *path,size_t *n) {
    FILE *f=fopen(path,"rb");if(!f)return NULL;REQUIRE(!fseek(f,0,SEEK_END));long len=ftell(f);REQUIRE(len>=0);rewind(f);
    char *data=malloc((size_t)len+1);REQUIRE(data);REQUIRE(fread(data,1,(size_t)len,f)==(size_t)len);fclose(f);data[len]=0;*n=(size_t)len;return data;
}
static nvn_gpu_shader shader(const char *path,nvn_gpu_stage stage,const nvn_gpu_layout *layout) {
    size_t n=0;void *data=slurp(path,&n);REQUIRE(data&&n>0);
    nvn_gpu_shader_src s={0};s.stage=stage;s.kind=NVN_GPU_BLOB_SPIRV;s.entry="main";s.blob=data;s.bytes=n;s.layout=layout;
    nvn_gpu_shader h=NULL;GPU(nvn_gpu_shader_load(&s,&h,&err));free(data);return h;
}
// 画一次：返回 16 个像素的 RGBA（out[16][4]）
static void draw(const char *shaders,const char *dir,const char *tag,float out[16][4]) {
    char path[1024],bindp[1024];
    REQUIRE(snprintf(path,sizeof path,"%s/fs_%s.spv",dir,tag)<(int)sizeof path);
    REQUIRE(snprintf(bindp,sizeof bindp,"%s/fs_%s.bind",dir,tag)<(int)sizeof bindp);
    size_t bn=0;char *bind=slurp(bindp,&bn);REQUIRE(bind);
    unsigned set=0,binding=0;const int has_fb=sscanf(bind,"%u %u",&set,&binding)==2;free(bind);
    nvn_gpu_layout_ent ent[1]={{0}};
    ent[0].set=(uint8_t)set;ent[0].binding=(uint16_t)binding;ent[0].cls=NVN_GPU_RES_TEX_SAMP;ent[0].access=NVN_GPU_ACC_R;ent[0].count=1;
    ent[0].stages=1u<<NVN_GPU_SH_FS;ent[0].src_reg2=UINT16_MAX;
    nvn_gpu_layout layout={0};layout.ent=ent;layout.nent=has_fb?1:0;
    char vpath[1024];REQUIRE(snprintf(vpath,sizeof vpath,"%s/fullscreen.vert.spv",shaders)<(int)sizeof vpath);
    nvn_gpu_shader vs=shader(vpath,NVN_GPU_SH_VS,NULL),fs=shader(path,NVN_GPU_SH_FS,&layout);
    nvn_gpu_pipe_desc pd={0};pd.poly.mode=NVN_POLYGON_MODE_FILL;pd.color.logic_op=3;pd.prim=4;pd.samples=1;pd.chmask.mask=15;
    pd.st[NVN_GPU_SH_VS].sh=vs;pd.st[NVN_GPU_SH_FS].sh=fs;pd.cfmt[0]=NVN_FORMAT_RGBA32F;   // 不混合：片元已算出预乘结果
    nvn_gpu_pipe pipe=NULL;GPU(nvn_gpu_pipe_get(&pd,NVN_GPU_PIPE_SYNC,&pipe,&err));
    nvn_gpu_tex_desc td={0};td.d.target=NVN_TEXTURE_TARGET_2D;td.d.format=NVN_FORMAT_RGBA32F;td.d.width=td.d.height=4;
    td.d.depth=1;td.d.levels=1;td.usage=NVN_GPU_TEX_RENDER|NVN_GPU_TEX_SAMPLED;
    nvn_gpu_tex img=NULL;nvn_gpu_view att=NULL,sample=NULL;
    GPU(nvn_gpu_tex_create(&td,&img,&err));GPU(nvn_gpu_view_create(img,NULL,&att,&err));GPU(nvn_gpu_view_create(img,NULL,&sample,&err));
    samp_par sp={0};nvn_gpu_samp sampler=NULL;GPU(nvn_gpu_samp_create(&sp,&sampler,&err));
    nvn_gpu_buf rb=NULL;unsigned char init[256];memset(init,0xa5,sizeof init);GPU(nvn_gpu_buf_create(sizeof init,NVN_GPU_MEM_SHARED,init,&rb,&err));
    nvn_gpu_cmd cmd=NULL;GPU(nvn_gpu_cmd_begin(NULL,&cmd,&err));
    nvn_gpu_pass_desc p={0};p.ncolor=1;p.color[0].view=att;p.color[0].load=NVN_GPU_LOAD_CLEAR;p.color[0].store=NVN_GPU_STORE_STORE;
    p.color[0].clear.f[0]=.3f;p.color[0].clear.f[1]=.6f;p.color[0].clear.f[2]=.15f;p.color[0].clear.f[3]=.75f;p.w=p.h=4;p.layers=1;nvn_gpu_pass_begin(cmd,&p);
    nvn_gpu_set_pipe(cmd,pipe);nvn_gpu_dyn dyn={0};dyn.nvp=1;dyn.vp[0][2]=dyn.vp[0][3]=4;dyn.vp[0][5]=1;dyn.has_sc=1;dyn.sc[2]=dyn.sc[3]=4;nvn_gpu_set_dyn(cmd,&dyn);
    if(has_fb){nvn_gpu_binding b={0};b.cls=NVN_GPU_RES_TEX_SAMP;b.u.ts.view=sample;b.u.ts.samp=sampler;nvn_gpu_bind(cmd,NVN_GPU_SH_FS,&b,1);}
    nvn_gpu_draw_args a={0};a.prim=4;a.count=3;a.instances=1;nvn_gpu_draw(cmd,&a);
    nvn_gpu_pass_end(cmd);nvn_gpu_copy_tex_buf(cmd,img,0,0,NULL,rb,0,64,256);
    GPU(nvn_gpu_cmd_commit(cmd,1,done,NULL,&err));GPU(nvn_gpu_fence_wait(1,S2A_TEST_FENCE_NS,&err));
    REQUIRE(nvn_gpu_fence_failed()==0);
    memcpy(out,nvn_gpu_buf_cpu(rb),256);
    nvn_gpu_buf_release(rb,NULL,NULL);nvn_gpu_samp_release(sampler);nvn_gpu_view_release(sample);nvn_gpu_view_release(att);nvn_gpu_tex_release(img);
    nvn_gpu_shader_release(vs);nvn_gpu_shader_release(fs);
}
static int match(float px[16][4],const float want[4],float *worst) {
    int ok=1;*worst=0;
    for(int i=0;i<16;i++)for(int c=0;c<4;c++){float d=fabsf(px[i][c]-want[c]);if(d>*worst)*worst=d;if(!(d<1e-5f))ok=0;}
    return ok;
}
int main(int argc,char **argv) {
    if(argc!=4)return 2;
    setvbuf(stdout,NULL,_IOLBF,0);
    struct s2a_vk_device device;char why[256];
    if(s2a_vk_device_create(&device,why,sizeof why)){fprintf(stderr,"%s\n",why);return 2;}
    nvn_gpu_open_desc od={0};od.host_device=&device;od.app_label="adv-blend";GPU(nvn_gpu_open(&od,&err));
    const int neg=!strcmp(argv[3],"neg");
    const char *tag=neg?"0":argv[3],*want_tag=neg?"17":argv[3];
    char wp[1024];REQUIRE(snprintf(wp,sizeof wp,"%s/fs_%s.want",argv[2],want_tag)<(int)sizeof wp);
    size_t wn=0;char *wtext=slurp(wp,&wn);REQUIRE(wtext);
    float want[4];REQUIRE(sscanf(wtext,"%f %f %f %f",&want[0],&want[1],&want[2],&want[3])==4);free(wtext);
    float px[16][4];draw(argv[1],argv[2],tag,px);
    float worst=0;const int ok=match(px,want,&worst);
    printf("adv-blend %s: px0 (%.6f, %.6f, %.6f, %.6f) want (%.6f, %.6f, %.6f, %.6f) worst |d| %.2e -> %s\n",argv[3],
           px[0][0],px[0][1],px[0][2],px[0][3],want[0],want[1],want[2],want[3],worst,neg?(ok?"FAIL（反证没抓到）":"PASS（反证：源色原样写与期望不等）"):(ok?"PASS":"FAIL"));
    GPU(nvn_gpu_close(S2A_TEST_FENCE_NS,&err));
    REQUIRE(!s2a_vk_device_destroy(&device,1));
    return neg?ok:!ok;
}
