// Write-protect dirty-page tracking for guest memory: pool pages of packaged textures (CPU writes, GPU reads) are set read-only after upload, and as soon as the game writes it faults -> mark dirty, unprotect;
// before use, check the write generation of the covered pages and re-upload if newer than at upload time. NVN semantics: a texture descriptor points to pool memory, and the GPU reads the current content every time
// (measured: the game writes streamed assets into texture storage that is still being sampled, without re-registering).
// Signal handler constraint: the page-fault path uses only atomic operations and mprotect, no allocation, no locks.
#include "nvn_dirty.h"
#include "nvn_longframe.h"
#include "../../host/dm.h"
#include <stdatomic.h>
#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <errno.h>
#include <sys/ucontext.h>
#include <unistd.h>
#include <string.h>
#if defined(__APPLE__)
#include <mach/mach_time.h>
#include <mach/mach.h>
#else
#include <time.h>
#endif
#include <sched.h>
#include <signal.h>

// Platform clock: Apple keeps mach_absolute_time (async-signal-safe, already used by the fault path);
// other hosts use CLOCK_MONOTONIC ns, so the dirty-page policy and its test build off-Mac too.
#if defined(__APPLE__)
static uint64_t dirty_tick(void) { return mach_absolute_time(); }
static void dirty_tick_rate(uint64_t *num, uint64_t *den) {
    mach_timebase_info_data_t tb; mach_timebase_info(&tb); *num = tb.numer; *den = tb.denom;
}
#else
static uint64_t dirty_tick(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static void dirty_tick_rate(uint64_t *num, uint64_t *den) { *num = 1; *den = 1; }
#endif

// Order of page state and mprotect: the side changing protection first sets the state to BUSY and sets the final state only after mprotect has landed; other threads wait when they see BUSY.
//   set read-only: NONE -> BUSY -> mprotect(read-only) -> PROT; unprotect: PROT -> BUSY -> mprotect(writable) -> NONE.
// 整块解除时，块内本来就是 NONE（可写）的页也要先认领：NONE -> BUSY_WRITABLE。否则并发的“加保护”线程可能在本线程
//   mprotect(可写) 之后才落地 mprotect(只读) 并写 PROT，留下“状态 PROT、内存可写”的漏检（维护方审 11-04 第 7 条）。
//   mprotect 失败时按认领前的状态回退（BUSY -> PROT、BUSY_WRITABLE -> NONE），不发布虚假状态。
// Invariant: a page whose state is NONE is always writable, one whose state is PROT is always read-only. Setting read-only used to be "record PROT, then mprotect"; in between, another thread's unprotect-before-write
// (the movie decoder thread writing a frame into texture storage, a disk read into a guest buffer) could set the state back to NONE, then the mprotect landed => the page read-only with state NONE: a game thread writing it got only
// "re-execute" from the fault handler and spun forever; a host system call reading into it saw NONE in prep_write, skipped, and failed with EFAULT (reproduced by t_dirty_race).
// BUSY lasts at most one mprotect (plus a few atomic writes when setting read-only). The wait is capped at BUSY_WAIT_MS and reports red beyond it: in the fault handler it then returns "not our page" so the crash handler reports truthfully
enum { PG_NONE = 0, PG_PROT = 1, PG_BUSY = 2, PG_BUSY_WRITABLE = 3, PG_WAIT, PG_WAIT_RO };
enum { BUSY_WAIT_MS = 2000 };
// Tracked ranges = the memory pools (registered by MemoryPoolInitialize). After a pool is destroyed its live=0 slot is reused; the signal handler scans without locks.
// The table grows in blocks of 1,024 slots, up to 262,144; a block is never moved or freed, so the signal handler reads it without locks. A pool past the end goes untracked: its textures count
// as dirty and are re-uploaded at every use. The table was a fixed 256 slots (Zelda has about 300 pools at the title), then a fixed 4,096, and Breath of the Wild reaches 4,006 pools in its first
// shrine. The scans only cover slots in use, so the capacity itself costs nothing
enum { BLK_SHIFT = 10, BLK = 1 << BLK_SHIFT, NBLK = 256, MAX_RANGE = BLK * NBLK };
// Ranges are rounded to host pages (16 KB) but guest memory pools are only 4 KB aligned: adjacent pools share their first / last pages, so one address can fall in several registered ranges.
// So: "is this texture tracked" looks for a range that holds its whole span; a fault / host pre-write unprotects and stamps every range covering that page; pool destruction identifies its range by the pool's exact start mem.
// (Previously the first range containing the address was always taken: two SMBW ASTC 6x5 textures whose pool's first page is shared with a small preceding pool were judged untracked and re-uploaded on every use, about 6 MB per frame)
// 脏页追加日志（#1501 A②）：本模块里不配置就不记（g_log_enabled 初值 0），须在任何池登记前 nvn_dirty_log_configure。
// 安卓 nvk_session 按开关 debug.s2a.nvk_buf_dirtylog 配置，缺省开、设 0 关；苹果侧不调 configure，日志不启用。
// 一页从只读变可写（缺页 / 宿主写前解除）就追加一条 [a, b)（宿主页对齐的地址），在 mprotect 之前发布——写入必然晚于这条事件。
// 两次加保护之间每页的解防事件覆盖「镜像上次同步后可能被写过的页」；局部 ENOMEM 改整段重试时事件可以重叠。
// 缺页路径里只有原子操作：条目预分配（总量有上限 g_log_bytes），写者 fetch_add 取槽、先清 seq 再写区间、最后发布 seq = 下标 + 1。
// 读者按 seqlock 读（见 nvn_dirty_log_read）；环绕（游标落后超过容量）、跟踪不可靠、换底、与别的池重叠、池销毁时判不可用，调用方退回逐页核对。
typedef struct dirty_log {
    uint64_t ident; uint32_t cap; _Atomic int bad;
    _Atomic uint64_t head;
    struct dirty_log *next;
    struct { _Atomic uint64_t seq; _Atomic uintptr_t a, b; } ev[];
} dirty_log;

typedef struct rw_alias {
    uintptr_t base;
    void *ptr;
    size_t size;
    uint64_t fence;
    struct rw_alias *next;
} rw_alias;
static rw_alias *g_retired_alias;
static uint64_t g_alias_generation, g_alias_done;
static _Atomic int g_disarm_red, g_drain_red, g_locked_red;
static void *(*g_alias_map)(void *, size_t);
static void (*g_alias_unmap)(void *, size_t, uintptr_t);
static _Thread_local int rw_nowait, rw_lock_depth;
void nvn_dirty_rw_lock_depth(int delta) {
    if (g_alias_map) rw_lock_depth += delta;
}
static _Atomic int g_alias_users, g_retired_pending;
static void collect_alias(void);

void nvn_dirty_rw_configure(void *(*map)(void *, size_t), void (*unmap)(void *, size_t, uintptr_t)) {
    g_alias_map = map;
    g_alias_unmap = unmap;
}
void nvn_dirty_rw_nowait(int delta) {
    if (!g_alias_map) return;
    if (delta > 0) {
        if (rw_nowait++ == 0) atomic_fetch_add(&g_alias_users, 1);
    } else if (--rw_nowait == 0 && atomic_fetch_sub(&g_alias_users, 1) == 1) collect_alias();
}
static void retire_alias(rw_alias **slot) {
    rw_alias *a = *slot;
    if (!a) return;
    *slot = NULL;
    a->next = g_retired_alias;
    g_retired_alias = a;
    atomic_store(&g_retired_pending, 1);
}
enum { REARM_COOLDOWN_BASE = 4, REARM_COOLDOWN_MAX = 64 };
typedef struct { uintptr_t base, end, mem; const void *own; _Atomic uint8_t *state; _Atomic uint64_t *gen; size_t cap; _Atomic int live;
                 rw_alias *alias;
                 uint64_t alias_generation;
                 int alias_tried, alias_ready;
                 _Atomic unsigned aliases;   // g_slot_mu 内增减，写路径读到共享槽就按实际写入范围解防。
                 _Atomic unsigned fault_mask;   // 两个发布阶段各一位；稳定活槽为 3，空槽为 0。
                 _Atomic(dirty_log *) log;
                 _Atomic uint64_t last;         // last: the largest write generation of any page in the range (CAS max next to every gen store): a range not written since a stamp answers without its page scan
                 _Atomic uint64_t mp_faults;    // 本池解防计数（MP_FAULT / MP_PROACTIVE）
                 _Atomic uint64_t rearm_seen_faults;   // 上次 rearm 观测到的 mp_faults（变化即立退 1 chunk 并重计静默冷却）
                 _Atomic uint32_t rearm_clean;         // 自上次缺页/解防以来连续无缺页 rearm 次数
                 _Atomic uint32_t rearm_cooldown;      // 恢复冷扩前所需的连续无缺页 rearm 门槛（缺省 4，打中前瞻区时 4→8→16→32→64）
                 _Atomic uintptr_t widen_lo, widen_hi; // 最近一次前瞻预布防区间 [lq+1, end)（缺页/写准备用于检测是否误伤活跃区）
                 _Atomic uintptr_t rearm_end;   // 上次冷池前瞻布防覆盖到的页尾（开区间）
                 _Atomic uint32_t rearm_chunks;   // 当前自适应窗口（chunk 数，1..g_rearm_max_chunks）
                 _Atomic int off; } range_t;   // 这个池已停跟踪（缺页解保护撞上 ENOMEM 后由安全阀置位，见 unprotect_valve）：不再加保护
static _Atomic uint64_t g_widen_calls, g_widen_extra_chunks, g_widen_skip_cool, g_widen_skip_alias, g_widen_bad_hits;
static inline void last_max(range_t *r, uint64_t g) { uint64_t c = atomic_load(&r->last); while (c < g && !atomic_compare_exchange_weak(&r->last, &c, g)) {} }   // async-signal-safe: atomics only
static _Atomic(range_t *) g_blk[NBLK];
static inline range_t *rg(int i) { return &atomic_load_explicit(&g_blk[i >> BLK_SHIFT], memory_order_acquire)[i & (BLK - 1)]; }
static _Atomic int g_nr;
static uintptr_t g_pg, g_shift;
static _Atomic uint64_t g_now = 1;
static _Atomic uint64_t g_faults, g_preps;
static _Atomic uint64_t g_adds_total;
static _Atomic int g_live, g_live_peak;   // number of registered pools and peak (for the memory readout line)
void nvn_dirty_stat(int *live, int *peak, int *cap) { *live = atomic_load(&g_live); *peak = atomic_load(&g_live_peak); *cap = MAX_RANGE; }
static _Atomic int g_overflow_logged;
static pthread_mutex_t g_slot_mu = PTHREAD_MUTEX_INITIALIZER;   // 串行化槽表管理；缺页和普通写准备均不取这把锁。
// 摘链与借用串行化。背板回收可能进入平台锁，须等槽表发布结束并放锁后再调。
static rw_alias *detach_alias(uint64_t done) {
    rw_alias *list = NULL;
    if (atomic_load(&g_alias_users)) return NULL;
    for (rw_alias **p = &g_retired_alias; *p;) {
        rw_alias *a = *p;
        if (a->fence > done) { p = &a->next; continue; }
        *p = a->next;
        a->next = list;
        list = a;
    }
    atomic_store(&g_retired_pending, g_retired_alias != NULL);
    return list;
}
static void unmap_alias(rw_alias *list) {
    while (list) {
        rw_alias *a = list;
        list = a->next;
        g_alias_unmap(a->ptr, a->size, a->base);
        free(a);
    }
}
static void collect_alias(void) {
    if (!atomic_load(&g_retired_pending)) return;
    pthread_mutex_lock(&g_slot_mu);
    rw_alias *list = detach_alias(g_alias_done);
    pthread_mutex_unlock(&g_slot_mu);
    unmap_alias(list);
}

// Range-table writers hold g_slot_mu and bracket publication/reuse with odd /
// even epochs. Never reset this counter: other threads can retain negative
// queries across sessions. Page protection and write generations are unrelated.
// find_span's sorted index (below) trusts this epoch too, as a seqlock: a writer that changes base / end / live / the index without bracketing it lets a reader return a stale answer.
static _Atomic uint64_t g_table_epoch = 2;
// 写者的括号。开工：代际变奇数，并且这次写必须先于后面对表和索引的任何写被别的线程看到（所以补一道 release 栅栏，
// 光靠这次自增本身只约束它之前的访问）；收工：代际变偶数，release 保证表和索引的写都先于它。读者的配套读法在 find_span。
static inline void table_write_begin(void) { atomic_fetch_add_explicit(&g_table_epoch, 1, memory_order_relaxed); atomic_thread_fence(memory_order_release); }
static inline void table_write_end(void) { atomic_fetch_add_explicit(&g_table_epoch, 1, memory_order_release); }
typedef struct { uintptr_t addr; size_t len; uint64_t epoch; } prep_miss;
static _Thread_local prep_miss g_prep_miss[64];
// Old arrays can still be held by a fault reader during slot reuse. Keep them
// until the same drained reset that already frees the current range arrays.
typedef struct retired_arrays {
    _Atomic uint8_t *state;
    _Atomic uint64_t *gen;
    struct retired_arrays *next;
} retired_arrays;
static retired_arrays *g_retired_arrays;   // g_slot_mu; never read by the signal path
// 追加日志：即使槽位复用，缺页线程仍可能握着旧日志，和旧页数组一样留到所有读者退出的会话重置再放；保留量有上限，耗尽则后续池没有日志（消费方退回逐页）。
static dirty_log *g_all_logs;            // g_slot_mu
static size_t g_log_bytes;               // g_slot_mu
static uint64_t g_log_ident;             // g_slot_mu；每次登记一条新日志加一（槽位复用后旧游标对不上）
// 日志事件序号（进程内单调，不随会话重置回退）：追加和作废都先加 ser，发布后再加 pub。
//   缺页路径先追加日志、后推页写代号；回放用 (ser, pub) 判断「有没有事件正写到一半」，关掉这段空窗。
//   只增不减；多个日志共用同一对计数（回放只拿它当「任何池可能变了」的保守信号）。
static _Atomic uint64_t g_log_ser, g_log_pub;
// 和 log_append 共用计数：不带事件的作废也必须使此前已核对的日志游标失效。
static inline void log_inval_begin(void) {
    (void)atomic_fetch_add_explicit(&g_log_ser, 1, memory_order_acq_rel);
#ifdef S2A_TEST_DIRTY_LOG
    void nvn_dirty_test_log_inval_mid(void) __attribute__((weak));
    if (nvn_dirty_test_log_inval_mid) nvn_dirty_test_log_inval_mid();
#endif
}
static inline void log_inval_end(void) {
    (void)atomic_fetch_add_explicit(&g_log_pub, 1, memory_order_release);
}

enum { LOG_BYTES_LIMIT = 64 * 1024 * 1024, LOG_CAP_MIN = 64, LOG_CAP_MAX = 16384 };

// ---- find_span 的有序索引（#1133；取代 #974 的线程内备忘）----
// 线性扫槽位表是 O(池数)：世界场景里池有上千个，回放线程每个走慢路的缓冲解析、每次贴图内容检查都问一次「哪个范围装得下 [a, a+len)」
// （真机取样：线性扫 + 备忘共占回放线程约 4%；备忘只在表没变时有效，命中 68–74%，其余每次整表扫）。
// 索引 = 现存范围按 (起点, 槽号) 排序的数组，外加「隐含的区间树」：以数组下标区间 [lo, hi) 的中点为根递归成树，每个根记子树里最大的 end（sm）。
// 查询 [a, a+len)：从根往下，子树 sm < a+len 整棵剪掉；根的起点 > a 则根和右子树都不可能装得下，只走左边；否则根是候选，左子树起点必然 ≤ a，右子树继续看。
// 复杂度 O(log N + k)，k = 真正装得下的范围数（共用边界页时 ≤ 2）；范围互相嵌套（一个大池里套小池）也不退化。取所有装得下的范围里槽号最小的，所以与线性扫逐位相同。
// 写者（登记 / 注销 / 重置会话）在 g_slot_mu 内、代际为奇数的窗口里增删条目并重算 sm，是 O(N)（N = 现存池数；宿主 -O2 读数：已有 1000 / 3000 个池时一次增或删约 2 / 7 微秒，不含 mprotect）。
// 并发：索引的每个字段都是 relaxed 原子量（读者和写者同时碰它不构成数据竞争）。读者按 seqlock 读：先取偶数代际、读完索引、再复查代际没变才信；
// 奇数（有写者在改）或复查不一致就退回线性扫。块只增不减，直到重置会话才释放，所以读者读到半改状态的条目也不会踩到已释放的内存，只是答案会被复查丢掉。
// 索引不可用（现存范围超上限 / 分配失败 / 与表对不上）时置 g_span_off，之后 find_span 一律线性扫（答案不变，只是慢），重置会话恢复；这是真退路，不是成功兜底。
#ifndef NVN_DIRTY_SPAN_IDX_MAX
#define NVN_DIRTY_SPAN_IDX_MAX 32768   // 索引最多收多少条（= 现存池数）；超了每次登记都要 O(N) 重算，不值得，退回线性扫
#endif
enum { SPAN_BLK_SHIFT = 10, SPAN_BLK = 1 << SPAN_BLK_SHIFT, SPAN_IDX_MAX = NVN_DIRTY_SPAN_IDX_MAX,
       SPAN_NBLK = (SPAN_IDX_MAX + SPAN_BLK - 1) >> SPAN_BLK_SHIFT, SPAN_STACK = 48 };
#define SPAN_NONE 0xFFFFFFFFu
typedef struct { _Atomic uintptr_t base, end, sm; _Atomic uint32_t slot; } span_ent;   // 32 字节：一个节点一条缓存线的一半
#ifndef NVN_DIRTY_SPAN_CALLOC
#define NVN_DIRTY_SPAN_CALLOC() calloc(SPAN_BLK, sizeof(span_ent))   // 单测钩子：换成可以注入失败的分配
#endif
static _Atomic(span_ent *) g_span_blk[SPAN_NBLK];   // 块每块 1024 条，按需分配，只增不减
static _Atomic int g_span_n;                         // 索引条数（= 现存范围数）；写者在 g_slot_mu 内改
static _Atomic int g_span_off;                       // 1 = 索引不可用（见上）；重置会话清零
static inline span_ent *span_at(int i) { return &atomic_load_explicit(&g_span_blk[i >> SPAN_BLK_SHIFT], memory_order_relaxed)[i & (SPAN_BLK - 1)]; }
static inline uintptr_t span_base(const span_ent *e) { return atomic_load_explicit(&e->base, memory_order_relaxed); }
static inline uintptr_t span_end(const span_ent *e) { return atomic_load_explicit(&e->end, memory_order_relaxed); }
static inline uint32_t span_slot(const span_ent *e) { return atomic_load_explicit(&e->slot, memory_order_relaxed); }
static void span_off(const char *why) {
    if (!atomic_exchange(&g_span_off, 1)) LOG("【红】 dirty-page tracking: 取范围索引停用（%s），find_span 退回线性扫（答案不变，只是慢）；重置会话后恢复", why);
}
static int span_lower(uintptr_t base, uint32_t slot, int n) {   // 第一个键 >= (base, slot) 的下标
    int lo = 0, hi = n;
    while (lo < hi) {
        const int mid = (lo + hi) >> 1; const span_ent *e = span_at(mid); const uintptr_t eb = span_base(e);
        if (eb < base || (eb == base && span_slot(e) < slot)) lo = mid + 1; else hi = mid;
    }
    return lo;
}
static void span_copy(span_ent *to, const span_ent *from) {
    atomic_store_explicit(&to->base, span_base(from), memory_order_relaxed);
    atomic_store_explicit(&to->end, span_end(from), memory_order_relaxed);
    atomic_store_explicit(&to->slot, span_slot(from), memory_order_relaxed);
}
static uintptr_t span_sm_build(int lo, int hi) {   // 返回 [lo, hi) 里最大的 end，并把它记在这棵子树的根（中点）上
    if (lo >= hi) return 0;
    const int mid = (lo + hi) >> 1; span_ent *e = span_at(mid);
    uintptr_t m = span_end(e);
    const uintptr_t l = span_sm_build(lo, mid), r = span_sm_build(mid + 1, hi);
    if (l > m) m = l;
    if (r > m) m = r;
    atomic_store_explicit(&e->sm, m, memory_order_relaxed);
    return m;
}
// 以下三个只在 g_slot_mu 内、代际为奇数时调（写者的括号里）
static void span_insert(uintptr_t base, uintptr_t end, uint32_t slot) {
    if (atomic_load_explicit(&g_span_off, memory_order_relaxed)) return;
    const int n = atomic_load_explicit(&g_span_n, memory_order_relaxed);
    if (n >= SPAN_IDX_MAX) { span_off("现存范围超过索引上限"); return; }
    if (!atomic_load_explicit(&g_span_blk[n >> SPAN_BLK_SHIFT], memory_order_relaxed)) {   // 先发布块，再让 g_span_n 数上它
        span_ent *nb = NVN_DIRTY_SPAN_CALLOC();
        if (!nb) { span_off("内存分配失败"); return; }
        atomic_store_explicit(&g_span_blk[n >> SPAN_BLK_SHIFT], nb, memory_order_release);
    }
    const int p = span_lower(base, slot, n);
    for (int i = n; i > p; i--) span_copy(span_at(i), span_at(i - 1));
    span_ent *e = span_at(p);
    atomic_store_explicit(&e->base, base, memory_order_relaxed); atomic_store_explicit(&e->end, end, memory_order_relaxed); atomic_store_explicit(&e->slot, slot, memory_order_relaxed);
    atomic_store_explicit(&g_span_n, n + 1, memory_order_release);
    span_sm_build(0, n + 1);
}
static void span_remove(uintptr_t base, uint32_t slot) {
    if (atomic_load_explicit(&g_span_off, memory_order_relaxed)) return;
    const int n = atomic_load_explicit(&g_span_n, memory_order_relaxed), p = span_lower(base, slot, n);
    if (p >= n || span_base(span_at(p)) != base || span_slot(span_at(p)) != slot) { span_off("索引里找不到要注销的范围"); return; }
    for (int i = p; i < n - 1; i++) span_copy(span_at(i), span_at(i + 1));
    atomic_store_explicit(&g_span_n, n - 1, memory_order_release);
    span_sm_build(0, n - 1);
}
static void span_reset(void) {   // 重置会话：所有读者线程已收拢（见 nvn_dirty_reset_session），块可以放掉
    for (int b = 0; b < SPAN_NBLK; b++) free(atomic_exchange(&g_span_blk[b], NULL));
    atomic_store(&g_span_n, 0); atomic_store(&g_span_off, 0);
}
static _Atomic uint64_t g_mp_calls, g_mp_pages, g_mp_ticks;
static _Atomic uint64_t g_mp_cause_calls[3], g_mp_cause_pages[3], g_mp_cause_ticks[3];
// 保护分块（页数，按绝对地址的固定网格对齐，见 chunk_first_page）。共享默认 0 = 逐页，与 main 行为一致：
// Apple 路径（iOS / Mac 也编本文件）没有 VMA 上限问题，不能替它付整块重传的代价（维护方审 11-04）。
// 安卓直连为什么分块：真机反例里一个 32 MiB AHB 初始只有 1 条 VMA，逐页 mprotect 后变成 65 条，
// 而且恢复读写、甚至整段恢复都不合并——碎片永久留下，世界跑几分钟就把 vm.max_map_count 吃满。
// 安卓在第一次纹理上传前由 fd_apply_chunk_kb() 设成 1 MiB（debug.s2a.chunk_kb 可调）。
static _Atomic uint32_t g_chunk_pages = 0;
static _Atomic uint32_t g_rearm_max_chunks = 0;
// 未恢复的 mprotect 失败才永久置位，之后所有查询走保守路径。
static _Atomic int g_track_unreliable;
// 信号路径也会作废：与追加一样只用无锁原子操作。
static void tracking_mark_unreliable(void) {
    log_inval_begin();
    atomic_store_explicit(&g_track_unreliable, 1, memory_order_release);
    log_inval_end();
}

// 局部解防返回 ENOMEM 后可能已有页可写。退还认领前开始保守查询，
// 直到整段重试结束。多个重试可并发，分别进出。
static _Atomic unsigned g_local_fault_unprotects;
static int g_log_enabled;      // g_slot_mu；只能在没有活池时设置（追加日志），缺页路径不读取此变量。
// 映射代际：换底/重建后自增，供纹理缓存判定“旧句柄/旧保护状态已失效，必须重新验证并重新加保护”。
static _Atomic uint64_t g_mapping_gen = 1;
void nvn_dirty_set_chunk_pages(uint32_t pages) { atomic_store(&g_chunk_pages, pages); }
uint32_t nvn_dirty_chunk_pages(void) { return atomic_load(&g_chunk_pages); }
void nvn_dirty_set_rearm_max_chunks(uint32_t max_chunks) { atomic_store(&g_rearm_max_chunks, max_chunks); }
uint32_t nvn_dirty_rearm_max_chunks(void) { return atomic_load(&g_rearm_max_chunks); }
int nvn_dirty_log_configure(int enabled) {
    pthread_mutex_lock(&g_slot_mu);
    int ok = atomic_load(&g_live) == 0;
    if (enabled && (ATOMIC_LLONG_LOCK_FREE != 2 || ATOMIC_LONG_LOCK_FREE != 2 ||
                    ATOMIC_INT_LOCK_FREE != 2 || ATOMIC_POINTER_LOCK_FREE != 2)) ok = 0;
    if (ok) g_log_enabled = !!enabled;
    pthread_mutex_unlock(&g_slot_mu);
    return ok;
}
int nvn_dirty_tracking_unreliable(void) {
    return atomic_load(&g_local_fault_unprotects) || atomic_load(&g_track_unreliable);
}
static _Atomic uint64_t g_mp_fails;
static _Atomic int g_mp_fail_logged;
// 返回 0 或具体 errno：失败时必须由调用方决定“不推进状态、不声称已处理”。
// 之前忽略返回值，失败后照样把页面记成已解除保护并声称异常已处理，会导致写异常反复触发。
// 单测钩子（默认 NULL）：记录实际 mprotect 区间，或注入失败。生产路径不设钩子，零开销。
int (*nvn_dirty_mp_hook)(void *addr, size_t len, int prot);
enum mp_cause { MP_FAULT, MP_PROACTIVE, MP_REARM, MP_READWAIT };
static _Atomic int g_lw_live, g_lw_wo_live;   // 武装着的「GPU 写完没落回」陷阱个数（读 + 写），g_lw_wo_live：其中写陷阱（见下面 nvn_dirty_lw_*）
static int lw_next(uintptr_t a, uintptr_t e, uintptr_t *lo, uintptr_t *hi);
static int mp1(uintptr_t a, size_t len, int prot, enum mp_cause cause);
// 写跟踪照常给页加 / 解写保护时，落回读陷阱盖着的页必须留在不可访问：这里跳过它们（调用方照样推进页状态，陷阱解除时按那时的页状态恢复保护）。
//   原先的回写读时等允许被顺带解除（少等一次）；落回陷阱不行——解掉以后游戏会直接读到没落回的旧内容
static int mp(uintptr_t a, size_t len, int prot, enum mp_cause cause) {
    if (cause == MP_READWAIT || !atomic_load(&g_lw_live)) return mp1(a, len, prot, cause);
    for (uintptr_t e = a + len, lo, hi; a < e; a = hi) {
        if (!lw_next(a, e, &lo, &hi)) return mp1(a, e - a, prot, cause);
        if (lo > a) { int rc = mp1(a, lo - a, prot, cause); if (rc) return rc; }
    }
    return 0;
}
static int mp1(uintptr_t a, size_t len, int prot, enum mp_cause cause) {
    if (nvn_dirty_mp_hook) {
        int saved = errno;
        errno = 0;
        int failed = nvn_dirty_mp_hook((void *)a, len, prot);
        int error = errno;
        errno = saved;
        if (failed) {
            atomic_fetch_add(&g_mp_fails, 1);
            return error ? error : EIO;
        }
    }
#if NVN_LONGFRAME_DIAG
    static const enum nvn_lf_event classes[] = {NVN_LF_MP_FAULT, NVN_LF_MP_PROACTIVE, NVN_LF_MP_REARM};
    const enum nvn_lf_event cls = cause == MP_READWAIT ? NVN_LF_MP_PROACTIVE : classes[cause];   // 回写读时等也是一次主动改保护，归到主动加保护那一类
    const int measure = nvn_longframe_on();
    const int traced = measure && cause != MP_FAULT ? nvn_longframe_begin(cls, 0) : 0;
#else
    (void)cause;
#endif
    uint64_t t = dirty_tick();
    int rc = mprotect((void *)a, len, prot);
    int error = rc ? errno : 0;
    const uint64_t elapsed = dirty_tick() - t;
    const uint64_t npg = len >> g_shift;
    atomic_fetch_add(&g_mp_ticks, elapsed); atomic_fetch_add(&g_mp_calls, 1); atomic_fetch_add(&g_mp_pages, npg);
    if ((unsigned)cause < 3u) {
        atomic_fetch_add_explicit(&g_mp_cause_calls[cause], 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_mp_cause_pages[cause], npg, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_mp_cause_ticks[cause], elapsed, memory_order_relaxed);
    }
#if NVN_LONGFRAME_DIAG
    if (measure) {
        if (traced) nvn_longframe_end(traced);
        nvn_longframe_note(cls, elapsed, rc != 0);
    }
#endif
    if (rc != 0) {
        atomic_fetch_add(&g_mp_fails, 1);
        if (!atomic_exchange(&g_mp_fail_logged, 1))
            LOG("【红】 dirty-page tracking: mprotect(%p, %zu, prot=%d) 失败 errno=%d；页面状态不推进，也不声称异常已处理（VMA 压力下 mmap/mprotect 可能返回 ENOMEM）",
                (void *)a, len, prot, error);
    }
    return error;
}

static uint64_t g_tb_num, g_tb_den;   // obtained when the first pool is registered (the fault path only multiplies and divides)
// This session has handed on_fault / prep_write to the native layer. Per session, not per process: the in-process restart clears every direct-host callback
//   slot (runtime/src/direct_host.c s2a_direct_host_session_reset); registering once per process left the second session's protected pages with no fault owner
//   (11-02 an open-world game restarting on an iPhone: SIGBUS on the first guest write to a pool page, main+0xd87c80)
static void rw_reset(void);   // 回写读时等的槽表清空（定义在下面 on_fault 之前；会话重置要调）
static _Atomic int g_hooks_on;
static _Atomic int g_busy_red;
// All guest fault handlers and graphics callbacks have been joined before this
// entry. Old protections belong to the native window that is remapped next.
void nvn_dirty_reset_session(void) {
    pthread_mutex_lock(&g_slot_mu);
    table_write_begin();
    log_inval_begin();
    span_reset();
    for (int b = 0; b < NBLK; b++) {
        range_t *r = atomic_exchange(&g_blk[b], NULL);
        if (!r) continue;
        for (int i = 0; i < BLK; i++) { retire_alias(&r[i].alias); free(r[i].state); free(r[i].gen); }
        free(r);
    }
    while (g_retired_arrays) {
        retired_arrays *r = g_retired_arrays; g_retired_arrays = r->next;
        free(r->state); free(r->gen); free(r);
    }
    while (g_all_logs) { dirty_log *l = g_all_logs; g_all_logs = l->next; free(l); }
    g_log_bytes = 0; g_log_enabled = 0;
    atomic_store(&g_nr, 0); atomic_store(&g_live, 0); atomic_store(&g_live_peak, 0);
    atomic_store(&g_now, 1); atomic_store(&g_overflow_logged, 0); atomic_store(&g_busy_red, 0); atomic_store(&g_hooks_on, 0);
    // 栅栏随会话重来：退役别名记的旧栅栏在新会话里很久都到不了，归零后最后一个借用者退出即放（不留背板引用）
    for (rw_alias *a = g_retired_alias; a; a = a->next) a->fence = 0;
    rw_alias *list = detach_alias(UINT64_MAX);
    g_alias_done = 0;
    atomic_store(&g_disarm_red, 0);
    rw_reset();   // 回写读时等：旧窗口的保护随映射一起没了，槽表清空（enable 的回调与开关保留，新会话照样武装）
    atomic_store_explicit(&g_track_unreliable, 0, memory_order_release);
    log_inval_end();
    table_write_end();
    pthread_mutex_unlock(&g_slot_mu);
    unmap_alias(list);
}
// Wait for this page to leave BUSY. Returns 1 = it has left; 0 = waited past the limit (reported red once). Usable in a signal handler: only atomic reads, dirty_tick and sched_yield
static int busy_wait(range_t *r, uintptr_t p) {
    uint64_t t0 = 0;
    for (unsigned n = 1; atomic_load(&r->state[p]) == PG_BUSY || atomic_load(&r->state[p]) == PG_BUSY_WRITABLE; n++) {
        if (n & 0x3ff) continue;
        uint64_t now = dirty_tick(); if (!t0) t0 = now;
        uint64_t num = g_tb_den ? g_tb_num : 1, den = g_tb_den ? g_tb_den : 1;
        if ((now - t0) * num / den > (uint64_t)BUSY_WAIT_MS * 1000000ull) {
            if (!atomic_exchange(&g_busy_red, 1)) LOG("【红】 dirty-page tracking: page %p stuck 'busy' for over %d ms (the thread changing its protection has not finished), no longer waiting", (void *)(r->base + (p << g_shift)), BUSY_WAIT_MS);
            return 0; }
        sched_yield();
    }
    return 1;
}
static int live_at(int i) { return atomic_load_explicit(&rg(i)->live, memory_order_acquire); }
// The registered range that holds all of [a, a+len) (used for a texture's tracking / protection / dirty check)
static range_t *find_span_scan(uintptr_t a, size_t len) {
    int n = atomic_load(&g_nr);
    for (int i = 0; i < n; i++) { range_t *r = rg(i); if (live_at(i) && a >= r->base && a + len <= r->end) return r; }
    return NULL;
}
// ---- find_span：查有序索引，不行就退回线性扫（索引的结构与并发说明见前面 span_ent 一节）----
// 不进信号路径：on_fault 自己扫，不走 find_span。
// 读者的计数是线程自己的（回放线程打印读数时读到的是它自己的），不用原子量。
static _Thread_local uint64_t g_span_idx_hits, g_span_scans, g_span_nodes;
void nvn_dirty_span_stats(uint64_t *idx_hits, uint64_t *scans, uint64_t *nodes) { *idx_hits = g_span_idx_hits; *scans = g_span_scans; *nodes = g_span_nodes; }
// 单测钩子（默认空，零开销）：单测编译时换成「在索引读完、复查代际之前插进一次写者操作」，确定性地走到复查不一致的那条路。
#ifndef NVN_DIRTY_SPAN_AFTER_QUERY
#define NVN_DIRTY_SPAN_AFTER_QUERY() ((void)0)
#endif
// 装得下 [a, endq) 的现存范围里槽号最小的；没有则 SPAN_NONE。读到半改状态的索引时返回值没有意义（调用方复查代际后丢掉），但不会越界。
static uint32_t span_query(uintptr_t a, uintptr_t endq, unsigned *nodes) {
    const int n = atomic_load_explicit(&g_span_n, memory_order_acquire);
    int slo[SPAN_STACK], shi[SPAN_STACK], sp = 0;
    uint32_t best = SPAN_NONE; unsigned visited = 0;
    if (n > 0) { slo[0] = 0; shi[0] = n; sp = 1; }
    while (sp > 0) {
        int lo = slo[--sp], hi = shi[sp];
        while (lo < hi) {
            const int mid = (lo + hi) >> 1; const span_ent *e = span_at(mid);
            visited++;
            if (atomic_load_explicit(&e->sm, memory_order_relaxed) < endq) break;   // 这棵子树里没有谁的 end 够得着：整棵剪掉
            if (span_base(e) > a) { hi = mid; continue; }   // 根和右子树的起点都在 a 之后：只看左边
            if (span_end(e) >= endq) { const uint32_t s = span_slot(e); if (s < best) best = s; }   // 根装得下
            if (mid + 1 < hi) { slo[sp] = mid + 1; shi[sp++] = hi; }   // 右子树留着以后看（里面的起点要逐个比）
            hi = mid;   // 左子树的起点都 ≤ 根的起点 ≤ a，继续往左
        }
    }
    *nodes = visited;
    return best;
}
static range_t *find_span(uintptr_t a, size_t len) {
    if (len && a + len >= a) {   // 零长度（nvn_dirty_tracked 会带 0 进来）和地址回绕：线性扫的比较自有语义，交给它，不在索引里重新发明
        const uint64_t epoch = atomic_load_explicit(&g_table_epoch, memory_order_acquire);
        if (!(epoch & 1) && !atomic_load_explicit(&g_span_off, memory_order_relaxed)) {   // 奇数 = 有写者正在改表（含索引）：不信索引
            unsigned nodes = 0;
            const uint32_t slot = span_query(a, a + len, &nodes);
            NVN_DIRTY_SPAN_AFTER_QUERY();
            atomic_thread_fence(memory_order_acquire);   // 读索引的那些 load 不能挪到下面这次代际复查之后
            if (atomic_load_explicit(&g_table_epoch, memory_order_relaxed) == epoch) {   // 整个查询期间表没变：答案（含「没有」）与线性扫在这张表上的逐位相同
                g_span_idx_hits++; g_span_nodes += nodes;
                return slot == SPAN_NONE ? NULL : rg((int)slot);
            }
        }
    }
    g_span_scans++;
    return find_span_scan(a, len);
}
// 分块边界：按绝对地址网格（块号 = 绝对页号 ÷ CP），首末块截在池边界内。返回池内页号。
// 加保护、缺页解保护、宿主写前解除、范围销毁四条路径都必须用它，否则仍会制造页级碎片。
// 不按池起点对齐：安卓等 Linux 系内核不合并改保护切出的相邻段（见上面 g_chunk_pages），按池起点对齐时，池销毁后同一段内存
//   再登记成起点不同的池，内部切点整批换位置，切点随池生灭无上界累积，段数涨到上限后缺页解保护回 ENOMEM。落在固定网格上后，
//   池内部的切点只可能是网格点：跟踪造成的段数 ≤ 受跟踪字节 ÷ 块大小 + 每个不同池边界 2 个，与运行时长无关。
//   池边界不在网格上时，边上那一块只到池边界为止（不越界保护相邻内存）。cp = 0（逐页，苹果路径）不变。
static uintptr_t chunk_first_page(range_t *r, uintptr_t p) {
    uint32_t cp = atomic_load(&g_chunk_pages);
    if (!cp) return p;
    const uintptr_t b = r->base >> g_shift, f = (b + p) / cp * cp;
    return f > b ? f - b : 0;
}
static uintptr_t chunk_last_page(range_t *r, uintptr_t p) {
    uint32_t cp = atomic_load(&g_chunk_pages);
    if (!cp) return p;
    uintptr_t npg = (r->end - r->base) >> g_shift;
    if (!npg) return p;
    const uintptr_t b = r->base >> g_shift, last = (b + p) / cp * cp + cp - 1 - b;
    return last < npg - 1 ? last : npg - 1;
}
// 追加一条事件（缺页路径可调：只有原子操作）。先把槽的 seq 清 0（读者见 0 = 正在写），写区间，最后发布 seq = 下标 + 1。
static void log_append(dirty_log *lg, uintptr_t a, uintptr_t b) {
    // 入口先记「已开始」：读方看到 ser 增加、pub 还没跟上，就知道不能拿这一笔的解析结果给下一笔。
    // acq_rel：后面的槽写 / mprotect 不能跑到这次自增前面（写方先发布日志、再让页变可写）。
    atomic_fetch_add_explicit(&g_log_ser, 1, memory_order_acq_rel);
    const uint64_t i = atomic_fetch_add_explicit(&lg->head, 1, memory_order_acq_rel);
    __typeof__(&lg->ev[0]) e = &lg->ev[i % lg->cap];
    atomic_store_explicit(&e->seq, 0, memory_order_relaxed);
    atomic_thread_fence(memory_order_release);
    atomic_store_explicit(&e->a, a, memory_order_relaxed);
    atomic_store_explicit(&e->b, b, memory_order_relaxed);
#ifdef S2A_TEST_DIRTY_LOG
    // 测试钩子：停在「ser 已加、槽已占、区间已写、seq 还没发布」——发布前的最后一刻，核此刻读者看到 settled=0、读日志也读不到这一条。生产构建不编。
    void nvn_dirty_test_log_append_mid(void) __attribute__((weak));
    if (nvn_dirty_test_log_append_mid) nvn_dirty_test_log_append_mid();
#endif
    atomic_store_explicit(&e->seq, i + 1, memory_order_release);
    atomic_fetch_add_explicit(&g_log_pub, 1, memory_order_release);
}
// 整段解除 first..last（含）：成功则整段记脏（代际推进）——共享块的另一半也必须看到写入，
// 否则只更新发起方会让同块内另一张纹理读到旧内容（维护者指出的“两张纹理共块”反例）。
// 先逐页认领（PROT→BUSY、NONE→BUSY_WRITABLE），挡住并发的加保护，再整段 mprotect：
// 不能 mprotect 完再无条件写状态——另一线程刚把某页 NONE→BUSY→mprotect(READ)，本线程再写 NONE
// 就留下“状态可写、内存只读”的漏检（维护方审 11-04 第 7 条）。
// ---- ENOMEM 安全阀 ----
// 缺页解保护撞上段数上限（mprotect 回 ENOMEM）：独占池走上面的整段重试；有别名的池（别的池也盖着这些页）不能整段重试，原先直接
//   返回「没处理」→ 写入 SIGSEGV 崩溃。这里改为解「这一块两侧相连的整串只读页」：只读页与可写页 / 不可访问页之间必然是段边界，
//   整串解除只改已有各段的权限、不用切段。整串推进代际（记脏）、追加日志；别名池的状态还是只读、查不准，置全局不可靠（查询一律按写过答，
//   用到时重传）；这个池停跟踪（off：不再加保护、不再往上切段）。每次报红：它只保证不崩，不是修好，段数的根因在切点（见 chunk_first_page 的固定网格）。
// 调用时 first..last 已由本线程认领（BUSY / BUSY_WRITABLE），代际已推、日志已追加。失败（串两端碰到池边界不是段边界等）：
//   把多认领的页退回 PROT，返回 0，按原路径报红。缺页路径可调：只有原子操作、mprotect 和栈上缓冲的 read。
static _Atomic uint64_t g_valve_n;
uint64_t nvn_dirty_valve_count(void) { return atomic_load(&g_valve_n); }
// 进程当前的段数（/proc/self/maps 行数）；读不到（苹果、无 /proc）为 -1。noinline：4 KB 缓冲只在真调到时占栈
__attribute__((noinline)) static long vma_count(void) {
    int fd = open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    char buf[4096]; long n = 0; ssize_t k;
    while ((k = read(fd, buf, sizeof buf)) > 0) for (ssize_t i = 0; i < k; i++) n += buf[i] == '\n';
    close(fd);
    return n;
}
static int unprotect_valve(range_t *r, uintptr_t first, uintptr_t last) {
    const uintptr_t npg = (r->end - r->base) >> g_shift;
    atomic_store(&r->off, 1);   // 先置：并发的加保护从此跳过这个池，不再往上切段
    tracking_mark_unreliable();   // 变可写之前让全部查询走保守（别名池那边的页状态还是只读）
    uintptr_t lo = first, hi = last;
    while (lo) { uint8_t st = PG_PROT; if (!atomic_compare_exchange_strong(&r->state[lo - 1], &st, PG_BUSY)) break; lo--; }
    while (hi + 1 < npg) { uint8_t st = PG_PROT; if (!atomic_compare_exchange_strong(&r->state[hi + 1], &st, PG_BUSY)) break; hi++; }
    const uintptr_t begin = r->base + (lo << g_shift), end = r->base + ((hi + 1) << g_shift);
    {   // 同主路径：日志与代际都在变可写之前
        dirty_log *lg = atomic_load_explicit(&r->log, memory_order_acquire);
        if (lg) log_append(lg, begin, end);
    }
    const uint64_t g = atomic_fetch_add(&g_now, 1) + 1;
    for (uintptr_t k = lo; k <= hi; k++) atomic_store(&r->gen[k], g);
    last_max(r, g);
    if (mp(begin, end - begin, PROT_READ | PROT_WRITE, MP_FAULT)) {
        for (uintptr_t k = lo; k < first; k++) atomic_store(&r->state[k], PG_PROT);
        for (uintptr_t k = last + 1; k <= hi; k++) atomic_store(&r->state[k], PG_PROT);
        return 0;
    }
    for (uintptr_t k = lo; k <= hi; k++) atomic_store(&r->state[k], PG_NONE);
    const uint64_t nth = atomic_fetch_add(&g_valve_n, 1) + 1;
    LOG("【红】 dirty-page tracking: 安全阀第 %llu 次：解保护撞上段数上限（ENOMEM），进程当前段数 %ld；整串解除 [%p,%p)（%zu 页）并记脏，"
        "池 [%p,%p)（%zu 页，有别名）停跟踪、全部查询转保守（用到时重传）。这不是修好：段数为什么涨到上限要接着查",
        (unsigned long long)nth, vma_count(), (void *)begin, (void *)end, (size_t)(hi - lo + 1),
        (void *)r->base, (void *)r->end, (size_t)npg);
    return 1;
}
static int unprotect_span_pages(range_t *r, uintptr_t first, uintptr_t last, enum mp_cause cause) {
    const int whole = !first && last + 1 == (r->end - r->base) >> g_shift;
    const uintptr_t limit = last;
next_run:
    for (uintptr_t k = first; k <= last; ) {
        uint8_t st = atomic_load(&r->state[k]);
        if (st == PG_PROT) { if (!atomic_compare_exchange_strong(&r->state[k], &st, PG_BUSY)) continue; }
        else if (st == PG_NONE) { if (!atomic_compare_exchange_strong(&r->state[k], &st, PG_BUSY_WRITABLE)) continue; }
        else if (st == PG_WAIT || st == PG_WAIT_RO) {
            // 整块解防遇到保留页，先发布已认领的前缀，跳过保留页再处理后缀。
            if (k == first) { first = ++k; continue; }
            last = k - 1;
            break;
        }
        else {
            if (!busy_wait(r, k)) {   // 别人正在改且等超时：把已认领的页按认领前状态回退，不能留下永久 BUSY
                for (uintptr_t j = first; j < k; j++) {
                    uint8_t js = atomic_load(&r->state[j]);
                    if (js == PG_BUSY) atomic_store(&r->state[j], PG_PROT);
                    else if (js == PG_BUSY_WRITABLE) atomic_store(&r->state[j], PG_NONE);
                }
                return 0;
            }
            continue;   // 等完要回头重判并认领这一页：直接往下走它就没被认领，别的线程可再认领它，后面的整段 mprotect / 发布 / 回退会盖掉别人的认领
        }
        k++;
    }
    if (first > last) return 1;
    uintptr_t begin = r->base + (first << g_shift), end = r->base + ((last + 1) << g_shift);
    {   // 局部解防和整段重试各自在变可写前追加 [begin, end)，重复覆盖只会让消费方多核对。
        dirty_log *lg = atomic_load_explicit(&r->log, memory_order_acquire);
        if (lg) log_append(lg, begin, end);
    }
    // 写代号在变可写之前发布：mprotect 落地后别的线程写这页不再缺页，若代号等到之后才推，空窗里的写就在「代号没变」时已进内存——
    //   查询（nvn_dirty_since_span 不看 BUSY）说没写过，打包贴图后台哈希据此定 PH_OK、哈希收进了新字节，之后按哈希判「没变」不重传，GPU 一直是旧内容（无声坏图）。
    //   提前推只会让失败回退的这段多一次保守重传。
    const uint64_t g = atomic_fetch_add(&g_now, 1) + 1;
    for (uintptr_t k = first; k <= last; k++) atomic_store(&r->gen[k], g);
    last_max(r, g);
    if (cause == MP_FAULT || cause == MP_PROACTIVE) {
        atomic_fetch_add_explicit(&r->mp_faults, 1, memory_order_relaxed);
        const uintptr_t wlo = atomic_load_explicit(&r->widen_lo, memory_order_relaxed);
        const uintptr_t whi = atomic_load_explicit(&r->widen_hi, memory_order_relaxed);
        if (whi > wlo && last >= wlo && first < whi) {
            uint32_t cd = atomic_load_explicit(&r->rearm_cooldown, memory_order_relaxed);
            uint32_t next_cd = cd < REARM_COOLDOWN_MAX ? (cd ? cd * 2u : REARM_COOLDOWN_BASE * 2u) : REARM_COOLDOWN_MAX;
            if (next_cd > REARM_COOLDOWN_MAX) next_cd = REARM_COOLDOWN_MAX;
            atomic_store_explicit(&r->rearm_cooldown, next_cd, memory_order_relaxed);
            atomic_store_explicit(&r->widen_hi, 0, memory_order_relaxed);
            atomic_fetch_add_explicit(&g_widen_bad_hits, 1, memory_order_relaxed);
        }
    }
    int error = mp(begin, end - begin, PROT_READ | PROT_WRITE, cause);
    if (error) {
        const int retry = !whole && cause == MP_FAULT && error == ENOMEM &&
                          (begin != r->base || end != r->end) && !atomic_load(&r->aliases);
        if (!retry && !whole && cause == MP_FAULT && error == ENOMEM && atomic_load(&r->aliases) && unprotect_valve(r, first, last)) {
            if (last < limit) { first = last + 2; last = limit; goto next_run; }
            return 1;
        }
        if (retry) atomic_fetch_add(&g_local_fault_unprotects, 1);
        else tracking_mark_unreliable();
        // 按认领前状态回退。跨 VMA 的 mprotect 可能已改过局部页，重试期间仍禁止读旧代际。
        for (uintptr_t k = first; k <= last; k++) {
            uint8_t st = atomic_load(&r->state[k]);
            if (st == PG_BUSY) atomic_store(&r->state[k], PG_PROT);
            else if (st == PG_BUSY_WRITABLE) atomic_store(&r->state[k], PG_NONE);
        }
        // 局部改保护可能需要拆 VMA。退还本段认领后，用同一套逐页认领把独占登记区一次恢复可写。
        // 整段不再扩大。即使重试在认领时超时，也要在退出保守查询前置永久标记。
        if (!retry) return 0;
        int recovered = unprotect_span_pages(r, 0, ((r->end - r->base) >> g_shift) - 1, cause);
        if (!recovered) tracking_mark_unreliable();
        atomic_fetch_sub(&g_local_fault_unprotects, 1);
        return recovered;
    }
    for (uintptr_t k = first; k <= last; k++) atomic_store(&r->state[k], PG_NONE);
    if (last < limit) { first = last + 2; last = limit; goto next_run; }
    return 1;
}
// mprotect 作用于宿主页，而页代际属于各自的槽。共享范围只解除本次请求的页，
// 让外层扫描能对每个受影响的活槽记账。独占范围保留整块解防。
// 缺页和普通写准备共享同一准入计数，遍历完所有重叠槽才退出。
// 高位选槽表发布阶段，低位计在途遍历。读者始终可以进入，不等槽表写者。
#define FAULT_PHASE (1u << 31)
_Static_assert(ATOMIC_INT_LOCK_FREE == 2, "fault admission must be lock-free");
static _Atomic unsigned g_fault_walks;

static unsigned fault_phase_bit(unsigned state) { return (state & FAULT_PHASE) ? 2u : 1u; }

// 只有持槽表锁的普通线程切阶段。先为下一阶段备好这一槽，再用一次 CAS 同时
// 确认旧读者为零并切换。CAS 后进入的读者按新表走，不会访问已注销的槽。
static void publish_fault_slot(range_t *r, int adding) {
    unsigned phase = atomic_load(&g_fault_walks) & FAULT_PHASE;
    unsigned old_bit = fault_phase_bit(phase);
    atomic_store(&r->fault_mask, adding ? (3u ^ old_bit) : old_bit);
    for (;;) {
        unsigned expected = phase;
        if (atomic_compare_exchange_strong(&g_fault_walks, &expected, phase ^ FAULT_PHASE)) break;
#ifdef S2A_TEST_DIRTY_LOG
        extern void nvn_dirty_test_fault_drain_wait(void);
        nvn_dirty_test_fault_drain_wait();
#endif
        sched_yield();
    }
    atomic_store(&r->fault_mask, adding ? 3u : 0u);
}
static int unprotect_chunk(range_t *r, uintptr_t p) {
    if (atomic_load(&r->aliases)) return unprotect_span_pages(r, p, p, MP_FAULT);
    return unprotect_span_pages(r, chunk_first_page(r, p), chunk_last_page(r, p), MP_FAULT);
}
// Unprotect one page of a range: if protected, unprotect and stamp it; if another thread is changing its protection, wait for it to finish and look again -- if the other side was setting read-only, the page is PROT after the wait and still has to be unprotected
// (an unprotect-before-write never reaches the fault handler, so it must be done here). Returns 1 = this page is managed by this module; 0 = it is not, or the wait on BUSY timed out
static int rwp_recent_off(uintptr_t pg);
static int release_page(range_t *r, uintptr_t p, _Atomic uint64_t *count) {
    for (;;) {
        uint8_t st = atomic_load(&r->state[p]);
        if (st == PG_WAIT || st == PG_WAIT_RO) return 1;
        if (st == PG_NONE) return atomic_load(&r->gen[p]) != 0 || (g_alias_map && rwp_recent_off(r->base + (p << g_shift)));   // already writable (another thread just unprotected it) -> re-execute; pages never protected are not ours
        if (st == PG_PROT) {
            if (!unprotect_chunk(r, p))
                return 0;   // 未确认解防成功，不能声称已处理
            if (count) atomic_fetch_add(count, 1);
            return 1;
        }
        if (!busy_wait(r, p)) return 0;   // another thread is changing its protection: wait, then look again
    }
}
// ---- 页陷阱槽表（两张，共用缺页入口 rw_fault）----
// g_rwp：回写读时等（开关 nvk_lwb_readwait，登记与放行在 rp_exec.c）。每槽一宿主页。普通线程在 g_slot_mu 下武装、延长和解除；
//   信号路径只能按完整代号认领。同页的新提交延长 fence，不会提前放开旧提交覆盖的其它页。提交后客体地址保持 PROT_NONE，
//   完成线程经共享别名写入，发布完成序号后再解除。改保护：武装走 MP_READWAIT（不被下面落回陷阱的跳过逻辑挡），解除走 MP_REARM（跳过落回陷阱盖着的页）。
// g_rw：GPU 写完不主动落回的贴图窗口（苹果直连，#2560，nvn_dirty_lw_*）。按段，st 状态机：0 空 1 占位 2 武装 3 解除中 4 已解除、别名映射待放；
//   占槽只经 rw_slot（同步推进 g_rw_hw），扫描只到 g_rw_hw，st = 4 不是空槽（等 nvn_dirty_lw_reap 放别名）。
// 过期缺页：本线程缺页时页还是陷阱，等缺页处理查槽表时已被别的线程解除（槽已空、页已恢复）。不靠登记表、不靠时间窗，直接核这个地址
//   当下可不可读：往自管的非阻塞管道写 1 字节（内核拷贝，不可读返回 EFAULT、不发信号；write / read 都是异步信号安全的）。
//   可读 → 重执行一定读得到（若又被武装，那是一次新的合法缺页）；不可读 → 不是过期缺页，交原路径（真非法访问照常崩）。只认跟踪范围里的地址。
//   原先是「武装过的页」登记表 g_rw_seen（4096 页、整局只增不减）：一局武装过的不同页超过 4096 后新页登不进、查不到，宿主线程（回放线程
//   同步池镜像）读到刚解除的页就按真非法访问崩掉（#3348 鸿蒙 Mate 90 Pro Max，约 11 分钟崩；那局每秒武装 / 解除约 2000–3700 段）。
enum { RW_N = NVN_LW_RD_CAP + NVN_LW_WO_CAP + 32, RW_WAIT_US = 100000 };
typedef struct { _Atomic int st; uintptr_t lo, hi; range_t *r; uint64_t fence;   // g_rw 一槽（只有落回陷阱）：st 见段首
    int lw, wo; _Atomic int req, ev; uint8_t *alias; uint64_t off; _Atomic uintptr_t tlo, thi; } rw_t;   // lw = 1：落回读陷阱（nvn_dirty_lw_*）；req：0 没人要 1 要落回 2 已有人在落；ev：谁要的（NVN_LW_EV_*）；alias：同物理页的可读写映射；off：解除时刻
static rw_t g_rw[RW_N];
typedef struct {
    _Atomic uint64_t tag, fence;   // 0 空，1 正在改保护，>=2 唯一代号
    _Atomic uintptr_t page;
    range_t *r;
} rwp_t;
static rwp_t g_rwp[RW_N];
static uint64_t g_rwp_tag = 1;
static _Atomic int g_rwp_live;
static _Atomic int g_rw_on, g_rw_live, g_rw_hw;   // g_rw_hw：用过的最高槽号 + 1（扫描只到这里）
static _Atomic uint64_t g_lw_epoch;   // 武装 / 解除一次加一：读方的别名缓存按它作废
static int (*g_lw_backend)(void); static void (*g_lw_poke)(void);
static int g_rw_probe[2] = {-1, -1};   // 可读探针用的管道（读端、写端），开读时等 / 落回读陷阱时建一次
static int (*g_rw_done)(uint64_t fence);   // 这次提交做完且已落地（完成序号落在它之后）；信号里调：只读原子量
static _Atomic uint64_t g_rw_st[NVN_DIRTY_RW_ST_N];
static _Atomic int g_rw_to_red;
static void rw_reset(void) { for (int i = 0; i < RW_N; i++) { atomic_store(&g_rw[i].st, 0); g_rw[i].lw = 0; atomic_store(&g_rwp[i].tag, 0); } atomic_store(&g_lw_live, 0); atomic_store(&g_lw_wo_live, 0); atomic_store(&g_rw_live, 0); atomic_store(&g_rwp_live, 0); atomic_store(&g_rw_to_red, 0);
}
static void rw_probe_init(void);
// 看门现场（出图停住 / 崩溃时 crash.c 打完线程表后调）里的读时等一行：缺页各分支累计与最近缺页地址，隔一会儿看两次就知道在哪一支打转（#3309）。
//   安卓 / 鸿蒙这个登记口没有别的主人；苹果由 Metal 后端占着（只许一个主人），读时等在苹果也不开，不挂
void nvn_dirty_rw_stall_dump(void) {
    uint64_t v[NVN_DIRTY_RW_ST_N]; nvn_dirty_rw_stats(v);
    LOG("看门现场：回写读时等 活槽 %d；武装 %llu、没武装成 %llu、真等 %llu 次、超时 %llu、RW_LOCKED_FAULT %llu、过期重执行 %llu；"
        "缺页 %llu 次（落回陷阱 %llu、命中槽 %llu、解不开交还 %llu、跟踪范围里不可读 %llu、不归这里 %llu），最近缺页 0x%llx",
        atomic_load(&g_rwp_live), (unsigned long long)v[NVN_DIRTY_RW_ARM], (unsigned long long)v[NVN_DIRTY_RW_SKIP], (unsigned long long)v[NVN_DIRTY_RW_WAIT_N],
        (unsigned long long)v[NVN_DIRTY_RW_TIMEOUT], (unsigned long long)v[NVN_DIRTY_RW_HOST], (unsigned long long)v[NVN_DIRTY_RW_STALE],
        (unsigned long long)v[NVN_DIRTY_RW_FAULT], (unsigned long long)v[NVN_DIRTY_RW_LW], (unsigned long long)v[NVN_DIRTY_RW_SLOT], (unsigned long long)v[NVN_DIRTY_RW_GIVEUP],
        (unsigned long long)v[NVN_DIRTY_RW_UNREADABLE], (unsigned long long)v[NVN_DIRTY_RW_OTHER], (unsigned long long)v[NVN_DIRTY_RW_LAST_ADDR]);
}
#if !defined(__APPLE__)
// 弱引用 s2a_crash_wait_dump_register（runtime/src/direct_host.c 提供；安卓宿主单测只链本文件，没有它）
extern void s2a_crash_wait_dump_register(void (*fn)(void)) __attribute__((weak));   // runtime/src/direct_host.c；只链本文件的单测没有它
#endif
void nvn_dirty_rw_enable(int (*done)(uint64_t fence)) {
    if (done) rw_probe_init();
#if !defined(__APPLE__)
    if (done && s2a_crash_wait_dump_register) s2a_crash_wait_dump_register(nvn_dirty_rw_stall_dump);
#endif
    g_rw_done = done; atomic_store(&g_rw_on, done != NULL);
}
void nvn_dirty_rw_stats(uint64_t *out) { for (int i = 0; i < NVN_DIRTY_RW_ST_N; i++) out[i] = atomic_load(&g_rw_st[i]); }
static void rw_probe_mk(void) {
    int p[2]; if (pipe(p)) return;
    for (int i = 0; i < 2; i++) { fcntl(p[i], F_SETFL, fcntl(p[i], F_GETFL) | O_NONBLOCK); fcntl(p[i], F_SETFD, FD_CLOEXEC); }
    g_rw_probe[0] = p[0]; __atomic_store_n(&g_rw_probe[1], p[1], __ATOMIC_RELEASE);
}
static void rw_probe_init(void) { static pthread_once_t once = PTHREAD_ONCE_INIT; pthread_once(&once, rw_probe_mk); }   // 非信号路径（enable）调；建一次
static int rw_readable(uintptr_t a) {   // a 这一刻可读；信号里调
    const int w = __atomic_load_n(&g_rw_probe[1], __ATOMIC_ACQUIRE), r = g_rw_probe[0]; if (w < 0) return 0;
    for (int k = 0; k < 2; k++) {
        const ssize_t n = write(w, (const void *)a, 1);
        if (n == 1) { char c; (void)!read(r, &c, 1); return 1; }
        if (n < 0 && errno == EAGAIN) { char b[256]; while (read(r, b, sizeof b) > 0) {} continue; }   // 管道满（别的线程的字节没取走）：倒空再试
        return 0;   // EFAULT：当下不可读
    }
    return 0;
}
// 把第 lo..hi 页按协议认领后改保护：arm = 1 设 PROT_NONE，2 设只读（写陷阱），0 按认领到的状态恢复。连续同状态的页一次 mprotect，再把状态还回去
static int rw_protect(range_t *r, uintptr_t lo, uintptr_t hi, int arm) {
    for (uintptr_t k = lo; k <= hi; ) {
        uint8_t st = atomic_load(&r->state[k]);
        const uint8_t want = st;
        if (st == PG_NONE) { if (!atomic_compare_exchange_strong(&r->state[k], &st, PG_BUSY_WRITABLE)) continue; }
        else if (st == PG_PROT) { if (!atomic_compare_exchange_strong(&r->state[k], &st, PG_BUSY)) continue; }
        else { if (arm) { atomic_fetch_add(&g_rw_st[NVN_DIRTY_RW_SKIP], 1); return 0; } if (!busy_wait(r, k)) return 0; continue; }
        uintptr_t e = k;
        while (e < hi) {
            uint8_t s2 = atomic_load(&r->state[e + 1]);
            if (s2 != want) break;
            if (!atomic_compare_exchange_strong(&r->state[e + 1], &s2, want == PG_NONE ? PG_BUSY_WRITABLE : PG_BUSY)) break;
            e++;
        }
        const int rc = mp(r->base + (k << g_shift), (e - k + 1) << g_shift, arm == 2 ? PROT_READ : arm ? PROT_NONE : want == PG_NONE ? PROT_READ | PROT_WRITE : PROT_READ, arm ? MP_READWAIT : MP_REARM);
        for (uintptr_t j = k; j <= e; j++) atomic_store(&r->state[j], want);
        if (rc != 0) return 0;
        k = e + 1;
    }
    return 1;
}
static void rw_off(rw_t *q) {   // 3 -> 4。别名映射别的线程可能正读着：只记时刻，过后由 nvn_dirty_lw_reap 放
    atomic_fetch_sub(&g_rw_live, 1);
    atomic_fetch_sub(&g_lw_live, 1); if (q->wo) atomic_fetch_sub(&g_lw_wo_live, 1); q->off = dirty_tick(); atomic_fetch_add(&g_lw_epoch, 1); atomic_store(&q->st, 4);
}
static int rw_disarm(rw_t *q) {   // 2 -> 3 的人解除；信号里也调
    int two = 2;
    if (!atomic_compare_exchange_strong(&q->st, &two, 3)) return 0;
    range_t *r = q->r;
    if (atomic_load(&r->live)) rw_protect(r, (q->lo - r->base) >> g_shift, (q->hi - 1 - r->base) >> g_shift, 0);
    rw_off(q);
    return 1;
}
static void rw_disarm_range(uintptr_t a, uintptr_t e) {   // 与 [a, e) 有交的落回陷阱全解除（宿主写前、池销毁前、换底前）
    if (!atomic_load(&g_rw_live)) return;
    for (int i = 0, hw = atomic_load(&g_rw_hw); i < hw; i++) { rw_t *q = &g_rw[i]; if (atomic_load(&q->st) == 2 && q->lo < e && q->hi > a) rw_disarm(q); }
}
void *nvn_dirty_rw_alias(const void *addr, size_t len) {
    if (!g_alias_map || !rw_nowait || !len) return (void *)addr;
    pthread_mutex_lock(&g_slot_mu);
    range_t *r = find_span((uintptr_t)addr, len);
    void *p = r && r->alias ? (uint8_t *)r->alias->ptr + ((uintptr_t)addr - r->base) : (void *)addr;
    pthread_mutex_unlock(&g_slot_mu);
    return p;
}
void nvn_dirty_rw_written(const void *addr, size_t len) {
    if (!g_alias_map || !rw_nowait || !len) return;
    const uintptr_t a = (uintptr_t)addr, end = a + len;
    pthread_mutex_lock(&g_slot_mu);
    for (int i = 0; i < atomic_load(&g_nr); i++) {
        range_t *r = rg(i);
        if (!live_at(i) || end <= r->base || a >= r->end) continue;
        uintptr_t lo = a < r->base ? r->base : a, hi = end > r->end ? r->end : end;
        dirty_log *lg = atomic_load(&r->log);
        if (lg) log_append(lg, lo, hi);
        uint64_t g = atomic_fetch_add(&g_now, 1) + 1;
        for (uintptr_t k = (lo - r->base) >> g_shift; k <= (hi - 1 - r->base) >> g_shift; k++) {
            uint64_t old = atomic_load(&r->gen[k]);
            while (old < g && !atomic_compare_exchange_weak(&r->gen[k], &old, g)) {}
        }
        last_max(r, g);
    }
    pthread_mutex_unlock(&g_slot_mu);
}

// 刚解除的页：另一线程的写缺页可能已在路上，RW_OFF_RECENT_MS 内认作「我们的」并重执行；过了窗口的真写故障交还故障处理器，
//   不按整局的 g_rw_seen 认（一页武装过一次就永远吞写故障，真只读页会无限重执行）。每槽记最近一次解除，信号里只读原子量
enum { RW_OFF_RECENT_MS = 100 };
static _Atomic uintptr_t g_rwp_off_pg[RW_N];
static _Atomic uint64_t g_rwp_off_t[RW_N];
static int rwp_recent_off(uintptr_t pg) {
    const uint64_t now = dirty_tick(), num = g_tb_den ? g_tb_num : 1, den = g_tb_den ? g_tb_den : 1;
    for (int i = 0; i < RW_N; i++) {
        if (atomic_load(&g_rwp_off_pg[i]) != pg) continue;
        const uint64_t t = atomic_load(&g_rwp_off_t[i]);
        if (now >= t && (now - t) * num / den < (uint64_t)RW_OFF_RECENT_MS * 1000000ull) return 1;
    }
    return 0;
}
// 返回 1 = 已解除；0 = 不归本线程（代号变了 / 别人在解）；-1 = 改保护失败（页仍 PROT_NONE，代号放回）
static int rwp_disarm(rwp_t *q, uint64_t tag) {
    if (tag < 2 || !atomic_compare_exchange_strong(&q->tag, &tag, 1)) return 0;
    range_t *r = q->r;
    uintptr_t pg = atomic_load(&q->page), k = (pg - r->base) >> g_shift;
    int ro = atomic_load(&r->state[k]) == PG_WAIT_RO;
    if (mp(pg, g_pg, ro ? PROT_READ : PROT_READ | PROT_WRITE, MP_REARM)) {
        if (!atomic_exchange(&g_disarm_red, 1)) LOG("【红】 RW_DISARM_FAILED page=%p fence=%llu", (void *)pg, (unsigned long long)q->fence);
        atomic_store(&q->tag, tag);
        return -1;
    }
    atomic_store(&r->state[k], ro ? PG_PROT : PG_NONE);
    atomic_store(&g_rwp_off_t[q - g_rwp], dirty_tick());
    atomic_store(&g_rwp_off_pg[q - g_rwp], pg);
    atomic_fetch_sub(&g_rwp_live, 1);
    atomic_store(&q->tag, 0);
    return 1;
}
// 作用域内（完成线程 / 持回放锁）等不了回写落地：nvn_dirty_rw_prep 会直接返回，调用方的等待循环会空转。
//   报红后把与 [a, e) 共页的保护强拆（这一笔可能读到旧值，红线具名），调用方继续。持 g_slot_mu
static void rwp_force_off(uintptr_t a, uintptr_t e) {
    if (!atomic_exchange(&g_drain_red, 1))
        LOG("【红】 RW_DRAIN_IN_SCOPE [%p, %p)：作用域内加池 / 销池等不了回写落地，强拆同页保护继续", (void *)a, (void *)e);
    for (int i = 0; i < RW_N; i++) {
        rwp_t *q = &g_rwp[i];
        const uint64_t tag = atomic_load(&q->tag);
        const uintptr_t pg = atomic_load(&q->page);
        if (tag >= 2 && pg < e && pg + g_pg > a) rwp_disarm(q, tag);
    }
}
// 池归还前不能撤掉仍在飞的保护或摘走完成线程将要借用的别名。
// 等待期间不持表锁，也不跨越槽表写阶段。重入后检查代际，不能误删同址新池。
static int rw_drain_pool(range_t *r) {
    const uint64_t generation = r->alias_generation;
    const uintptr_t a = r->base, e = r->end;
    while (atomic_load(&g_rwp_live)) {
        int i = 0;
        for (; i < RW_N; i++) {
            const uintptr_t pg = g_rwp[i].page;
            if (g_rwp[i].tag && pg < e && pg + g_pg > a) break;
        }
        if (i == RW_N) break;
        if (rw_nowait || rw_lock_depth) { rwp_force_off(a, e); break; }
        pthread_mutex_unlock(&g_slot_mu);
        nvn_dirty_rw_prep(a, e - a);
        pthread_mutex_lock(&g_slot_mu);
        if (!atomic_load(&r->live) || r->alias_generation != generation) return 0;
    }
    return 1;
}
static int rwp_arm_page(range_t *r, uintptr_t pg, uint64_t fence) {
    rwp_t *q = NULL;
    for (int i = 0; i < RW_N; i++) {
        rwp_t *s = &g_rwp[i];
        uint64_t tag = atomic_load(&s->tag);
        if (!tag) { if (!q) q = s; continue; }
        if (s->page != pg) continue;
        if (tag == 1 || !atomic_compare_exchange_strong(&s->tag, &tag, 1)) return 0;
        if (fence > s->fence) s->fence = fence;
        atomic_store(&s->tag, ++g_rwp_tag);
        return 1;
    }
    if (!q) return 0;
    uintptr_t k = (pg - r->base) >> g_shift;
    uint8_t st = atomic_load(&r->state[k]);
    if (st != PG_NONE && st != PG_PROT) return 0;
    if (!atomic_compare_exchange_strong(&r->state[k], &st, st == PG_PROT ? PG_WAIT_RO : PG_WAIT)) return 0;
    q->r = r; q->page = pg; q->fence = fence;
    atomic_store(&q->tag, 1);
    atomic_fetch_add(&g_rwp_live, 1);
    if (mp(pg, g_pg, PROT_NONE, MP_READWAIT)) {
        atomic_fetch_sub(&g_rwp_live, 1);
        atomic_store(&r->state[k], st);
        atomic_store(&q->tag, 0);
        return 0;
    }
    atomic_store(&q->tag, ++g_rwp_tag);
    atomic_fetch_add(&g_rw_st[NVN_DIRTY_RW_ARM], 1);
    return 1;
}
// 只由等待线程首次武装时调用。进出均持 g_slot_mu，扫描 VMA / 建映射期间放锁。
// 同池并发首用和旧指针还在借用时均退真等，不持回放锁等待完成线程。
static int rw_alias_ready(range_t *r) {
    if (!g_alias_map || !g_alias_unmap || r->aliases) return 0;
    if (!r->alias_tried) {
        r->alias_tried = 1;
        const uint64_t generation = r->alias_generation;
        const uintptr_t base = r->base;
        const size_t size = r->end - base;
        pthread_mutex_unlock(&g_slot_mu);
        rw_alias *a = calloc(1, sizeof *a);
        if (a) {
            a->base = base;
            a->size = size;
            a->ptr = g_alias_map((void *)base, size);
            if (!a->ptr) { free(a); a = NULL; }
        }
        pthread_mutex_lock(&g_slot_mu);
        if (!atomic_load(&r->live) || r->alias_generation != generation || r->aliases) {
            retire_alias(&a);
            return 0;
        }
        r->alias = a;
    }
    if (!r->alias) return 0;
    // 在别名发布前曾取走原地址的回放者须先离开作用域。之后的读者在同一把锁下只取别名。
    if (!r->alias_ready && !atomic_load(&g_alias_users)) r->alias_ready = 1;
    return r->alias_ready;
}
int nvn_dirty_rw_arm(const void *addr, size_t len, uint64_t fence) {
    uintptr_t a = (uintptr_t)addr;
    if (!atomic_load(&g_rw_on) || !len || !g_pg || len > UINTPTR_MAX - a || a + len > UINTPTR_MAX - (g_pg - 1)) return 0;
    uintptr_t lo = a & ~(g_pg - 1), last = (a + len - 1) & ~(g_pg - 1);
    if (last - lo >= RW_N * g_pg) return 0;
    pthread_mutex_lock(&g_slot_mu);
    range_t *r = find_span(lo, last - lo + g_pg);
    int ok = r && !rw_nowait && !nvn_dirty_tracking_unreliable() && rw_alias_ready(r);
    if (ok && !g_rw_done(fence)) {
        if (r->alias->fence < fence) r->alias->fence = fence;
        // 后一页失败时保留已武装前缀，调用方真等此 fence，land 会解掉前缀。
        for (uintptr_t p = lo; p <= last; p += g_pg)
            if (!rwp_arm_page(r, p, fence)) { ok = 0; break; }
    }
    pthread_mutex_unlock(&g_slot_mu);
    if (!ok) { collect_alias(); atomic_fetch_add(&g_rw_st[NVN_DIRTY_RW_SKIP], 1); }
    return ok;
}
void nvn_dirty_rw_land(uint64_t fence) {
    if (!g_alias_map) return;
    pthread_mutex_lock(&g_slot_mu);
    for (int i = 0; i < RW_N; i++) {
        rwp_t *q = &g_rwp[i];
        uint64_t tag = atomic_load(&q->tag);
        if (tag >= 2 && q->fence <= fence) rwp_disarm(q, tag);
    }
    if (fence > g_alias_done) g_alias_done = fence;
    rw_alias *list = detach_alias(g_alias_done);
    pthread_mutex_unlock(&g_slot_mu);
    unmap_alias(list);
}
// 普通宿主读写与客体同序。信号里不取锁，不借用可能被回收的区间对象。
// 返回 rwp_disarm 的结果（-1 = 改保护失败，调用方不能再重执行 / 再等）
static int rwp_wait(rwp_t *q, uint64_t tag) {
    const uint64_t fence = atomic_load(&q->fence);
    if (tag != atomic_load(&q->tag)) return 0;
    if (g_rw_done(fence)) return rwp_disarm(q, tag);
    const uint64_t t0 = dirty_tick();
    int to = 0;
    const uint64_t num = g_tb_den ? g_tb_num : 1, den = g_tb_den ? g_tb_den : 1;
    while (atomic_load(&q->tag) == tag && !g_rw_done(fence)) {
        if (!to && (dirty_tick() - t0) * num / den > (uint64_t)RW_WAIT_US * 1000ull) {
            to = 1;
            atomic_fetch_add(&g_rw_st[NVN_DIRTY_RW_TIMEOUT], 1);
            if (!atomic_exchange(&g_rw_to_red, 1)) LOG("【红】 回写读时等：等提交 %llu 落地超过 %d 毫秒，继续等", (unsigned long long)fence, RW_WAIT_US / 1000);
        }
        struct timespec ts = {0, 50000}; nanosleep(&ts, NULL);
    }
    uint64_t us = (dirty_tick() - t0) * num / den / 1000;
    atomic_fetch_add(&g_rw_st[NVN_DIRTY_RW_WAIT_N], 1);
    atomic_fetch_add(&g_rw_st[NVN_DIRTY_RW_WAIT_US], us);
    uint64_t mx = atomic_load(&g_rw_st[NVN_DIRTY_RW_WAIT_MAX]);
    while (us > mx && !atomic_compare_exchange_weak(&g_rw_st[NVN_DIRTY_RW_WAIT_MAX], &mx, us)) {}
    return rwp_disarm(q, tag);
}
void nvn_dirty_rw_prep(uint64_t addr, uint64_t len) {
    if (!len || !atomic_load(&g_rwp_live)) return;
    for (int i = 0; i < RW_N; i++) {
        rwp_t *q = &g_rwp[i];
        for (;;) {
            uint64_t tag = atomic_load(&q->tag);
            uintptr_t pg = atomic_load(&q->page);
            if (!tag || pg >= addr + len || pg + g_pg <= addr) break;
            if (tag == 1) { sched_yield(); continue; }
            // 持锁或正在完成的线程必须借别名。误用原地址不能解除整页保护。
            if (rw_nowait || rw_lock_depth) { atomic_fetch_add(&g_rw_st[NVN_DIRTY_RW_HOST], 1); return; }
            if (rwp_wait(q, tag) < 0) break;   // 解不开：不再空转，接下来的访问按缺页交还故障处理器
        }
    }
}
// ---- GPU 写完不主动落回的贴图窗口（苹果直连，#2560）----
// 真机上 GPU 画完内容就在内存里，游戏的 CPU 随时能读。原先靠「写完 30 帧一轮主动落回」顶替，绝大多数贴图从来没人读，读回 + 重排白做
//   （0100ACB0187C0000 一局 5632 次 15.6 GB，游戏读 0 次）。现在只把那段页设成不可访问：
//   · 游戏代码读（含用指针直接读，不经过任何接口——靠的是缺页，不是接口计数）：缺页里叫落回线程，等它落完、解除，再重执行。绝不先给旧内容；
//   · 游戏代码写：同样先落完再放行（它只改一部分，其余仍要是 GPU 的内容）；
//   · 宿主代码直接碰（拷贝、解码）：同样等，上限 LW_HOST_CAP_US，超时放行并报红；
//   · 系统调用拿游戏地址去读写（存档 / 发包 / 读文件进游戏内存：内核只回 EFAULT，不进缺页）：宿主取游戏内存视图前调 nvn_dirty_lw_read_prep，一直等到落完；
//     视图用完之前（同线程再取 16 段之前，GuestMemory 的视图就是这个寿命）这段登记在 g_lw_hold，期间不许再设陷阱；
//   · 直连层提交线程直接读到同页的邻居（取常量、顶点）：不等、只解除，下一帧重新设；几次以后这窗口改回主动落回；
//   · 直连层自己查内容（逐页哈希、过期账）：不放开，从同物理页的另一份映射读（nvn_dirty_lw_host）。
// 抓不到的：GPU 以外的设备直接读物理页（没有这种设备）；同一段物理页被游戏映射到别的地址再读（重映射前 nvn_dirty_lw_forget / 写前通知会先解除，重映射之后新写的不在这条保护里——有别名的范围 cnt != 1 时本来就不武装）。
enum { LW_HOST_CAP_US = 100000 };
static _Atomic uint64_t g_lw_st[NVN_LW_ST_N], g_lw_host_pc, g_lw_letgo_pc, g_lw_wo_h[NVN_LW_WO_HN]; static _Atomic int g_lw_red;
void nvn_dirty_lw_wo_hist(uint64_t *out) { for (int i = 0; i < NVN_LW_WO_HN; i++) out[i] = atomic_load(&g_lw_wo_h[i]); }
void nvn_dirty_lw_enable(void (*poke)(void), int (*backend)(void)) { if (poke) rw_probe_init(); g_lw_backend = backend; g_lw_poke = poke; atomic_store(&g_rw_on, g_rw_done != NULL || poke != NULL); }
void nvn_dirty_lw_stats(uint64_t *out) { for (int i = 0; i < NVN_LW_ST_N; i++) out[i] = atomic_load(&g_lw_st[i]); out[NVN_LW_ARMED] = (uint64_t)atomic_load(&g_lw_live); out[NVN_LW_WO_ARMED] = (uint64_t)atomic_load(&g_lw_wo_live); out[NVN_LW_HOST_PC] = atomic_load(&g_lw_host_pc); out[NVN_LW_LETGO_PC] = atomic_load(&g_lw_letgo_pc); }
static int lw_next(uintptr_t a, uintptr_t e, uintptr_t *lo, uintptr_t *hi) {   // [a, e) 里地址最低的那段武装着的落回陷阱（截到范围内）
    uintptr_t bl = e, bh = e; int ok = 0;
    for (int i = 0, hw = atomic_load(&g_rw_hw); i < hw; i++) { rw_t *q = &g_rw[i];
        if (atomic_load(&q->st) != 2 || !q->lw || q->lo >= e || q->hi <= a) continue;
        uintptr_t l = q->lo > a ? q->lo : a, h = q->hi < e ? q->hi : e; if (!ok || l < bl) { bl = l; bh = h; ok = 1; } }
    *lo = bl; *hi = bh; return ok;
}
int nvn_dirty_lw_hit(const void *p, size_t n) { uintptr_t lo, hi; return atomic_load(&g_lw_live) && n && lw_next((uintptr_t)p, (uintptr_t)p + n, &lo, &hi); }
uintptr_t nvn_dirty_lw_end(uintptr_t a) { uintptr_t lo, hi; return atomic_load(&g_lw_live) && lw_next(a, UINTPTR_MAX, &lo, &hi) && lo == a ? hi : 0; }   // a 在武装着的段里：那段的末尾；不在：0
const void *nvn_dirty_lw_host(const void *p) {   // 武装着：同一字节在别名映射里的地址；没武装：NULL（照原地址读）
    static __thread struct { uint64_t ep; uintptr_t lo, hi; ptrdiff_t d; int arm; } c;
    if (!atomic_load_explicit(&g_lw_live, memory_order_acquire)) return NULL;
    uintptr_t a = (uintptr_t)p; uint64_t ep = atomic_load(&g_lw_epoch) + 1;
    if (c.ep != ep || a < c.lo || a >= c.hi) {
        c.ep = ep; c.arm = 0; c.lo = 0; c.hi = UINTPTR_MAX;
        for (int i = 0, hw = atomic_load(&g_rw_hw); i < hw; i++) { rw_t *q = &g_rw[i]; if (atomic_load(&q->st) != 2 || !q->lw) continue;
            if (q->hi <= a) { if (q->hi > c.lo) c.lo = q->hi; } else if (q->lo > a) { if (q->lo < c.hi) c.hi = q->lo; }
            else { c.lo = q->lo; c.hi = q->hi; c.d = q->alias - (uint8_t *)q->lo; c.arm = 1; break; } }
    }
    return c.arm ? (const uint8_t *)p + c.d : NULL;
}
static void lw_touch(rw_t *q, uintptr_t a, uintptr_t e) {   // 记下碰到的是哪几页（信号里也调）
    a &= ~(g_pg - 1); e = (e + g_pg - 1) & ~(g_pg - 1); if (a < q->lo) a = q->lo; if (e > q->hi) e = q->hi;
    uintptr_t v = atomic_load(&q->tlo); while (a < v && !atomic_compare_exchange_weak(&q->tlo, &v, a)) {}
    v = atomic_load(&q->thi); while (e > v && !atomic_compare_exchange_weak(&q->thi, &v, e)) {}
}
static int lw_wait(rw_t *q, uint64_t id, int ev, uint64_t cap_us, uintptr_t a, uintptr_t e) {   // 要这段落回并等它解除；cap_us = 0：一直等。返回 1 = 落完 0 = 到上限放行（信号里也调）
    lw_touch(q, a, e);
    static const int which[] = {[NVN_LW_EV_READ] = NVN_LW_READ, [NVN_LW_EV_WRITE] = NVN_LW_WRITE, [NVN_LW_EV_HOST] = NVN_LW_HOST, [NVN_LW_EV_SYS] = NVN_LW_SYS, [NVN_LW_EV_SAVE] = NVN_LW_SYS};
    const uint64_t t0 = dirty_tick(), num = g_tb_den ? g_tb_num : 1, den = g_tb_den ? g_tb_den : 1; int to = 0, ok = 1;
    atomic_fetch_or(&q->ev, ev); atomic_fetch_add(&g_lw_st[which[ev]], 1);
    { int z = 0; atomic_compare_exchange_strong(&q->req, &z, 1); }
    if (g_lw_poke) g_lw_poke();
    for (;;) { int st = atomic_load(&q->st); if ((st != 2 && st != 3) || q->fence != id) break;
        uint64_t us = (dirty_tick() - t0) * num / den / 1000;
        if (us > LW_HOST_CAP_US && !to) { to = 1; atomic_fetch_add(&g_lw_st[NVN_LW_TIMEOUT], 1);
            if (!atomic_exchange(&g_lw_red, 1)) LOG("【红】 落回读时等：等贴图内容落回超过 %d 毫秒还没到，%s", LW_HOST_CAP_US / 1000, cap_us ? "宿主代码先放行（这次可能读到旧内容）" : "接着等（不读旧内容）"); }
        if (cap_us && us > cap_us) { ok = 0; atomic_store(&g_lw_letgo_pc, atomic_load(&g_lw_host_pc)); atomic_fetch_add(&g_lw_st[NVN_LW_LETGO], 1); rw_disarm(q); break; }
        struct timespec ts = {0, 20000}; nanosleep(&ts, NULL); }
    const uint64_t us = (dirty_tick() - t0) * num / den / 1000;
    if (q->wo) { int b = 0; while (b < NVN_LW_WO_HN - 1 && (us >> b) > 1) b++; atomic_fetch_add(&g_lw_wo_h[b], 1); atomic_fetch_add(&g_lw_st[NVN_LW_WO_WAIT], 1); }   // 写陷阱：等了多久按 2 的幂分桶（算 p95）
    atomic_fetch_add(&g_lw_st[NVN_LW_WAIT_US], us); uint64_t mx = atomic_load(&g_lw_st[NVN_LW_WAIT_MAX]); while (us > mx && !atomic_compare_exchange_weak(&g_lw_st[NVN_LW_WAIT_MAX], &mx, us)) {}
    return ok;
}
static int lw_want(uintptr_t a, uintptr_t e, int ev, uint64_t cap_us) {   // 与 [a, e) 有交的落回陷阱全部要落、等完
    int n = 0;
    for (int i = 0, hw = atomic_load(&g_rw_hw); i < hw; i++) { rw_t *q = &g_rw[i]; if (atomic_load(&q->st) != 2 || !q->lw || q->lo >= e || q->hi <= a) continue;
        lw_wait(q, q->fence, ev, cap_us, a, e); n++; }
    return n;
}
// 服务正拿着的视图：每条线程最近 16 段。取视图的人「先登记、再查陷阱」，设陷阱的人「先设、再查登记」，都是顺序一致的原子，所以至少一方看得见另一方，
//   不会有「放行之后、系统调用真正执行之前又被设成不可访问」的空档（存档写出去只得 EFAULT）
enum { LW_HOLD_T = 256, LW_HOLD_N = 16 };
typedef struct { _Atomic int used; unsigned at; struct { _Atomic uintptr_t lo, hi; } v[LW_HOLD_N]; } lw_hold;
static lw_hold g_lw_hold[LW_HOLD_T]; static _Atomic int g_lw_hold_hw, g_lw_hold_full; static pthread_key_t g_lw_hold_key; static pthread_once_t g_lw_hold_once = PTHREAD_ONCE_INIT;
static void lw_hold_drop(void *u) { lw_hold *h = u; for (int i = 0; i < LW_HOLD_N; i++) atomic_store(&h->v[i].hi, 0); h->at = 0; atomic_store(&h->used, 0); }   // 线程退出
static void lw_hold_key(void) { if (pthread_key_create(&g_lw_hold_key, lw_hold_drop)) atomic_store(&g_lw_hold_full, 1); }
static void lw_hold_add(uintptr_t a, uintptr_t e) {
    static __thread lw_hold *h;
    if (!h) { pthread_once(&g_lw_hold_once, lw_hold_key); if (atomic_load(&g_lw_hold_full)) return;
        for (int i = 0; i < LW_HOLD_T && !h; i++) { int z = 0; if (!atomic_compare_exchange_strong(&g_lw_hold[i].used, &z, 1)) continue;
            int hw = atomic_load(&g_lw_hold_hw); while (hw < i + 1 && !atomic_compare_exchange_weak(&g_lw_hold_hw, &hw, i + 1)) {}
            h = &g_lw_hold[i]; }
        if (!h || pthread_setspecific(g_lw_hold_key, h)) { if (!atomic_exchange(&g_lw_hold_full, 1)) LOG("【红】 落回读时等：取游戏内存的服务线程超过 %d 条，登记不下，从此不设读陷阱（贴图照旧主动落回）", LW_HOLD_T); return; } }
    unsigned k = h->at++ % LW_HOLD_N; atomic_store(&h->v[k].hi, 0); atomic_store(&h->v[k].lo, a); atomic_store(&h->v[k].hi, e);
}
void nvn_dirty_lw_read_prep(const void *p, size_t n) {   // 宿主服务取游戏内存视图前（之后可能把地址交给系统调用）：等到落完为止，不放行旧内容
    if (!n || !g_lw_poke || (g_lw_backend && g_lw_backend())) return;
    lw_hold_add((uintptr_t)p, (uintptr_t)p + n);
    if (atomic_load(&g_lw_live)) lw_want((uintptr_t)p, (uintptr_t)p + n, NVN_LW_EV_SYS, 0);
}
void nvn_dirty_lw_flush(const void *p, size_t n) { if (n && atomic_load(&g_lw_live)) lw_want((uintptr_t)p, (uintptr_t)p + n, NVN_LW_EV_SAVE, 0); }
int nvn_dirty_lw_take(uint64_t *id, int *ev, uintptr_t *lo, uintptr_t *hi) {   // 落回线程取一个要落的（req 1 -> 2）
    for (int i = 0, hw = atomic_load(&g_rw_hw); i < hw; i++) { rw_t *q = &g_rw[i]; int one = 1;
        if (atomic_load(&q->st) == 2 && q->lw && atomic_compare_exchange_strong(&q->req, &one, 2)) { *id = q->fence; *ev = atomic_load(&q->ev); *lo = atomic_load(&q->tlo); *hi = atomic_load(&q->thi); return 1; } }
    return 0;
}
int nvn_dirty_lw_touched(uint64_t id, uintptr_t *lo, uintptr_t *hi) {
    for (int i = 0, hw = atomic_load(&g_rw_hw); i < hw; i++) { rw_t *q = &g_rw[i]; if (atomic_load(&q->st) != 4 || q->fence != id) continue; *lo = atomic_load(&q->tlo); *hi = atomic_load(&q->thi); return *lo < *hi; }
    return 0;
}
void nvn_dirty_lw_release(uint64_t id) { for (int i = 0, hw = atomic_load(&g_rw_hw); i < hw; i++) { rw_t *q = &g_rw[i]; if (atomic_load(&q->st) == 2 && q->lw && q->fence == id) rw_disarm(q); } }
int nvn_dirty_lw_armed(uint64_t id) { for (int i = 0, hw = atomic_load(&g_rw_hw); i < hw; i++) { rw_t *q = &g_rw[i]; if (atomic_load(&q->st) == 2 && q->lw && q->fence == id) return 1; } return 0; }
void nvn_dirty_lw_forget(const void *p, size_t n) {   // 游戏 / 系统层改了 [p, p + n) 的映射或权限：这段的陷阱作废、不碰它现在的保护，段外的部分恢复
    if (!n || !atomic_load_explicit(&g_lw_live, memory_order_acquire)) return;
    const uintptr_t a = (uintptr_t)p & ~(g_pg - 1), e = ((uintptr_t)p + n + g_pg - 1) & ~(g_pg - 1);
    for (int i = 0, hw = atomic_load(&g_rw_hw); i < hw; i++) { rw_t *q = &g_rw[i]; int two = 2;
        if (atomic_load(&q->st) != 2 || !q->lw || q->lo >= e || q->hi <= a || !atomic_compare_exchange_strong(&q->st, &two, 3)) continue;
        range_t *r = q->r;
        if (atomic_load(&r->live)) { if (q->lo < a) rw_protect(r, (q->lo - r->base) >> g_shift, (a - 1 - r->base) >> g_shift, 0);
            if (q->hi > e) rw_protect(r, (e - r->base) >> g_shift, (q->hi - 1 - r->base) >> g_shift, 0); }
        rw_off(q); atomic_fetch_add(&g_lw_st[NVN_LW_FORGET], 1); }
}
#if defined(__APPLE__)
// 占槽只有苹果的落回陷阱用（安卓 / 鸿蒙放外面是未用函数）
static rw_t *rw_slot(void) {   // 占一个空槽（st = 1）
    for (int i = 0; i < RW_N; i++) { int z = 0; if (!atomic_compare_exchange_strong(&g_rw[i].st, &z, 1)) continue;
        int hw = atomic_load(&g_rw_hw); while (hw < i + 1 && !atomic_compare_exchange_weak(&g_rw_hw, &hw, i + 1)) {}
        return &g_rw[i]; }
    return NULL;
}
// 有没有服务线程正拿着 [a, e) 的视图：只有设读陷阱（下面的 nvn_dirty_lw_arm，苹果专有）要问；安卓 / 鸿蒙没有读陷阱，放外面是未用函数、-Werror 编不过
static int lw_held(uintptr_t a, uintptr_t e) {
    if (atomic_load(&g_lw_hold_full)) return 1;
    for (int i = 0, hw = atomic_load(&g_lw_hold_hw); i < hw; i++) for (int k = 0; k < LW_HOLD_N; k++) { uintptr_t h = atomic_load(&g_lw_hold[i].v[k].hi); if (h > a && atomic_load(&g_lw_hold[i].v[k].lo) < e) return 1; }
    return 0;
}
static void lw_alias_free(rw_t *q) { if (q->alias) vm_deallocate(mach_task_self(), (vm_address_t)q->alias, q->hi - q->lo); q->alias = NULL; }
static int lw_prot_ok(const range_t *r, uintptr_t lo, uintptr_t hi) {   // 现在每页的实际保护正好是写跟踪以为的那样（游戏自己改过权限的不武装：解除时会还错）
    for (vm_address_t cur = lo; cur < hi; ) {
        vm_address_t ra = cur; vm_size_t rs = 0; vm_region_basic_info_data_64_t bi; mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64; mach_port_t obj = MACH_PORT_NULL;
        if (vm_region_64(mach_task_self(), &ra, &rs, VM_REGION_BASIC_INFO_64, (vm_region_info_t)&bi, &cnt, &obj) != KERN_SUCCESS) return 0;
        if (obj != MACH_PORT_NULL) mach_port_deallocate(mach_task_self(), obj);
        if (ra > cur) return 0;
        for (uintptr_t p = cur, e = ra + rs < hi ? ra + rs : hi; p < e; p += g_pg) { uint8_t st = atomic_load(&r->state[(p - r->base) >> g_shift]);
            if (bi.protection != (st == PG_NONE ? (VM_PROT_READ | VM_PROT_WRITE) : VM_PROT_READ) || (st != PG_NONE && st != PG_PROT)) return 0; }
        cur = ra + rs;
    }
    return 1;
}
void nvn_dirty_lw_reap(void) {   // 放掉 2 秒前就解除的别名映射（只由武装的那条线程调）
    const uint64_t now = dirty_tick(), num = g_tb_den ? g_tb_num : 1, den = g_tb_den ? g_tb_den : 1;
    for (int i = 0, hw = atomic_load(&g_rw_hw); i < hw; i++) { rw_t *q = &g_rw[i]; int four = 4;
        if (atomic_load(&q->st) != 4 || (now - q->off) * num / den < 2000000000ull || !atomic_compare_exchange_strong(&q->st, &four, 1)) continue;
        lw_alias_free(q); q->lw = 0; atomic_store(&q->st, 0); }
}
// 给 [addr, addr + len) 所在的整页设读陷阱，id 由调用方给（不重复）。已武装、完全落在里面的旧陷阱并进来（中间没有放开的空档）；只部分重叠的算失败（调用方先并成大段）。返回 1 = 武装好
static int lw_arm_x(const void *addr, size_t len, uint64_t id, int wo) {
    if (!g_lw_poke || !len || !g_pg) return 0;
    const uintptr_t lo = (uintptr_t)addr & ~(g_pg - 1), hi = ((uintptr_t)addr + len + g_pg - 1) & ~(g_pg - 1);
    range_t *r = NULL; int cnt = 0; const int n = atomic_load(&g_nr);
    for (int i = 0; i < n; i++) { range_t *c = rg(i); if (live_at(i) && lo < c->end && hi > c->base) { cnt++; r = c; } }
    int bad = cnt != 1 || lo < r->base || hi > r->end || lw_held(lo, hi);
    int old[64], no = 0;
    for (int i = 0, hw = atomic_load(&g_rw_hw); i < hw && !bad; i++) { rw_t *q = &g_rw[i]; if (atomic_load(&q->st) != 2 || q->lo >= hi || q->hi <= lo) continue;
        if (!q->lw || q->lo < lo || q->hi > hi || no == 64 || (wo && !q->wo)) bad = 1; else old[no++] = i; }   // 写陷阱不并读陷阱（会把读放开）
    if (!bad) {   // 各按自己那一半槽判上限（并掉的同类旧陷阱让出位置）：读陷阱再多也挤不掉写陷阱，反之亦然
        int same = 0; for (int i = 0; i < no; i++) same += g_rw[old[i]].wo == wo;
        const int wl = atomic_load(&g_lw_wo_live), have = wo ? wl : atomic_load(&g_lw_live) - wl;
        if (have - same >= (wo ? NVN_LW_WO_CAP : NVN_LW_RD_CAP)) bad = 1; }
    for (uintptr_t p = lo; p < hi && !bad; ) {   // 没被旧陷阱盖着的部分核保护
        uintptr_t l, h; if (!lw_next(p, hi, &l, &h)) l = h = hi;
        if (l > p && !lw_prot_ok(r, p, l)) bad = 1;
        p = h; }
    vm_address_t al = 0; vm_prot_t cur = 0, mx = 0;
    if (!bad && vm_remap(mach_task_self(), &al, hi - lo, 0, VM_FLAGS_ANYWHERE, mach_task_self(), (vm_address_t)lo, FALSE, &cur, &mx, VM_INHERIT_NONE) != KERN_SUCCESS) { al = 0; bad = 1; }
    if (!bad && vm_protect(mach_task_self(), al, hi - lo, FALSE, VM_PROT_READ | VM_PROT_WRITE) != KERN_SUCCESS) bad = 1;
    rw_t *q = bad ? NULL : rw_slot();
    if (!q) { if (al) vm_deallocate(mach_task_self(), al, hi - lo); atomic_fetch_add(&g_lw_st[NVN_LW_SKIP], 1); return 0; }
    q->lo = lo; q->hi = hi; q->r = r; q->fence = id; q->lw = 1; q->wo = wo; q->alias = (uint8_t *)al; atomic_store(&q->req, 0); atomic_store(&q->ev, 0); atomic_store(&q->tlo, UINTPTR_MAX); atomic_store(&q->thi, 0);
    atomic_fetch_add(&g_rw_live, 1); atomic_fetch_add(&g_lw_live, 1); if (wo) atomic_fetch_add(&g_lw_wo_live, 1);
    atomic_store(&q->st, 2); atomic_fetch_add(&g_lw_epoch, 1);   // 先公布再改保护：缺页的人总能查到槽
    const int ok = rw_protect(r, (lo - r->base) >> g_shift, (hi - 1 - r->base) >> g_shift, wo ? 2 : 1);
    for (int i = 0; i < no; i++) { rw_t *o = &g_rw[old[i]]; int two = 2;   // 旧陷阱并掉：页已经归新槽管，不恢复保护。有人正等它的，转到新槽上要
        if (!atomic_compare_exchange_strong(&o->st, &two, 3)) continue;
        if (atomic_load(&o->req)) { lw_touch(q, atomic_load(&o->tlo), atomic_load(&o->thi)); atomic_fetch_or(&q->ev, atomic_load(&o->ev)); atomic_store(&q->req, 1); g_lw_poke(); }
        rw_off(o); }
    if (!ok || lw_held(lo, hi)) { rw_disarm(q); atomic_fetch_add(&g_lw_st[NVN_LW_SKIP], 1); return 0; }   // 设好之后再查一遍有没有服务正拿着
    atomic_fetch_add(&g_lw_st[wo ? NVN_LW_WO_ARM : NVN_LW_ARM], 1);
    return 1;
}
int nvn_dirty_lw_arm(const void *addr, size_t len, uint64_t id) { return lw_arm_x(addr, len, id, 0); }
int nvn_dirty_lw_arm_wo(const void *addr, size_t len, uint64_t id) { return lw_arm_x(addr, len, id, 1); }
#else
void nvn_dirty_lw_reap(void) {}
int nvn_dirty_lw_arm(const void *addr, size_t len, uint64_t id) { (void)addr; (void)len; (void)id; return 0; }
int nvn_dirty_lw_arm_wo(const void *addr, size_t len, uint64_t id) { (void)addr; (void)len; (void)id; return 0; }   // 安卓 / 鸿蒙回放层另有自己的落回，不用这条
#endif
// 缺页现场的 pc：判断是游戏代码（要等）还是宿主代码（只解除）。读不到 pc 按游戏代码保守处理。
// module_of 在宿主单测里没有实现：按弱引用声明，缺实现时指针为空，一律当游戏代码（保守等，不读旧值）。
extern module_t *module_of(const void *p) __attribute__((weak));
static uintptr_t rw_pc(void *uc) {
#if defined(__APPLE__)
    return uc ? (uintptr_t)((ucontext_t *)uc)->uc_mcontext->__ss.__pc : 0;
#elif defined(__aarch64__)
    return uc ? (uintptr_t)((ucontext_t *)uc)->uc_mcontext.pc : 0;
#else
    (void)uc; return 0;
#endif
}
static int lw_wait(rw_t *q, uint64_t id, int ev, uint64_t cap_us, uintptr_t a, uintptr_t e); static void lw_touch(rw_t *q, uintptr_t a, uintptr_t e);
// ESR 的数据故障状态码（低 6 位；0x04–0x07 转换故障 ≈ SEGV_MAPERR，0x0C–0x0F 权限故障 ≈ SEGV_ACCERR）。安卓 / 鸿蒙由 fault.c 给，苹果没有（弱链接为空）
#if defined(__APPLE__)
static int (*const s2a_android_fault_dfsc)(const void *, unsigned *) = 0;   // Mach-O 不认未定义的弱符号
#else
// 弱引用 s2a_android_fault_dfsc（安卓 / 鸿蒙 fault.c 提供；安卓宿主单测不链它）
int s2a_android_fault_dfsc(const void *context, unsigned *dfsc) __attribute__((weak));
#endif
static _Atomic int g_unreadable_red;
// 跟踪范围里的读缺页、槽表没有、这一刻也不可读：既不是陷阱页也不是过期缺页，交还后会按真非法访问崩。崩之前具名报一次现场（信号里只读原子量与本模块的表）
static void rw_unreadable_red(uintptr_t a, void *uc, range_t *r, int idx) {
    atomic_fetch_add(&g_rw_st[NVN_DIRTY_RW_UNREADABLE], 1);
    if (atomic_exchange(&g_unreadable_red, 1)) return;
    const uintptr_t pg = a & ~(g_pg - 1), p = (pg - r->base) >> g_shift;
    unsigned dfsc = 0; const int has = s2a_android_fault_dfsc && uc && s2a_android_fault_dfsc(uc, &dfsc);
    const int e = errno, mapped = msync((void *)pg, g_pg, MS_ASYNC) == 0 ? 1 : errno == ENOMEM ? 0 : -1; errno = e;   // 没映射 = ENOMEM（Linux / 苹果同）：游戏内存已收回；MS_ASYNC 不动数据
    LOG("【红】 RW_FAULT_UNREADABLE addr=%p page=%p %s %s DFSC=0x%02x；池 #%d [%p, %p) live=%d fault_mask=%u；本页登记 state=%u gen=%llu 刚解除=%d；回写读时等活槽 %d：读缺页落在跟踪范围、槽表没有、当下不可读，交还故障处理器",
        (void *)a, (void *)pg, mapped == 1 ? "映射在（无读权限）" : mapped == 0 ? "没映射（内存已收回）" : "映射未知",
        !has ? "si_code 等价未知" : (dfsc & 0x3c) == 0x04 ? "≈SEGV_MAPERR（转换故障）" : (dfsc & 0x3c) == 0x0c ? "≈SEGV_ACCERR（权限故障）" : "其它故障", dfsc,
        idx, (void *)r->base, (void *)r->end, atomic_load(&r->live), atomic_load(&r->fault_mask),
        (unsigned)atomic_load(&r->state[p]), (unsigned long long)atomic_load(&r->gen[p]), g_alias_map ? rwp_recent_off(pg) : -1, atomic_load(&g_rwp_live));
}
// 返回 1 = 已处理（重执行）；-1 = 交还故障处理器；0 = 不是陷阱页
static int rw_fault(uintptr_t a, int is_write, void *uc) {
    atomic_fetch_add(&g_rw_st[NVN_DIRTY_RW_FAULT], 1); atomic_store(&g_rw_st[NVN_DIRTY_RW_LAST_ADDR], (uint64_t)a);
    for (int i = 0, hw = atomic_load(&g_rw_live) ? atomic_load(&g_rw_hw) : 0; i < hw; i++) {   // 落回读陷阱：当场等落完再重执行。宿主代码可能正拿着落回要用的锁：等到上限就放行并报红
        rw_t *q = &g_rw[i]; const int st = atomic_load(&q->st);
        if ((st != 2 && st != 3) || a < q->lo || a >= q->hi) continue;
        atomic_fetch_add(&g_rw_st[NVN_DIRTY_RW_LW], 1);
        if (st == 3) { sched_yield(); return 1; }   // 别人正在解除
        const uint64_t fence = q->fence;
        const uintptr_t pc = rw_pc(uc);
        const int guest = !pc || !module_of || module_of((void *)pc) != NULL;
        if (!guest) atomic_store(&g_lw_host_pc, (uint64_t)pc);
        if (!guest && g_lw_backend && g_lw_backend()) { atomic_fetch_add(&g_lw_st[NVN_LW_SELF], 1); lw_touch(q, a, a + 1); rw_disarm(q); return 1; }   // 提交 / 落回线程自己碰到（读同页的邻居）：它可能拿着落回要的锁，不等；只解除，下一帧还有没落的就重新设
        lw_wait(q, fence, guest ? (is_write ? NVN_LW_EV_WRITE : NVN_LW_EV_READ) : NVN_LW_EV_HOST, guest ? 0 : LW_HOST_CAP_US, a, a + 1);
        return 1;
    }
    uintptr_t pg = a & ~(g_pg - 1);
    for (int i = 0; i < RW_N; i++) {
        rwp_t *q = &g_rwp[i];
        uint64_t tag = atomic_load(&q->tag);
        if (!tag || q->page != pg) continue;
        // 回调误触受保护地址时交还故障处理器，既不等自身，也不放行其他读者。
        if (rw_nowait || rw_lock_depth) {
            atomic_fetch_add(&g_rw_st[NVN_DIRTY_RW_HOST], 1);
            if (!atomic_exchange(&g_locked_red, 1)) LOG("【红】 RW_LOCKED_FAULT page=%p fence=%llu：持回放锁 / 完成线程直接碰了等回写的客体页（该走 rp_rw_ptr 别名），交还故障处理器", (void *)pg, (unsigned long long)atomic_load(&q->fence));
            return -1;
        }
        if (tag != 1 && rwp_wait(q, tag) < 0) { atomic_fetch_add(&g_rw_st[NVN_DIRTY_RW_GIVEUP], 1); return -1; }   // 解不开（RW_DISARM_FAILED 已报）：重执行只会无限缺页
        atomic_fetch_add(&g_rw_st[NVN_DIRTY_RW_SLOT], 1);
        return 1;
    }
    if (!is_write) {   // 过期读缺页（见段首）：这一刻已可读才重执行；写交给原路径
        // 只重试活池刚刚解除的页，已归还地址上的新故障不归这里处理。
        const int readable = rw_readable(a);
        unsigned bit = fault_phase_bit(atomic_fetch_add(&g_fault_walks, 1));
        int ours = 0;
        for (int i = 0; i < atomic_load(&g_nr); i++) {
            range_t *r = rg(i);
            if ((atomic_load(&r->fault_mask) & bit) && pg >= r->base && pg < r->end) { ours = 1; if (!readable) rw_unreadable_red(a, uc, r, i); break; }
        }
        atomic_fetch_sub(&g_fault_walks, 1);
        if (ours && readable) { atomic_fetch_add(&g_rw_st[NVN_DIRTY_RW_STALE], 1); return 1; }
        if (!ours) atomic_fetch_add(&g_rw_st[NVN_DIRTY_RW_OTHER], 1);
        return 0;
    }
    atomic_fetch_add(&g_rw_st[NVN_DIRTY_RW_OTHER], 1);
    return 0;
}
// noinline：它和下面整条解保护链的栈帧只在换栈之后才分配（内联进 on_fault 就会在切栈前、原信号栈上占掉）
__attribute__((noinline)) static int on_fault_body(void *addr, int is_write, void *uc) {
    if (atomic_load(&g_rw_on)) { const int e = errno; const int t = rw_fault((uintptr_t)addr, is_write, uc); errno = e; if (t) return t > 0; }
    if (!is_write) return 0;
    unsigned bit = fault_phase_bit(atomic_fetch_add(&g_fault_walks, 1));
    uintptr_t a = (uintptr_t)addr; int ours = 0, n = atomic_load(&g_nr);
    for (int i = 0; i < n; i++) {
        range_t *r = rg(i);
        if ((atomic_load(&r->fault_mask) & bit) && a >= r->base && a < r->end)
            ours |= release_page(r, (a - r->base) >> g_shift, &g_faults);
    }
    atomic_fetch_sub(&g_fault_walks, 1);
    return ours;
}
// ---- 缺页处理换栈 ----
// 宿主线程（视频解码、音频、.NET 线程池等）写到受保护的游戏页时，缺页处理跑在该线程自己的信号栈上。有的 musl 平台给每个线程装的
//   信号栈只有 28 KB（安卓 bionic 宿主线程约 16 KB），处理链（崩溃分发 → on_fault → 解保护 → mprotect 进 libc）实测约 28.9 KB，撞信号栈底的保护页，
//   进程崩溃（真机：解码线程写受保护页，三次逐字节同址）。我们 256 KB 的信号栈只装在游戏线程上。
// 做法：on_fault 入口看本线程在哪块栈上。在足够大（≥ 128 KB）的信号栈上（游戏线程）就地跑，零额外开销；否则切到本线程
//   专用的 256 KB 栈上跑（第一次缺页时 mmap，底部一页保护页，按线程存在 pthread key 里，线程退出时还回）。
// 切栈期间屏蔽所有可屏蔽信号：内核只按 sp 判断「是否已在信号栈上」，离开原信号栈后再来一个 SA_ONSTACK 的信号会从原信号栈顶
//   重新建帧，盖掉外层处理函数还活着的帧和内核保存的现场。已在专用栈上（嵌套）就不再换，接着往下用，不会重入同一块栈顶。
// 默认只在 Linux 系编进来，换不换按本线程信号栈的实际大小判（能力判断，不按平台名）：苹果宿主线程没有信号栈，处理跑在线程栈上（512 KB 起）。单测可用 -DNVN_DIRTY_FAULT_STACK=1 / 0 强制。
#ifndef NVN_DIRTY_FAULT_STACK
#  if defined(__linux__) && defined(__aarch64__)
#    define NVN_DIRTY_FAULT_STACK 1
#  else
#    define NVN_DIRTY_FAULT_STACK 0
#  endif
#endif
#if NVN_DIRTY_FAULT_STACK && !defined(__aarch64__)
#  undef NVN_DIRTY_FAULT_STACK
#  define NVN_DIRTY_FAULT_STACK 0   // 切栈跳板只写了 arm64
#endif
static _Atomic uint64_t g_fs_switches;
uint64_t nvn_dirty_fault_stack_switches(void) { return atomic_load(&g_fs_switches); }
#if NVN_DIRTY_FAULT_STACK
static _Atomic uint64_t g_fs_maps, g_fs_map_fails;   // 建了几块专用栈 / 建失败几次（失败就地跑，同改前）
#define FS_SIZE (256u << 10)
#define FS_BIG  (128u << 10)   // 信号栈达到这么大就就地跑（游戏线程 256 KB）
typedef struct { uintptr_t lo, hi; void *map; size_t maplen; size_t alt_size; } fault_stack;   // 放在专用栈映射的最高处，栈从它下面往下长
#define FS_BIG_ALT ((void *)1)   // pthread key 里的标记：本线程信号栈够大，不换
static pthread_key_t g_fs_key;
static _Atomic int g_fs_key_ok;
static pthread_once_t g_fs_once = PTHREAD_ONCE_INIT;
static _Atomic int g_fs_logged;
static void fs_free(void *v) { if (v && v != FS_BIG_ALT) { fault_stack *s = v; munmap(s->map, s->maplen); } }
static void fs_key_init(void) { if (!pthread_key_create(&g_fs_key, fs_free)) atomic_store_explicit(&g_fs_key_ok, 1, memory_order_release); }
// 在 top 指的新栈上调 fn(arg)，返回后回到原栈。x29 是被调者保存寄存器，存着原栈上的帧，回来时据它恢复 sp；
//   帧链经 x29 连回原栈，栈回溯照样走得通
int nvn_dirty_call_on_stack(int (*fn)(void *), void *arg, void *top);
__asm__(".text\n.p2align 2\n"
#if defined(__APPLE__)
        ".globl _nvn_dirty_call_on_stack\n.private_extern _nvn_dirty_call_on_stack\n_nvn_dirty_call_on_stack:\n"
#else
        ".globl nvn_dirty_call_on_stack\n.hidden nvn_dirty_call_on_stack\n.type nvn_dirty_call_on_stack, %function\nnvn_dirty_call_on_stack:\n"
#endif
        "  stp x29, x30, [sp, #-16]!\n"
        "  mov x29, sp\n"
        "  mov x9, x0\n"
        "  mov x0, x1\n"
        "  mov sp, x2\n"
        "  blr x9\n"
        "  mov sp, x29\n"
        "  ldp x29, x30, [sp], #16\n"
        "  ret\n"
#if !defined(__APPLE__)
        ".size nvn_dirty_call_on_stack, .-nvn_dirty_call_on_stack\n"
#endif
);
typedef struct { void *addr; int is_write; void *uc; size_t alt_size; } fault_args;
static int on_fault_thunk(void *p) {   // 已在专用栈上：首次换栈报一行（打日志要栈，不能在原信号栈上打）
    fault_args *a = p;
    if (!atomic_exchange(&g_fs_logged, 1))
        LOG("【绿】 dirty-page tracking: 缺页换栈生效：本线程信号栈 %zu 字节（< %u），缺页处理改在专用 %u KB 栈上跑", a->alt_size, FS_BIG, FS_SIZE >> 10);
    return on_fault_body(a->addr, a->is_write, a->uc);
}
// 本线程的专用栈：第一次缺页时建。失败返回 NULL（就地跑，同改前）
static fault_stack *fs_map(size_t alt_size) {
    const size_t pg = (size_t)getpagesize(), len = FS_SIZE + pg;
    uint8_t *m = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
    if (m == MAP_FAILED) return NULL;
    if (mprotect(m, pg, PROT_NONE)) { munmap(m, len); return NULL; }   // 底部保护页：专用栈溢出也是确定的崩溃，不悄悄写坏相邻内存
    fault_stack *s = (fault_stack *)(((uintptr_t)m + len - sizeof(fault_stack)) & ~(uintptr_t)63);
    s->lo = (uintptr_t)m + pg; s->hi = (uintptr_t)s & ~(uintptr_t)15; s->map = m; s->maplen = len; s->alt_size = alt_size;
    if (pthread_setspecific(g_fs_key, s)) { munmap(m, len); return NULL; }
    return s;
}
#endif
static int on_fault(void *addr, int is_write, void *uc) {
    if (!is_write && !atomic_load(&g_rw_on)) return 0;   // 读时等武装时读缺页也要进来（同 on_fault_body 头两行）
#if NVN_DIRTY_FAULT_STACK
    if (atomic_load_explicit(&g_fs_key_ok, memory_order_acquire)) {
        void *v = pthread_getspecific(g_fs_key);
        if (v != FS_BIG_ALT) {
            const uintptr_t sp = (uintptr_t)__builtin_frame_address(0);
            fault_stack *s = v;
            if (!s) {   // 本线程第一次缺页：看它的信号栈
                stack_t ss = {0}; size_t alt = 0;
                if (!sigaltstack(NULL, &ss) && !(ss.ss_flags & SS_DISABLE)) alt = ss.ss_size;
                if ((ss.ss_flags & SS_ONSTACK) && alt >= FS_BIG) { pthread_setspecific(g_fs_key, FS_BIG_ALT); return on_fault_body(addr, is_write, uc); }
                s = fs_map(alt);
                if (!s) { atomic_fetch_add(&g_fs_map_fails, 1); return on_fault_body(addr, is_write, uc); }
                atomic_fetch_add(&g_fs_maps, 1);
            }
            if (sp < s->lo || sp >= s->hi) {   // 不在专用栈上：屏蔽信号、换栈跑、换回、恢复原屏蔽字
                fault_args a = { addr, is_write, uc, s->alt_size };
                sigset_t all, old; sigfillset(&all);
                pthread_sigmask(SIG_SETMASK, &all, &old);
                const int r = nvn_dirty_call_on_stack(on_fault_thunk, &a, (void *)s->hi);
                pthread_sigmask(SIG_SETMASK, &old, NULL);
                atomic_fetch_add_explicit(&g_fs_switches, 1, memory_order_relaxed);
                return r;
            }
        }
    }
#endif
    return on_fault_body(addr, is_write, uc);
}
// Unprotect pages p..q of a range with one mprotect per run of protected pages (a host write over a whole texture, e.g. WriteTexels, used to make one system call per 16 KB page:
// Link's Awakening, about 275 a frame). Pages another thread is changing are handled one by one after the run so far is finished, so no BUSY page is held while waiting
// 分块模式下先把 [p,q] 扩到整块边界：块内只要有一段要解除，就整块解除并整块记脏。
// 逐块处理：块内没有只读页就跳过（保持 main 的“不碰可写页”，避免无谓 mprotect / 记脏）；
// 扫描与解除之间若有线程新加保护，写入会再次缺页，由缺页路径兜住。
static void release_pages(range_t *r, uintptr_t p, uintptr_t q, _Atomic uint64_t *count) {
    int exact = atomic_load(&r->aliases) != 0;
    uintptr_t fp = exact ? p : chunk_first_page(r, p), lq = exact ? q : chunk_last_page(r, q);
    // 把连续的「含只读页的块」攒成一段，只调一次 unprotect_span_pages：
    // 分块 = 0（苹果路径）时退化成 main 的「连续只读页一段」，整张 WriteTexels 仍是一次 mprotect；
    // 不能逐块各调一次，否则 16 KiB 页的宿主会从 1 次变 64 次（维护方 Mac 实跑）。
    uintptr_t run_first = 0; int open = 0;
    for (uintptr_t i = fp; i <= lq; ) {
        uintptr_t last = exact ? i : chunk_last_page(r, i);
        if (last > lq) last = lq;
        if (last < i) break;
        int any_prot = 0;
        for (uintptr_t k = i; k <= last; k++) if (atomic_load(&r->state[k]) != PG_NONE) { any_prot = 1; break; }
        if (any_prot) {
            if (!open) { run_first = i; open = 1; }
        } else if (open) {
            if (unprotect_span_pages(r, run_first, i - 1, MP_PROACTIVE)) { if (count) atomic_fetch_add(count, i - run_first); }
            open = 0;
        }
        i = last + 1;
    }
    if (open && unprotect_span_pages(r, run_first, lq, MP_PROACTIVE)) { if (count) atomic_fetch_add(count, lq - run_first + 1); }
}
#ifdef S2A_TEST_DIRTY_LOG
extern void nvn_dirty_test_prep_selected(void);
int nvn_dirty_test_can_remove(void) {
    if (pthread_mutex_trylock(&g_slot_mu)) return 0;
    pthread_mutex_unlock(&g_slot_mu);
    return 1;
}
#endif
// 调用方须已准入，或持槽表锁。选页到解防期间槽不能复用。
static int prep_write_walk(uintptr_t a, uintptr_t e, unsigned bit) {
    int n = atomic_load(&g_nr), overlap = 0;
    for (int i = 0; i < n; i++) {
        range_t *r = rg(i);
        if (!(atomic_load(&r->fault_mask) & bit) || e <= r->base || a >= r->end) continue;
        overlap = 1;
        uintptr_t lo = a > r->base ? a : r->base, hi = e < r->end ? e : r->end;
        uintptr_t first = (lo - r->base) >> g_shift, last = (hi - 1 - r->base) >> g_shift;
#ifdef S2A_TEST_DIRTY_LOG
        nvn_dirty_test_prep_selected();
#endif
        release_pages(r, first, last, &g_preps);
    }
    return overlap;
}
static void prep_write(void *addr, size_t len) {
    if (!len) return;
    uintptr_t a = (uintptr_t)addr, e = a + len;
    if (nvn_dirty_lw_hit(addr, len) && !(g_lw_backend && g_lw_backend())) { atomic_store(&g_lw_host_pc, (uint64_t)(uintptr_t)__builtin_return_address(0)); lw_want(a, e, NVN_LW_EV_WRITE, LW_HOST_CAP_US); }   // 只写一部分时其余仍要是 GPU 的内容：先落完
    if (atomic_load(&g_rw_live)) rw_disarm_range(a, e);   // 宿主马上要写：先解除落回陷阱（上一行已等落完）
    if (atomic_load(&g_rwp_live)) nvn_dirty_rw_prep(a, len);   // 回写读时等：宿主读写与客体同序，等那次提交落地
    uint64_t epoch = atomic_load(&g_table_epoch);
    prep_miss *miss = &g_prep_miss[((a >> 2) ^ (a >> 11) ^ len) & 63];
    if (!(epoch & 1) && miss->epoch == epoch && miss->addr == a && miss->len == len &&
        atomic_load(&g_table_epoch) == epoch) return;
    unsigned bit = fault_phase_bit(atomic_fetch_add(&g_fault_walks, 1));
    int overlap = prep_write_walk(a, e, bit);
    atomic_fetch_sub(&g_fault_walks, 1);
    // 只缓存同一稳定代际内的未命中，不能用变更后的代际标记旧表的结果。
    if (!overlap && e >= a && !(epoch & 1) && atomic_load(&g_table_epoch) == epoch)
        *miss = (prep_miss){a, len, epoch};
}

// 落回刚经别名映射写过 [p, p + n)（nvn_dirty_lw_host），这几页还盖着读陷阱，同一段陷阱里别的贴图也还没落：只记「写过」，不解除。
//   页状态照 prep_write 推成可写、代号照推；改保护那一步自己跳过陷阱盖着的页（mp），等陷阱解除时按页状态恢复。
//   走 prep_write 会把整段陷阱解除：邻居那份内容还没落，下一帧重新设上之前游戏来读就拿到旧的
void nvn_dirty_lw_note(const void *p, size_t n) {
    if (!n) return;
    unsigned bit = fault_phase_bit(atomic_fetch_add(&g_fault_walks, 1));
    prep_write_walk((uintptr_t)p, (uintptr_t)p + n, bit);
    atomic_fetch_sub(&g_fault_walks, 1);
}
int nvn_dirty_lw_win(const void *p, uintptr_t *lo, uintptr_t *hi) {   // 盖着 p 的那段陷阱的整个范围
    uintptr_t a = (uintptr_t)p;
    for (int i = 0, hw = atomic_load(&g_lw_live) ? atomic_load(&g_rw_hw) : 0; i < hw; i++) { rw_t *q = &g_rw[i]; if (atomic_load(&q->st) == 2 && q->lw && a >= q->lo && a < q->hi) { *lo = q->lo; *hi = q->hi; return 1; } }
    return 0;
}

// AHB 换底：同一地址的新映射实际是“可读写”，旧条目的「已保护」状态不能继承。
// 否则 find_span 先命中旧条目 → 以为已保护而跳过保护 → 游戏写入不触发异常 → 代际不变
// → 纹理缓存误判“内容没变”，表现为花屏/噪点（维护者反例：换底后写入 0 次异常、判脏=否）。
// 这里在同一把表锁内：原地重置状态与代际（旧句柄继续指向同一条 range，看到的是新状态）、
// 发布新的映射代际、并按分块重新加只读保护。
static void dirty_add(const void *own, const void *mem, size_t size);
static void dirty_remove(const void *own, const void *mem);
int nvn_dirty_replace_range(const void *mem, size_t size) {
    if (!g_pg) { g_pg = (uintptr_t)getpagesize(); g_shift = __builtin_ctzl(g_pg); }
    pthread_mutex_lock(&g_slot_mu);
    range_t *r = NULL;
    int n = atomic_load(&g_nr);
    for (int i = 0; i < n && !r; i++) if (live_at(i) && rg(i)->mem == (uintptr_t)mem) r = rg(i);
    if (!r || !rw_drain_pool(r)) { pthread_mutex_unlock(&g_slot_mu); return 0; }
    table_write_begin();
    rw_disarm_range((uintptr_t)mem, (uintptr_t)mem + size);   // 换底前先解除这一段的落回陷阱（旧映射要还回去）
    retire_alias(&r->alias);
    r->alias_generation = ++g_alias_generation;
    r->alias_tried = 1;   // 换底后的 AHB 不再是原背板
    // 换底长度/对齐与登记时不同：旧的页状态数组按旧 end 分配，不能按旧 end 重加只读（会保护到新映射之外）。
    // 报红并走「删除 + 重新登记」，由 add_range 按新长度重新分配页状态（维护方审 11-04 第 8 条）。
    const uintptr_t nbase = (uintptr_t)mem & ~(g_pg - 1);
    const uintptr_t nend = ((uintptr_t)mem + size + g_pg - 1) & ~(g_pg - 1);
    if (nbase != r->base || nend != r->end) {
        LOG("【红】 dirty-page tracking: replace_range %p size=%zu 与登记区间 [%p,%p) 不同，删除并重新登记（不按旧 end 加保护）",
            mem, size, (void *)r->base, (void *)r->end);
        const void *own = r->own;   // 删除 + 重新登记仍记在同一个池对象名下
        table_write_end();
        pthread_mutex_unlock(&g_slot_mu);
        collect_alias();
        dirty_remove(own, mem);
        dirty_add(own, mem, size);
        atomic_fetch_add(&g_mapping_gen, 1);
        return 1;
    }
    log_inval_begin();
    uintptr_t np = (r->end - r->base) >> g_shift;
    // 换底后内容可能整体变了：把整段标记为“在新代际上写过”，这样任何换底前取的 stamp
    // 比较都会得到“脏”，缓存必须重新上传。归零会让人误判成“从没写过”（测试抓到的正是这点）。
    const uint64_t newg = atomic_fetch_add(&g_now, 1) + 1;
    { dirty_log *lg = atomic_load_explicit(&r->log, memory_order_acquire); if (lg) atomic_store_explicit(&lg->bad, 1, memory_order_release); }   // 换底不走解保护，日志里没有这次「整段变了」：作废
    for (uintptr_t k = 0; k < np; k++) { atomic_store(&r->state[k], PG_NONE); atomic_store(&r->gen[k], newg); }
    last_max(r, newg);
    atomic_store_explicit(&r->mp_faults, 0, memory_order_relaxed);
    atomic_store_explicit(&r->rearm_seen_faults, 0, memory_order_relaxed);
    atomic_store_explicit(&r->rearm_clean, 0u, memory_order_relaxed);
    atomic_store_explicit(&r->rearm_cooldown, REARM_COOLDOWN_BASE, memory_order_relaxed);
    atomic_store_explicit(&r->widen_lo, 0, memory_order_relaxed);
    atomic_store_explicit(&r->widen_hi, 0, memory_order_relaxed);
    atomic_store_explicit(&r->rearm_end, 0, memory_order_relaxed);
    atomic_store_explicit(&r->rearm_chunks, 0u, memory_order_relaxed);
    atomic_fetch_add(&g_mapping_gen, 1);
    for (uintptr_t k = 0; k < np; ) {
        uintptr_t first = chunk_first_page(r, k), last = chunk_last_page(r, k);
        if (last >= np) last = np - 1;
        if (first >= np) break;
        if (mp(r->base + (first << g_shift), (last - first + 1) << g_shift, PROT_READ, MP_REARM) == 0) {
            for (uintptr_t j = first; j <= last; j++) atomic_store(&r->state[j], PG_PROT);
        } else {
            tracking_mark_unreliable();
            break;
        }
        k = last + 1;
    }
    log_inval_end();
    table_write_end();
    pthread_mutex_unlock(&g_slot_mu);
    collect_alias();
    return 1;
}
uint64_t nvn_dirty_mapping_generation(void) { return atomic_load(&g_mapping_gen); }

// 远端别名区判定（宿主填 runtime/src/far.c s2a_far_has，graphics/nvn/host_adapt.m；没填 = 没有远端，照常登记）。函数指针而不是弱引用：只链本文件的单测照常链得上
// 弱链接[nvntest]：s2a_far_has（host_adapt.m 填上面的指针时取它；NVN 单测链 libnvn 不链原生层，按这行放行未定义）
int (*nvn_dirty_far_fn)(uint64_t a, uint64_t n);
static _Atomic int g_far_skip_logged;
static void dirty_add(const void *own, const void *mem, size_t size) {
    // 远端别名区里的内存池不登记（11-14 D-GCMY：窗口 2048 MB、内存池全落在远端）。远端的游戏地址在宿主上没有映射（iPhone）或是护栏页（Mac），
    //   内容在影子里：对游戏地址加只读保护，iPhone 上回 ENOMEM，一次失败就把全局「跟踪不可靠」置位，此后所有打包纹理一律当脏重传；
    //   Mac 上反而会成功，把护栏页改成可读，游戏读到护栏里的 0 而不是影子。远端的写还走缺页代执行、改写器直达影子、SDK 内存函数快路径，
    //   缺页跟踪本来也看不全。所以不登记：这些池的纹理查不到跟踪条目，按「可能写过」在用到时重传（只影响远端池，不连累别的）
    int (*far)(uint64_t, uint64_t) = nvn_dirty_far_fn;
    if (far && size && (far((uint64_t)(uintptr_t)mem, 1) || far((uint64_t)(uintptr_t)mem + size - 1, 1))) {
        if (!atomic_exchange(&g_far_skip_logged, 1)) LOG("【黄】 dirty-page tracking: memory pool %p +%#zx is in the far alias region (no host mapping): not write-protected; its packaged textures are re-uploaded at use", mem, size);
        return;
    }
    static int inited;
    if (!inited) { inited = 1; g_pg = (uintptr_t)getpagesize(); g_shift = __builtin_ctzl(g_pg); dirty_tick_rate(&g_tb_num, &g_tb_den); }
#if NVN_DIRTY_FAULT_STACK
    pthread_once(&g_fs_once, fs_key_init);   // 缺页换栈要的 pthread key：在信号路径外建好
#endif
    if (!atomic_exchange(&g_hooks_on, 1)) { dm_fault_hook_register(on_fault); dm_guest_write_prep_register(prep_write); }   // before any page of this session is protected
    atomic_fetch_add(&g_adds_total, 1);
    // 新池与在飞的旧池共页时，先让旧页落地，避免新池以独立页状态改掉它的保护。
    for (;;) {
        pthread_mutex_lock(&g_slot_mu);
        if (!atomic_load(&g_rwp_live)) break;
        int overlap = 0;
        for (int i = 0; i < RW_N; i++) {
            uintptr_t pg = g_rwp[i].page;
            if (g_rwp[i].tag && pg < (uintptr_t)mem + size && pg + g_pg > (uintptr_t)mem) { overlap = 1; break; }
        }
        if (!overlap) break;
        if (rw_nowait || rw_lock_depth) { rwp_force_off((uintptr_t)mem, (uintptr_t)mem + size); break; }
        pthread_mutex_unlock(&g_slot_mu);
        nvn_dirty_rw_prep((uintptr_t)mem, size);
    }
    table_write_begin();
    int n = atomic_load(&g_nr);
    int slot = -1;
    for (int i = 0; i < n; i++) if (!live_at(i)) { slot = i; break; }
    if (slot < 0) {
        if (n >= MAX_RANGE) {
            int expected = 0;
            if (atomic_compare_exchange_strong(&g_overflow_logged, &expected, 1)) LOG("【红】 dirty-page tracking ranges are full (%d), pool %p not tracked", MAX_RANGE, mem);
            table_write_end();
            pthread_mutex_unlock(&g_slot_mu); return;
        }
        slot = n;
        if (!atomic_load_explicit(&g_blk[n >> BLK_SHIFT], memory_order_acquire)) {   // published before g_nr counts the slot (the scans read g_nr first)
            range_t *b = calloc(BLK, sizeof *b); if (!b) die("dirty-page tracking range table allocation failed (block %d)", n >> BLK_SHIFT);
            atomic_store_explicit(&g_blk[n >> BLK_SHIFT], b, memory_order_release);
        }
    }
    { int lv = atomic_fetch_add(&g_live, 1) + 1, pk = atomic_load(&g_live_peak); while (lv > pk && !atomic_compare_exchange_weak(&g_live_peak, &pk, lv)) {} }
    range_t *r = rg(slot);
    uintptr_t base = (uintptr_t)mem & ~(g_pg - 1), end = ((uintptr_t)mem + size + g_pg - 1) & ~(g_pg - 1);
    size_t np = (end - base) >> g_shift;
    _Atomic uint8_t *state = r->state;
    _Atomic uint64_t *gen = r->gen;
    if (r->cap < np) {
        size_t cap = np;
        if (r->cap) {
            if (r->cap > SIZE_MAX / 2) die("dirty-page capacity overflow (%zu pages)", np);
            if (cap < r->cap * 2) cap = r->cap * 2;
        }
        if (cap > SIZE_MAX / sizeof *gen) die("dirty-page table size overflow (%zu pages)", cap);
        state = calloc(cap, sizeof *state); gen = calloc(cap, sizeof *gen);
        if (!state || !gen) die("dirty-page table allocation failed (%zu pages)", cap);
        if (r->cap) {
            retired_arrays *old = malloc(sizeof *old);
            if (!old) die("dirty-page retirement record allocation failed");
            *old = (retired_arrays){r->state, r->gen, g_retired_arrays};
            g_retired_arrays = old;
        }
        r->cap = cap;
    } else {
        memset((void *)state, 0, np); memset((void *)gen, 0, np * sizeof *gen);
    }
    dirty_log *lg = NULL;
    if (g_log_enabled && end > base) {
        size_t cap = np / 16; if (cap < LOG_CAP_MIN) cap = LOG_CAP_MIN; if (cap > LOG_CAP_MAX) cap = LOG_CAP_MAX;
        const size_t bytes = sizeof *lg + cap * sizeof lg->ev[0];
        if (bytes <= LOG_BYTES_LIMIT - g_log_bytes) lg = calloc(1, bytes);
        if (lg) {
            lg->ident = ++g_log_ident; lg->cap = (uint32_t)cap; atomic_init(&lg->bad, 0); atomic_init(&lg->head, 0);
            lg->next = g_all_logs; g_all_logs = lg; g_log_bytes += bytes;
        } else LOG("【黄】 dirty-page tracking: 追加日志不可用（保留量用尽），这个池保守使用逐页核对");
    }
    r->aliases = 0;
    for (int i = 0; i < n; i++) if (i != slot && live_at(i)) {
        range_t *other = rg(i);
        if (base >= other->end || other->base >= end) continue;
        if (!r->aliases) log_inval_begin();
        r->aliases++;
        other->aliases++;
        dirty_log *ol = atomic_load(&other->log);
        if (ol) atomic_store_explicit(&ol->bad, 1, memory_order_release);
        if (lg) atomic_store_explicit(&lg->bad, 1, memory_order_release);
    }
    r->base = base; r->end = end; r->mem = (uintptr_t)mem; r->own = own; r->state = state; r->gen = gen; atomic_store(&r->last, 0); atomic_store(&r->off, 0);   // every gen is 0 here (calloc / memset above)
    atomic_store_explicit(&r->mp_faults, 0, memory_order_relaxed);
    atomic_store_explicit(&r->rearm_seen_faults, 0, memory_order_relaxed);
    atomic_store_explicit(&r->rearm_clean, 0u, memory_order_relaxed);
    atomic_store_explicit(&r->rearm_cooldown, REARM_COOLDOWN_BASE, memory_order_relaxed);
    atomic_store_explicit(&r->widen_lo, 0, memory_order_relaxed);
    atomic_store_explicit(&r->widen_hi, 0, memory_order_relaxed);
    atomic_store_explicit(&r->rearm_end, 0, memory_order_relaxed);
    atomic_store_explicit(&r->rearm_chunks, 0u, memory_order_relaxed);
    atomic_store_explicit(&r->log, lg, memory_order_release);
    r->alias_generation = ++g_alias_generation;
    r->alias_tried = r->alias_ready = 0;
    if (slot == n) atomic_store(&g_nr, n + 1);
    if (r->aliases) publish_fault_slot(r, 1);
    else atomic_store(&r->fault_mask, 3u);   // 没有旧池能解保护这个范围。
    atomic_store_explicit(&r->live, 1, memory_order_release);
    span_insert(base, end, (uint32_t)slot);
    if (r->aliases) log_inval_end();
    table_write_end();
    pthread_mutex_unlock(&g_slot_mu);
}
void nvn_dirty_add_range(const void *mem, size_t size) { dirty_add(NULL, mem, size); }
void nvn_dirty_add_range_obj(const void *obj, const void *mem, size_t size) { dirty_add(obj, mem, size); }
void nvn_dirty_remove_range(const void *mem) { dirty_remove(NULL, mem); }
void nvn_dirty_remove_range_obj(const void *obj, const void *mem) { dirty_remove(obj, mem); }
// Pool destruction: first restore still-protected pages to writable (the pool memory may be reused for something else once returned to the game), then mark invalid
// 注销：按「池对象 + 起点」认登记（own 为空 = 宿主自己登记的那条）。两个池对象同起点同时活着时，注销一个不能删到另一个的跟踪区间
static void dirty_remove(const void *own, const void *mem) {
    pthread_mutex_lock(&g_slot_mu);
    range_t *r; int n, slot;
    for (;;) {   // rw_drain_pool 放锁等过：期间同址换底（代号变）或删除重建都要按 own+mem 重找，只在真找不到时什么也不删
        r = NULL; n = atomic_load(&g_nr); slot = -1;
        for (int i = 0; i < n && !r; i++) if (live_at(i) && rg(i)->own == own && rg(i)->mem == (uintptr_t)mem) { r = rg(i); slot = i; }   // Match by the pool's exact start: an adjacent pool sharing a page may have the same rounded base
        if (!r || rw_drain_pool(r)) break;
    }
    table_write_begin();
    if (r) {
        n = atomic_load(&g_nr);
        log_inval_begin();
        rw_disarm_range(r->base, r->end);   // 池要还给游戏了：先解除落回陷阱
        retire_alias(&r->alias);
        prep_write_walk(r->base, r->end, fault_phase_bit(atomic_load(&g_fault_walks)));
        publish_fault_slot(r, 0);   // 旧缺页和旧写准备全部退出后才可复用槽。
        atomic_store_explicit(&r->live, 0, memory_order_release);
        atomic_fetch_sub(&g_live, 1);
        span_remove(r->base, (uint32_t)slot);
        if (r->aliases) for (int i = 0; i < n; i++) if (live_at(i)) {
            range_t *other = rg(i);
            if (r->base < other->end && other->base < r->end) other->aliases--;
        }
        log_inval_end();
    }
    table_write_end();
    pthread_mutex_unlock(&g_slot_mu);
    collect_alias();
}
int nvn_dirty_tracked(const void *addr, size_t len) {
    return find_span((uintptr_t)addr, len) != NULL;
}
// The tracked range holding [addr, addr+len), as a handle a caller keeps (packaged textures: the scan over every range ran twice per texture lookup). NULL = untracked
const void *nvn_dirty_span(const void *addr, size_t len) { return len ? find_span((uintptr_t)addr, len) : NULL; }
// 冷池自适应前瞻保护窗（Step 2D8-C2 v2）：仅对独占大池（!aliases、g_chunk_pages > 0、池 >= 4 块）生效。
// 按 g_chunk_pages 整数倍向前认领连续 PG_NONE 整块（1→2→4→8→16→32 块，默认上限 8 MiB），把数百次逐 draw 256 KiB mprotect 压成少量整段。
// 冷却退避：发生任何新 MP_FAULT/MP_PROACTIVE 立刻回退 1 chunk 并清零静默计数，避免活跃写池产生 SIGSEGV 风暴；
// 但不再因加载期曾有过写入而永久锁死整张大池——连续 rearm_cooldown（缺省 4）次无缺页重布防后自动恢复冷扩；
// 若缺页/写准备打中刚预布防的前瞻区 [widen_lo, widen_hi)，冷却门槛指数翻倍（4→8→16→32→64）。
// 任一页已 PG_PROT 或并发 PG_BUSY 时立刻回退该半块并停在整块边界，保证零 VMA 碎片；只置 PG_PROT，不清调用方脏位图（m->stale）。
static uintptr_t rearm_widen_forward(range_t *r, uintptr_t fp, uintptr_t lq, uintptr_t npg) {
    const uint32_t max_w = atomic_load_explicit(&g_rearm_max_chunks, memory_order_relaxed);
    const uint32_t cp = atomic_load_explicit(&g_chunk_pages, memory_order_relaxed);
    if (max_w <= 1u || !cp || npg < (uintptr_t)cp * 4u)
        return lq + 1;
    if (atomic_load_explicit(&r->aliases, memory_order_relaxed)) {
        atomic_fetch_add_explicit(&g_widen_skip_alias, 1, memory_order_relaxed);
        return lq + 1;
    }
    const uint64_t faults = atomic_load_explicit(&r->mp_faults, memory_order_relaxed);
    const uint64_t seen = atomic_load_explicit(&r->rearm_seen_faults, memory_order_relaxed);
    if (faults != seen) {
        atomic_store_explicit(&r->rearm_seen_faults, faults, memory_order_relaxed);
        atomic_store_explicit(&r->rearm_clean, 0u, memory_order_relaxed);
        atomic_store_explicit(&r->rearm_chunks, 0u, memory_order_relaxed);
        atomic_store_explicit(&r->widen_lo, 0, memory_order_relaxed);
        atomic_store_explicit(&r->widen_hi, 0, memory_order_relaxed);
        atomic_store_explicit(&r->rearm_end, lq + 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_widen_skip_cool, 1, memory_order_relaxed);
        return lq + 1;
    }
    if (faults != 0) {
        const uint32_t cd = atomic_load_explicit(&r->rearm_cooldown, memory_order_relaxed);
        const uint32_t clean = atomic_fetch_add_explicit(&r->rearm_clean, 1u, memory_order_relaxed) + 1u;
        if (clean < (cd ? cd : REARM_COOLDOWN_BASE)) {
            atomic_store_explicit(&r->rearm_chunks, 0u, memory_order_relaxed);
            atomic_store_explicit(&r->rearm_end, lq + 1, memory_order_relaxed);
            atomic_fetch_add_explicit(&g_widen_skip_cool, 1, memory_order_relaxed);
            return lq + 1;
        }
    }
    const uintptr_t prev_end = atomic_load_explicit(&r->rearm_end, memory_order_relaxed);
    uint32_t win = atomic_load_explicit(&r->rearm_chunks, memory_order_relaxed);
    if (!win && !prev_end) {
        win = 1u;   // 首触保持 1 块，零投机超前
    } else if (fp >= prev_end && fp - prev_end <= (uintptr_t)cp * 4u) {
        win = win < 1u ? 2u : (win * 2u > max_w ? max_w : win * 2u);
    } else {
        win = 2u <= max_w ? 2u : max_w;
    }
    uintptr_t end = lq + 1;
    if (win > 1u && end < npg) {
        const uintptr_t extra = (uintptr_t)(win - 1u) * (uintptr_t)cp;
        const uintptr_t target = (npg - end > extra) ? (end + extra) : npg;
        while (end < target) {
            uintptr_t c_last = chunk_last_page(r, end);
            if (c_last >= npg) c_last = npg - 1;
            uintptr_t k = end;
            for (; k <= c_last; k++) {
                uint8_t cur = atomic_load_explicit(&r->state[k], memory_order_acquire);
                if (cur != PG_NONE) break;
                uint8_t st = PG_NONE;
                if (!atomic_compare_exchange_strong(&r->state[k], &st, PG_BUSY)) break;
            }
            if (k <= c_last) {
                for (uintptr_t j = end; j < k; j++) atomic_store(&r->state[j], PG_NONE);
                break;
            }
            end = c_last + 1;
        }
    }
    if (end > lq + 1) {
        atomic_store_explicit(&r->widen_lo, lq + 1, memory_order_relaxed);
        atomic_store_explicit(&r->widen_hi, end, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_widen_calls, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&g_widen_extra_chunks, (uint64_t)((end - (lq + 1)) / cp), memory_order_relaxed);
    } else {
        atomic_store_explicit(&r->widen_lo, 0, memory_order_relaxed);
        atomic_store_explicit(&r->widen_hi, 0, memory_order_relaxed);
    }
    atomic_store_explicit(&r->rearm_end, end, memory_order_relaxed);
    atomic_store_explicit(&r->rearm_chunks, win, memory_order_relaxed);
    return end;
}
// Set read-only: mark the pages BUSY first and mark them PROT only after mprotect has landed (for the order and the invariant see the state notes at the top of the file)
int nvn_dirty_protect_armed(const void *addr, size_t len) {
    range_t *r = len ? find_span((uintptr_t)addr, len) : NULL;
    if (!r || atomic_load(&r->off)) return 0;   // 停跟踪的池不再加保护（安全阀）
    uintptr_t a = (uintptr_t)addr, p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift;
    uintptr_t npg = (r->end - r->base) >> g_shift;
    // 按整块加保护：块边界落在绝对地址网格上（chunk_first_page），连续块合并成一次 mprotect。
    // 逐页/跨块保护都会在映射里制造新的 VMA，而实测恢复后不合并（32 MiB AHB：1 条 → 65 条）。
    uintptr_t fp = chunk_first_page(r, p), lq = chunk_last_page(r, q);
    uintptr_t run = 0; int open = 0;
    int all_armed = 1;
    for (uintptr_t i = fp; i <= lq + 1; i++) {
        int took = 0;
        if (i <= lq) {
            uint8_t cur = atomic_load_explicit(&r->state[i], memory_order_acquire);
            if (cur == PG_NONE) {
                uint8_t st = PG_NONE;
                took = atomic_compare_exchange_strong(&r->state[i], &st, PG_BUSY);
                if (!took) cur = st;
            }
            if (!took && i >= p && i <= q && cur != PG_PROT) all_armed = 0;
        }
        if (took && !open) { run = i; open = 1; }
        if (!took && open) {
            uintptr_t span_end = (i == lq + 1) ? rearm_widen_forward(r, fp, lq, npg) : i;
            // 只有整段成功才记 PG_PROT；失败则记未跟踪并置“跟踪不可靠”，让查询走保守路径。
            if (mp(r->base + (run << g_shift), (span_end - run) << g_shift, PROT_READ, MP_REARM) == 0) {
                for (uintptr_t k = run; k < span_end; k++) atomic_store(&r->state[k], PG_PROT);
            } else {
                for (uintptr_t k = run; k < span_end; k++) atomic_store(&r->state[k], PG_NONE);
                tracking_mark_unreliable(); all_armed = 0;
            }
            open = 0;
        }
    }
    return all_armed && atomic_load_explicit(&r->live, memory_order_acquire) && !nvn_dirty_tracking_unreliable();
}
void nvn_dirty_protect(const void *addr, size_t len) {
    (void)nvn_dirty_protect_armed(addr, len);
}
uint64_t nvn_dirty_now(void) { return atomic_load(&g_now); }
int nvn_dirty_since_span(const void *span, const void *addr, size_t len, uint64_t stamp) {
    if (!len) return 0;
    range_t *r = (range_t *)span; uintptr_t a0 = (uintptr_t)addr;   // the kept handle still holds the span (a slot reused by another pool over the same memory is as good): no scan
    if (!r || !atomic_load_explicit(&r->live, memory_order_acquire) || a0 < r->base || a0 + len > r->end) r = find_span(a0, len);
    if (!r) return 1;   // When untracked, conservatively treat as dirty: better to upload more than to show stale content
    if (nvn_dirty_tracking_unreliable()) return 1;   // 整段重试在途或保护失败未恢复：不能靠旧代际跳过上传
    if (atomic_load(&r->last) <= stamp) return 0;   // nothing in the whole range written after the stamp (马车世界缺口 ①：稀疏贴图每次提交按物理段查，段多的池不再逐页扫)
    uintptr_t a = (uintptr_t)addr, p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift;
    for (uintptr_t i = p; i <= q; i++) if (atomic_load(&r->gen[i]) > stamp) return 1;   // The generation of the last write before upload is <= the stamp; any later write must be > the stamp
    return 0;
}
int nvn_dirty_since(const void *addr, size_t len, uint64_t stamp) { return nvn_dirty_since_span(NULL, addr, len, stamp); }
// The write generation of each page of [addr, addr+len) (gens[k] = page k counted from the one holding addr; 0 = not written since tracking began); returns the page count, -1 = untracked / over n
long nvn_dirty_page_gens(const void *span, const void *addr, size_t len, uint64_t *gens, size_t n) {
    if (!len) return 0;
    range_t *r = (range_t *)span; uintptr_t a = (uintptr_t)addr;
    if (!r || !atomic_load_explicit(&r->live, memory_order_acquire) || a < r->base || a + len > r->end) r = find_span(a, len);
    if (!r) return -1;
    if (nvn_dirty_tracking_unreliable()) return -1;   // 保守：调用方按“整张需要上传”处理
    uintptr_t p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift;
    if (q - p + 1 > n) return -1;
    for (uintptr_t i = p; i <= q; i++) gens[i - p] = atomic_load(&r->gen[i]);
    return (long)(q - p + 1);
}
size_t nvn_dirty_page_size(void) { return g_pg ? (size_t)g_pg : (size_t)getpagesize(); }
// Which pages of [addr, addr+len) were written after stamp, page by page as nvn_dirty_since: bit k of bits = the k-th host page counted from the one holding addr.
// Returns how many pages the span covers; -1 = untracked (as nvn_dirty_since: count it all as written) or more pages than nbits
long nvn_dirty_written_pages(const void *span, const void *addr, size_t len, uint64_t stamp, uint64_t *bits, size_t nbits) {
    if (!len) return 0;
    range_t *r = (range_t *)span; uintptr_t a = (uintptr_t)addr;
    if (!r || !atomic_load_explicit(&r->live, memory_order_acquire) || a < r->base || a + len > r->end) r = find_span(a, len);
    if (!r) return -1;
    // 代际此刻不可用：返回“未知”，调用方必须整张上传。
    if (nvn_dirty_tracking_unreliable()) return -1;
    uintptr_t p = (a - r->base) >> g_shift, q = (a + len - 1 - r->base) >> g_shift; size_t n = q - p + 1;
    if (n > nbits) return -1;
    memset(bits, 0, (n + 63) / 64 * sizeof *bits);
    for (uintptr_t i = p; i <= q; i++) if (atomic_load(&r->gen[i]) > stamp) bits[(i - p) >> 6] |= 1ull << ((i - p) & 63);
    return (long)n;
}
// ---- 追加日志的读面（调用方：回放核心 rp_buf.c 的池镜像，持自己的锁；不进信号路径）----
static dirty_log *log_usable(const void *span) {
    range_t *r = (range_t *)span;
    // 只在未恢复时作废。局部解防和整段重试期间，日志已在各自 mprotect 前覆盖相应范围。
    if (!r || !atomic_load_explicit(&r->live, memory_order_acquire) || atomic_load(&g_track_unreliable)) return NULL;
    dirty_log *lg = atomic_load_explicit(&r->log, memory_order_acquire);
    return lg && !atomic_load(&lg->bad) ? lg : NULL;
}
int nvn_dirty_log_open(const void *span, uint64_t *ident, uint64_t *cursor) {
    dirty_log *lg = log_usable(span);
    if (!lg || !ident || !cursor) return 0;
    *ident = lg->ident; *cursor = atomic_load_explicit(&lg->head, memory_order_acquire);
    return 1;
}
int nvn_dirty_log_read(const void *span, uint64_t ident, uint64_t *cursor, void (*fn)(void *user, uintptr_t a, uintptr_t b), void *user) {
    dirty_log *lg = log_usable(span);
    if (!lg || lg->ident != ident || !cursor) return 0;
    const uint64_t head = atomic_load_explicit(&lg->head, memory_order_acquire), from = *cursor;
    if (head < from || head - from > lg->cap) return 0;   // 环绕：游标之后有事件已被覆盖
    uint64_t next = head;   // 读完后游标停在哪：第一条还没发布完的事件（它的页还没变可写，写入不可能发生，下次重读）
    for (uint64_t i = from; i < head; i++) {
        __typeof__(&lg->ev[0]) e = &lg->ev[i % lg->cap];
        const uint64_t s1 = atomic_load_explicit(&e->seq, memory_order_acquire);
        const uintptr_t a = atomic_load_explicit(&e->a, memory_order_relaxed), b = atomic_load_explicit(&e->b, memory_order_relaxed);
        atomic_thread_fence(memory_order_acquire);
        const uint64_t s2 = atomic_load_explicit(&e->seq, memory_order_relaxed);
        if (s1 == i + 1 && s2 == i + 1) { fn(user, a, b); continue; }
        if (s1 > i + 1 || s2 > i + 1 || atomic_load_explicit(&lg->head, memory_order_acquire) - i > lg->cap) return 0;   // 已被下一圈覆盖
        if (next == head) next = i;   // 写者取了槽还没发布：后面已发布的照读（重复读无害），游标不越过它
    }
    if (atomic_load(&lg->bad) || atomic_load(&g_track_unreliable)) return 0;   // 读的过程中作废了：这一轮读到的不算
    *cursor = next;
    return 1;
}
// 日志序号：返回最新「已开始」的号；*settled = 1 表示追加和作废全部已发布（ser == pub 的同一快照）。
//   读法 ser → pub → ser 双读：两次 ser 相等才信这次快照。若读 pub 期间有 append 开始 / 结束，ser 会变，重读；
//   pub 的 release 自增都在状态发布之后，acquire 读到相同计数的 release sequence，之前的事件和作废对读者都可见。
//   ser != pub 表示仍有追加或作废未完成。
//   必须信号安全：只有原子读写，不取锁、不分配。
uint64_t nvn_dirty_log_serial(int *settled) {
    if (!settled) return atomic_load_explicit(&g_log_ser, memory_order_acquire);
    uint64_t s1, pub, s2;
    do {
        s1 = atomic_load_explicit(&g_log_ser, memory_order_acquire);
        pub = atomic_load_explicit(&g_log_pub, memory_order_acquire);
        s2 = atomic_load_explicit(&g_log_ser, memory_order_acquire);
    } while (s1 != s2);
    *settled = pub == s2;
    return s2;
}
int nvn_dirty_page_armed(const void *span, const void *addr) {
    range_t *r = (range_t *)span; uintptr_t a = (uintptr_t)addr;
    if (!r || !atomic_load_explicit(&r->live, memory_order_acquire) || a < r->base || a >= r->end) return 0;
    // 部分解防后回退到 PG_PROT 的页可能实际可写。日志消费者此时保留旧页位，下次继续核对。
    return atomic_load(&r->state[(a - r->base) >> g_shift]) == PG_PROT && !nvn_dirty_tracking_unreliable();
}
void nvn_dirty_slot_stats(int *live, int *used_slots, uint64_t *adds_total) {
    int n = atomic_load(&g_nr), active = 0;
    for (int i = 0; i < n; i++) active += live_at(i) != 0;
    *live = active; *used_slots = n; *adds_total = atomic_load(&g_adds_total);
}
void nvn_dirty_stats(uint64_t *faults, uint64_t *preps) { *faults = atomic_load(&g_faults); *preps = atomic_load(&g_preps); }
void nvn_dirty_mp_stats(uint64_t *calls, uint64_t *pages, uint64_t *ns) {
    uint64_t num = g_tb_num, den = g_tb_den;
    if (!den) dirty_tick_rate(&num, &den);
    *calls = atomic_load(&g_mp_calls); *pages = atomic_load(&g_mp_pages); *ns = atomic_load(&g_mp_ticks) * num / den;
}
void nvn_dirty_mp_breakdown_stats(nvn_dirty_mp_breakdown *out) {
    if (!out) return;
    uint64_t num = g_tb_num, den = g_tb_den;
    if (!den) dirty_tick_rate(&num, &den);
    out->fault_calls  = atomic_load_explicit(&g_mp_cause_calls[MP_FAULT], memory_order_relaxed);
    out->fault_pages  = atomic_load_explicit(&g_mp_cause_pages[MP_FAULT], memory_order_relaxed);
    out->fault_ns     = atomic_load_explicit(&g_mp_cause_ticks[MP_FAULT], memory_order_relaxed) * num / den;
    out->proact_calls = atomic_load_explicit(&g_mp_cause_calls[MP_PROACTIVE], memory_order_relaxed);
    out->proact_pages = atomic_load_explicit(&g_mp_cause_pages[MP_PROACTIVE], memory_order_relaxed);
    out->proact_ns    = atomic_load_explicit(&g_mp_cause_ticks[MP_PROACTIVE], memory_order_relaxed) * num / den;
    out->rearm_calls  = atomic_load_explicit(&g_mp_cause_calls[MP_REARM], memory_order_relaxed);
    out->rearm_pages  = atomic_load_explicit(&g_mp_cause_pages[MP_REARM], memory_order_relaxed);
    out->rearm_ns     = atomic_load_explicit(&g_mp_cause_ticks[MP_REARM], memory_order_relaxed) * num / den;
    out->widen_calls        = atomic_load_explicit(&g_widen_calls, memory_order_relaxed);
    out->widen_extra_chunks = atomic_load_explicit(&g_widen_extra_chunks, memory_order_relaxed);
    out->widen_skip_cool    = atomic_load_explicit(&g_widen_skip_cool, memory_order_relaxed);
    out->widen_skip_alias   = atomic_load_explicit(&g_widen_skip_alias, memory_order_relaxed);
    out->widen_bad_hits     = atomic_load_explicit(&g_widen_bad_hits, memory_order_relaxed);
}
