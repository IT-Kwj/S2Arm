// 安卓 / 鸿蒙 GLES 直通层（B′）的装载入口：游戏的 egl* / gl* 导入与 eglGetProcAddress 都经这里解析到系统原生 EGL / GLES 3.2。
//   苹果不链（继续 GL→Metal：graphics/nvn/gfx/gl）。名字规则与安全空实现与苹果共用 gl_names.c。
#pragma once
#include <stdint.h>

struct s2a_gles_host {
    uint32_t size;                                   // sizeof(struct s2a_gles_host)
    void *(*sym)(const char *name);                  // 系统库导出的符号（dlsym libGLESv3 / libEGL）：核心函数，确定、不依赖上下文
    void *(*proc)(const char *name);                 // 系统 eglGetProcAddress：扩展函数
    void *(*wrap)(const char *name, void *fn);       // S2Arm 切栈桩（sw_xstack_wrap）：进驱动的调用跑在宿主大栈上
    void (*log)(const char *line);                   // 宿主日志一行（带【红】的就是报红）
};
// 起局时宿主配置一次（GL 客体判定之后、重定位之前）；参数不全回 EINVAL，已配过回 EALREADY
int s2a_gles_configure(const struct s2a_gles_host *host);
// 装载器 / eglGetProcAddress：egl* 交 EGL 层（s2a_gles_egl_entry，没链回 NULL）；gl* 依次 差异层 → 系统核心名 → ARB/EXT/OES/KHR 去后缀的核心名 → 系统扩展。
//   都没有回 NULL：装载器接着找游戏自己的模块（glslc* 等由游戏导出），找遍再问 s2a_gles_stub
void *s2a_gles_entry(const char *name);
// 装载器找遍之后（游戏模块 / libc / romfs NRO 都没有）：gl* 核心名给安全空实现（第一次调用报红一次、回 0），其余回 NULL
void *s2a_gles_stub(const char *name);
