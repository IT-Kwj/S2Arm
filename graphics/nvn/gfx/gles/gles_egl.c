// GLES 直通层的 EGL 层（B′ 第 2 块的 GL 侧，安卓 / 鸿蒙共用；苹果不链，继续 GL→Metal 的 graphics/nvn/gfx/gl/egl.m）。
// 结构（设计正本：交换 = pbuffer → 原生缓冲 → 上屏器外部图入口）：
//   - 游戏的「窗口面」是宿主 pbuffer，按 vi 层缺省最大 1920×1080 建（同 egl.m：S2Arm 的 vi 在服务层拿不到游戏的层尺寸）；
//     游戏的 0 号帧缓冲就是它，不改写任何帧缓冲绑定。GL 永远不碰系统窗口：撤销 / 回前台全归上屏器（rp_present.c）现有路径。
//   - 本帧 0 号帧缓冲画到的范围（视口右上角，经 glViewport / glBindFramebuffer 跟踪）小于表面时只上屏这块（同 Switch 合成器只显示层内容）。
//   - eglSwapBuffers：等这张缓冲上一次上屏读完（done fd）→ 把 pbuffer 这块 blit 到一张原生缓冲（上下翻成自上而下存，上屏不再翻）→
//     插原生栅栏导出 sync fd → rp_present_external（走 NVN 直连同一条上屏：铺满方式、触点换算、帧率行、健康表）→ 按交换间隔等拍。
//     原生缓冲 3 张轮换，按 R8G8B8A8_UNORM 建与导入（Vulkan 侧不用 sRGB 视图，防双重 gamma）。
//   - 同步只有一条退路：系统 EGL 没有 EGL_ANDROID_native_fence_sync 时交出前 glFinish，复用缓冲前在主机上等 done fd。不许没同步就交。
//   - eglBindAPI(桌面 GL) 照收、记在本线程；宿主只绑 GLES。eglCreateContext：桌面 GL（任何版本 / 配置档）→ GLES 3.2，GLES 请求照原版本，调试标志保留。
//   - eglChooseConfig：渲染类型改 ES3、表面类型改 pbuffer。eglGetProcAddress → s2a_gles_entry，没有再给 s2a_gles_stub（同苹果 gl_entry_or_stub）。
//   - 其余 egl* 照转宿主。交给游戏的每个函数都经宿主切栈桩（游戏线程的小栈压不穿驱动）。
#include "gles_egl.h"
#include "gles_entry.h"
#include "nvn_backend.h"
#include "nvn_fps.h"
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

// EGL / GLES 的类型与常量按规范值自给（共用目录在 Mac 上也要能编单测，Mac 没有 EGL 头）
typedef void *EGLDisplay, *EGLConfig, *EGLSurface, *EGLContext, *EGLImageKHR, *EGLSyncKHR, *EGLClientBuffer;
typedef int32_t EGLint; typedef uint32_t EGLBoolean, EGLenum; typedef uint32_t GLenum, GLuint, GLbitfield; typedef int32_t GLint, GLsizei; typedef uint8_t GLboolean;
enum {
    EGL_NONE = 0x3038, EGL_SURFACE_TYPE = 0x3033, EGL_RENDERABLE_TYPE = 0x3040, EGL_CONFORMANT = 0x3042,
    EGL_PBUFFER_BIT = 0x1, EGL_OPENGL_ES3_BIT = 0x40, EGL_WIDTH = 0x3057, EGL_HEIGHT = 0x3056,
    EGL_CONTEXT_MAJOR_VERSION = 0x3098, EGL_CONTEXT_MINOR_VERSION = 0x30FB, EGL_CONTEXT_FLAGS_KHR = 0x30FC,
    EGL_CONTEXT_OPENGL_DEBUG = 0x31B0, EGL_CONTEXT_OPENGL_DEBUG_BIT_KHR = 0x1,
    EGL_OPENGL_ES_API = 0x30A0, EGL_OPENGL_API = 0x30A2,
    EGL_SYNC_NATIVE_FENCE_ANDROID = 0x3144, EGL_SYNC_NATIVE_FENCE_FD_ANDROID = 0x3145, EGL_IMAGE_PRESERVED_KHR = 0x30D2,
};
enum {
    GL_VIEWPORT = 0x0BA2, GL_SCISSOR_TEST = 0x0C11, GL_RASTERIZER_DISCARD = 0x8C89, GL_TEXTURE_2D = 0x0DE1, GL_TEXTURE_BINDING_2D = 0x8069,
    GL_FRAMEBUFFER = 0x8D40, GL_READ_FRAMEBUFFER = 0x8CA8, GL_DRAW_FRAMEBUFFER = 0x8CA9,
    GL_DRAW_FRAMEBUFFER_BINDING = 0x8CA6, GL_READ_FRAMEBUFFER_BINDING = 0x8CAA, GL_COLOR_ATTACHMENT0 = 0x8CE0,
    GL_FRAMEBUFFER_COMPLETE = 0x8CD5, GL_COLOR_BUFFER_BIT = 0x4000, GL_NEAREST = 0x2600, GL_NO_ERROR = 0,
    GL_SAMPLE_BUFFERS = 0x80A8, GL_RENDERBUFFER = 0x8D41, GL_RENDERBUFFER_BINDING = 0x8CA7, GL_RGBA8 = 0x8058,
    GL_RGB8 = 0x8051, GL_RGB565 = 0x8D62, GL_RGB10_A2 = 0x8059, GL_BACK = 0x0405, GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE = 0x8212,
};
#define EGL_DEFAULT_DISPLAY ((void *)0)
#define WIN_W 1920u
#define WIN_H 1080u
#define NSLOT 3
#define NCTX 32
#define NWIN 8

// runtime/src/thread.c：按时睡（游戏线程的定时器余量放宽时 nanosleep 会多睡上百毫秒）。安卓诊断构建链本文件但不链运行时：弱引用，没有就 EGL 层不可用
void s2a_sleep_ns(int64_t ns) __attribute__((weak));

// ---------- 宿主函数 ----------
static struct {
    EGLDisplay (*GetDisplay)(void *); EGLBoolean (*Initialize)(EGLDisplay, EGLint *, EGLint *); EGLBoolean (*Terminate)(EGLDisplay);
    EGLBoolean (*ReleaseThread)(void); EGLBoolean (*BindAPI)(EGLenum);
    EGLBoolean (*ChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
    EGLContext (*CreateContext)(EGLDisplay, EGLConfig, EGLContext, const EGLint *); EGLBoolean (*DestroyContext)(EGLDisplay, EGLContext);
    EGLBoolean (*MakeCurrent)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
    EGLSurface (*CreatePbufferSurface)(EGLDisplay, EGLConfig, const EGLint *); EGLBoolean (*DestroySurface)(EGLDisplay, EGLSurface);
    EGLBoolean (*SwapBuffers)(EGLDisplay, EGLSurface); EGLContext (*GetCurrentContext)(void);
    EGLImageKHR (*CreateImageKHR)(EGLDisplay, EGLContext, EGLenum, EGLClientBuffer, const EGLint *); EGLBoolean (*DestroyImageKHR)(EGLDisplay, EGLImageKHR);
    EGLSyncKHR (*CreateSyncKHR)(EGLDisplay, EGLenum, const EGLint *); EGLBoolean (*DestroySyncKHR)(EGLDisplay, EGLSyncKHR);
    EGLint (*WaitSyncKHR)(EGLDisplay, EGLSyncKHR, EGLint); EGLint (*DupNativeFenceFDANDROID)(EGLDisplay, EGLSyncKHR);
    void (*Viewport)(GLint, GLint, GLsizei, GLsizei); void (*BindFramebuffer)(GLenum, GLuint);
    void (*GetIntegerv)(GLenum, GLint *); GLboolean (*IsEnabled)(GLenum); void (*Enable)(GLenum); void (*Disable)(GLenum);
    void (*GenFramebuffers)(GLsizei, GLuint *); void (*DeleteFramebuffers)(GLsizei, const GLuint *);
    void (*GenTextures)(GLsizei, GLuint *); void (*DeleteTextures)(GLsizei, const GLuint *); void (*BindTexture)(GLenum, GLuint);
    void (*FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint); GLenum (*CheckFramebufferStatus)(GLenum);
    void (*BlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
    void (*EGLImageTargetTexture2DOES)(GLenum, void *); void (*Flush)(void); void (*Finish)(void); GLenum (*GetError)(void);
    void (*GenRenderbuffers)(GLsizei, GLuint *); void (*DeleteRenderbuffers)(GLsizei, const GLuint *); void (*BindRenderbuffer)(GLenum, GLuint);
    void (*RenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei); void (*FramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint);
    EGLBoolean (*QuerySurface)(EGLDisplay, EGLSurface, EGLint, EGLint *);
    void (*GetFramebufferAttachmentParameteriv)(GLenum, GLenum, GLenum, GLint *);
    void (*DrawArrays)(GLenum, GLint, GLsizei); void (*DrawElements)(GLenum, GLsizei, GLenum, const void *);
    void (*DrawArraysInstanced)(GLenum, GLint, GLsizei, GLsizei); void (*DrawElementsInstanced)(GLenum, GLsizei, GLenum, const void *, GLsizei);
    void (*DrawRangeElements)(GLenum, GLuint, GLuint, GLsizei, GLenum, const void *);
    void (*DrawElementsBaseVertex)(GLenum, GLsizei, GLenum, const void *, GLint);
    void (*DrawRangeElementsBaseVertex)(GLenum, GLuint, GLuint, GLsizei, GLenum, const void *, GLint);
    void (*DrawElementsInstancedBaseVertex)(GLenum, GLsizei, GLenum, const void *, GLsizei, GLint);
    void (*DrawArraysIndirect)(GLenum, const void *); void (*DrawElementsIndirect)(GLenum, GLenum, const void *);
} H;
static const struct s2a_gles_host *g_host;
static int g_ok;            // 必需函数齐了（__atomic）
static int g_fence;         // 系统 EGL 有 EGL_ANDROID_native_fence_sync 一套（建 / 导出 / 等 / 删）
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

static void say(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void say(const char *fmt, ...) {
    char line[512] = "[gles] "; va_list ap; va_start(ap, fmt); vsnprintf(line + 7, sizeof line - 7, fmt, ap); va_end(ap);
    if (g_host) g_host->log(line); else fprintf(stderr, "%s\n", line);
}

#define SYM(f, n) (*(void **)&H.f = g_host->sym(n))
#define PROC(f, n) (*(void **)&H.f = g_host->proc(n))
static int load(void) {
    if (__atomic_load_n(&g_ok, __ATOMIC_ACQUIRE)) return 1;
    g_host = s2a_gles_host_current();
    if (!g_host) return 0;
    if (!s2a_sleep_ns) { say("【红】 本构建没链运行时的 s2a_sleep_ns：EGL 层不可用"); return 0; }
    SYM(GetDisplay, "eglGetDisplay"); SYM(Initialize, "eglInitialize"); SYM(Terminate, "eglTerminate"); SYM(ReleaseThread, "eglReleaseThread");
    SYM(BindAPI, "eglBindAPI"); SYM(ChooseConfig, "eglChooseConfig"); SYM(CreateContext, "eglCreateContext"); SYM(DestroyContext, "eglDestroyContext");
    SYM(MakeCurrent, "eglMakeCurrent"); SYM(CreatePbufferSurface, "eglCreatePbufferSurface"); SYM(DestroySurface, "eglDestroySurface");
    SYM(SwapBuffers, "eglSwapBuffers"); SYM(GetCurrentContext, "eglGetCurrentContext");
    PROC(CreateImageKHR, "eglCreateImageKHR"); PROC(DestroyImageKHR, "eglDestroyImageKHR");
    PROC(CreateSyncKHR, "eglCreateSyncKHR"); PROC(DestroySyncKHR, "eglDestroySyncKHR"); PROC(WaitSyncKHR, "eglWaitSyncKHR");
    PROC(DupNativeFenceFDANDROID, "eglDupNativeFenceFDANDROID");
    SYM(Viewport, "glViewport"); SYM(BindFramebuffer, "glBindFramebuffer"); SYM(GetIntegerv, "glGetIntegerv"); SYM(IsEnabled, "glIsEnabled");
    SYM(Enable, "glEnable"); SYM(Disable, "glDisable"); SYM(GenFramebuffers, "glGenFramebuffers"); SYM(DeleteFramebuffers, "glDeleteFramebuffers");
    SYM(GenTextures, "glGenTextures"); SYM(DeleteTextures, "glDeleteTextures"); SYM(BindTexture, "glBindTexture");
    SYM(FramebufferTexture2D, "glFramebufferTexture2D"); SYM(CheckFramebufferStatus, "glCheckFramebufferStatus"); SYM(BlitFramebuffer, "glBlitFramebuffer");
    PROC(EGLImageTargetTexture2DOES, "glEGLImageTargetTexture2DOES"); SYM(Flush, "glFlush"); SYM(Finish, "glFinish"); SYM(GetError, "glGetError");
    SYM(GenRenderbuffers, "glGenRenderbuffers"); SYM(DeleteRenderbuffers, "glDeleteRenderbuffers"); SYM(BindRenderbuffer, "glBindRenderbuffer");
    SYM(RenderbufferStorage, "glRenderbufferStorage"); SYM(FramebufferRenderbuffer, "glFramebufferRenderbuffer"); SYM(QuerySurface, "eglQuerySurface");
    SYM(GetFramebufferAttachmentParameteriv, "glGetFramebufferAttachmentParameteriv");
    // 画到 0 号帧缓冲的 draw 入口（GLES 3.2 核心；系统没有的那几个本层也不交，游戏取不到）
    SYM(DrawArrays, "glDrawArrays"); SYM(DrawElements, "glDrawElements"); SYM(DrawArraysInstanced, "glDrawArraysInstanced");
    SYM(DrawElementsInstanced, "glDrawElementsInstanced"); SYM(DrawRangeElements, "glDrawRangeElements"); SYM(DrawElementsBaseVertex, "glDrawElementsBaseVertex");
    SYM(DrawRangeElementsBaseVertex, "glDrawRangeElementsBaseVertex"); SYM(DrawElementsInstancedBaseVertex, "glDrawElementsInstancedBaseVertex");
    SYM(DrawArraysIndirect, "glDrawArraysIndirect"); SYM(DrawElementsIndirect, "glDrawElementsIndirect");
    void **need[] = {(void **)&H.GetDisplay, (void **)&H.Initialize, (void **)&H.Terminate, (void **)&H.ReleaseThread, (void **)&H.BindAPI,
        (void **)&H.ChooseConfig, (void **)&H.CreateContext, (void **)&H.DestroyContext, (void **)&H.MakeCurrent, (void **)&H.CreatePbufferSurface,
        (void **)&H.DestroySurface, (void **)&H.SwapBuffers, (void **)&H.GetCurrentContext, (void **)&H.CreateImageKHR, (void **)&H.DestroyImageKHR,
        (void **)&H.Viewport, (void **)&H.BindFramebuffer, (void **)&H.GetIntegerv, (void **)&H.IsEnabled, (void **)&H.Enable, (void **)&H.Disable,
        (void **)&H.GenFramebuffers, (void **)&H.DeleteFramebuffers, (void **)&H.GenTextures, (void **)&H.DeleteTextures, (void **)&H.BindTexture,
        (void **)&H.FramebufferTexture2D, (void **)&H.CheckFramebufferStatus, (void **)&H.BlitFramebuffer, (void **)&H.EGLImageTargetTexture2DOES,
        (void **)&H.Flush, (void **)&H.Finish, (void **)&H.GetError, (void **)&H.GenRenderbuffers, (void **)&H.DeleteRenderbuffers,
        (void **)&H.BindRenderbuffer, (void **)&H.RenderbufferStorage, (void **)&H.FramebufferRenderbuffer, (void **)&H.QuerySurface,
        (void **)&H.GetFramebufferAttachmentParameteriv};
    static const char *const need_name[] = {"eglGetDisplay", "eglInitialize", "eglTerminate", "eglReleaseThread", "eglBindAPI", "eglChooseConfig",
        "eglCreateContext", "eglDestroyContext", "eglMakeCurrent", "eglCreatePbufferSurface", "eglDestroySurface", "eglSwapBuffers",
        "eglGetCurrentContext", "eglCreateImageKHR", "eglDestroyImageKHR", "glViewport", "glBindFramebuffer", "glGetIntegerv", "glIsEnabled",
        "glEnable", "glDisable", "glGenFramebuffers", "glDeleteFramebuffers", "glGenTextures", "glDeleteTextures", "glBindTexture",
        "glFramebufferTexture2D", "glCheckFramebufferStatus", "glBlitFramebuffer", "glEGLImageTargetTexture2DOES", "glFlush", "glFinish", "glGetError",
        "glGenRenderbuffers", "glDeleteRenderbuffers", "glBindRenderbuffer", "glRenderbufferStorage", "glFramebufferRenderbuffer", "eglQuerySurface",
        "glGetFramebufferAttachmentParameteriv"};
    for (size_t i = 0; i < sizeof need / sizeof need[0]; i++)
        if (!*need[i]) { say("【红】 系统 EGL / GLES 缺 %s：EGL 层不可用", need_name[i]); return 0; }
    g_fence = H.CreateSyncKHR && H.DestroySyncKHR && H.WaitSyncKHR && H.DupNativeFenceFDANDROID;
    say("EGL 层就绪：跨 API 同步 %s", g_fence ? "原生栅栏 sync fd（EGL_ANDROID_native_fence_sync）" : "没有原生栅栏扩展，交出前 glFinish、复用前主机等");
    __atomic_store_n(&g_ok, 1, __ATOMIC_RELEASE);
    return 1;
}

// ---------- 上下文 / 窗口面记录 ----------
// 上下文：当前视口、绘制目标是不是 0 号帧缓冲；多重采样窗口面的解析中转（帧缓冲对象不跨上下文共享，按上下文建）
struct ctx { EGLContext h; GLint vp[4]; int fb0; GLuint rfbo, rrb; uint32_t rw, rh; GLenum rfmt; };
struct slot { void *native, *client; EGLImageKHR img; nvn_gpu_tex tex; nvn_gpu_view view; int done_fd; EGLContext ctx; GLuint fbo, gltex; uint32_t w, h; };
// 窗口面：ext_*：本帧画到它 0 号帧缓冲的范围（draw 时的视口右上角取最大；同苹果记在当前画面上，不记在上下文上）；last_*：上一帧上屏的范围
struct win { EGLSurface h; EGLDisplay dpy; uint32_t interval, cur, ext_w, ext_h, last_w, last_h; double next_swap; struct slot s[NSLOT]; };
static struct ctx g_ctx[NCTX]; static struct win g_win[NWIN];
static __thread EGLenum t_api = EGL_OPENGL_ES_API;
static __thread struct ctx *t_ctx;
static __thread struct win *t_win;

static struct ctx *ctx_of(EGLContext h) { for (int i = 0; i < NCTX; i++) if (h && g_ctx[i].h == h) return &g_ctx[i]; return NULL; }
static struct win *win_of(EGLSurface h) { for (int i = 0; i < NWIN; i++) if (h && g_win[i].h == h) return &g_win[i]; return NULL; }

// 复用前等这张缓冲上一次上屏读完。有原生栅栏：交给 GL 在 GPU 上等（fd 归 EGL 同步对象）；没有：主机上等它发出，上限 2 秒
static void slot_wait(EGLDisplay dpy, struct slot *s) {
    if (s->done_fd < 0) return;
    if (g_fence) {
        const EGLint a[] = {EGL_SYNC_NATIVE_FENCE_FD_ANDROID, s->done_fd, EGL_NONE};
        EGLSyncKHR y = H.CreateSyncKHR(dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, a);
        if (y) { H.WaitSyncKHR(dpy, y, 0); H.DestroySyncKHR(dpy, y); s->done_fd = -1; return; }   // 建成功后 fd 归同步对象
    }
    struct pollfd p = {.fd = s->done_fd, .events = POLLIN}; int r;
    do r = poll(&p, 1, 2000); while (r < 0 && errno == EINTR);
    close(s->done_fd); s->done_fd = -1;
}
static void slot_free(EGLDisplay dpy, struct slot *s) {
    if (!s->native) return;
    struct pollfd p = {.fd = s->done_fd, .events = POLLIN};
    if (s->done_fd >= 0) { while (poll(&p, 1, 2000) < 0 && errno == EINTR) {} close(s->done_fd); }
    if (s->ctx && s->ctx == H.GetCurrentContext()) { H.DeleteFramebuffers(1, &s->fbo); H.DeleteTextures(1, &s->gltex); }   // 别的上下文的名字随那个上下文删
    if (s->view) nvn_gpu_view_release(s->view);
    if (s->tex) nvn_gpu_tex_release(s->tex);
    if (s->img) H.DestroyImageKHR(dpy, s->img);
    struct s2a_gles_buf b = {s->native, s->client, 0};
    g_host->buf_free(&b);
    memset(s, 0, sizeof *s); s->done_fd = -1;
}
// 原生缓冲 + 上屏器导入（与上下文无关，按尺寸建一次）
static int g_make_reds;   // 建不出时每帧都会再试：红行只记前 3 次
#define MAKE_RED(...) do { if (g_make_reds++ < 3) say(__VA_ARGS__); } while (0)
static int slot_make(EGLDisplay dpy, struct slot *s, uint32_t w, uint32_t h) {
    struct s2a_gles_buf b = {0};
    if (g_host->buf_alloc(w, h, &b)) { MAKE_RED("【红】 交换：原生缓冲 %ux%u 分配失败（这帧不上屏）", w, h); return -1; }
    s->native = b.native; s->client = b.client; s->w = w; s->h = h; s->done_fd = -1;
    const EGLint ia[] = {EGL_IMAGE_PRESERVED_KHR, 1, EGL_NONE};
    s->img = H.CreateImageKHR(dpy, NULL, (EGLenum)b.target, b.client, ia);
    nvn_gpu_err e = {0};
    if (!s->img) { MAKE_RED("【红】 交换：原生缓冲建 EGLImage 失败（%ux%u，这帧不上屏）", w, h); slot_free(dpy, s); return -1; }
    if (!nvn_gpu_ok(nvn_gpu_tex_import_native(b.native, &s->tex, &e)) || !nvn_gpu_ok(nvn_gpu_view_create(s->tex, NULL, &s->view, &e))) {
        MAKE_RED("【红】 交换：上屏器导入原生缓冲失败：%s（这帧不上屏）", e.why); slot_free(dpy, s); return -1;
    }
    return 0;
}
// 当前上下文里挂这张缓冲的帧缓冲（帧缓冲不跨上下文共享：换了上下文就在新上下文里再挂一次）
static int slot_attach(struct slot *s, EGLContext cur) {
    if (s->ctx == cur && s->fbo) return 0;
    GLint tex0 = 0; H.GetIntegerv(GL_TEXTURE_BINDING_2D, &tex0);
    H.GenTextures(1, &s->gltex); H.BindTexture(GL_TEXTURE_2D, s->gltex); H.EGLImageTargetTexture2DOES(GL_TEXTURE_2D, s->img);
    H.BindTexture(GL_TEXTURE_2D, (GLuint)tex0);
    H.GenFramebuffers(1, &s->fbo); H.BindFramebuffer(GL_DRAW_FRAMEBUFFER, s->fbo);
    H.FramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, s->gltex, 0);
    const GLenum st = H.CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
    s->ctx = cur;
    if (st != GL_FRAMEBUFFER_COMPLETE) { say("【红】 交换：原生缓冲挂帧缓冲不完整（0x%x）", st); return -1; }
    return 0;
}

// ---------- 交换 ----------
static double mono(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + (double)t.tv_nsec * 1e-9; }
static struct { double t_prev, frame, blit, sync, present, pace; uint64_t n; } g_acct;

// 多重采样 0 号帧缓冲 → 本上下文的单采样中转（同尺寸同矩形，合规的解析）；之后读帧缓冲留在中转上。没跟踪到的上下文没法建中转：报红、这帧不上屏
//   同一节另一条：读多重采样时读、画两边颜色格式也必须一致——中转格式按窗口面各分量位数取（读帧缓冲是 0 号，附件是 GL_BACK），对不上已知格式的报红、这帧不上屏
static GLenum ms_format(GLint *bits) {
    for (int i = 0; i < 4; i++) H.GetFramebufferAttachmentParameteriv(GL_READ_FRAMEBUFFER, GL_BACK, GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE + (GLenum)i, &bits[i]);
    static const struct { GLint r, g, b, a; GLenum f; } map[] = {{8, 8, 8, 8, GL_RGBA8}, {8, 8, 8, 0, GL_RGB8}, {5, 6, 5, 0, GL_RGB565}, {10, 10, 10, 2, GL_RGB10_A2}};
    for (size_t i = 0; i < sizeof map / sizeof map[0]; i++)
        if (bits[0] == map[i].r && bits[1] == map[i].g && bits[2] == map[i].b && bits[3] == map[i].a) return map[i].f;
    return 0;
}
static int resolve_ms(struct ctx *c, uint32_t cw, uint32_t ch) {
    if (!c) { static int n; if (!n++) say("【红】 交换：多重采样窗口面，但当前上下文不在本层记录里（超过 %d 个），没法解析", NCTX); return -1; }
    GLint bits[4] = {0};
    const GLenum fmt = ms_format(bits);
    if (!fmt) { static int n; if (!n++) say("【红】 交换：多重采样窗口面颜色格式 R%dG%dB%dA%d 没有对应的单采样中转格式，这帧不上屏", bits[0], bits[1], bits[2], bits[3]); return -1; }
    if (!c->rfbo || c->rw != cw || c->rh != ch || c->rfmt != fmt) {
        GLint rb0 = 0; H.GetIntegerv(GL_RENDERBUFFER_BINDING, &rb0);
        if (!c->rfbo) { H.GenFramebuffers(1, &c->rfbo); H.GenRenderbuffers(1, &c->rrb); }
        H.BindRenderbuffer(GL_RENDERBUFFER, c->rrb); H.RenderbufferStorage(GL_RENDERBUFFER, fmt, (GLsizei)cw, (GLsizei)ch);
        H.BindRenderbuffer(GL_RENDERBUFFER, (GLuint)rb0);
        H.BindFramebuffer(GL_DRAW_FRAMEBUFFER, c->rfbo); H.FramebufferRenderbuffer(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, c->rrb);
        const GLenum st = H.CheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
        if (st != GL_FRAMEBUFFER_COMPLETE) { c->rw = c->rh = 0; say("【红】 交换：多重采样解析中转不完整（0x%x，格式 0x%x），这帧不上屏", st, fmt); return -1; }
        c->rw = cw; c->rh = ch; c->rfmt = fmt;
        say("交换：窗口面是多重采样，先解析到 %ux%u 单采样中转（格式 0x%x，同窗口面 R%dG%dB%dA%d）再交上屏", cw, ch, fmt, bits[0], bits[1], bits[2], bits[3]);
    }
    H.BindFramebuffer(GL_DRAW_FRAMEBUFFER, c->rfbo);
    H.BlitFramebuffer(0, 0, (GLint)cw, (GLint)ch, 0, 0, (GLint)cw, (GLint)ch, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    H.BindFramebuffer(GL_READ_FRAMEBUFFER, c->rfbo);
    return 0;
}

static EGLBoolean swap_window(EGLDisplay dpy, struct win *w) {
    const double t0 = mono();
    struct ctx *c = t_ctx; EGLContext cur = H.GetCurrentContext();
    // 本帧 0 号帧缓冲画到的范围；本帧没往 0 号上画（内容没变）沿用上一帧，第一帧也没画按整面
    uint32_t cw = w->last_w ? w->last_w : WIN_W, ch = w->last_h ? w->last_h : WIN_H;
    if (w->ext_w && w->ext_h) { cw = w->ext_w; ch = w->ext_h; }
    w->ext_w = w->ext_h = 0;
    w->last_w = cw; w->last_h = ch;
    struct slot *s = &w->s[w->cur];
    if (s->native && (s->w != cw || s->h != ch)) {   // 范围变了：整组换成新尺寸（换档 / 换场景才发生）
        for (int i = 0; i < NSLOT; i++) slot_free(dpy, &w->s[i]);
        say("交换：上屏范围改为 %ux%u（游戏 0 号帧缓冲画到的范围）", cw, ch);
    }
    if (!s->native && slot_make(dpy, s, cw, ch)) return H.SwapBuffers(dpy, w->h);
    // 1) 等这张上一次上屏读完 2) blit（存 / 还游戏状态）3) 栅栏 → sync fd
    slot_wait(dpy, s);
    const double t1 = mono();
    GLint draw0 = 0, read0 = 0; H.GetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &draw0); H.GetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read0);
    const GLboolean sc = H.IsEnabled(GL_SCISSOR_TEST), rd = H.IsEnabled(GL_RASTERIZER_DISCARD);
    if (sc) H.Disable(GL_SCISSOR_TEST);
    if (rd) H.Disable(GL_RASTERIZER_DISCARD);
    int ok = slot_attach(s, cur) == 0;
    if (ok) {
        H.BindFramebuffer(GL_FRAMEBUFFER, 0);   // GL_SAMPLE_BUFFERS 问的是绘制帧缓冲：读 / 画都先绑 0 号
        // 多重采样窗口面（游戏选配置要了 EGL_SAMPLES）：GLES 3.0 §4.3.3 规定读多重采样时源 / 目标矩形必须相同，上下翻的一次 blit 会
        //   INVALID_OPERATION、不拷。先同矩形解析到单采样中转，再从中转翻进原生缓冲
        GLint ms = 0; H.GetIntegerv(GL_SAMPLE_BUFFERS, &ms);
        if (ms > 0) ok = resolve_ms(c, cw, ch) == 0;
        H.BindFramebuffer(GL_DRAW_FRAMEBUFFER, s->fbo);
        // GL 行序第 0 行在底；原生缓冲给 Vulkan 按第 0 行在顶读：目标上下颠倒，上屏不再翻
        if (ok) H.BlitFramebuffer(0, 0, (GLint)cw, (GLint)ch, 0, (GLint)ch, (GLint)cw, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
        const GLenum ge = H.GetError();
        if (ge != GL_NO_ERROR) { static int n; if (!n++) say("【红】 交换：blit 出错 0x%x（%ux%u）", ge, cw, ch); }
    }
    H.BindFramebuffer(GL_READ_FRAMEBUFFER, (GLuint)read0); H.BindFramebuffer(GL_DRAW_FRAMEBUFFER, (GLuint)draw0);
    if (sc) H.Enable(GL_SCISSOR_TEST);
    if (rd) H.Enable(GL_RASTERIZER_DISCARD);
    const double t2 = mono();
    int wait_fd = -1;
    if (ok && g_fence) {
        const EGLint a[] = {EGL_SYNC_NATIVE_FENCE_FD_ANDROID, -1, EGL_NONE};
        EGLSyncKHR y = H.CreateSyncKHR(dpy, EGL_SYNC_NATIVE_FENCE_ANDROID, a);
        H.Flush();   // 栅栏要随命令流交出去，fd 才能导出
        if (y) { wait_fd = H.DupNativeFenceFDANDROID(dpy, y); H.DestroySyncKHR(dpy, y); }
    }
    if (ok && wait_fd < 0) H.Finish();   // 唯一的退路：交出前 GPU 做完，不许没同步就交
    const double t3 = mono();
    int done_fd = -1;
    if (ok) rp_present_external(s->view, cw, ch, wait_fd, &done_fd, nvn_fps_period((w->interval ? w->interval : 1) / (double)nvn_be_fps_target()));
    s->done_fd = done_fd;
    w->cur = (w->cur + 1) % NSLOT;
    const double t4 = mono();
    // 交换锁垂直同步（Switch 语义，同 egl.m）：按 交换间隔 / 目标帧率 的刻度等到下一拍，帧比周期长就落到下一个刻度，不补发；间隔 0 不等
    const double per = w->interval ? nvn_fps_period(w->interval / (double)nvn_be_fps_target()) : 0;
    if (per > 0) {
        const double now = mono();
        if (w->next_swap <= 0) w->next_swap = now;
        double k = ceil((now - w->next_swap) / per); if (k < 1) k = 1;
        w->next_swap += k * per;
        if (w->next_swap > now) s2a_sleep_ns((int64_t)((w->next_swap - now) * 1e9));
    }
    const double t5 = mono();
    // 每 300 帧一行拆账：交换里 blit（含挂帧缓冲）与跨 API 同步（等上一轮读完 + 栅栏 / glFinish）单列
    if (g_acct.t_prev > 0) g_acct.frame += t5 - g_acct.t_prev;
    g_acct.t_prev = t5; g_acct.sync += (t1 - t0) + (t3 - t2); g_acct.blit += t2 - t1; g_acct.present += t4 - t3; g_acct.pace += t5 - t4;
    if (++g_acct.n % 300 == 0) {
        const double f = g_acct.frame / 299 * 1e3;
        say("近 300 帧拆账：每帧 %.2f ms（%.1f 帧/秒）= 游戏 %.2f + blit %.2f + 跨 API 同步 %.2f（%s）+ 交上屏 %.2f + 节拍等 %.2f；上屏 %ux%u、交换间隔 %u",
            f, f > 0 ? 1e3 / f : 0, f - (g_acct.blit + g_acct.sync + g_acct.present + g_acct.pace) / 300 * 1e3, g_acct.blit / 300 * 1e3,
            g_acct.sync / 300 * 1e3, g_fence ? "sync fd" : "glFinish", g_acct.present / 300 * 1e3, g_acct.pace / 300 * 1e3, cw, ch, w->interval);
        g_acct.frame = g_acct.blit = g_acct.sync = g_acct.present = g_acct.pace = 0;
    }
    return 1;   // 这帧没上屏也回成功（红行已记）：有的游戏交换失败会走自己的退出路径
}

// ---------- 交给游戏的 EGL 函数 ----------
static EGLDisplay e_GetDisplay(void *native) { (void)native; return H.GetDisplay(EGL_DEFAULT_DISPLAY); }   // 一律系统缺省显示
static EGLBoolean e_BindAPI(EGLenum api) {   // 照收、记在本线程（EGL 1.5 §3.7：当前 API 按线程）；宿主只绑 GLES
    if (api != EGL_OPENGL_ES_API && api != EGL_OPENGL_API) return 0;
    t_api = api; return 1;
}
static EGLBoolean e_ChooseConfig(EGLDisplay dpy, const EGLint *attr, EGLConfig *cfg, EGLint n, EGLint *num) {
    EGLint a[130]; int k = 0, have_rt = 0, have_st = 0;
    for (const EGLint *p = attr; p && *p != EGL_NONE && k < 124; p += 2) {
        EGLint v = p[1];
        if (p[0] == EGL_RENDERABLE_TYPE || p[0] == EGL_CONFORMANT) { v = EGL_OPENGL_ES3_BIT; have_rt |= p[0] == EGL_RENDERABLE_TYPE; }
        if (p[0] == EGL_SURFACE_TYPE) { v = EGL_PBUFFER_BIT; have_st = 1; }   // 游戏的窗口面是 pbuffer
        a[k++] = p[0]; a[k++] = v;
    }
    if (!have_rt) { a[k++] = EGL_RENDERABLE_TYPE; a[k++] = EGL_OPENGL_ES3_BIT; }
    if (!have_st) { a[k++] = EGL_SURFACE_TYPE; a[k++] = EGL_PBUFFER_BIT; }
    a[k] = EGL_NONE;
    return H.ChooseConfig(dpy, a, cfg, n, num);
}
static EGLContext e_CreateContext(EGLDisplay dpy, EGLConfig cfg, EGLContext share, const EGLint *attr) {
    EGLint major = t_api == EGL_OPENGL_API ? 3 : 1, minor = t_api == EGL_OPENGL_API ? 2 : 0, debug = 0;
    for (const EGLint *p = attr; p && *p != EGL_NONE; p += 2) {
        if (p[0] == EGL_CONTEXT_MAJOR_VERSION && t_api != EGL_OPENGL_API) major = p[1];
        else if (p[0] == EGL_CONTEXT_MINOR_VERSION && t_api != EGL_OPENGL_API) minor = p[1];
        else if (p[0] == EGL_CONTEXT_FLAGS_KHR) debug |= (p[1] & EGL_CONTEXT_OPENGL_DEBUG_BIT_KHR) != 0;
        else if (p[0] == EGL_CONTEXT_OPENGL_DEBUG) debug |= p[1] != 0;
    }   // 配置档（桌面 GL 才有）、向前兼容、健壮性不转：GLES 上下文按版本建
    if (major < 2) { major = 2; minor = 0; }   // GLES 1.x 不支持（游戏不用固定管线 ES）；缺省版本 1 = 没给版本，按 2.0
    // 次版本号 / 调试只在要时给：没有 EGL_KHR_create_context 的 EGL 1.4 认不得它们，给了整条失败
    EGLint a[7]; int k = 0;
    a[k++] = EGL_CONTEXT_MAJOR_VERSION; a[k++] = major;
    if (minor) { a[k++] = EGL_CONTEXT_MINOR_VERSION; a[k++] = minor; }
    if (debug) { a[k++] = EGL_CONTEXT_FLAGS_KHR; a[k++] = EGL_CONTEXT_OPENGL_DEBUG_BIT_KHR; }
    a[k] = EGL_NONE;
    EGLContext h = H.CreateContext(dpy, cfg, share, a);
    if (!h) { say("【红】 eglCreateContext 失败：GLES %d.%d%s（游戏请求 %s）", major, minor, debug ? " 调试" : "", t_api == EGL_OPENGL_API ? "桌面 GL" : "GLES"); return h; }
    pthread_mutex_lock(&g_mu);
    struct ctx *c = NULL; for (int i = 0; i < NCTX && !c; i++) if (!g_ctx[i].h) c = &g_ctx[i];
    if (c) { memset(c, 0, sizeof *c); c->h = h; c->fb0 = 1; }
    pthread_mutex_unlock(&g_mu);
    if (!c) say("【红】 上下文超过 %d 个：多出的不跟踪 0 号帧缓冲范围（按整面上屏）", NCTX);
    say("eglCreateContext：游戏请求 %s → 宿主 GLES %d.%d%s", t_api == EGL_OPENGL_API ? "桌面 GL" : "GLES", major, minor, debug ? "（调试）" : "");
    return h;
}
static EGLBoolean e_DestroyContext(EGLDisplay dpy, EGLContext h) {
    pthread_mutex_lock(&g_mu); struct ctx *c = ctx_of(h); if (c) memset(c, 0, sizeof *c); pthread_mutex_unlock(&g_mu);
    if (t_ctx == c) t_ctx = NULL;
    return H.DestroyContext(dpy, h);
}
static EGLSurface e_CreateWindowSurface(EGLDisplay dpy, EGLConfig cfg, void *native, const EGLint *attr) {
    (void)native; (void)attr;   // 系统窗口归上屏器（租约），游戏的窗口面是 Switch 尺寸 pbuffer
    const EGLint a[] = {EGL_WIDTH, (EGLint)WIN_W, EGL_HEIGHT, (EGLint)WIN_H, EGL_NONE};
    EGLSurface h = H.CreatePbufferSurface(dpy, cfg, a);
    if (!h) { say("【红】 eglCreateWindowSurface：宿主 pbuffer %ux%u 建不出", WIN_W, WIN_H); return h; }
    pthread_mutex_lock(&g_mu);
    struct win *w = NULL; for (int i = 0; i < NWIN && !w; i++) if (!g_win[i].h) w = &g_win[i];
    if (w) { memset(w, 0, sizeof *w); w->h = h; w->dpy = dpy; w->interval = 1; for (int i = 0; i < NSLOT; i++) w->s[i].done_fd = -1; }
    pthread_mutex_unlock(&g_mu);
    if (!w) { say("【红】 窗口面超过 %d 个", NWIN); H.DestroySurface(dpy, h); return NULL; }
    say("eglCreateWindowSurface → 宿主 pbuffer %ux%u（上屏走外部图入口）", WIN_W, WIN_H);
    return h;
}
static EGLBoolean e_DestroySurface(EGLDisplay dpy, EGLSurface h) {
    pthread_mutex_lock(&g_mu);
    struct win *w = win_of(h);
    if (w) { for (int i = 0; i < NSLOT; i++) slot_free(dpy, &w->s[i]); memset(w, 0, sizeof *w); }
    pthread_mutex_unlock(&g_mu);
    if (w && t_win == w) t_win = NULL;
    return H.DestroySurface(dpy, h);
}
static EGLBoolean e_MakeCurrent(EGLDisplay dpy, EGLSurface draw, EGLSurface read, EGLContext ctx) {
    const EGLBoolean r = H.MakeCurrent(dpy, draw, read, ctx);
    if (!r) return r;
    pthread_mutex_lock(&g_mu);
    struct ctx *c = ctx_of(ctx);
    struct win *w = win_of(draw);
    if (c && draw && !c->vp[2] && !c->vp[3]) {   // 初次绑表面：视口 = 这个表面的尺寸（GL 规范初值）；本层窗口面 1920×1080，游戏自己的面问宿主
        EGLint sw = (EGLint)WIN_W, sh = (EGLint)WIN_H;
        if (!w) { H.QuerySurface(dpy, draw, EGL_WIDTH, &sw); H.QuerySurface(dpy, draw, EGL_HEIGHT, &sh); }
        c->vp[2] = sw; c->vp[3] = sh;
    }
    t_ctx = c; t_win = w;
    pthread_mutex_unlock(&g_mu);
    return r;
}
static EGLBoolean e_ReleaseThread(void) { t_ctx = NULL; t_win = NULL; t_api = EGL_OPENGL_ES_API; return H.ReleaseThread(); }
static EGLBoolean e_SwapInterval(EGLDisplay dpy, EGLint n) { (void)dpy; if (t_win) t_win->interval = n < 0 ? 0 : (uint32_t)n; return 1; }   // pbuffer 没有交换间隔：本层按它等拍
static EGLBoolean e_SwapBuffers(EGLDisplay dpy, EGLSurface h) {
    pthread_mutex_lock(&g_mu); struct win *w = win_of(h); pthread_mutex_unlock(&g_mu);
    return w ? swap_window(dpy, w) : H.SwapBuffers(dpy, h);   // 游戏自己建的 pbuffer：照转（隐式刷新、不上屏）
}
// 带损伤区的交换（EGL_KHR_swap_buffers_with_damage / EXT）：损伤区不管，整块照常上屏（照转宿主 = 交换 pbuffer = 不上屏）
static EGLBoolean e_SwapBuffersWithDamage(EGLDisplay dpy, EGLSurface h, const EGLint *rects, EGLint n) { (void)rects; (void)n; return e_SwapBuffers(dpy, h); }
static void *e_GetProcAddress(const char *name) { void *p = s2a_gles_entry(name); return p ? p : s2a_gles_stub(name); }

// ---------- 0 号帧缓冲范围跟踪 ----------
// glViewport / glBindFramebuffer 只记状态；往 0 号帧缓冲上真画（draw）时按当时的视口记范围（同苹果 gl_draw.m → egl.m gl_surface_extent；
//   清除不受视口限制，不记）。
//   这样「先在离屏帧缓冲上按全尺寸画、再绑 0 号按小视口画」与「视口只在初始化时设一次」两种写法都对
static void ext_note(void) {
    struct ctx *c = t_ctx; struct win *w = t_win;
    if (!c || !c->fb0 || !w) return;   // 只记画到本层窗口面的：游戏自己的 pbuffer 上画 0 号帧缓冲不算
    const int64_t r = (int64_t)c->vp[0] + c->vp[2], t = (int64_t)c->vp[1] + c->vp[3];
    if (r > 0 && (uint64_t)r > w->ext_w) w->ext_w = (uint32_t)(r < WIN_W ? r : WIN_W);
    if (t > 0 && (uint64_t)t > w->ext_h) w->ext_h = (uint32_t)(t < WIN_H ? t : WIN_H);
}
static void g_Viewport(GLint x, GLint y, GLsizei w, GLsizei h) {
    H.Viewport(x, y, w, h);
    struct ctx *c = t_ctx; if (c) { c->vp[0] = x; c->vp[1] = y; c->vp[2] = w; c->vp[3] = h; }
}
static void g_BindFramebuffer(GLenum target, GLuint fb) {
    H.BindFramebuffer(target, fb);
    struct ctx *c = t_ctx; if (c && (target == GL_FRAMEBUFFER || target == GL_DRAW_FRAMEBUFFER)) c->fb0 = fb == 0;
}
static void g_DrawArrays(GLenum m, GLint f, GLsizei n) { ext_note(); H.DrawArrays(m, f, n); }
static void g_DrawElements(GLenum m, GLsizei n, GLenum t, const void *i) { ext_note(); H.DrawElements(m, n, t, i); }
static void g_DrawArraysInstanced(GLenum m, GLint f, GLsizei n, GLsizei k) { ext_note(); H.DrawArraysInstanced(m, f, n, k); }
static void g_DrawElementsInstanced(GLenum m, GLsizei n, GLenum t, const void *i, GLsizei k) { ext_note(); H.DrawElementsInstanced(m, n, t, i, k); }
static void g_DrawRangeElements(GLenum m, GLuint a, GLuint b, GLsizei n, GLenum t, const void *i) { ext_note(); H.DrawRangeElements(m, a, b, n, t, i); }
static void g_DrawElementsBaseVertex(GLenum m, GLsizei n, GLenum t, const void *i, GLint v) { ext_note(); H.DrawElementsBaseVertex(m, n, t, i, v); }
static void g_DrawRangeElementsBaseVertex(GLenum m, GLuint a, GLuint b, GLsizei n, GLenum t, const void *i, GLint v) { ext_note(); H.DrawRangeElementsBaseVertex(m, a, b, n, t, i, v); }
static void g_DrawElementsInstancedBaseVertex(GLenum m, GLsizei n, GLenum t, const void *i, GLsizei k, GLint v) { ext_note(); H.DrawElementsInstancedBaseVertex(m, n, t, i, k, v); }
static void g_DrawArraysIndirect(GLenum m, const void *p) { ext_note(); H.DrawArraysIndirect(m, p); }
static void g_DrawElementsIndirect(GLenum m, GLenum t, const void *p) { ext_note(); H.DrawElementsIndirect(m, t, p); }

void *s2a_gles_egl_gl_hook(const char *core) {
    if (!core || !load()) return NULL;
    static const struct { const char *n; void *f; void **host; } hook[] = {
        {"glViewport", (void *)g_Viewport, (void **)&H.Viewport}, {"glBindFramebuffer", (void *)g_BindFramebuffer, (void **)&H.BindFramebuffer},
        {"glDrawArrays", (void *)g_DrawArrays, (void **)&H.DrawArrays},
        {"glDrawElements", (void *)g_DrawElements, (void **)&H.DrawElements}, {"glDrawArraysInstanced", (void *)g_DrawArraysInstanced, (void **)&H.DrawArraysInstanced},
        {"glDrawElementsInstanced", (void *)g_DrawElementsInstanced, (void **)&H.DrawElementsInstanced},
        {"glDrawRangeElements", (void *)g_DrawRangeElements, (void **)&H.DrawRangeElements},
        {"glDrawElementsBaseVertex", (void *)g_DrawElementsBaseVertex, (void **)&H.DrawElementsBaseVertex},
        {"glDrawRangeElementsBaseVertex", (void *)g_DrawRangeElementsBaseVertex, (void **)&H.DrawRangeElementsBaseVertex},
        {"glDrawElementsInstancedBaseVertex", (void *)g_DrawElementsInstancedBaseVertex, (void **)&H.DrawElementsInstancedBaseVertex},
        {"glDrawArraysIndirect", (void *)g_DrawArraysIndirect, (void **)&H.DrawArraysIndirect},
        {"glDrawElementsIndirect", (void *)g_DrawElementsIndirect, (void **)&H.DrawElementsIndirect},
    };
    for (size_t i = 0; i < sizeof hook / sizeof hook[0]; i++) if (!strcmp(core, hook[i].n)) return *hook[i].host ? hook[i].f : NULL;   // 系统没有就不交（同直取）
    return NULL;
}

void *s2a_gles_egl_entry(const char *name) {
    if (!name || strncmp(name, "egl", 3) || !load()) return NULL;
    static const struct { const char *n; void *f; } own[] = {
        {"eglGetDisplay", (void *)e_GetDisplay}, {"eglBindAPI", (void *)e_BindAPI}, {"eglChooseConfig", (void *)e_ChooseConfig},
        {"eglCreateContext", (void *)e_CreateContext}, {"eglDestroyContext", (void *)e_DestroyContext},
        {"eglCreateWindowSurface", (void *)e_CreateWindowSurface}, {"eglDestroySurface", (void *)e_DestroySurface},
        {"eglMakeCurrent", (void *)e_MakeCurrent}, {"eglReleaseThread", (void *)e_ReleaseThread}, {"eglSwapInterval", (void *)e_SwapInterval},
        {"eglSwapBuffers", (void *)e_SwapBuffers}, {"eglGetProcAddress", (void *)e_GetProcAddress},
        {"eglSwapBuffersWithDamageKHR", (void *)e_SwapBuffersWithDamage}, {"eglSwapBuffersWithDamageEXT", (void *)e_SwapBuffersWithDamage},
    };
    for (size_t i = 0; i < sizeof own / sizeof own[0]; i++) if (!strcmp(name, own[i].n)) return g_host->wrap(name, own[i].f);
    void *f = g_host->sym(name);   // eglInitialize / eglTerminate / eglQuerySurface / eglGetError / eglQueryString… 照转宿主
    if (!f) f = g_host->proc(name);
    return f ? g_host->wrap(name, f) : NULL;
}
