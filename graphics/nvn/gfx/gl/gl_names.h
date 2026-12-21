// GL 函数名规则（gl_names.c）：苹果 GL→Metal 前端与安卓 / 鸿蒙 GLES 直通层共用
#pragma once
#include <stddef.h>
// 核心名：「gl」紧跟大写字母、结尾不是两个以上大写的厂商后缀（glslc* 不是）
int gl_core_name(const char *n);
// 扩展别名（ARB / EXT / OES / KHR）去后缀得核心名，签名或语义不同的除外；得出的是核心名回 1
int gl_core_alias(const char *name, char *core, size_t cap);
// 没实现的核心名的安全空实现（同名同址、第一次调用报红一次、回 0）；不是核心名回 NULL。调用方找遍真实现之后才要
void *gl_stub(const char *name);
// 日志出口：各用方给一份（苹果 gl_core.m → [gl] 行；GLES 层 → 宿主报红）
void gl_names_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
