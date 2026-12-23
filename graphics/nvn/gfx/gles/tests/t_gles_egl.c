// GLES 直通层 EGL 层单测（gles_egl.c + gles_entry.c + gl_names.c）：假宿主模拟系统 EGL / GLES 与上屏器，记下每次调用。
//   期望按 EGL 1.5 / GLES 3.2 规范与本层合同手写，不跑被测实现推算。Mac / Linux 都能跑，不要 GPU。
//   用法：t_gles_egl        有原生栅栏扩展（sync fd 一路）
//         t_gles_egl nofence 系统 EGL 没有 EGL_ANDROID_native_fence_sync（退路：交出前 glFinish、复用前主机等 done fd）
#include "../gles_entry.h"
#include "../gles_egl.h"
#include "nvn_backend.h"
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fails, checks;
#define CHECK(c, ...) do { checks++; if (!(c)) { fails++; printf("✗ "); printf(__VA_ARGS__); printf("\n"); } } while (0)
typedef int32_t EGLint;
enum { NONE = 0x3038, RT = 0x3040, ST = 0x3033, RED = 0x3024, ES3 = 0x40, GLBIT = 0x8, WINBIT = 0x4, PBUF = 0x1,
       MAJ = 0x3098, MIN = 0x30FB, FLAGS = 0x30FC, PROFILE = 0x30FD, W = 0x3057, H = 0x3056, ES_API = 0x30A0, GL_API = 0x30A2,
       FENCE = 0x3144, FENCE_FD = 0x3145, FB = 0x8D40, RFB = 0x8CA8, DFB = 0x8CA9, DFB_B = 0x8CA6, RFB_B = 0x8CAA, SCISSOR = 0x0C11, RDISC = 0x8C89 };
static int nofence;
static char DPY, CFG, CTX[8], SURF, SURF2, IMG, SYNC; static int n_ctx, n_pb;

// ---------- 假 EGL ----------
static EGLint last_cfg[64], last_ctx[16], last_pb[16], last_sync_attr[8]; static void *getdisplay_arg = (void *)1;
static int n_wait_sync, n_flush, n_finish, n_dup, n_destroy_sync; static int dup_next = 100;
static void cp(EGLint *d, const EGLint *s, int cap) { int i = 0; for (; s && s[i] != NONE && i < cap - 1; i++) d[i] = s[i]; d[i] = NONE; }
static void *f_GetDisplay(void *n) { getdisplay_arg = n; return &DPY; }
static uint32_t f_Initialize(void *d, EGLint *a, EGLint *b) { (void)d; if (a) *a = 1; if (b) *b = 5; return 1; }
static uint32_t f_Terminate(void *d) { (void)d; return 1; }
static uint32_t f_ReleaseThread(void) { return 1; }
static uint32_t n_bindapi; static uint32_t f_BindAPI(uint32_t a) { (void)a; n_bindapi++; return 1; }
static uint32_t f_ChooseConfig(void *d, const EGLint *a, void **c, EGLint n, EGLint *num) { (void)d; (void)n; cp(last_cfg, a, 64); if (c) c[0] = &CFG; *num = 1; return 1; }
static void *cur_ctx; static void *f_CreateContext(void *d, void *c, void *s, const EGLint *a) { (void)d; (void)c; (void)s; cp(last_ctx, a, 16); return &CTX[n_ctx++ & 7]; }   // 每次一个新句柄
static uint32_t f_DestroyContext(void *d, void *c) { (void)d; (void)c; return 1; }
static uint32_t f_MakeCurrent(void *d, void *dr, void *rd, void *c) { (void)d; (void)dr; (void)rd; cur_ctx = c; return 1; }
static void *f_CreatePbufferSurface(void *d, void *c, const EGLint *a) { (void)d; (void)c; cp(last_pb, a, 16); return n_pb++ ? &SURF2 : &SURF; }   // 第一次是本层窗口面，之后是游戏自己的
static uint32_t f_QuerySurface(void *d, void *s, EGLint a, EGLint *v) { (void)d; (void)s; *v = a == W ? 640 : a == H ? 480 : 0; return 1; }   // 游戏自己的 pbuffer 640×480
static uint32_t f_DestroySurface(void *d, void *s) { (void)d; (void)s; return 1; }
static int n_host_swap; static uint32_t f_SwapBuffers(void *d, void *s) { (void)d; (void)s; n_host_swap++; return 1; }
static void *f_GetCurrentContext(void) { return cur_ctx; }
static void *f_CreateImageKHR(void *d, void *c, uint32_t t, void *cb, const EGLint *a) { (void)d; (void)c; (void)a; return t == 0x3140 && cb ? &IMG : NULL; }
static uint32_t f_DestroyImageKHR(void *d, void *i) { (void)d; (void)i; return 1; }
static void *f_CreateSyncKHR(void *d, uint32_t t, const EGLint *a) { (void)d; cp(last_sync_attr, a, 8); return t == FENCE ? &SYNC : NULL; }
static uint32_t f_DestroySyncKHR(void *d, void *s) { (void)d; (void)s; n_destroy_sync++; return 1; }
static EGLint waited_fd[16]; static EGLint f_WaitSyncKHR(void *d, void *s, EGLint fl) { (void)d; (void)s; (void)fl; waited_fd[n_wait_sync++ & 15] = last_sync_attr[1]; return 1; }
static EGLint f_Dup(void *d, void *s) { (void)d; (void)s; n_dup++; return dup_next++; }
// ---------- 假 GLES（只记帧缓冲绑定 / 开关 / blit） ----------
static int dfb, rfb, scissor_on = 1, rdisc_on, n_draw_host; static int blit[8], n_blit, n_viewport_host;
static void f_Viewport(int x, int y, int w, int h) { (void)x; (void)y; (void)w; (void)h; n_viewport_host++; }
static void f_BindFramebuffer(uint32_t t, uint32_t f) { if (t == FB || t == DFB) dfb = (int)f; if (t == FB || t == RFB) rfb = (int)f; }
static int msaa; static void f_GetIntegerv(uint32_t p, int *v) { *v = p == DFB_B ? dfb : p == RFB_B ? rfb : p == 0x80A8 ? (dfb == 0 && msaa) : 0; }   // GL_SAMPLE_BUFFERS 按绘制帧缓冲答
static uint8_t f_IsEnabled(uint32_t c) { return c == SCISSOR ? (uint8_t)scissor_on : c == RDISC ? (uint8_t)rdisc_on : 0; }
static int blit_saw_scissor = -1, blit_rfb = -1, blit_dfb = -1;
static void f_Enable(uint32_t c) { if (c == SCISSOR) scissor_on = 1; if (c == RDISC) rdisc_on = 1; }
static void f_Disable(uint32_t c) { if (c == SCISSOR) scissor_on = 0; if (c == RDISC) rdisc_on = 0; }
static uint32_t next_name = 50;
static void f_Gen(int n, uint32_t *o) { for (int i = 0; i < n; i++) o[i] = next_name++; }
static void f_Del(int n, const uint32_t *o) { (void)n; (void)o; }
static void f_BindTexture(uint32_t t, uint32_t n) { (void)t; (void)n; }
static void f_FbTex(uint32_t a, uint32_t b, uint32_t c, uint32_t d, int e) { (void)a; (void)b; (void)c; (void)d; (void)e; }
static int fb_bad; static uint32_t f_CheckFb(uint32_t t) { (void)t; return fb_bad ? 0x8CD6 : 0x8CD5; }
static uint32_t rb_name; static int rb_w, rb_h; static void f_BindRb(uint32_t t, uint32_t n) { (void)t; rb_name = n; }
static uint32_t rb_fmt; static void f_RbStorage(uint32_t t, uint32_t f, int w, int h) { (void)t; rb_fmt = f; rb_w = w; rb_h = h; }
static int win_bits[4] = {8, 8, 8, 8};   // 窗口面各分量位数（GL_BACK 附件），单测按场景改
static void f_FbAttParam(uint32_t t, uint32_t a, uint32_t p, int *v) { *v = t == RFB && a == 0x0405 && rfb == 0 && p >= 0x8212 && p <= 0x8215 ? win_bits[p - 0x8212] : -1; }
static void f_FbRb(uint32_t a, uint32_t b, uint32_t c, uint32_t d) { (void)a; (void)b; (void)c; (void)d; }
static int hist[16][10];   // 每次 blit：8 个坐标 + 读 / 画帧缓冲
static void f_Blit(int a, int b, int c, int d, int e, int f, int g, int h, uint32_t m, uint32_t fl) {
    (void)m; (void)fl; int v[8] = {a, b, c, d, e, f, g, h}; memcpy(blit, v, sizeof v); blit_saw_scissor = scissor_on; blit_rfb = rfb; blit_dfb = dfb;
    memcpy(hist[n_blit & 15], v, sizeof v); hist[n_blit & 15][8] = rfb; hist[n_blit & 15][9] = dfb; n_blit++;
}
static void f_ImgTarget(uint32_t t, void *i) { (void)t; (void)i; }
static void f_Flush(void) { n_flush++; }
static void f_Finish(void) { n_finish++; }
static uint32_t f_GetError(void) { return 0; }
static void f_Clear(uint32_t m) { (void)m; n_draw_host++; }
static void f_DrawArrays(uint32_t m, int f, int n) { (void)m; (void)f; (void)n; n_draw_host++; }

static void *fake_sym(const char *n) {
    static const struct { const char *n; void *f; } t[] = {
        {"eglGetDisplay", (void *)f_GetDisplay}, {"eglInitialize", (void *)f_Initialize}, {"eglTerminate", (void *)f_Terminate},
        {"eglReleaseThread", (void *)f_ReleaseThread}, {"eglBindAPI", (void *)f_BindAPI}, {"eglChooseConfig", (void *)f_ChooseConfig},
        {"eglCreateContext", (void *)f_CreateContext}, {"eglDestroyContext", (void *)f_DestroyContext}, {"eglMakeCurrent", (void *)f_MakeCurrent},
        {"eglCreatePbufferSurface", (void *)f_CreatePbufferSurface}, {"eglDestroySurface", (void *)f_DestroySurface},
        {"eglSwapBuffers", (void *)f_SwapBuffers}, {"eglGetCurrentContext", (void *)f_GetCurrentContext},
        {"glViewport", (void *)f_Viewport}, {"glBindFramebuffer", (void *)f_BindFramebuffer}, {"glGetIntegerv", (void *)f_GetIntegerv},
        {"glIsEnabled", (void *)f_IsEnabled}, {"glEnable", (void *)f_Enable}, {"glDisable", (void *)f_Disable},
        {"glGenFramebuffers", (void *)f_Gen}, {"glDeleteFramebuffers", (void *)f_Del}, {"glGenTextures", (void *)f_Gen},
        {"glDeleteTextures", (void *)f_Del}, {"glBindTexture", (void *)f_BindTexture}, {"glFramebufferTexture2D", (void *)f_FbTex},
        {"glCheckFramebufferStatus", (void *)f_CheckFb}, {"glBlitFramebuffer", (void *)f_Blit}, {"glFlush", (void *)f_Flush},
        {"eglQuerySurface", (void *)f_QuerySurface}, {"glGenRenderbuffers", (void *)f_Gen}, {"glDeleteRenderbuffers", (void *)f_Del},
        {"glGetFramebufferAttachmentParameteriv", (void *)f_FbAttParam}, {"glBindRenderbuffer", (void *)f_BindRb}, {"glRenderbufferStorage", (void *)f_RbStorage}, {"glFramebufferRenderbuffer", (void *)f_FbRb},
        {"glFinish", (void *)f_Finish}, {"glGetError", (void *)f_GetError}, {"glClear", (void *)f_Clear}, {"glDrawArrays", (void *)f_DrawArrays},
    };
    for (size_t i = 0; i < sizeof t / sizeof t[0]; i++) if (!strcmp(n, t[i].n)) return t[i].f;
    return NULL;
}
static void *fake_proc(const char *n) {
    if (!strcmp(n, "eglCreateImageKHR")) return (void *)f_CreateImageKHR;
    if (!strcmp(n, "eglDestroyImageKHR")) return (void *)f_DestroyImageKHR;
    if (!strcmp(n, "glEGLImageTargetTexture2DOES")) return (void *)f_ImgTarget;
    if (nofence) return NULL;
    if (!strcmp(n, "eglCreateSyncKHR")) return (void *)f_CreateSyncKHR;
    if (!strcmp(n, "eglDestroySyncKHR")) return (void *)f_DestroySyncKHR;
    if (!strcmp(n, "eglWaitSyncKHR")) return (void *)f_WaitSyncKHR;
    if (!strcmp(n, "eglDupNativeFenceFDANDROID")) return (void *)f_Dup;
    return NULL;
}
static int nwrap; static void *fake_wrap(const char *n, void *fn) { (void)n; nwrap++; return fn; }
static char logbuf[16384];
static void fake_log(const char *l) { strncat(logbuf, l, sizeof logbuf - strlen(logbuf) - 2); strcat(logbuf, "\n"); }
static int n_alloc, n_free; static uint32_t alloc_w, alloc_h; static char NATIVE[8], CLIENT[8];
static int fake_alloc(uint32_t w, uint32_t h, struct s2a_gles_buf *o) { alloc_w = w; alloc_h = h; o->native = &NATIVE[n_alloc % 8]; o->client = &CLIENT[n_alloc % 8]; o->target = 0x3140; n_alloc++; return 0; }
static void fake_free(const struct s2a_gles_buf *b) { (void)b; n_free++; }

// ---------- 假上屏器 / 后端 / 节拍 ----------
static int pr_w, pr_h, pr_wait_fd = -2, n_present; static double pr_period; static int done_pipe[16][2];
uint64_t rp_present_external(nvn_gpu_view v, uint32_t w, uint32_t h, int wait_fd, int *done_fd, double period_s) {
    (void)v; pr_w = (int)w; pr_h = (int)h; pr_wait_fd = wait_fd; pr_period = period_s;
    // 完成 fd：退路一档给真的可读管道（复用前主机 poll 它）；有栅栏一档给假号，交给 eglCreateSyncKHR
    if (nofence) { int *p = done_pipe[n_present & 15]; if (pipe(p) == 0) { (void)!write(p[1], "x", 1); *done_fd = p[0]; } }
    else *done_fd = 200 + n_present;
    return (uint64_t)++n_present;
}
static char TEX, VIEW;
nvn_gpu_rc nvn_gpu_tex_import_native(void *native, nvn_gpu_tex *out, nvn_gpu_err *err) { (void)native; (void)err; *out = (nvn_gpu_tex)&TEX; return (nvn_gpu_rc){NVN_GPU_OK}; }
nvn_gpu_rc nvn_gpu_view_create(nvn_gpu_tex t, const view_t *v, nvn_gpu_view *out, nvn_gpu_err *err) { (void)t; (void)v; (void)err; *out = (nvn_gpu_view)&VIEW; return (nvn_gpu_rc){NVN_GPU_OK}; }
void nvn_gpu_view_release(nvn_gpu_view v) { (void)v; }
void nvn_gpu_tex_release(nvn_gpu_tex t) { (void)t; }
int nvn_be_fps_target(void) { return 60; }
double nvn_fps_period(double p) { return p; }
static int64_t slept_ns; static int n_sleep;
void s2a_sleep_ns(int64_t ns) { slept_ns = ns; n_sleep++; }

typedef void *(*pv)(); typedef uint32_t (*pu)();
int main(int argc, char **argv) {
    nofence = argc > 1 && !strcmp(argv[1], "nofence");
    struct s2a_gles_host h = {sizeof h, fake_sym, fake_proc, fake_wrap, fake_log, fake_alloc, fake_free};
    CHECK(s2a_gles_egl_entry("eglGetDisplay") == NULL, "配置前 EGL 层回空");
    struct s2a_gles_host bad = h; bad.buf_alloc = NULL;
    CHECK(s2a_gles_configure(&bad) == EINVAL, "缺原生缓冲分配要拒");
    CHECK(s2a_gles_configure(&h) == 0, "配置成功");

    void *(*GetDisplay)(void *) = (void *(*)(void *))s2a_gles_entry("eglGetDisplay");
    CHECK(GetDisplay && GetDisplay((void *)0x1234) == &DPY && getdisplay_arg == NULL, "eglGetDisplay(任何值) → 宿主缺省显示");
    CHECK(strstr(logbuf, nofence ? "没有原生栅栏扩展" : "原生栅栏 sync fd"), "就绪行写明同步方式");
    uint32_t (*Init)(void *, EGLint *, EGLint *) = (uint32_t (*)(void *, EGLint *, EGLint *))s2a_gles_entry("eglInitialize");
    EGLint mj = 0, mn = 0; CHECK(Init && Init(&DPY, &mj, &mn) == 1 && mj == 1 && mn == 5, "eglInitialize 照转宿主");

    uint32_t (*Choose)(void *, const EGLint *, void **, EGLint, EGLint *) = (uint32_t (*)(void *, const EGLint *, void **, EGLint, EGLint *))s2a_gles_entry("eglChooseConfig");
    void *cfg = NULL; EGLint num = 0;
    const EGLint a1[] = {RT, GLBIT, ST, WINBIT, RED, 8, NONE};
    Choose(&DPY, a1, &cfg, 1, &num);
    CHECK(last_cfg[0] == RT && last_cfg[1] == ES3 && last_cfg[2] == ST && last_cfg[3] == PBUF && last_cfg[4] == RED && last_cfg[5] == 8 && last_cfg[6] == NONE,
          "选配置：桌面 GL 位改 ES3、窗口位改 pbuffer，其余照抄");
    const EGLint a2[] = {RED, 8, NONE};
    Choose(&DPY, a2, &cfg, 1, &num);
    CHECK(last_cfg[0] == RED && last_cfg[2] == RT && last_cfg[3] == ES3 && last_cfg[4] == ST && last_cfg[5] == PBUF && last_cfg[6] == NONE, "选配置：没写渲染 / 表面类型就补上 ES3 + pbuffer");

    uint32_t (*BindAPI)(uint32_t) = (uint32_t (*)(uint32_t))s2a_gles_entry("eglBindAPI");
    void *(*CreateCtx)(void *, void *, void *, const EGLint *) = (void *(*)(void *, void *, void *, const EGLint *))s2a_gles_entry("eglCreateContext");
    CHECK(BindAPI(0x30A1) == 0, "eglBindAPI(OpenVG) 拒");
    CHECK(BindAPI(GL_API) == 1 && n_bindapi == 0, "eglBindAPI(桌面 GL) 照收、不转宿主");
    const EGLint c1[] = {MAJ, 4, MIN, 5, PROFILE, 1, FLAGS, 1, NONE};
    void *ctx1 = CreateCtx(&DPY, cfg, NULL, c1);
    CHECK(ctx1 == &CTX[0], "建上下文成功");
    CHECK(last_ctx[0] == MAJ && last_ctx[1] == 3 && last_ctx[2] == MIN && last_ctx[3] == 2 && last_ctx[4] == FLAGS && last_ctx[5] == 1 && last_ctx[6] == NONE,
          "桌面 GL 4.5 核心配置档 + 调试 → GLES 3.2 + 调试，配置档不转");
    BindAPI(ES_API);
    const EGLint c2[] = {MAJ, 3, NONE};
    CreateCtx(&DPY, cfg, NULL, c2);
    CHECK(last_ctx[0] == MAJ && last_ctx[1] == 3 && last_ctx[2] == NONE, "GLES 3.0 请求照原版本，不给次版本号");
    CreateCtx(&DPY, cfg, NULL, NULL);
    CHECK(last_ctx[0] == MAJ && last_ctx[1] == 2 && last_ctx[2] == NONE, "GLES 没给版本 → 2.0");

    void *(*CreateWin)(void *, void *, void *, const EGLint *) = (void *(*)(void *, void *, void *, const EGLint *))s2a_gles_entry("eglCreateWindowSurface");
    void *surf = CreateWin(&DPY, cfg, (void *)0x77, NULL);
    CHECK(surf == &SURF && last_pb[0] == W && last_pb[1] == 1920 && last_pb[2] == H && last_pb[3] == 1080 && last_pb[4] == NONE, "窗口面 → 宿主 pbuffer 1920×1080");
    uint32_t (*MakeCur)(void *, void *, void *, void *) = (uint32_t (*)(void *, void *, void *, void *))s2a_gles_entry("eglMakeCurrent");
    CHECK(MakeCur(&DPY, surf, surf, ctx1) == 1, "绑当前");

    void (*Viewport)(int, int, int, int) = (void (*)(int, int, int, int))s2a_gles_entry("glViewport");
    void (*BindFb)(uint32_t, uint32_t) = (void (*)(uint32_t, uint32_t))s2a_gles_entry("glBindFramebufferEXT");
    void (*Draw)(uint32_t, int, int) = (void (*)(uint32_t, int, int))s2a_gles_entry("glDrawArrays");
    CHECK(Viewport && BindFb && Draw, "glViewport / glBindFramebufferEXT（后缀别名）/ glDrawArrays 经 EGL 层交出");
    uint32_t (*Swap)(void *, void *) = (uint32_t (*)(void *, void *))s2a_gles_entry("eglSwapBuffers");
    uint32_t (*Interval)(void *, EGLint) = (uint32_t (*)(void *, EGLint))s2a_gles_entry("eglSwapInterval");

    // 第 1 帧：离屏帧缓冲按 1920×1080 画；绑 0 号、视口还是 1920×1080 时清屏（清除不受视口限制，不算画到的范围），
    //   再按 1280×720 画；游戏交换前绑着 7 号帧缓冲、开着剪裁
    void (*Clear)(uint32_t) = (void (*)(uint32_t))s2a_gles_entry("glClear");
    BindFb(FB, 5); Viewport(0, 0, 1920, 1080); Draw(4, 0, 3);
    BindFb(FB, 0); Clear(0x4000); Viewport(0, 0, 1280, 720); Draw(4, 0, 3);
    BindFb(FB, 7); scissor_on = 1; rdisc_on = 1;
    CHECK(n_viewport_host == 2 && n_draw_host == 3, "钩子照转宿主");
    CHECK(Swap(&DPY, surf) == 1 && n_host_swap == 0, "窗口面交换走本层，不交宿主 eglSwapBuffers");
    CHECK(n_blit == 1 && blit[0] == 0 && blit[1] == 0 && blit[2] == 1280 && blit[3] == 720 && blit[4] == 0 && blit[5] == 720 && blit[6] == 1280 && blit[7] == 0,
          "blit 只取 0 号帧缓冲画到的 1280×720，目标上下翻（%d %d %d %d → %d %d %d %d）", blit[0], blit[1], blit[2], blit[3], blit[4], blit[5], blit[6], blit[7]);
    CHECK(blit_rfb == 0 && blit_dfb != 0 && blit_dfb != 7 && blit_saw_scissor == 0, "blit 时读 0 号、画原生缓冲的帧缓冲、剪裁关着");
    CHECK(dfb == 7 && rfb == 7 && scissor_on == 1 && rdisc_on == 1, "交换后游戏的帧缓冲绑定、剪裁、光栅丢弃原样还回");
    CHECK(n_alloc == 1 && alloc_w == 1280 && alloc_h == 720, "原生缓冲按上屏范围建（%ux%u）", alloc_w, alloc_h);
    CHECK(pr_w == 1280 && pr_h == 720, "交上屏 1280×720");
    if (!nofence) CHECK(pr_wait_fd == 100 && n_flush >= 1 && n_finish == 0 && last_sync_attr[0] == FENCE_FD && last_sync_attr[1] == -1, "有栅栏：建原生栅栏、刷新、导出 fd 交上屏，不 glFinish");
    else CHECK(pr_wait_fd == -1 && n_finish == 1, "没栅栏：交出前 glFinish，wait_fd = -1");
    CHECK(n_sleep == 1 && slept_ns > 16000000 && slept_ns <= 16666667 + 1000000, "交换间隔 1 @60：按 1/60 秒刻度等（%lld ns）", (long long)slept_ns);
    CHECK(pr_period > 0.0166 && pr_period < 0.0167, "上屏周期 = 间隔 / 目标帧率");

    // 第 2、3 帧：没往 0 号上画 → 沿用 1280×720；第 4 帧复用第 1 张，先等它第 1 次上屏的完成 fd
    Swap(&DPY, surf); Swap(&DPY, surf);
    CHECK(n_alloc == 3 && pr_w == 1280 && pr_h == 720, "三张轮换、本帧没画沿用上一帧范围（alloc %d，%dx%d）", n_alloc, pr_w, pr_h);
    int waits0 = n_wait_sync;
    Swap(&DPY, surf);
    CHECK(n_alloc == 3, "第 4 帧复用，不再分配");
    if (!nofence) CHECK(n_wait_sync == waits0 + 1 && waited_fd[(n_wait_sync - 1) & 15] == 200, "有栅栏：复用前让 GL 等第 1 次上屏的完成 fd（200），等的是 %d", waited_fd[(n_wait_sync - 1) & 15]);
    else CHECK(n_wait_sync == 0, "没栅栏：不走 eglWaitSync（主机 poll 完成 fd）");

    // 交换间隔 2：1/30 秒刻度；间隔 0：不等
    Interval(&DPY, 2); n_sleep = 0; Swap(&DPY, surf);
    CHECK(pr_period > 0.0333 && pr_period < 0.0334, "间隔 2 → 上屏周期 1/30");
    Interval(&DPY, 0); n_sleep = 0; Swap(&DPY, surf);
    CHECK(n_sleep == 0, "间隔 0 不等拍");

    // 0 号上按 1920×1080 画：上屏范围变了，整组换尺寸
    int freed0 = n_free; BindFb(DFB, 0); Viewport(0, 0, 1920, 1080); Draw(4, 0, 3); Swap(&DPY, surf);
    CHECK(n_free == freed0 + 3 && alloc_w == 1920 && alloc_h == 1080 && pr_w == 1920, "范围变 1920×1080：旧的 3 张放掉、按新尺寸建");
    CHECK(strstr(logbuf, "上屏范围改为 1920x1080"), "范围变化记一行");

    // 复审②：范围记在窗口面上。上下文切到游戏自己的 pbuffer 按 1920×1080 画 0 号帧缓冲，不算进窗口面的范围
    BindFb(DFB, 0); Viewport(0, 0, 1280, 720); Draw(4, 0, 3); Swap(&DPY, surf);
    CHECK(pr_w == 1280 && pr_h == 720, "窗口面这帧画到 1280×720");
    void *(*CreatePb)(void *, void *, const EGLint *) = (void *(*)(void *, void *, const EGLint *))s2a_gles_entry("eglCreatePbufferSurface");
    void *pb = CreatePb(&DPY, cfg, NULL);
    CHECK(pb == &SURF2, "游戏自己的 pbuffer 照转宿主");
    MakeCur(&DPY, pb, pb, ctx1); Viewport(0, 0, 1920, 1080); Draw(4, 0, 3);
    MakeCur(&DPY, surf, surf, ctx1); Swap(&DPY, surf);
    CHECK(pr_w == 1280 && pr_h == 720, "画在游戏 pbuffer 上的 1920×1080 不改窗口面上屏范围（读到 %dx%d）", pr_w, pr_h);
    //   新上下文先绑游戏 pbuffer：视口初值按那个面的尺寸（宿主答 640×480），不是一律 1920×1080
    void *ctx4 = CreateCtx(&DPY, cfg, NULL, NULL);
    MakeCur(&DPY, pb, pb, ctx4); MakeCur(&DPY, surf, surf, ctx4); BindFb(DFB, 0); Draw(4, 0, 3); Swap(&DPY, surf);
    CHECK(pr_w == 640 && pr_h == 480, "视口初值取第一次绑的面的尺寸 640×480（读到 %dx%d）", pr_w, pr_h);

    // 复审①：多重采样窗口面。先同矩形解析到单采样中转，再从中转上下翻进原生缓冲
    const int d_before = dfb, r_before = rfb;
    msaa = 1; int b0 = n_blit; Swap(&DPY, surf); msaa = 0;
    CHECK(n_blit == b0 + 2, "多重采样：两次 blit（%d）", n_blit - b0);
    { const int *x = hist[b0 & 15], *y = hist[(b0 + 1) & 15];
      CHECK(x[0] == 0 && x[1] == 0 && x[2] == 640 && x[3] == 480 && x[4] == 0 && x[5] == 0 && x[6] == 640 && x[7] == 480 && x[8] == 0 && x[9] != 0,
            "第一次：读 0 号、同矩形解析到中转");
      CHECK(y[4] == 0 && y[5] == 480 && y[6] == 640 && y[7] == 0 && y[8] == x[9] && y[9] != x[9], "第二次：读中转、上下翻进原生缓冲");
      CHECK(rb_w == 640 && rb_h == 480 && rb_fmt == 0x8058, "中转按上屏范围、窗口面格式建（%dx%d，0x%x）", rb_w, rb_h, rb_fmt); }
    CHECK(dfb == d_before && rfb == r_before, "多重采样交换后帧缓冲绑定还回（画 %d→%d、读 %d→%d）", d_before, dfb, r_before, rfb);
    //   复审 #rvgles2：配置不带 alpha（ALPHA_SIZE=0）→ 中转 RGB8（读、画格式一致才能解析）；RGB565 → RGB565；对不上已知格式 → 不上屏、回 1
    win_bits[3] = 0; msaa = 1; Swap(&DPY, surf);
    CHECK(rb_fmt == 0x8051, "R8G8B8A0 多重采样窗口面 → 中转 RGB8（读到 0x%x）", rb_fmt);
    win_bits[0] = 5; win_bits[1] = 6; win_bits[2] = 5; Swap(&DPY, surf);
    CHECK(rb_fmt == 0x8D62, "R5G6B5 → 中转 RGB565（读到 0x%x）", rb_fmt);
    win_bits[0] = 4; win_bits[1] = 4; win_bits[2] = 4; win_bits[3] = 4; { int p1 = n_present, bb = n_blit;
      CHECK(Swap(&DPY, surf) == 1 && n_present == p1 && n_blit == bb, "R4G4B4A4 没有对应格式：不 blit、不上屏、交换回 1"); }
    win_bits[0] = win_bits[1] = win_bits[2] = win_bits[3] = 8; msaa = 0;

    // 提示③：带损伤区的交换同样上屏，不交宿主
    uint32_t (*SwapDmg)(void *, void *, const EGLint *, EGLint) = (uint32_t (*)(void *, void *, const EGLint *, EGLint))s2a_gles_entry("eglSwapBuffersWithDamageKHR");
    int p0 = n_present; CHECK(SwapDmg && SwapDmg(&DPY, surf, NULL, 0) == 1 && n_present == p0 + 1 && n_host_swap == 0, "eglSwapBuffersWithDamageKHR 走本层上屏");
    // 提示⑥：挂帧缓冲失败这帧不上屏，但交换回成功
    void *ctx5 = CreateCtx(&DPY, cfg, NULL, NULL); MakeCur(&DPY, surf, surf, ctx5); fb_bad = 1; p0 = n_present;
    CHECK(Swap(&DPY, surf) == 1 && n_present == p0, "挂帧缓冲不完整：不上屏、交换仍回 1");
    fb_bad = 0;

    void *(*Proc)(const char *) = (void *(*)(const char *))s2a_gles_entry("eglGetProcAddress");
    CHECK(Proc && Proc("eglSwapBuffers") == (void *)Swap, "eglGetProcAddress(egl*) → 本层");
    CHECK(Proc("glClearDepth") && Proc("glClearDepth") == s2a_gles_stub("glClearDepth"), "eglGetProcAddress 找遍没有的桌面核心名 → 安全空实现");
    CHECK(Proc("glslcCompile") == NULL, "非 GL 名回空");
    CHECK(s2a_gles_entry("eglQueryString") == NULL, "宿主也没有的 egl* 回空");
    uint32_t (*Destroy)(void *, void *) = (uint32_t (*)(void *, void *))s2a_gles_entry("eglDestroySurface");
    freed0 = n_free; Destroy(&DPY, surf);
    CHECK(n_free > freed0 && n_free == n_alloc, "删窗口面放掉手上的原生缓冲：分配 %d = 释放 %d", n_alloc, n_free);
    CHECK(nwrap > 0, "交出的函数都经切栈桩");
    if (fails) { printf("%s", logbuf); return 1; }
    printf("PASS t_gles_egl（%s）：%d 项\n", nofence ? "无栅栏退路" : "sync fd", checks);
    return 0;
}
