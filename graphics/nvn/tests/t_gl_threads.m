// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 多线程进 GL（D-9ETK 收局 abort）：上下文按线程各绑各的，命令缓冲与编码器全进程一份。原先没有锁：一条线程在 gl_commit 收完编码器、
//   另一条随即在同一命令缓冲上开新编码器，前者 encodeSignalEvent 撞「with uncommitted encoder」断言中止（玩家 iPhone 现场）。期望手写、不跑实现推：
//   ① 两条线程各绑自己的上下文 + 离屏表面，各 3000 次「清除 + glFlush」：进程不中止、两边都做完
//   ② 一条线程 glClientWaitSync 等别的队列的事件（超时 2 秒）时，另一条线程照常进 GL 做 20 次清除 + 提交、再触发事件：等的一方回 CONDITION_SATISFIED（0x911C）、
//      另一方 1 秒内做完（等的时候没放锁 = 另一方堵到超时、等的一方回 TIMEOUT_EXPIRED 0x911B；「1 秒内」是墙钟，只在计时档判）
//   ③ 入口返回后本线程锁层数回 0（作用域放锁没漏）
//   反证：去掉 CTX 宏里的 GL_LOCK，① 撞 Metal 断言中止；去掉 glClientWaitSync 里的 GL_UNLOCK_SCOPE，② 回 0x911B。真 EGL / GL / Metal，无替身
#include "../gfx/gl/gl_int.h"
#include "../graphics_session.h"
#include <pthread.h>
static _Atomic int checks, failures;
static int timing_on(void) { const char *e = getenv("S2A_TEST_TIMING"); return e && *e == '1'; }   // 墙钟上沿只在计时档判（S2A_TEST_TIMING=1，runtime/tests/mk/nvn_timing.mk 组；主组只判事件 / 计数）
#define CHECK(c) do { checks++; if (!(c)) { failures++; fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #c); } } while (0)
static void *(*gpa)(const char *);
static EGLDisplay g_d; static EGLConfig g_cfg; static EGLContext g_c0;
static EGLContext (*mkctx)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
static EGLSurface (*mkpb)(EGLDisplay, EGLConfig, const EGLint *);
static EGLBoolean (*cur)(EGLDisplay, EGLSurface, EGLSurface, EGLContext);
static void (*clearc)(GLfloat, GLfloat, GLfloat, GLfloat); static void (*clear)(GLbitfield); static void (*flush)(void);
static GLenum (*cwait)(GLsync, GLbitfield, GLuint64);
static int bind_own(void) {
    EGLint size[] = {0x3057, 64, 0x3056, 64, 0x3038};
    EGLContext c = mkctx(g_d, g_cfg, g_c0, NULL); EGLSurface s = mkpb(g_d, g_cfg, size);
    return c && s && cur(g_d, s, s, c);
}
static _Atomic int done_n[2];
static void *spam(void *arg) { @autoreleasepool {
    int k = (int)(intptr_t)arg; if (!bind_own()) { CHECK(!"bind_own"); return NULL; }
    for (int i = 0; i < 3000; i++) { @autoreleasepool { clearc(k, 1 - k, 0, 1); clear(0x4000); flush(); } done_n[k]++; }
    return NULL;
}}
static id<MTLSharedEvent> g_ev; static GLsync g_sync; static _Atomic GLenum g_wait_ret; static _Atomic int g_waiting; static double g_other_s;
static void *waiter(void *arg) { @autoreleasepool {
    (void)arg; if (!bind_own()) { CHECK(!"bind_own"); return NULL; }
    g_waiting = 1; g_wait_ret = cwait(g_sync, 0, 2000000000ull);
    return NULL;
}}
static void *other(void *arg) { @autoreleasepool {
    (void)arg; if (!bind_own()) { CHECK(!"bind_own"); return NULL; }
    while (!g_waiting) usleep(1000); usleep(50000);   // 等的一方已经进 glClientWaitSync
    double t0 = CFAbsoluteTimeGetCurrent();
    for (int i = 0; i < 20; i++) { @autoreleasepool { clearc(0, 0, 1, 1); clear(0x4000); flush(); } }
    g_other_s = CFAbsoluteTimeGetCurrent() - t0;
    g_ev.signaledValue = 1;
    return NULL;
}}
int main(void) { @autoreleasepool {
    gpa = gl_entry("eglGetProcAddress"); CHECK(gpa); if (!gpa) return 1;
    EGLDisplay (*getdisp)(void *) = gpa("eglGetDisplay"); EGLBoolean (*init)(EGLDisplay, EGLint *, EGLint *) = gpa("eglInitialize");
    EGLBoolean (*bind)(EGLenum) = gpa("eglBindAPI"); EGLBoolean (*cfgs)(EGLDisplay, EGLConfig *, EGLint, EGLint *) = gpa("eglGetConfigs");
    mkctx = gpa("eglCreateContext"); mkpb = gpa("eglCreatePbufferSurface"); cur = gpa("eglMakeCurrent");
    clearc = gpa("glClearColor"); clear = gpa("glClear"); flush = gpa("glFlush"); cwait = gpa("glClientWaitSync");
    CHECK(s2a_graphics_native_begin_session() == 0);
    g_d = getdisp(NULL); EGLint ma = 0, mi = 0; CHECK(init(g_d, &ma, &mi)); CHECK(bind(0x30A0));
    EGLint n = 0; CHECK(cfgs(g_d, &g_cfg, 1, &n) && n == 1);
    g_c0 = mkctx(g_d, g_cfg, NULL, NULL); CHECK(g_c0);
    CHECK(bind_own());
    clearc(0, 0, 0, 1); clear(0x4000); flush();
    CHECK(gl_lock_depth() == 0);   // ③
    pthread_t t[2];
    for (int k = 0; k < 2; k++) pthread_create(&t[k], NULL, spam, (void *)(intptr_t)k);
    for (int k = 0; k < 2; k++) pthread_join(t[k], NULL);
    fprintf(stderr, "[gl-threads] ① 两条线程各做完 %d / %d 次清除 + 提交\n", done_n[0], done_n[1]);
    CHECK(done_n[0] == 3000 && done_n[1] == 3000);
    g_ev = [MTLCreateSystemDefaultDevice() newSharedEvent]; g_ev.signaledValue = 0;
    g_sync = (GLsync)(uintptr_t)gl_sync_from_event((__bridge void *)g_ev, 1); CHECK(g_sync);
    pthread_t w, o; pthread_create(&w, NULL, waiter, NULL); pthread_create(&o, NULL, other, NULL);
    pthread_join(o, NULL); pthread_join(w, NULL);
    fprintf(stderr, "[gl-threads] ② 等的一方回 %#x（期望 0x911c）、另一方 20 次用 %.3f 秒（期望 < 1）\n", (unsigned)g_wait_ret, g_other_s);
    CHECK(g_wait_ret == 0x911C); CHECK(!timing_on() || g_other_s < 1.0);
    CHECK(gl_lock_depth() == 0);   // ③
    fprintf(stderr, "[gl-threads] %d checks, %d failures\n", (int)checks, (int)failures);
    return failures ? 1 : 0;
}}
