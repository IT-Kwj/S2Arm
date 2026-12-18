// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// s2a_test_log.h：测试宿主一行日志一次写出。
//   ① 两线程写同一条管道：一边 20000 行 1088 字节的长行（走 s2a_test_logf），一边 20000 行短行（直接 write），
//      逐行核：长行、短行各 20000 行完整（行首对、长度对），没有一行被劈开。
//   ② 4095 字节（含换行）的行原样写出；4096 字节的截断成「…截断」结尾、不超过 4095 字节、前缀照留。
//   ③ 中文填满超长：截断落在 UTF-8 字边界（截断前的字节数是 3 的整数倍）。
// 负对照（-DS2A_TEST_LOG_NEG）：长行改回 fprintf(stderr)，① 必红（12-18 实测 Linux glibc 20000 行劈开 4498、macOS 5738）。
#include "s2a_test_log.h"
#include <pthread.h>
#include <stdlib.h>

static int fails;
static void ck(const char *what, long long got, long long want) {
    if (got != want) { fails++; printf("FAIL %s：得 %lld，期望 %lld\n", what, got, want); }
}

enum { N = 20000, LONG_BODY = 1081 };   // "[mem] " 6 + 1081 + 换行 1 = 1088 字节
static char g_body[LONG_BODY + 1];
static int g_pipe[2];
static char *g_out; static size_t g_len, g_cap;

static void *reader(void *u) {
    (void)u; char b[65536];
    for (;;) {
        ssize_t r = read(g_pipe[0], b, sizeof b);
        if (r <= 0) break;
        if (g_len + (size_t)r > g_cap) { g_cap = (g_len + (size_t)r) * 2; g_out = realloc(g_out, g_cap); }
        memcpy(g_out + g_len, b, (size_t)r); g_len += (size_t)r;
    }
    return NULL;
}
static void *long_writer(void *u) {
    (void)u;
    for (int i = 0; i < N; i++) {
#ifdef S2A_TEST_LOG_NEG
        fprintf(stderr, "[%s] %s\n", "mem", g_body);
#else
        s2a_test_logf("[%s] %s\n", "mem", g_body);
#endif
    }
    return NULL;
}
static void *short_writer(void *u) {
    (void)u;
    for (int i = 0; i < N; i++) { if (write(2, "device: llvmpipe\n", 17) != 17) {} }
    return NULL;
}

// 把 fn 写到 stderr 的东西收进 g_out（stderr 临时接到管道上）
static void capture(void (*fn)(void)) {
    g_len = 0;
    if (pipe(g_pipe)) { perror("pipe"); exit(2); }
    int saved = dup(2); dup2(g_pipe[1], 2); close(g_pipe[1]);
    pthread_t rd; pthread_create(&rd, NULL, reader, NULL);
    fn();
    dup2(saved, 2); close(saved);   // 写端最后一个引用关掉，reader 读到 EOF
    pthread_join(rd, NULL); close(g_pipe[0]);
}

static void race(void) {
    pthread_t a, b;
    pthread_create(&a, NULL, long_writer, NULL); pthread_create(&b, NULL, short_writer, NULL);
    pthread_join(a, NULL); pthread_join(b, NULL);
}

static char g_msg[8192];
static void one_line(void) { s2a_test_logf("[mem] %s\n", g_msg); }

int main(void) {
    memset(g_body, 'x', LONG_BODY); g_body[LONG_BODY] = 0;

    // ① 竞态
    capture(race);
    long long longs = 0, shorts = 0, broken = 0;
    for (size_t i = 0; i < g_len;) {
        char *nl = memchr(g_out + i, '\n', g_len - i); if (!nl) { broken++; break; }
        size_t len = (size_t)(nl - (g_out + i)) + 1;
        if (len == 1088 && !memcmp(g_out + i, "[mem] ", 6) && !memcmp(g_out + i + 6, g_body, LONG_BODY)) longs++;
        else if (len == 17 && !memcmp(g_out + i, "device: llvmpipe\n", 17)) shorts++;
        else broken++;
        i += len;
    }
    ck("① 长行完整", longs, N);
    ck("① 短行完整", shorts, N);
    ck("① 被劈开的行", broken, 0);

    // ② 边界：4095 字节（含换行）原样；4096 字节截断
    memset(g_msg, 'y', 4095 - 7); g_msg[4095 - 7] = 0;   // "[mem] " 6 + 4088 + 换行 1 = 4095
    capture(one_line);
    ck("② 4095 字节原样写出：长度", (long long)g_len, 4095);
    ck("② 4095 字节原样写出：结尾是 y 加换行", g_len >= 2 && g_out[g_len - 2] == 'y' && g_out[g_len - 1] == '\n', 1);
    memset(g_msg, 'y', 4096 - 7); g_msg[4096 - 7] = 0;   // 4096 字节
    capture(one_line);
    static const char tail[] = "…截断\n";
    ck("② 4096 字节截断：不超过 4095", g_len <= 4095, 1);
    ck("② 4096 字节截断：「…截断」结尾", g_len >= sizeof tail - 1 && !memcmp(g_out + g_len - (sizeof tail - 1), tail, sizeof tail - 1), 1);
    ck("② 4096 字节截断：前缀照留", g_len >= 6 && !memcmp(g_out, "[mem] ", 6), 1);

    // ③ 中文填满：截断在字边界
    size_t at = 0; while (at + 3 < sizeof g_msg) { memcpy(g_msg + at, "汉", 3); at += 3; } g_msg[at] = 0;
    capture(one_line);
    size_t body = g_len - 6 - (sizeof tail - 1);
    ck("③ 中文截断：不超过 4095", g_len <= 4095, 1);
    ck("③ 中文截断：截断前是整字（字节数 %3）", (long long)(body % 3), 0);
    ck("③ 中文截断：最后一个整字是「汉」", body >= 3 && !memcmp(g_out + 6 + body - 3, "汉", 3), 1);

    free(g_out);
    printf("s2a_test_log: %s\n", fails ? "FAIL" : "all checks passed");
    return fails ? 1 : 0;
}
