// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
//
// 上屏帧率行（见 present_fps.h）。窗口由上屏驱动：窗口内第一帧起算，满 5 秒的那一帧收口出一行并起下一窗；
// 卡住不出帧时不出行，等下一帧收口时这一窗照实记长时间、少帧数（卡顿进读数，不被丢掉）。每条路径各一窗，混用看得出来。
#include "present_fps.h"
#include <pthread.h>
#include <stdio.h>
#include <time.h>
#ifdef __ANDROID__
#include <android/log.h>
#endif

#ifdef S2A_PRESENT_FPS_TEST
extern uint64_t s2a_present_fps_test_now(void);
extern void s2a_present_fps_test_log(const char *text);
static uint64_t now_ns(void) { return s2a_present_fps_test_now(); }
static void fps_log(const char *text) { s2a_present_fps_test_log(text); }
#else
static uint64_t now_ns(void) {
    struct timespec t;
    return clock_gettime(CLOCK_MONOTONIC, &t) ? 0 : (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}
void s2a_log_text(const char *line) __attribute__((weak));   // runtime/src/logcap.c（宿主日志）
static void fps_log(const char *text) {
#ifdef __ANDROID__
    __android_log_print(ANDROID_LOG_INFO, "S2Arm", "%s", text);
#endif
    if (s2a_log_text) s2a_log_text(text);
}
#endif

static const char *path_name(int path) {
    return path == S2A_PRESENT_NVN ? "NVN" : path == S2A_PRESENT_GENERIC ? "通用GPU" : path == S2A_PRESENT_DIRECT_VK ? "Vulkan直连" : "未知路径";
}

int s2a_present_fps_format(char *out, size_t n, uint64_t span_ns, uint64_t frames, int path) {
    const double sec = (double)span_ns / 1e9;
    return snprintf(out, n, "上屏帧率：%.1f 秒 %llu 帧、%.1f 帧/秒（%s）", sec, (unsigned long long)frames,
                    sec > 0 ? (double)frames / sec : 0.0, path_name(path));
}

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static struct { uint64_t start_ns, frames; int open; } win[4];   // 下标 = 路径；open = 已起窗（不拿 start_ns 为 0 当没起窗：时钟可以正好是 0）

void s2a_present_fps_note(int path) {
    if (path < 1 || path > 3) path = 0;
    const uint64_t now = now_ns();
    char line[160]; line[0] = 0;
    pthread_mutex_lock(&mu);
    if (!win[path].open) {
        win[path].open = 1; win[path].start_ns = now; win[path].frames = 0;
    } else {
        win[path].frames++;
        if (now - win[path].start_ns >= S2A_PRESENT_FPS_WINDOW_NS) {
            s2a_present_fps_format(line, sizeof line, now - win[path].start_ns, win[path].frames, path);
            win[path].start_ns = now; win[path].frames = 0;
        }
    }
    pthread_mutex_unlock(&mu);
    if (line[0]) fps_log(line);
}

void s2a_present_fps_reset(void) {
    pthread_mutex_lock(&mu);
    for (int i = 0; i < 4; i++) { win[i].open = 0; win[i].start_ns = win[i].frames = 0; }
    pthread_mutex_unlock(&mu);
}
