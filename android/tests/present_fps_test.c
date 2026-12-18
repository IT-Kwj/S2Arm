// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
//
// 上屏帧率行（android/native/present_fps.c）：三条呈现路径打出的行能被同一个判据（S2A_PRESENT_FPS_ERE）解析，期望值手算；
// 旧写法（「实际 x 帧/秒」「呈现 x 帧/s」、GPU 提频的帧间隔直方图行）不被认成帧率行；
// 上屏点接线（argv：rp_present.c direct_vk.c direct_wsi.inc AndroidGameRuntime.cs hle_nvn.c）：帧率行与浮层上屏计数在同一处记——
//   NVN 在 rp_present.c 的 g_n_shown++ 旁（12-18 真机：原先打在 hle_nvn.c 游戏交帧处，丢帧时与浮层计数不一致）；
//   Vulkan 直连的计数只在 count_present() 里递增、它打帧率行（12-18 真机：VI 上屏 vi_present 另有一处递增没接，Hades 一行都没有）；
//   通用 GPU 挂在 FramePresented 上、常量等于头文件；hle_nvn.c 不再打。
#include "present_fps.h"
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failed;
#define CHECK(x) do { checks++; if (!(x)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #x); failed++; } } while (0)
#define MS 1000000ull

static uint64_t fake_now;
static char lines[16][200];
static int nlines;
uint64_t s2a_present_fps_test_now(void) { return fake_now; }
void s2a_present_fps_test_log(const char *text) { if (nlines < 16) snprintf(lines[nlines++], sizeof lines[0], "%s", text); }

static regex_t re;
// 用判据解析一行：命中回 1，取出帧率与路径
static int parse(const char *line, char *fps, char *path) {
    regmatch_t m[5];
    if (regexec(&re, line, 5, m, 0)) return 0;
    snprintf(fps, 16, "%.*s", (int)(m[3].rm_eo - m[3].rm_so), line + m[3].rm_so);
    snprintf(path, 32, "%.*s", (int)(m[4].rm_eo - m[4].rm_so), line + m[4].rm_so);
    return 1;
}

static int count(const char *s, const char *needle) { int n = 0; for (const char *p = s; p && (p = strstr(p, needle)); p++) n++; return n; }

static char *slurp(const char *p) {
    FILE *f = fopen(p, "rb"); if (!f) return NULL;
    fseek(f, 0, SEEK_END); long n = ftell(f); fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1); size_t r = fread(b, 1, (size_t)n, f); b[r] = 0; fclose(f); return b;
}

int main(int argc, char **argv) {
    CHECK(regcomp(&re, S2A_PRESENT_FPS_ERE, REG_EXTENDED) == 0);
    const struct { int path; const char *want; } cases[] = {
        {S2A_PRESENT_NVN, "上屏帧率：5.0 秒 300 帧、60.0 帧/秒（NVN）"},
        {S2A_PRESENT_GENERIC, "上屏帧率：5.0 秒 300 帧、60.0 帧/秒（通用GPU）"},
        {S2A_PRESENT_DIRECT_VK, "上屏帧率：5.0 秒 300 帧、60.0 帧/秒（Vulkan直连）"},
    };
    const char *names[] = {"NVN", "通用GPU", "Vulkan直连"};
    for (int c = 0; c < 3; c++) {
        // 301 次上屏、间隔 16.666667 ms：第 300 个间隔时窗口满 5 秒（5.0000001 秒）→ 一行 300 帧、60.0 帧/秒
        s2a_present_fps_reset(); nlines = 0; fake_now = 1000 * MS;
        for (int k = 0; k <= 300; k++) { fake_now = 1000 * MS + (uint64_t)k * 16666667ull; s2a_present_fps_note(cases[c].path); }
        CHECK(nlines == 1);
        CHECK(nlines >= 1 && !strcmp(lines[0], cases[c].want));
        char fps[16] = "", path[32] = "";
        CHECK(nlines >= 1 && parse(lines[0], fps, path) && !strcmp(fps, "60.0") && !strcmp(path, names[c]));
        if (nlines >= 1) printf("%s\n", lines[0]);
    }
    // 卡顿进读数：起窗后 10 帧（到 166.7 ms），停 7 秒再来一帧 → 7.2 秒 11 帧、1.5 帧/秒（11 ÷ 7.1667）
    s2a_present_fps_reset(); nlines = 0;
    for (int k = 0; k <= 10; k++) { fake_now = (uint64_t)k * 16666667ull; s2a_present_fps_note(S2A_PRESENT_DIRECT_VK); }
    fake_now += 7000 * MS; s2a_present_fps_note(S2A_PRESENT_DIRECT_VK);
    CHECK(nlines == 1 && !strcmp(lines[0], "上屏帧率：7.2 秒 11 帧、1.5 帧/秒（Vulkan直连）"));
    // 前后台切换丢掉没满的窗口：100 帧后 reset，再 301 帧 → 只有一行、300 帧
    s2a_present_fps_reset(); nlines = 0;
    for (int k = 0; k < 100; k++) { fake_now = (uint64_t)k * 16666667ull; s2a_present_fps_note(S2A_PRESENT_NVN); }
    s2a_present_fps_reset();
    for (int k = 0; k <= 300; k++) { fake_now = 100000 * MS + (uint64_t)k * 16666667ull; s2a_present_fps_note(S2A_PRESENT_NVN); }
    CHECK(nlines == 1 && !strcmp(lines[0], "上屏帧率：5.0 秒 300 帧、60.0 帧/秒（NVN）"));
    // 旧写法不是帧率行
    const char *old[] = {
        "[s2a] nvk present: 分时（目标帧率）：第 1/1 段 1.0–6.0 秒（5.01 秒）：上屏 186 帧、实际 37.1 帧/秒、达标 62%",
        "[s2a] 拆线程 60 帧：呈现 60.02 帧/s；模拟线程 CPU 1.06 ms/帧",
        "[s2a] [s2a-gpu-turbo] 帧间隔 5.1 s：≤17:5 ≤25:10 | p50 ≤25 p99 ≤51 ms",
    };
    for (int i = 0; i < 3; i++) { char f[16], p[32]; CHECK(!parse(old[i], f, p)); }
    // 上屏点接线：帧率行与浮层上屏计数同一处记；路径号与头文件一致
    if (argc == 6) {
        char *rp = slurp(argv[1]), *vk = slurp(argv[2]), *wsi = slurp(argv[3]), *cs = slurp(argv[4]), *hle = slurp(argv[5]);
        CHECK(rp && vk && wsi && cs && hle);
        if (rp && vk && wsi && cs && hle) {
            char want[64];
            snprintf(want, sizeof want, "#define S2A_PRESENT_NVN %d", S2A_PRESENT_NVN); CHECK(strstr(rp, want));
            const char *note = strstr(rp, "s2a_present_fps_note(S2A_PRESENT_NVN);"), *shown = strstr(rp, "g_n_shown++");
            CHECK(count(rp, "g_n_shown++") == 1 && count(rp, "s2a_present_fps_note(S2A_PRESENT_NVN)") == 1);
            CHECK(note && shown && shown > note && shown - note < 200);   // 紧挨着计数递增
            CHECK(!strstr(hle, "s2a_present_fps_note"));
            CHECK(count(vk, "atomic_fetch_add(&presents") + count(wsi, "atomic_fetch_add(&presents") + count(wsi, "presents++") == 1);
            const char *fn = strstr(vk, "static void count_present(void)"), *inc = strstr(vk, "atomic_fetch_add(&presents"),
                       *vnote = strstr(vk, "s2a_present_fps_note(S2A_PRESENT_DIRECT_VK)");
            CHECK(fn && inc && vnote && inc > fn && vnote > inc && vnote - fn < 200 && count(vk, "s2a_present_fps_note(S2A_PRESENT_DIRECT_VK)") == 1);
            CHECK(strstr(wsi, "count_present();") && strstr(vk, "count_present(); }"));
            snprintf(want, sizeof want, "PresentFpsGeneric = %d;", S2A_PRESENT_GENERIC);
            CHECK(strstr(cs, want) && strstr(cs, "s2a_present_fps_note(PresentFpsGeneric)"));
        }
        free(rp); free(vk); free(wsi); free(cs); free(hle);
    } else {
        fprintf(stderr, "FAIL 要五个源文件参数（rp_present.c direct_vk.c direct_wsi.inc AndroidGameRuntime.cs hle_nvn.c）\n"); failed++;
    }
    regfree(&re);
    printf("present_fps：%d 项，%s\n", checks, failed ? "有红" : "全过");
    return failed ? 1 : 0;
}
