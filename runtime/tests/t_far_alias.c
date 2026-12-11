// 方案 A 代价面集成（#1441）：别名区伸出宿主窗口、伸出段走远端时，游戏的物理映射落到窗口外，访存真走缺页代执行、结果对、不崩，并量每次缺页的代价。
//   链生产的 svc_mem.c + layout.c + far.c + 读写模拟器，真信号（同 crash.c 数据缺页分支先问远端）。期望手写、不跑被测实现推：
//   ① 远端没开：窗口外 0x2C 回 0xD001（负对照）  ② 开了：同一笔回 0、游戏地址仍不可访问
//   ③ 1 / 2 / 4 / 8 / 成对 16 字节写后读回原值，缺页 10 次（5 写 + 5 读）  ④ 跨窗口末的映射：窗口内半不缺页、远端半缺页，各自读回
//   ⑤ 代价：远端读 20 万次每次都缺页，打印每次耗时对窗口内同样的读；最后 0x2D 解除回 0
//   反证：不调 s2a_far_set（远端不开）→ ② 起全红；信号处理不问远端 → ③ 起被拒
#include "../src/native.h"
#include <time.h>
#include <errno.h>
#include <signal.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include "../include/s2a_init_fail.h"
// 初启失败出口（宿主里 host_main.c 的强定义走提示页、不返回）：单测里记下码就返回，svc_mem.c 的弱定义被它顶替
static int g_if_code;
void s2a_init_failed(int code) { g_if_code = code; }
#include <stdatomic.h>
#include <mach/mach.h>
#include <stdlib.h>
#include <string.h>
// This isolated Apple host test uses the shared layout, as the Apple provider does.
int plat_layout_override(const char *p, uint32_t t, uint64_t r, uint64_t id, uint64_t b, uint64_t n,
                         struct s2a_layout *o, uint64_t *need, char *d, size_t cap) {
    (void)p; (void)t; (void)r; (void)id; (void)b; (void)n; (void)o; (void)need; (void)d; (void)cap;
    return ENOTSUP;
}
void s2a_vaguard_open(void);
S2A_TEST_MOD_TABLE(64); int g_nmod;
void s2a_mem_test_setup(uint64_t, uint64_t, uint64_t, uint64_t, void *, uint64_t);
int s2a_snap_page_released(uint64_t hp);   // svc_mem.c：即时存档跳过已释放待清零的页
uint64_t s2a_mem_test_punch_pending(void); void s2a_mem_test_punch_stats(uint64_t *inline_zero, uint64_t *forget);   // #258 懒清零
void s2a_mem_test_subpage(uint64_t a, int on); void s2a_mem_test_map(uint64_t b, uint64_t n);
void s2a_mem_test_map_diag_reset(void); void s2a_mem_test_stack(uint64_t base, uint64_t size);
void s2a_mem_test_astype(uint32_t t);
void s2a_mem_test_host_avail(uint64_t v); void s2a_mem_test_headroom_div(uint64_t d);   // 扩池上限 = 池 + 池 / d（缺省 8；单测调大好用小映射测到边界）   // 应用池按宿主余量扩：测试里的宿主余量（缺省 0 = 宿主给不了，照模拟的池拒）
int s2a_mem_mapped(uint64_t addr, uint64_t size);
int s2a_mem_readable(uint64_t addr, uint64_t size);
uint32_t s2a_mem_tmem_borrow(uint64_t a, uint64_t n, uint32_t perm); void s2a_mem_tmem_unborrow(uint64_t a, uint64_t n); void s2a_mem_tmem_close(uint64_t a, uint64_t n);
void s2a_mem_codemem_free(void *o);
void s2a_mem_test_map_perm(int index, uint32_t perm);
void s2a_mem_test_tlr(uint64_t base, uint64_t next);
void s2a_mem_test_reset_probes(void);
uint64_t s2a_mem_test_probes(void);
void s2a_mem_test_sysres(uint64_t v, uint64_t heap_region); void s2a_mem_test_alias_report(uint64_t v); uint64_t s2a_mem_test_phys(void); int svc_mem(int num, uint64_t *regs, uint64_t orig);
// svc_mem.c 的其余外部依赖（本单测不走到）
void s2a_backtrace(uint64_t fp) { (void)fp; } int s2a_det_shmem_map(uint64_t ga, const void *h, uint64_t n, uint64_t sp, int pr) { (void)ga; (void)h; (void)n; (void)sp; (void)pr; return 0; } uint64_t s2a_det_tick(uint64_t t) { return t; } uint64_t s2a_entropy64(void) { return 0; }
void s2a_host_shutdown(const char *w) { (void)w; }
uint32_t s2a_process_handle_new(void) { return 0; }   // 本单测不覆盖 GetInfo 进程句柄的创建
int s2a_process_handle_is(uint32_t h) { return h == S2A_H_CUR_PROCESS; }
void s2a_low_holes(uint64_t *t, uint64_t *l) { *t = *l = 0; } uint64_t s2a_process_id(void) { return 0x51; } static uint8_t *g_shm; static uint64_t g_shm_n; void *s2a_shmem_lookup(uint32_t h, uint64_t *s) { if (h != 0x77 || !g_shm) return NULL; *s = g_shm_n; return g_shm; }   // 换页事务单测配
void s2a_svc_frame(uint64_t pc) { (void)pc; } static int g_red_n; void s2a_svc_red(int n, const uint64_t *r, uint64_t o, const char *w) { (void)n; (void)r; (void)o; (void)w; g_red_n++; }   // 族 25 单测数报红次数
// 族 28：s2a_thread_cpu_ns 替身——当前线程伪句柄 0xFFFF8000 累计 625 µs（= 12000 个 19.2 MHz 计数），其余句柄无效
int s2a_thread_alive_count(void) { return 0; } void s2a_thread_set_npdm(int c, int p) { (void)c; (void)p; } void s2a_thread_set_hw_cores(int n) { (void)n; } int s2a_thread_hw_cores(void) { return 4; } static void *g_hobj; uint32_t s2a_native_handle_new(uint32_t s, void *o) { if (s != 2) return 0; g_hobj = o; return 0x66; } void *s2a_native_handle_obj(uint32_t h, uint32_t s) { return h == 0x66 && s == 2 ? g_hobj : NULL; } void s2a_handle_kind_count(uint32_t k, int *c, int *p) { (void)k; *c = *p = 0; } static uint64_t g_tm_a, g_tm_n; int s2a_tmem_get(uint32_t h, uint64_t *a, uint64_t *n, uint32_t *p) { if (h != 0x55 || !g_tm_a) return 0; *a = g_tm_a; *n = g_tm_n; *p = 3; return 1; } void s2a_thread_set_caps(uint64_t c, uint64_t p) { (void)c; (void)p; } uint64_t s2a_thread_cpu_ns(uint32_t h, int *ok) { *ok = h == 0xFFFF8000u; return *ok ? 625000 : 0; } int s2a_thread_cur_core(void) { return 0; }
int s2a_svc_check_perm(const uint64_t perm[3], char *out, size_t cap) { (void)perm; if (cap) out[0] = 0; return 0; } int s2a_svc_ryu_missing(int n) { (void)n; return 0; }   // gate.c：NPDM 许可比对（本测不链 gate.c）
uint64_t guest_tick(void) { return 0; }
static uint64_t g_t_hz = 19200000; void s2a_guest_tick_hz_set(uint64_t hz) { g_t_hz = hz; } uint64_t s2a_guest_tick_hz(void) { return g_t_hz; }   // os.c 替身（本测不链 os.c）
uint64_t s2a_ns_to_tick(uint64_t ns) { return (uint64_t)((unsigned __int128)ns * g_t_hz / 1000000000u); } static module_t g_tmod; module_t *module_of(const void *p) { uint64_t x = (uint64_t)p; return g_tmod.base && x >= (uint64_t)g_tmod.base && x < (uint64_t)g_tmod.base + g_tmod.size ? &g_tmod : NULL; }
static uint64_t g_tw_b, g_tw_s; void s2a_window_get(uint64_t *b, uint64_t *s) { *b = g_tw_b; *s = g_tw_s; } void s2a_window_trim(uint64_t s) { (void)s; } int s2a_guest_zero(uint64_t a, uint64_t n) { (void)a; (void)n; return 0; }   // 窗口替身缺省 0（即时存档暂存区用例设成真内存）
// #258 懒清零的桩：g_gfile=1 时把 [g_gfile_lo, g_gfile_hi) 当成文件后备窗口（没有文件后备时还页照旧换匿名占位）
static int g_gfile; static uint64_t g_gfile_lo, g_gfile_hi;
int s2a_guest_in_file(uint64_t a, uint64_t n) { return g_gfile && n && a >= g_gfile_lo && a + n <= g_gfile_hi; }
void s2a_guest_commit(uint64_t a, uint64_t n) { (void)a; (void)n; }   // vawin.c 的桩：放开前按块定后备（文件后备溢出模式；本测不链 vawin.c）
uint64_t s2a_module_span(const char *d) { (void)d; return 0; }   // 桩：模块跨度（loader.c；本单测不装模块）
#include <setjmp.h>
#include <sys/ucontext.h>

void *s2a_guest_map_any(uint64_t len) { (void)len; return MAP_FAILED; }   // vawin.c 的替身：同生产没开客体内存文件后备时（far.c 改用匿名影子块）

static int bad, checks;
#define CHECK(c, ...) do { checks++; if (c) { printf("✓ " __VA_ARGS__); printf("\n"); } else { bad++; printf("✗ " __VA_ARGS__); printf("\n"); } } while (0)
void s2a_mem_test_vamm(uint64_t sysres, uint64_t heap_base, uint64_t heap_size);
void s2a_far_set(uint64_t lo, uint64_t hi, uint64_t sh_lo, uint64_t sh_hi);
int s2a_far_fault(void *ctx, uint64_t fa, int w); uint64_t s2a_far_faults_total(void);
static sigjmp_buf g_jb; static volatile int g_refused;
// 同生产 crash.c 的数据缺页分支：先问远端，远端不认就算拒绝（单测 longjmp 回来记下）
static void on_fault(int sig, siginfo_t *si, void *ctx) {
    (void)sig; uint32_t esr = ((ucontext_t *)ctx)->uc_mcontext->__es.__esr;
    if (s2a_far_fault(ctx, (uint64_t)si->si_addr, (int)(esr >> 6 & 1))) return;
    g_refused = 1; siglongjmp(g_jb, 1);
}
static int prot_of(uint64_t a) { vm_address_t ra = (vm_address_t)a; vm_size_t rs = 0; vm_region_basic_info_data_64_t ri; mach_msg_type_number_t rn = VM_REGION_BASIC_INFO_COUNT_64; mach_port_t ro = MACH_PORT_NULL;
    if (vm_region_64(mach_task_self(), &ra, &rs, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&ri, &rn, &ro) != KERN_SUCCESS || ra > a) return -1; return ri.protection; }
static double fa_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e9 + t.tv_nsec; }
int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    const uint64_t MB = 1ull << 20, G = 1ull << 30, WIN = G, FARN = 4 * G;
    uint64_t r[8];
    #define SVH(n, x0, x1) (memset(r, 0, sizeof r), r[0] = (x0), r[1] = (x1), svc_mem((n), r, 0), r[0])
    // 地址：一次取「窗口 + 远端」，只留窗口那段（PROT_NONE 预留，同生产窗口）；远端那段还给系统成空洞，s2a_far_set 自己把它占成不可访问（同生产压窗口）
    uint8_t *R = mmap(NULL, WIN + FARN + 2 * MB, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_NORESERVE, -1, 0);
    CHECK(R != MAP_FAILED, "夹具：预留窗口 + 远端 %llu GB 地址", (unsigned long long)((WIN + FARN) >> 30)); if (R == MAP_FAILED) return 1;
    uint64_t W = ((uint64_t)R + 2 * MB - 1) & ~(2 * MB - 1);
    munmap((void *)(W + WIN), (uint64_t)R + WIN + FARN + 2 * MB - (W + WIN));
    // 布局：窗口 1 GB；堆区在窗口里（影子区与堆共用，同生产 layout.c 乙）；别名区从窗口末前 256 MB 起、伸出窗口 4 GB
    const uint64_t HB = W + 256 * MB, HS = 512 * MB, AB = W + WIN - 256 * MB, AS = 256 * MB + FARN, FAR = W + WIN + G;
    s2a_mem_test_setup(AB, AS, W, WIN, (void *)HB, 0); s2a_mem_test_vamm(0x1000000, HB, HS); g_tw_b = W; g_tw_s = WIN;
    // ① 负对照：远端没开，窗口外的物理映射回内存不足（不开远端时的行为，t_svc_mem 同款）
    CHECK(SVH(0x2C, FAR, 0x10000) == 0xD001, "远端没开：窗口外 0x2C 回 0xD001（期望 0xD001）");
    // 开远端：与生产 svc_mem.c 布局收尾同一句（乙：别名区伸出窗口，伸出段走远端影子）
    s2a_far_set(W + WIN, AB + AS, HB, HB + HS);
    // ② 远端开着：同一笔映射成功，游戏地址本身仍不可访问（一碰即缺页），窗口外没被改成可读写
    CHECK(SVH(0x2C, FAR, 0x10000) == 0, "远端开着：窗口外 0x2C 64 KB 回 0");
    CHECK(prot_of(FAR) == 0, "映射后游戏地址仍不可访问（保护 %d，期望 0）", prot_of(FAR));
    struct sigaction sa = {0}; sa.sa_sigaction = on_fault; sa.sa_flags = SA_SIGINFO; sigaction(SIGBUS, &sa, NULL); sigaction(SIGSEGV, &sa, NULL);
    // ③ 各宽度读写：经游戏地址写、再经游戏地址读回，值不变；每次访存缺页一次（缺页计数 = 访存次数）
    uint64_t f0 = s2a_far_faults_total(); g_refused = 0;
    volatile uint8_t *b1 = (volatile uint8_t *)(FAR + 0x11); volatile uint16_t *b2 = (volatile uint16_t *)(FAR + 0x22);
    volatile uint32_t *b4 = (volatile uint32_t *)(FAR + 0x44); volatile uint64_t *b8 = (volatile uint64_t *)(FAR + 0x88);
    uint64_t lo = 0, hi = 0, p0 = 0x1122334455667788ull, p1 = 0x99AABBCCDDEEFF00ull;
    if (!sigsetjmp(g_jb, 1)) {
        *b1 = 0xA5; *b2 = 0xBEEF; *b4 = 0xDEADBEEF; *b8 = 0x0123456789ABCDEFull;
        __asm__ volatile("stp %0, %1, [%2]" :: "r"(p0), "r"(p1), "r"(FAR + 0x100) : "memory");
        __asm__ volatile("ldp %0, %1, [%2]" : "=r"(lo), "=r"(hi) : "r"(FAR + 0x100) : "memory");
    }
    uint8_t v1 = 0; uint16_t v2 = 0; uint32_t v4 = 0; uint64_t v8 = 0;
    if (!g_refused && !sigsetjmp(g_jb, 1)) { v1 = *b1; v2 = *b2; v4 = *b4; v8 = *b8; }
    uint64_t nf = s2a_far_faults_total() - f0;
    CHECK(!g_refused, "远端访存没被拒（缺页处理认了）");
    CHECK(v1 == 0xA5 && v2 == 0xBEEF && v4 == 0xDEADBEEF && v8 == 0x0123456789ABCDEFull, "1 / 2 / 4 / 8 字节写后读回：%#x %#x %#x %#llx（期望 0xa5 0xbeef 0xdeadbeef 0x123456789abcdef）",
          v1, v2, v4, (unsigned long long)v8);
    CHECK(lo == p0 && hi == p1, "成对 16 字节 stp / ldp 读回：%#llx %#llx", (unsigned long long)lo, (unsigned long long)hi);
    CHECK(nf == 10, "缺页代执行 %llu 次（期望 10：写 5 次 + 读 5 次，每次访存一次）", (unsigned long long)nf);
    // ④ 跨窗口末的映射：窗口内那半是真内存（不缺页），窗口外那半走远端；两边写的值各自读回
    uint64_t X = W + WIN - 0x4000;
    CHECK(SVH(0x2C, X, 0x8000) == 0, "跨窗口末的 0x2C（窗口内 16 KB + 远端 16 KB）回 0");
    uint64_t in = 0, out = 0; f0 = s2a_far_faults_total(); g_refused = 0;
    if (!sigsetjmp(g_jb, 1)) { *(volatile uint64_t *)(W + WIN - 8) = 0x1111; *(volatile uint64_t *)(W + WIN) = 0x2222; in = *(volatile uint64_t *)(W + WIN - 8); out = *(volatile uint64_t *)(W + WIN); }
    nf = s2a_far_faults_total() - f0;
    CHECK(!g_refused && in == 0x1111 && out == 0x2222 && nf == 2, "跨窗口末：窗口内读回 %#llx、远端读回 %#llx、缺页 %llu 次（期望 0x1111 / 0x2222 / 2：只远端那半缺页）",
          (unsigned long long)in, (unsigned long long)out, (unsigned long long)nf);
    // ⑤ 代价：远端每次访存（缺页 + 代执行 + 返回）对窗口里同样的读
    const int N = 200000; uint64_t sum = 0; f0 = s2a_far_faults_total(); g_refused = 0;
    double t0 = fa_ns();
    if (!sigsetjmp(g_jb, 1)) for (int i = 0; i < N; i++) sum += *(volatile uint64_t *)(FAR + 0x88);
    double t1 = fa_ns();
    for (int i = 0; i < N; i++) sum += *(volatile uint64_t *)(W + WIN - 8);
    double t2 = fa_ns(); nf = s2a_far_faults_total() - f0;
    printf("代价：远端读 %d 次 %.0f ns / 次；窗口内同样的读 %.1f ns / 次（校验和 %llu）\n", N, (t1 - t0) / N, (t2 - t1) / N, (unsigned long long)(sum & 0xFF));
    CHECK(!g_refused && nf == (uint64_t)N, "代价段每次远端读都缺页代执行（%llu / %d）", (unsigned long long)nf, N);
    CHECK(SVH(0x2D, FAR, 0x10000) == 0, "解除窗口外 0x2D 回 0");
    printf("%s t_far_alias：%d 项，不符 %d 项\n", bad ? "✗" : "✓", checks, bad);
    return bad ? 1 : 0;
}
