// GLES 直通层装载入口单测（gles_entry.c + 共用 gl_names.c）：假宿主（核心表 / 扩展表 / 切栈桩记名），Mac / Linux 都能跑，约 1 秒。
//   期望全部按 GLES 3.2 规范与本层合同手写，不跑被测实现推算。
#include "../gles_entry.h"
#include "../../gl/gl_names.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("✗ "); printf(__VA_ARGS__); printf("\n"); } } while (0)

static char A_core, B_core, C_ext;   // 三个假函数地址
static void *fake_sym(const char *n) {
    if (!strcmp(n, "glBindBuffer") || !strcmp(n, "glActiveTexture")) return &A_core;
    if (!strcmp(n, "glDrawArraysInstanced")) return &B_core;
    return NULL;   // 桌面 GL 名（glClearDepth、glPolygonMode…）系统没有
}
static void *fake_proc(const char *n) { return !strcmp(n, "glBufferStorageEXT") ? &C_ext : NULL; }
static const char *last_wrap; static int nwrap;
static void *fake_wrap(const char *n, void *fn) { last_wrap = n; nwrap++; return fn; }
static char logbuf[8192];
static void fake_log(const char *l) { strncat(logbuf, l, sizeof logbuf - strlen(logbuf) - 2); strcat(logbuf, "\n"); }
static int fake_alloc(uint32_t w, uint32_t h, struct s2a_gles_buf *o) { (void)w; (void)h; (void)o; return ENOTSUP; }
static void fake_free(const struct s2a_gles_buf *b) { (void)b; }

int main(void) {
    struct s2a_gles_host h = {sizeof h, fake_sym, fake_proc, fake_wrap, fake_log, fake_alloc, fake_free};
    CHECK(s2a_gles_entry("glBindBuffer") == NULL, "配置前一律回空");
    struct s2a_gles_host bad = h; bad.wrap = NULL;
    CHECK(s2a_gles_configure(&bad) == EINVAL, "缺切栈桩要拒");
    CHECK(s2a_gles_configure(&h) == 0, "首次配置成功");
    CHECK(s2a_gles_configure(&h) == EALREADY, "重复配置回 EALREADY");

    CHECK(s2a_gles_entry("glBindBuffer") == &A_core && last_wrap && !strcmp(last_wrap, "glBindBuffer"), "核心名直取系统、按原名切栈");
    CHECK(s2a_gles_entry("glBindBufferARB") == &A_core && last_wrap && !strcmp(last_wrap, "glBindBuffer"), "ARB 后缀去后缀取核心，切栈桩按核心名");
    CHECK(s2a_gles_entry("glActiveTextureARB") == &A_core, "glActiveTextureARB → glActiveTexture");
    CHECK(s2a_gles_entry("glDrawArraysInstancedEXT") == &B_core, "EXT 后缀 → 核心");
    CHECK(s2a_gles_entry("glBufferStorageEXT") == &C_ext, "核心没有的扩展走系统 eglGetProcAddress");
    CHECK(s2a_gles_entry("glGetProgramivARB") == NULL, "语义不同的 ARB 名不按核心交（ARB_vertex_program）");
    CHECK(s2a_gles_entry("glClearDepth") == NULL, "桌面 GL 核心名系统没有：回空，留给差异层 / 找遍后的空实现");
    CHECK(s2a_gles_entry("glslcCompile") == NULL, "glslc* 不是 GL：回空，装载器接着找游戏模块");
    CHECK(s2a_gles_entry("nvnBootstrapLoader") == NULL, "非 gl/egl 名回空");
    CHECK(s2a_gles_entry("eglGetDisplay") == NULL, "EGL 层没链时 egl* 回空");

    void *s1 = s2a_gles_stub("glClearDepth"), *s2 = s2a_gles_stub("glClearDepth"), *s3 = s2a_gles_stub("glPolygonMode");
    CHECK(s1 && s1 == s2 && s3 && s3 != s1, "桌面核心名给空实现：同名同址、异名异址");
    CHECK(s2a_gles_stub("glslcCompile") == NULL && s2a_gles_stub("glFooNV") == NULL && s2a_gles_stub("vkCreateDevice") == NULL, "非核心名不给空实现");
    CHECK(((unsigned long (*)(void))s1)() == 0 && ((unsigned long (*)(void))s1)() == 0, "空实现回 0");
    CHECK(strstr(logbuf, "【红】") && strstr(logbuf, "glClearDepth") && !strstr(strstr(strstr(logbuf, "【红】") + 1, "glClearDepth") + 1, "【红】 游戏调了没实现的 GL 核心函数 glClearDepth"),
          "空实现第一次调用报红一次（两次调用只一行）");
    CHECK(strstr(logbuf, "[gles] lookup glBindBufferARB → 按核心名") && strstr(logbuf, "[gles] lookup glBufferStorageEXT → 系统扩展")
          && strstr(logbuf, "[gles] lookup glClearDepth → 没有（回空）"), "每个名字记 lookup 去处");
    { int n = 0; for (const char *p = logbuf; (p = strstr(p, "lookup glBindBuffer →")); p++) n++; s2a_gles_entry("glBindBuffer");
      int m = 0; for (const char *p = logbuf; (p = strstr(p, "lookup glBindBuffer →")); p++) m++; CHECK(n == 1 && m == 1, "同名 lookup 只记一次（%d→%d）", n, m); }
    if (fails) { printf("%s", logbuf); return 1; }
    printf("PASS t_gles_entry：20 项\n");
    return 0;
}
