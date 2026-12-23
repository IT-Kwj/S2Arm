// B′ GL 直通的平台宿主（安卓 / 鸿蒙共用，GLES 层 graphics/nvn/gfx/gles 的 s2a_gles_host）：
//   系统 EGL / GLES 库按名 dlopen（两端库名相同，构建不加链接项）；交给游戏的函数经切栈桩 sw_xstack_wrap；
//   原生缓冲两端各一段：安卓 AHardwareBuffer + eglGetNativeClientBufferANDROID，鸿蒙 OH_NativeBuffer + OHNativeWindowBuffer。
//   格式一律 R8G8B8A8_UNORM（上屏器按它导入，不用 sRGB 视图），用途 = GL 颜色附件 + Vulkan 采样。
#include "gles_host.h"
#include "../../../graphics/nvn/gfx/gles/gles_entry.h"
#include "direct/selection.h"
#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#if defined(__ANDROID__)
#include <android/hardware_buffer.h>
#elif defined(__OHOS__)
#include <native_buffer/native_buffer.h>
#include <native_window/external_window.h>
#endif

#define TAG "S2Arm"
// 切栈桩在运行时侧（游戏构建才链）；诊断构建也链本文件但走不到 GL 直通，弱引用免得它链不上，装宿主时没有就报不支持
void *sw_xstack_wrap(const char *name, void *fn) __attribute__((weak));

static void *g_egl, *g_gles;
static void *(*g_get_proc)(const char *);

static void *host_sym(const char *name) {
    void *f = g_gles ? dlsym(g_gles, name) : NULL;
    return f ? f : g_egl ? dlsym(g_egl, name) : NULL;
}
static void *host_proc(const char *name) { return g_get_proc ? g_get_proc(name) : NULL; }
static void host_log(const char *line) {
    fprintf(stderr, "%s\n", line);
    __android_log_print(strstr(line, "【红】") ? ANDROID_LOG_ERROR : ANDROID_LOG_INFO, TAG, "%s", line);
}

#if defined(__ANDROID__)
static void *(*g_client_of)(const void *);   // eglGetNativeClientBufferANDROID
static int (*g_ahb_alloc)(const AHardwareBuffer_Desc *, AHardwareBuffer **);   // 同鸿蒙按名取：链这个文件的单测不必多链 libandroid
static void (*g_ahb_release)(AHardwareBuffer *);
static int buf_alloc(uint32_t w, uint32_t h, struct s2a_gles_buf *out) {
    if (!g_client_of || !g_ahb_alloc || !g_ahb_release) return ENOTSUP;
    AHardwareBuffer_Desc d = {.width = w, .height = h, .layers = 1, .format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
                              .usage = AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE};
    AHardwareBuffer *b = NULL;
    const int rc = g_ahb_alloc(&d, &b);
    if (rc || !b) return rc ? (rc < 0 ? -rc : rc) : ENOMEM;
    void *client = g_client_of(b);
    if (!client) { g_ahb_release(b); return EIO; }
    out->native = b; out->client = client; out->target = 0x3140;   // EGL_NATIVE_BUFFER_ANDROID
    return 0;
}
static void buf_free(const struct s2a_gles_buf *b) { if (b && b->native) g_ahb_release((AHardwareBuffer *)b->native); }   // 客户缓冲是它的别名，不单独放
static const char *plat_init(void) {
    void *a = dlopen("libandroid.so", RTLD_NOW | RTLD_LOCAL);
    if (a) { *(void **)&g_ahb_alloc = dlsym(a, "AHardwareBuffer_allocate"); *(void **)&g_ahb_release = dlsym(a, "AHardwareBuffer_release"); }
    if (!g_ahb_alloc || !g_ahb_release) return "libandroid.so 没有 AHardwareBuffer_allocate / AHardwareBuffer_release";
    *(void **)&g_client_of = host_proc("eglGetNativeClientBufferANDROID");
    return g_client_of ? NULL : "系统 EGL 没有 eglGetNativeClientBufferANDROID";
}
#elif defined(__OHOS__)
static OH_NativeBuffer *(*g_alloc)(const OH_NativeBuffer_Config *);
static int32_t (*g_unref)(OH_NativeBuffer *);
static OHNativeWindowBuffer *(*g_window_of)(OH_NativeBuffer *);
static void (*g_window_free)(OHNativeWindowBuffer *);
static int buf_alloc(uint32_t w, uint32_t h, struct s2a_gles_buf *out) {
    if (!g_alloc || !g_unref || !g_window_of || !g_window_free) return ENOTSUP;
    const OH_NativeBuffer_Config c = {.width = (int32_t)w, .height = (int32_t)h, .format = NATIVEBUFFER_PIXEL_FMT_RGBA_8888,
                                      .usage = NATIVEBUFFER_USAGE_HW_RENDER | NATIVEBUFFER_USAGE_HW_TEXTURE};
    OH_NativeBuffer *b = g_alloc(&c);
    if (!b) return ENOMEM;
    OHNativeWindowBuffer *client = g_window_of(b);
    if (!client) { g_unref(b); return EIO; }
    out->native = b; out->client = client; out->target = 0x34E1;   // EGL_NATIVE_BUFFER_OHOS
    return 0;
}
static void buf_free(const struct s2a_gles_buf *b) {
    if (!b) return;
    if (b->client) g_window_free((OHNativeWindowBuffer *)b->client);
    if (b->native) g_unref((OH_NativeBuffer *)b->native);
}
static const char *plat_init(void) {
    void *nb = dlopen("libnative_buffer.so", RTLD_NOW | RTLD_LOCAL), *nw = dlopen("libnative_window.so", RTLD_NOW | RTLD_LOCAL);
    if (!nb || !nw) return "dlopen libnative_buffer.so / libnative_window.so 失败";
    *(void **)&g_alloc = dlsym(nb, "OH_NativeBuffer_Alloc");
    *(void **)&g_unref = dlsym(nb, "OH_NativeBuffer_Unreference");
    *(void **)&g_window_of = dlsym(nw, "OH_NativeWindow_CreateNativeWindowBufferFromNativeBuffer");
    *(void **)&g_window_free = dlsym(nw, "OH_NativeWindow_DestroyNativeWindowBuffer");
    return g_alloc && g_unref && g_window_of && g_window_free ? NULL : "原生缓冲 / 原生窗口缓冲函数不全";
}
#else
static int buf_alloc(uint32_t w, uint32_t h, struct s2a_gles_buf *out) { (void)w; (void)h; (void)out; return ENOTSUP; }
static void buf_free(const struct s2a_gles_buf *b) { (void)b; }
static const char *plat_init(void) { return "本平台没有原生缓冲（只在安卓 / 鸿蒙）"; }
#endif

int s2a_gles_host_install(char *why, size_t why_size) {
    if (s2a_gles_host_current()) return 0;   // 一进程只有一种会话（选择是进程级冻结），配过就是配好了
    if (!sw_xstack_wrap) { snprintf(why, why_size, "GL direct: this build has no guest stack switch (sw_xstack_wrap not linked)"); return ENOTSUP; }
    g_egl = dlopen("libEGL.so", RTLD_NOW | RTLD_LOCAL);
    g_gles = dlopen("libGLESv3.so", RTLD_NOW | RTLD_LOCAL);
    if (!g_egl || !g_gles) { snprintf(why, why_size, "GL direct: dlopen %s failed", !g_egl ? "libEGL.so" : "libGLESv3.so"); return ENOENT; }
    *(void **)&g_get_proc = dlsym(g_egl, "eglGetProcAddress");
    if (!g_get_proc) { snprintf(why, why_size, "GL direct: libEGL.so has no eglGetProcAddress"); return ENOENT; }
    const char *bad = plat_init();
    if (bad) { snprintf(why, why_size, "GL direct: %s", bad); return ENOTSUP; }
    const struct s2a_gles_host h = {sizeof h, host_sym, host_proc, sw_xstack_wrap, host_log, buf_alloc, buf_free};
    const int rc = s2a_gles_configure(&h);
    if (rc && rc != EALREADY) { snprintf(why, why_size, "GL direct: GLES layer configure rc=%d", rc); return rc; }
    return 0;
}

// 游戏导入的 egl* / gl*（两端 s2a_direct_lookup / s2a_direct_stub 调，规则同苹果 runtime/src/gfxmode.c 同名两个函数）：
//   只在选择已冻结为 GL 直通时接管。EGL / GL 的定义只在游戏自带的 GL 驱动模块里，直通时它不装，原路径不存在。
//   lookup（重定位先问）：GLES 层有的交它（已套切栈桩），没有回 0 照原路径找（游戏模块自己导出的 glslc* 这类）。
//   stub（找遍之后才问，免得顶掉游戏模块自己的定义）：带前导下划线的 _gl* / _egl*（GL 驱动模块同时导出的另一份名字）去掉下划线再问层；
//   层里没有的 gl* 核心名给安全空实现。
static int gl_session(void) {
    const struct s2a_direct_selection *sel = s2a_direct_selection_current();
    return sel && sel->mode == 1 && sel->kind == S2A_DIRECT_KIND_GL;
}
uint64_t s2a_gles_direct_lookup(const char *name) {
    if (!name || (strncmp(name, "egl", 3) && strncmp(name, "gl", 2)) || !gl_session()) return 0;
    return (uint64_t)(uintptr_t)s2a_gles_entry(name);
}
uint64_t s2a_gles_direct_stub(const char *name) {
    if (!name || !gl_session()) return 0;
    if (name[0] == '_' && (!strncmp(name + 1, "gl", 2) || !strncmp(name + 1, "egl", 3))) {
        void *f = s2a_gles_entry(name + 1);
        if (f) return (uint64_t)(uintptr_t)f;
        name++;
    }
    return (uint64_t)(uintptr_t)s2a_gles_stub(name);
}
