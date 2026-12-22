// Android 起局准入：只用已持有窗口与 HostApi 实际读数，不套 iOS 签名权限阈值。
#include "native.h"
#include "as_type.h"
#include "s2a_hostapi.h"

#ifndef S2A_MEM_NEED_MB
#define S2A_MEM_NEED_MB 0
#endif
_Static_assert(S2A_MEM_NEED_MB >= 0, "memory budget must not be negative");
static char g_hint[640] = "Android 原生运行时尚未完成起局自检";
const char *s2a_selfcheck_hint(void) { return g_hint; }

static int selfcheck_fail(const char *why) {
    snprintf(g_hint, sizeof g_hint, "%s", why);
    LOG("【红】Android 自检不过：%s", g_hint);
    return 0;
}

int s2a_selfcheck(void) {
    uint64_t base = 0, size = 0;
    s2a_window_get(&base, &size);
    if (!s2a_window_ok() || !base || (base & ((1ull << 30) - 1)) ||
        (size != S2A_WIN_SIZE && size != S2A_WIN_SIZE_MIN) || base > (1ull << 39) - size)
        return selfcheck_fail("尚未持有完整、1 GiB 对齐且位于 39 位地址范围内的游戏窗口（75 GiB，退路 72 GiB）");
    const s2a_host_api_v1 *host = s2a_host_get();
    if (!host || host->hdr.size < sizeof *host || host->hdr.abi_version != S2A_HOST_API_ABI_VERSION ||
        !(host->capabilities & S2A_HOST_CAP_MEMINFO) || !host->meminfo ||
        host->meminfo->hdr.size < sizeof *host->meminfo ||
        host->meminfo->hdr.abi_version != S2A_HOST_API_ABI_VERSION || !host->meminfo->query)
        return selfcheck_fail("HostApi 内存查询接口未就绪");
    s2a_host_meminfo memory = {.size = sizeof memory, .abi_version = S2A_HOST_API_ABI_VERSION};
    int error = host->meminfo->query(host->host, &memory);
    if (error || memory.size < sizeof memory || memory.abi_version != S2A_HOST_API_ABI_VERSION ||
        !memory.total_bytes || !memory.available_bytes || memory.available_bytes > memory.total_bytes)
        return selfcheck_fail("HostApi 内存读数不可用或不完整，不能确认当前内存状况");
    LOG("Android 自检：持有窗口 %#llx +%llu MB｜物理内存 %llu MB｜当前可用 %llu MB（%s）｜进程 RSS %llu MB",
        (unsigned long long)base, (unsigned long long)(size >> 20),
        (unsigned long long)(memory.total_bytes >> 20), (unsigned long long)(memory.available_bytes >> 20),
        memory.flags & 1 ? "HostApi 明示硬上限" : "瞬时估计，非单进程硬上限",
        (unsigned long long)(memory.process_rss_bytes >> 20));
#if S2A_MEM_NEED_MB > 0
    if (memory.available_bytes < (uint64_t)S2A_MEM_NEED_MB * (1ull << 20))
        return selfcheck_fail("当前可用内存低于本构建明确声明的起局预算");
#endif
    snprintf(g_hint, sizeof g_hint, "Android 地址窗口与当前内存读数可用；不保证后续全部游戏分配成功");
    return 1;
}

// 程序 NPDM 的指令集与地址空间类型（META +0x0C：位 0 = AArch64，位 1–3 = 地址空间类型，见 runtime/src/as_type.h）。布局只支持
//   AArch64 + 类型 1（36 位）/ 3（39 位）；原先 32 位款一路走到 s2a_mem_init 的 layout_prepare 才 die()，安卓上是 SIGABRT 闪退（#3323）。
//   这里起局装模块前先读：AArch32 与 32 位地址空间各记一种原因（日志分得清），外壳 PlayerError.stopText 按下面两个开头认出、都给「这款是 32 位游戏」停局页
//   （android/tests/npdm_selfcheck_test.sh 核原生与外壳两边串一致）。读不到 NPDM 不拦：照旧由 s2a_mem_init 读、报具名原因。
#define S2A_NPDM_AARCH32_WHY "unsupported game: 32-bit (AArch32) program"
#define S2A_NPDM_AS32_WHY    "unsupported game: 32-bit address space"
int s2a_selfcheck_npdm(const char *npdm) {
    uint8_t meta[0x10];
    FILE *f = fopen(npdm, "rb");
    size_t n = f ? fread(meta, 1, sizeof meta, f) : 0;
    if (f) fclose(f);
    if (n < sizeof meta || memcmp(meta, "META", 4)) {
        LOG("Android 自检：读不到 NPDM 头（%s），指令集与地址空间类型交给装模块时再读", npdm);
        return 1;
    }
    unsigned flags = meta[0x0C], type = (flags >> 1) & 7, a64 = flags & 1;
    LOG("Android 自检：NPDM 标志 %#04x｜指令集 %s｜地址空间类型 %u（%s）", flags, a64 ? "AArch64" : "AArch32", type, s2a_as_type_bits(type));
    char why[160];
    if (!a64) {
        snprintf(why, sizeof why, S2A_NPDM_AARCH32_WHY " (NPDM flags %#04x, address space type %u)", flags, type);
        return selfcheck_fail(why);
    }
    if (type == 0 || type == 2) {   // 0 = 32 位、2 = 32 位无保留区
        snprintf(why, sizeof why, S2A_NPDM_AS32_WHY " (NPDM flags %#04x, address space type %u)", flags, type);
        return selfcheck_fail(why);
    }
    if (!s2a_as_type_top(type)) {   // 4–7 没有定义：照实报类型，不套 32 位那句
        snprintf(why, sizeof why, "unsupported game: NPDM address space type %u is undefined (NPDM flags %#04x)", type, flags);
        return selfcheck_fail(why);
    }
    return 1;
}
