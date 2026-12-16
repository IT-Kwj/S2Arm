// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 独立夹具崩溃打栈：编进测试程序即生效（构造函数装处理，不用改 main）。SIGSEGV / SIGBUS / SIGILL / SIGFPE / SIGABRT 时往 stderr 写
//   「【崩溃栈】信号 N（名字）出错地址 0x…」+ 每帧一行「【崩溃栈】 <模块>(+偏移)[地址]」（backtrace_symbols_fd，不 malloc），再按缺省处理重发信号
//   （退出码、core 与原来一样，夹具判红照旧），中间 fork 一个 addr2line 把本程序里的帧翻成「函数 at 文件:行」（同样带前缀；机上没有 addr2line 就只有地址）。
// 起因：12-16 android-vk 模拟档 no_bc 里 libpack-vsdepth 一局「Segmentation fault (core dumped)」，日志只有这一行，CI 机上没有 core、没有栈，
//   三轮 / 十一轮复跑都没再现，定不到函数。只在测试程序里装：不经 LD_PRELOAD 全局注入（带消毒器的夹具要求消毒器运行时排第一）。
//   已有处理（测试自己装的 SIGSEGV 处理、消毒器）不覆盖。
#define _GNU_SOURCE
#include <execinfo.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

extern char __executable_start;   // GNU ld 给的本程序装载基址（PIE 下即运行时基址），帧地址减它就是 addr2line 要的偏移
static char crash_exe[4096];

static void crash_put(const char *s) {
    for (size_t n = strlen(s); n;) {
        const ssize_t w = write(2, s, n);
        if (w <= 0) return;
        s += w;
        n -= (size_t)w;
    }
}

static void crash_hex(char *out, unsigned long v) {   // 不用 snprintf：信号处理里只用可重入的
    static const char digits[] = "0123456789abcdef";
    char tmp[2 * sizeof v + 1];
    int n = 0;
    do { tmp[n++] = digits[v & 15]; v >>= 4; } while (v);
    *out++ = '0'; *out++ = 'x';
    while (n) *out++ = tmp[--n];
    *out = 0;
}

static void crash_handler(int sig, siginfo_t *info, void *ctx) {
    (void)ctx;
    char num[4] = { (char)('0' + sig / 10), (char)('0' + sig % 10), 0, 0 };
    char addr[2 + 2 * sizeof(unsigned long) + 1];
    crash_hex(addr, (unsigned long)(info ? info->si_addr : 0));
    crash_put("\n【崩溃栈】信号 ");
    crash_put(num[0] == '0' ? num + 1 : num);
    crash_put("（");
    crash_put(sig == SIGSEGV ? "SIGSEGV" : sig == SIGBUS ? "SIGBUS" : sig == SIGILL ? "SIGILL" : sig == SIGFPE ? "SIGFPE" : "SIGABRT");
    crash_put("）出错地址 ");
    crash_put(addr);
    crash_put("\n");
    void *frames[64];
    const int n = backtrace(frames, 64);
    char line[] = "【崩溃栈】 ";
    for (int i = 0; i < n; ++i) {   // 一帧一行，前缀让脚本好挑；backtrace_symbols_fd 自己写换行
        crash_put(line);
        backtrace_symbols_fd(frames + i, 1, 2);
    }
    if (crash_exe[0] && n > 0) {   // 符号化：fork + execve 是信号处理里允许的；子进程只用栈上缓冲
        static char offs[64][2 + 2 * sizeof(unsigned long) + 1];
        char *argv[8 + 64];
        int a = 0;
        argv[a++] = "addr2line"; argv[a++] = "-f"; argv[a++] = "-C"; argv[a++] = "-i"; argv[a++] = "-p";
        argv[a++] = "-e"; argv[a++] = crash_exe;
        for (int i = 0; i < n; ++i) {
            crash_hex(offs[i], (unsigned long)((char *)frames[i] - &__executable_start));
            argv[a++] = offs[i];
        }
        argv[a] = NULL;
        crash_put("【崩溃栈】本程序帧（偏移顺序同上；不在本程序里的帧显示 ??）：\n");
        const pid_t pid = fork();
        if (pid == 0) {
            dup2(2, 1);
            char *envp[] = { NULL };
            execve("/usr/bin/addr2line", argv, envp);
            execve("/bin/addr2line", argv, envp);
            _exit(127);
        }
        if (pid > 0) { int st; waitpid(pid, &st, 0); }
    }
    signal(sig, SIG_DFL);
    raise(sig);
}

__attribute__((constructor)) static void crash_trace_install(void) {
    void *warm[1];
    backtrace(warm, 1);   // 先走一遍：第一次调用会加载 libgcc 的展开器（会 malloc），不能留到信号处理里
    const ssize_t len = readlink("/proc/self/exe", crash_exe, sizeof crash_exe - 1);
    crash_exe[len > 0 ? len : 0] = 0;
    static const int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
    for (size_t i = 0; i < sizeof sigs / sizeof *sigs; ++i) {
        struct sigaction old;
        if (sigaction(sigs[i], NULL, &old) || old.sa_handler != SIG_DFL) continue;   // 别人装过（消毒器 / 测试自己）就不动
        struct sigaction act;
        memset(&act, 0, sizeof act);
        act.sa_sigaction = crash_handler;
        act.sa_flags = SA_SIGINFO | SA_RESETHAND;
        sigemptyset(&act.sa_mask);
        sigaction(sigs[i], &act, NULL);
    }
}
