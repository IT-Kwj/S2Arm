// GLES 直通层的 EGL 层（gles_egl.c）：游戏的 egl* 解析到这里；游戏面是 Switch 尺寸 pbuffer，交换时经平台原生缓冲交给上屏器外部图入口。
#pragma once
// 装载入口（gles_entry.c 对 egl* 名字转来）：本层实现的 14 个 + 其余照转宿主，都已套切栈桩；宿主也没有回 NULL
void *s2a_gles_egl_entry(const char *name);
// 本层要看见的 gl* 核心名（glViewport / glBindFramebuffer：跟踪本帧 0 号帧缓冲画到的范围），gles_entry.c 先问这里；其余回 NULL
void *s2a_gles_egl_gl_hook(const char *core);
