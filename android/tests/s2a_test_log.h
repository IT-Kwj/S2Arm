// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 测试宿主的日志一行：拼好后用一次 write(2) 写到 stderr。
//   为什么不用 fprintf(stderr)：stderr 无缓冲，glibc 把超过 1024 字节的一行分几次 write 写出；夹具把 stdout / stderr
//   合进同一条管道（2>&1 | tee），别的线程同时写的行会插进这一行中间，按行首判的读数（如 ^device:）就被劈开。
//   12-18 main android-vk 模拟档 desw-batch 红就是这样：1087 字节的 memacct tick 行在第 1024 字节处被 device 行劈开。
//   管道对不超过 PIPE_BUF（4096 字节）的单次写保证不被打断，所以一行限在 4096 字节内：
//   超长的截断在 UTF-8 字边界，行尾标「…截断」，前缀（类别）照留，按行首判的读数不受影响。
#pragma once
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

enum { S2A_TEST_LOG_LINE_MAX = 4096 };   // 含换行；等于 Linux 的 PIPE_BUF

static inline void s2a_test_logf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static inline void s2a_test_logf(const char *fmt, ...) {
    char b[S2A_TEST_LOG_LINE_MAX];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if ((size_t)n >= sizeof b) {   // 超长：在 UTF-8 字边界截断，留出「…截断\n」的位置
        static const char tail[] = "…截断\n";
        size_t cut = sizeof b - sizeof tail;   // tail 连 NUL，写出时不含 NUL：整行正好 sizeof b - 1 字节以内
        while (cut > 0 && ((unsigned char)b[cut] & 0xC0) == 0x80) cut--;
        memcpy(b + cut, tail, sizeof tail);
        n = (int)(cut + sizeof tail - 1);
    }
    for (size_t off = 0; off < (size_t)n;) {   // 管道上 ≤ PIPE_BUF 的写一次写完；写文件 / 终端被打断时补写余下的
        ssize_t w = write(2, b + off, (size_t)n - off);
        if (w <= 0) break;
        off += (size_t)w;
    }
}
