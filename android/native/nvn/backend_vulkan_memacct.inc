// ---------------------------------------------------------------- 设备显存账（诊断，常开）
// 读档时 GL 显存一个取样间隔里从 ~125 MB 涨到 1–5 GB、被系统按 GPU_OVER_LIMIT 杀掉（Pura X，11-19），而日志里没有任何分配读数。
// 这里给每次 vkAllocateMemory / vkFreeMemory 按类别（nvn_vk_memacct.h）记存活字节，两种行（宿主日志里 grep "memacct"）：
//   memacct big  ：单笔 ≥ 64 MiB 的分配（每秒最多 8 行，超出的计数随下一行报）；
//   memacct step ：合计每越过一个新的 256 MiB 台阶报一行各类别现存量（高水位，回落再涨回不重报）。
// 句柄 → (字节, 类别) 用开放寻址表（删除做后移，不留墓碑），一把锁护；只在分配 / 释放时走，与驱动调用相比可忽略。
// 本文件在 nvn_vk_dq.inc 之后包含：下面的 vkFreeMemory 重定向接在两级回放的包装之上，后端（含后面的 .inc）每次释放都过账。
#define MA_BIG (64ull << 20)
#define MA_STEP (256ull << 20)
#define MA_SLOTS (1u << 17)
static const char *const ma_names[NVK_MA_N] = {
    "tex", "tex-bcdec", "bc-decode-dst", "bc-staging", "bc-shadow", "upload-staging", "frontend-buf", "wsi", "other",
};
static struct { VkDeviceMemory m; uint64_t bytes; uint32_t cat; } g_ma_tab[MA_SLOTS];
static pthread_mutex_t g_ma_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_ma_cur[NVK_MA_N], g_ma_live[NVK_MA_N], g_ma_total, g_ma_peak, g_ma_step, g_ma_n;
static uint64_t g_ma_untracked, g_ma_fails;
static uint64_t g_ma_win_ns; static uint32_t g_ma_win_n, g_ma_dropped;

static uint32_t ma_hash(VkDeviceMemory m) { return (uint32_t)(((uint64_t)(uintptr_t)m * 0x9E3779B97F4A7C15ull) >> 47) & (MA_SLOTS - 1); }
static uint64_t ma_now_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
static int ma_big_ok_locked(void) {   // 大块行限速：每秒最多 8 行
    uint64_t now = ma_now_ns();
    if (now - g_ma_win_ns >= 1000000000ull) { g_ma_win_ns = now; g_ma_win_n = 0; }
    if (g_ma_win_n >= 8) { g_ma_dropped++; return 0; }
    g_ma_win_n++;
    return 1;
}
static int ma_cats_locked(char *b, size_t n) {   // 各类别现存量：名字=MiB/个数（空类别不列）
    int at = 0;
    for (int i = 0; i < NVK_MA_N && at >= 0 && (size_t)at < n; i++)
        if (g_ma_live[i])
            at += snprintf(b + at, n - (size_t)at, " %s=%.1fMiB/%llu", ma_names[i], (double)g_ma_cur[i] / 1048576.0, (unsigned long long)g_ma_live[i]);
    return at;
}

void nvn_vk_memacct_alloc(VkDeviceMemory m, uint64_t bytes, int cat) {
    if (!m) return;
    if (cat < 0 || cat >= NVK_MA_N) cat = NVK_MA_OTHER;
    char big[256], step[640]; big[0] = step[0] = 0;
    pthread_mutex_lock(&g_ma_mu);
    if (g_ma_n >= MA_SLOTS - MA_SLOTS / 8) { g_ma_untracked++; pthread_mutex_unlock(&g_ma_mu); return; }   // 表满：不记（释放时也查不到，账平）
    uint32_t i = ma_hash(m);
    while (g_ma_tab[i].m) i = (i + 1) & (MA_SLOTS - 1);
    g_ma_tab[i].m = m; g_ma_tab[i].bytes = bytes; g_ma_tab[i].cat = (uint32_t)cat; g_ma_n++;
    g_ma_cur[cat] += bytes; g_ma_live[cat]++; g_ma_total += bytes;
    if (g_ma_total > g_ma_peak) g_ma_peak = g_ma_total;
    if (bytes >= MA_BIG && ma_big_ok_locked()) {
        snprintf(big, sizeof big, "memacct big: %.1f MiB cat=%s total=%.1fMiB live=%llu dropped=%u",
                 (double)bytes / 1048576.0, ma_names[cat], (double)g_ma_total / 1048576.0, (unsigned long long)g_ma_n, g_ma_dropped);
        g_ma_dropped = 0;
    }
    if (g_ma_total >= (g_ma_step + 1) * MA_STEP) {
        g_ma_step = g_ma_total / MA_STEP;
        int at = snprintf(step, sizeof step, "memacct step %llu MiB: total=%.1fMiB peak=%.1fMiB live=%llu untracked=%llu fails=%llu |",
                          (unsigned long long)(g_ma_step * (MA_STEP >> 20)), (double)g_ma_total / 1048576.0, (double)g_ma_peak / 1048576.0,
                          (unsigned long long)g_ma_n, (unsigned long long)g_ma_untracked, (unsigned long long)g_ma_fails);
        if (at > 0 && (size_t)at < sizeof step) ma_cats_locked(step + at, sizeof step - (size_t)at);
    }
    pthread_mutex_unlock(&g_ma_mu);
    if (big[0]) nvn_plat_log(NVN_PLAT_LOG_INFO, "mem", big);
    if (step[0]) nvn_plat_log(NVN_PLAT_LOG_INFO, "mem", step);
}

void nvn_vk_memacct_free(VkDeviceMemory m) {
    if (!m) return;
    pthread_mutex_lock(&g_ma_mu);
    uint32_t i = ma_hash(m);
    while (g_ma_tab[i].m && g_ma_tab[i].m != m) i = (i + 1) & (MA_SLOTS - 1);
    if (g_ma_tab[i].m) {
        uint32_t cat = g_ma_tab[i].cat;
        g_ma_cur[cat] -= g_ma_tab[i].bytes; g_ma_live[cat]--; g_ma_total -= g_ma_tab[i].bytes; g_ma_n--;
        for (uint32_t j = i;;) {   // 后移删除：把探测链上后面能前移的项挪进空位
            j = (j + 1) & (MA_SLOTS - 1);
            if (!g_ma_tab[j].m) break;
            uint32_t k = ma_hash(g_ma_tab[j].m);
            if ((j > i && (k <= i || k > j)) || (j < i && k <= i && k > j)) { g_ma_tab[i] = g_ma_tab[j]; i = j; }
        }
        g_ma_tab[i].m = VK_NULL_HANDLE;
    }
    pthread_mutex_unlock(&g_ma_mu);
}

// 分配失败也报一行（限速同大块行）：GPU_OVER_LIMIT 之前驱动若先拒了，能看到是哪一类。
static void ma_fail(uint64_t bytes, int cat, VkResult r) {
    char b[200]; b[0] = 0;
    pthread_mutex_lock(&g_ma_mu);
    g_ma_fails++;
    if (ma_big_ok_locked())
        snprintf(b, sizeof b, "memacct fail: %.1f MiB cat=%s rc=%d total=%.1fMiB", (double)bytes / 1048576.0,
                 ma_names[cat >= 0 && cat < NVK_MA_N ? cat : NVK_MA_OTHER], (int)r, (double)g_ma_total / 1048576.0);
    pthread_mutex_unlock(&g_ma_mu);
    if (b[0]) nvn_plat_log(NVN_PLAT_LOG_RED, "mem", b);
}

static VkResult ma_alloc(VkDevice d, const VkMemoryAllocateInfo *ai, VkDeviceMemory *m, int cat) {
    VkResult r = vkAllocateMemory(d, ai, NULL, m);
    if (r == VK_SUCCESS && *m) nvn_vk_memacct_alloc(*m, (uint64_t)ai->allocationSize, cat);
    else ma_fail((uint64_t)ai->allocationSize, cat, r);
    return r;
}

static VKAPI_ATTR void VKAPI_CALL ma_vkFreeMemory(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) {
    if (m) nvn_vk_memacct_free(m);   // 先出账再真释放：释放之后同一句柄可能马上被别的线程分到
    vkFreeMemory(d, m, a);
}
#undef vkFreeMemory
#define vkFreeMemory ma_vkFreeMemory
