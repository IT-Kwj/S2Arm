// 安卓进程的 stderr 接进 logcat。
//   安卓 App 进程（zygote 派生）的 fd 2 缺省是 /dev/null：本局会话日志（runtime/src/os.c s2a_android_session_log_start
//   把 host-*.log dup2 到 fd 2）接上之前，任何 fprintf(stderr) 都没人收。12-16 一局里「描述文件的直连编译器闭包不是本引擎的、
//   整份离线库作废」那行【红】就是这样丢的：logcat / host.log 都是 0 行，查了一下午才从 APK 里读出闭包对不上。
//   这里在库加载时把 fd 2 换成管道写端，抽水线程按行转 __android_log_write(…, "S2Arm", "stderr| …")，含【红】的行记 ERROR。
//   会话日志接上时 dup2(文件, 2) 顶掉写端 → 管道没有写端 → 抽水线程读到 EOF、补出半行后退出；此后 stderr 整份进 host.log
//   （诊断包、logpull.c 直取口都拿得到），不再双写 logcat：有的机型 logd 对应用日志限速，整局的 stderr 灌进去会把 LOG 行挤掉。
//   debug.s2a.stderr=<路径> 的落盘调试（bridge.cpp JNI_OnLoad）同理顶掉写端，照旧生效。
//   时机：constructor(102)，晚于 os.c logfd_init(100) 取 g_s2a_logfd = dup(2)（那份留着 /dev/null）——LOG 自己经
//   plat_android.c s2a_log_emit 进 logcat，若 g_s2a_logfd 也指到管道，每行 LOG 会在 logcat 里出两遍。
//   写端非阻塞：抽水线程卡住时宁可丢行，也不让写 stderr 的线程（含信号处理里的崩溃现场）卡死。
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#if defined(__ANDROID__) && !defined(S2A_UNIT_TEST)
#include <android/log.h>
#else
#define ANDROID_LOG_WARN 5
#define ANDROID_LOG_ERROR 6
#endif

#define S2A_STDERR_LINE 1000   // logcat 单条上限约 4 KB；超长行按满块分条出，不截断

#ifdef S2A_UNIT_TEST
int (*s2a_stderr_test_writer)(int priority, const char *tag, const char *text);
void (*s2a_stderr_test_pump_done)(void);
#endif

static void emit(char *line, size_t n) {
    line[n] = 0;
    char text[S2A_STDERR_LINE + 16];
    snprintf(text, sizeof text, "stderr| %s", line);
    int priority = strstr(line, "【红】") ? ANDROID_LOG_ERROR : ANDROID_LOG_WARN;
#ifdef S2A_UNIT_TEST
    if (s2a_stderr_test_writer) (void)s2a_stderr_test_writer(priority, "S2Arm", text);
#elif defined(__ANDROID__)
    (void)__android_log_write(priority, "S2Arm", text);
#else
    (void)priority;
#endif
}

static void *pump(void *arg) {
    int fd = (int)(intptr_t)arg;
    char buf[S2A_STDERR_LINE + 1];
    size_t n = 0;
    for (;;) {
        ssize_t r = read(fd, buf + n, S2A_STDERR_LINE - n);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        n += (size_t)r;
        size_t start = 0;
        for (size_t i = 0; i < n; i++)
            if (buf[i] == '\n') { emit(buf + start, i - start); start = i + 1; }
        if (start) { memmove(buf, buf + start, n - start); n -= start; }
        else if (n == S2A_STDERR_LINE) { emit(buf, n); n = 0; }
    }
    if (n) emit(buf, n);   // 写端全关前没换行的半行
    close(fd);
#ifdef S2A_UNIT_TEST
    if (s2a_stderr_test_pump_done) s2a_stderr_test_pump_done();
#endif
    return NULL;
}

// 把 target_fd 换成管道写端，起抽水线程。成功返回 0，失败返回 errno（target_fd 不动）。
int s2a_stderr_logcat_install(int target_fd) {
    int p[2];
    if (pipe(p)) return errno;
    int err = 0;
    if (fcntl(p[0], F_SETFD, FD_CLOEXEC) < 0 || fcntl(p[1], F_SETFD, FD_CLOEXEC) < 0 ||
        fcntl(p[1], F_SETFL, O_NONBLOCK) < 0) err = errno;
    pthread_attr_t attr;
    pthread_t thread;
    if (!err && (err = pthread_attr_init(&attr)) == 0) {
        (void)pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
        err = pthread_create(&thread, &attr, pump, (void *)(intptr_t)p[0]);
        (void)pthread_attr_destroy(&attr);
    }
    if (err) { close(p[0]); close(p[1]); return err; }
    // 读端从这里起归抽水线程；dup2 失败只关写端，线程读到 EOF 自己关读端退出
    if (dup2(p[1], target_fd) < 0) err = errno;
    close(p[1]);
    return err;
}

#if defined(__ANDROID__) && !defined(S2A_UNIT_TEST)
__attribute__((constructor(102))) static void stderr_logcat_init(void) {
    int err = s2a_stderr_logcat_install(STDERR_FILENO);
    if (err)
        __android_log_print(ANDROID_LOG_ERROR, "S2Arm", "【红】stderr 接 logcat 失败（errno=%d）：会话日志接上前写 stderr 的行看不到", err);
    else   // 自检行本身走 stderr：logcat 里见到它，就说明这条路通
        fprintf(stderr, "[s2a] stderr 已接 logcat（pid=%d；本局会话日志接上后 stderr 改进 host.log）\n", (int)getpid());
}
#endif
