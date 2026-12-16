// 取视图窗口不拿锁（rp_res.c rp_view_pin_begin / end，开关 nvk_pin_lockfree）：
//   线程 A（像回放线程）：开窗口 → 再嵌套开一层 → 取登记视图 → 收内层 → 隔一会儿再读这些视图 → 收外层；
//   线程 B（像游戏线程）：不停注销 / 重登记同一批贴图号，让登记视图被放（窗口开着就挂待放，没开就当场放）。
//   提前放（窗口没收完视图就被放了）由 ASan（释放后读）/ TSan（释放与读之间没有先后）抓；
//   漏放：两线程停下后再走一个空窗口，待放链必须是空的（rp_view_pin_pending）。
// 编译与链接同 t_nvn_replay（重命名它的 main 与开关替身后 include）。
#define main replay_main
#define nvn_plat_flag base_plat_flag
#include "t_nvn_replay.c"
#undef main
#undef nvn_plat_flag
#include <pthread.h>
#include <stdatomic.h>
static int g_lf;
int nvn_plat_flag(const char *n, int d) { return !strcmp(n, "nvk_pin_lockfree") ? g_lf : !strcmp(n, "nvk_view_memo") ? 1 : base_plat_flag(n, d); }
int rp_view_pin_pending(void);
enum { NT = 8, ID0 = 40 };
static tex_t TXP[NT];
static atomic_int g_stop; static atomic_long g_windows, g_views, g_churn;
static void *thread_a(void *u) {
    (void)u; uint32_t s = 4242;
    while (!atomic_load(&g_stop)) {
        nvn_gpu_view got[NT]; int n = 0;
        rp_view_pin_begin(); rp_view_pin_begin();
        for (int k = 0; k < NT; k++) { s ^= s << 13; s ^= s >> 17; s ^= s << 5; if (s & 1) continue;
            nvn_gpu_view v = rp_view_by_id_decl(ID0 + k, 0, 0, 0, &g_fake_cmd, NULL); if (v) got[n++] = v; }
        rp_view_pin_end();   // 内层收：外层还开着，什么都不能放
        for (volatile int spin = 0; spin < 200; spin++) {}
        long sum = 0; for (int i = 0; i < n; i++) sum += got[i]->rid + got[i]->tag;   // 读视图内存：被提前放了 = 释放后读
        rp_view_pin_end();
        atomic_fetch_add(&g_views, n + (sum == -1)); atomic_fetch_add(&g_windows, 1);
    }
    return NULL;
}
static void *thread_b(void *u) {
    (void)u; uint32_t s = 99;
    while (!atomic_load(&g_stop)) {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        const int k = (int)(s % NT);
        nvn_be_unreg_tex_range(ID0 + k, 1); nvn_be_reg_tex(ID0 + k, &TXP[k], NULL);
        atomic_fetch_add(&g_churn, 1);
    }
    return NULL;
}
int main(void) {
    int fails = 0;
    for (int pass = 0; pass < 2; pass++) {
        pass_fresh(); g_buf_cpu_auto = 1; g_lf = pass; atomic_store(&g_stop, 0); atomic_store(&g_windows, 0); atomic_store(&g_views, 0); atomic_store(&g_churn, 0);
        for (int k = 0; k < NT; k++) { TXP[k] = mk_tex((uint64_t)(900 + k), 0x200000 + 0x4000 * k, NVN_FORMAT_RGBA8, 16, 16, 1, 0); nvn_be_reg_tex(ID0 + k, &TXP[k], NULL); }
        nvn_be_sub_begin();
        pthread_t a, b; pthread_create(&a, NULL, thread_a, NULL); pthread_create(&b, NULL, thread_b, NULL);
        // 跑到交错够了才停（12-16）：原先固定 1.2 秒，ASan 档在有负载的门禁机上取视图线程 1.2 秒只拿到 736 次（< 1000）判「交错太少」，
        //   是拿墙钟判机器快慢。改为至少 1.2 秒、且两边都到 1000 次才停；60 秒还不够才是真饿死（下面照判红）
        struct timespec t0, now, d = {0, 50000000}; clock_gettime(CLOCK_MONOTONIC, &t0);
        for (;;) { nanosleep(&d, NULL); clock_gettime(CLOCK_MONOTONIC, &now);
            const double el = (double)(now.tv_sec - t0.tv_sec) + (now.tv_nsec - t0.tv_nsec) / 1e9;
            if (el >= 60.0 || (el >= 1.2 && atomic_load(&g_views) >= 1000 && atomic_load(&g_churn) >= 1000)) break; }
        atomic_store(&g_stop, 1); pthread_join(a, NULL); pthread_join(b, NULL);
        rp_view_pin_begin(); rp_view_pin_end();   // 停下后再走一个空窗口：之前没赶上放的这里放
        const int pend = rp_view_pin_pending();
        printf("档 %d：窗口 %ld 个、取到视图 %ld 次、注销重登记 %ld 次；收尾后待放 %d\n", pass, atomic_load(&g_windows), atomic_load(&g_views), atomic_load(&g_churn), pend);
        if (pend) { printf("红：档 %d 漏放 %d 项\n", pass, pend); fails++; }
        if (atomic_load(&g_views) < 1000 || atomic_load(&g_churn) < 1000) { printf("红：档 %d 交错太少\n", pass); fails++; }
        nvn_be_sub_commit(); fake_complete(NVN_GPU_DONE_OK);
    }
    pass_fresh();
    printf("t_pin_lockfree：%d 红\n", fails);
    printf("%s t_pin_lockfree：%s\n", fails ? "✗" : "✓", fails ? "有不通" : "全过");
    return fails != 0;
}
