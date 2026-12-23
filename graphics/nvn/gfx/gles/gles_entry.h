// 安卓 / 鸿蒙 GLES 直通层（B′）的装载入口：游戏的 egl* / gl* 导入与 eglGetProcAddress 都经这里解析到系统原生 EGL / GLES 3.2。
//   苹果不链（继续 GL→Metal：graphics/nvn/gfx/gl）。名字规则与安全空实现与苹果共用 gl_names.c。
#pragma once
#include <stdint.h>

// 平台原生缓冲（安卓 AHardwareBuffer* / 鸿蒙 OH_NativeBuffer*）：EGL 层交换时 GL 把帧 blit 进它，上屏器导入后合成
struct s2a_gles_buf {
    void *native;                                    // 原生缓冲句柄（交 nvn_gpu_tex_import_native）
    void *client;                                    // 交 eglCreateImageKHR 的客户缓冲（安卓 eglGetNativeClientBufferANDROID / 鸿蒙 OHNativeWindowBuffer*）
    int32_t target;                                  // eglCreateImageKHR 的 target（EGL_NATIVE_BUFFER_ANDROID / EGL_NATIVE_BUFFER_OHOS）
};
struct s2a_gles_host {
    uint32_t size;                                   // sizeof(struct s2a_gles_host)
    void *(*sym)(const char *name);                  // 系统库导出的符号（dlsym libGLESv3 / libEGL）：核心函数，确定、不依赖上下文
    void *(*proc)(const char *name);                 // 系统 eglGetProcAddress：扩展函数
    void *(*wrap)(const char *name, void *fn);       // S2Arm 切栈桩（sw_xstack_wrap）：进驱动的调用跑在宿主大栈上
    void (*log)(const char *line);                   // 宿主日志一行（带【红】的就是报红）
    // 建一张 w×h、R8G8B8A8_UNORM、GPU 可当颜色附件也可采样的原生缓冲；0 成功。释放：两个句柄都放
    int (*buf_alloc)(uint32_t w, uint32_t h, struct s2a_gles_buf *out);
    void (*buf_free)(const struct s2a_gles_buf *buf);
};
// 起局时宿主配置一次（GL 客体判定之后、重定位之前）；参数不全回 EINVAL，已配过回 EALREADY
int s2a_gles_configure(const struct s2a_gles_host *host);
// 已配置的宿主（EGL 层取宿主函数用）；没配回 NULL
const struct s2a_gles_host *s2a_gles_host_current(void);
// 装载器 / eglGetProcAddress：egl* 交 EGL 层（s2a_gles_egl_entry，没链回 NULL）；gl* 依次 EGL 层要看见的几个 → 差异层 → 系统核心名 → ARB/EXT/OES/KHR 去后缀的核心名 → 系统扩展。
//   都没有回 NULL：装载器接着找游戏自己的模块（glslc* 等由游戏导出），找遍再问 s2a_gles_stub
void *s2a_gles_entry(const char *name);
// 装载器找遍之后（游戏模块 / libc / romfs NRO 都没有）：gl* 核心名给安全空实现（第一次调用报红一次、回 0），其余回 NULL
void *s2a_gles_stub(const char *name);
