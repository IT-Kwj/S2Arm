// android/native/stderr_logcat.c 单测：把真 fd 2 接到管道，故意 fprintf(stderr) 几行，核 logcat 写入口收到的原文与优先级；
// 再 dup2 一个文件顶掉 fd 2（同会话日志接上），核抽水线程补出半行后退出、此后的 stderr 不再进 logcat。
#include "../../../native/stderr_logcat.c"
#include <stdatomic.h>
#include <stdlib.h>
#include <time.h>

static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static int prios[64]; static char texts[64][S2A_STDERR_LINE + 32]; static int count;
static atomic_int done;
static int fails, checks;

static int writer(int priority, const char *tag, const char *text) {
    pthread_mutex_lock(&mu);
    if (count < 64 && !strcmp(tag, "S2Arm")) { prios[count] = priority; snprintf(texts[count], sizeof texts[count], "%s", text); count++; }
    pthread_mutex_unlock(&mu);
    return 0;
}
static void on_done(void) { atomic_store(&done, 1); }
static void sleep_ms(int ms) { struct timespec t = {0, ms * 1000000L}; nanosleep(&t, NULL); }
static int wait_count(int want) {
    for (int i = 0; i < 500; i++) { pthread_mutex_lock(&mu); int c = count; pthread_mutex_unlock(&mu); if (c >= want) return 1; sleep_ms(10); }
    return 0;
}
static void check(int ok, const char *what, int idx, int want_prio, const char *want_text) {
    checks++;
    if (ok && idx >= 0) ok = idx < count && prios[idx] == want_prio && !strcmp(texts[idx], want_text);
    if (ok) { printf("ok %s\n", what); return; }
    fails++;
    printf("【红】%s：期望 第 %d 条 prio=%d「%s」，读到 %s prio=%d「%s」（共 %d 条）\n", what, idx, want_prio, want_text ? want_text : "",
           idx >= 0 && idx < count ? "" : "无此条", idx >= 0 && idx < count ? prios[idx] : -1, idx >= 0 && idx < count ? texts[idx] : "", count);
}

int main(void) {
    s2a_stderr_test_writer = writer; s2a_stderr_test_pump_done = on_done;
    setvbuf(stdout, NULL, _IONBF, 0);
    int saved = dup(STDERR_FILENO);
    char tmpl[] = "/tmp/s2a_stderr_logcat_XXXXXX"; int file = mkstemp(tmpl); unlink(tmpl);
    if (saved < 0 || file < 0) { printf("【红】夹具：dup/mkstemp 失败\n"); return 1; }
    int err = s2a_stderr_logcat_install(STDERR_FILENO);
    check(err == 0, "install 返回 0", -1, 0, NULL);
    fprintf(stderr, "[s2a] 【红】graphics descriptor closure A is not this engine's compiler (B)\n");
    check(wait_count(1), "故意 fprintf(stderr) 的【红】行进 logcat", 0, ANDROID_LOG_ERROR,
          "stderr| [s2a] 【红】graphics descriptor closure A is not this engine's compiler (B)");
    fprintf(stderr, "普通行一\n普通行二\n");
    check(wait_count(3), "一次写两行拆成两条（第一条）", 1, ANDROID_LOG_WARN, "stderr| 普通行一");
    check(1, "一次写两行拆成两条（第二条）", 2, ANDROID_LOG_WARN, "stderr| 普通行二");
    fputs("跨两次", stderr); sleep_ms(50); fputs("写的一行\n", stderr);
    check(wait_count(4), "跨两次 write 的行拼成一条", 3, ANDROID_LOG_WARN, "stderr| 跨两次写的一行");
    char big[2501]; memset(big, 'x', 2500); big[2500] = 0;
    fputs(big, stderr); fputc('\n', stderr);
    char k1000[S2A_STDERR_LINE + 16], k500[600];
    snprintf(k1000, sizeof k1000, "stderr| %.*s", S2A_STDERR_LINE, big); snprintf(k500, sizeof k500, "stderr| %.*s", 500, big);
    check(wait_count(7), "超长行按 1000 字节分条（第一块）", 4, ANDROID_LOG_WARN, k1000);
    check(1, "超长行第二块", 5, ANDROID_LOG_WARN, k1000);
    check(1, "超长行第三块（余 500）", 6, ANDROID_LOG_WARN, k500);
    fputs("没换行的半行", stderr);
    sleep_ms(50);
    // 会话日志接上：文件顶掉 fd 2 → 管道没有写端 → 抽水线程补出半行后退出
    dup2(file, STDERR_FILENO);
    check(wait_count(8), "顶掉写端时补出没换行的半行", 7, ANDROID_LOG_WARN, "stderr| 没换行的半行");
    for (int i = 0; i < 500 && !atomic_load(&done); i++) sleep_ms(10);
    check(atomic_load(&done), "顶掉写端后抽水线程退出", -1, 0, NULL);
    fprintf(stderr, "接上会话日志之后的行\n");
    sleep_ms(100);
    check(count == 8, "接上会话日志之后的 stderr 不再进 logcat", -1, 0, NULL);
    char got[128] = {0}; lseek(file, 0, SEEK_SET); ssize_t r = read(file, got, sizeof got - 1);
    check(r > 0 && !strcmp(got, "接上会话日志之后的行\n"), "接上会话日志之后的 stderr 进文件", -1, 0, NULL);
    dup2(saved, STDERR_FILENO);
    if (fails) { printf("FAIL %d/%d\n", fails, checks); return 1; }
    printf("PASS %d 项\n", checks);
    return 0;
}
