// B′ GL 直通的平台宿主（gles_host.c）：装好 GLES 层的宿主函数（系统 EGL / GLES、切栈桩、原生缓冲分配）。
#pragma once
#include <stddef.h>
// 0 成功（已装过也算成功）；失败写 why 回 errno 值（系统库 / 扩展缺什么）
int s2a_gles_host_install(char *why, size_t why_size);
#include <stdint.h>
// 游戏导入的 egl* / gl* 在 GL 直通会话里的解析（两端 s2a_direct_lookup 先问、s2a_direct_stub 找遍之后问）；非 GL 直通恒 0
uint64_t s2a_gles_direct_lookup(const char *name);
uint64_t s2a_gles_direct_stub(const char *name);
