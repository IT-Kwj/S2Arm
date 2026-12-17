// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 驱动侧对象计数（诊断，常开）：不经 vkAllocateMemory 的 Vulkan 对象（管线、描述符池、查询池、视图、帧缓冲、渲染通道、着色器模块、
//   采样器）占的显存驱动自己分，memacct（按 vkAllocateMemory 记账）看不见。真机 12-16 一局恢复出图后 kgsl 计账 1.58 → 7.12 GB、
//   memacct 只到 3.8 GB 上下，差的几 GB 要按对象类分账才知道是谁。这里数每类的累计新建与现存（新建 − 销毁），memacct tick 行带出
//   （grep "memacct tick" 的「objs」段），与同一行的驱动堆用量（VK_EXT_memory_budget）对着看：kgsl 涨时跟哪一类走。
// 一个名字只由一层持有，各层之间显式调下一层，不靠撤宏改指：
//   - 新建（除管线）：本文件用函数式宏持有名字（只改调用、不改取址），包装里用括号名调驱动；
//   - 销毁：名字归两级回放（nvn_vk_dq.inc 的 w_* 与 dq_raw_destroy_*），它们的真销毁经 NVK_OBJ_DESTROY 调到这里的 oc_vkDestroy*，再调驱动；
//   - 建管线：外层名归本文件，经 NVK_GPIPE_OUTER / NVK_CPIPE_OUTER 选最外层——调试构建里阶段观察（nvn_vk_stage_watchdog.inc）挂成最外层、
//     里面调这里的计数包装（阶段 → 计数 → 驱动），其余构建外层就是计数包装（缺省绑定在 backend_vulkan.c 包含两级回放之后）。
//   本文件要在 nvn_vk_dq.inc 之前包含。别的翻译单元（BC 解码、直连层、上屏）不在这里数。
// 命令池（每个池的命令缓冲录制区 Adreno 从 kgsl 分、reset 不还）、缓冲视图 12-17 加：trMx9w 对不上的约 730 MiB 末段还在涨，按来源拆
enum { OBJ_GPIPE, OBJ_CPIPE, OBJ_DPOOL, OBJ_QPOOL, OBJ_VIEW, OBJ_FB, OBJ_RP, OBJ_SHMOD, OBJ_SAMP, OBJ_CPOOL, OBJ_BVIEW, OBJ_N };
static const char *const g_obj_names[OBJ_N] = {"gpipe", "cpipe", "dpool", "qpool", "view", "fb", "rp", "shmod", "samp", "cpool", "bview"};
static _Atomic uint64_t g_obj_new[OBJ_N], g_obj_del[OBJ_N];
static _Atomic uint64_t g_pipe_live;   // 管线现存（图形与计算共用一个销毁入口，分不开类，合计记）
static inline void obj_new(int k, uint64_t n) { atomic_fetch_add_explicit(&g_obj_new[k], n, memory_order_relaxed); }
static inline void obj_del(int k) { atomic_fetch_add_explicit(&g_obj_del[k], 1, memory_order_relaxed); }
static uint64_t obj_pipes_made(const VkPipeline *p, uint32_t n) { uint64_t c = 0; for (uint32_t i = 0; p && i < n; i++) c += p[i] != VK_NULL_HANDLE; return c; }

// 管线私有内存（诊断，VK_KHR_pipeline_executable_properties）：真机 12-17 trMx6w 缺口约 3.5 GB，读码能定的各类加起来约 0.75 GB，
//   剩下只有每条管线驱动私有的内存（寄存器溢出 scratch 等）能随管线数涨到 GB 级。驱动暴露扩展时，建管线带 CAPTURE_STATISTICS，
//   建完读每个可执行体的统计，名字里有 private / scratch / spill / pvt 且像字节量（memory / size / bytes）的项按字节累加，
//   按管线句柄记进表（销毁时减）：tick 报现存总和、累计总和、有这类非零项的管线数。统计名与单位驱动自定，头几条管线的全部统计原样打一行，
//   单位以那几行为准。扩展没有 / nvk_pipe_stats=0：tick 写「管线私有内存：无此扩展 / 已关」。
enum { PST_LIVE = 16384, PST_DUMP = 4 };
static int g_pst_on, g_pst_ever;   // 会话打开时定（pst_open），之后只读；ever = 进程里开过（用例读）
static const char *g_pst_off_why = "未打开";
static PFN_vkGetPipelineExecutablePropertiesKHR g_pst_props;
static PFN_vkGetPipelineExecutableStatisticsKHR g_pst_stats;
static pthread_mutex_t g_pst_mu = PTHREAD_MUTEX_INITIALIZER;
static struct { uint64_t h, bytes; } g_pst_live[PST_LIVE]; static uint32_t g_pst_nlive;
static _Atomic uint64_t g_pst_live_bytes, g_pst_all_bytes, g_pst_q, g_pst_nz, g_pst_dumped, g_pst_del_n, g_pst_del_bytes;   // del：开着时销毁的管线条数 / 它们读到的私有内存
static void pst_open(VkDevice d, int ext) {
    g_pst_on = 0; g_pst_props = NULL; g_pst_stats = NULL;
    if (!ext) { g_pst_off_why = "无此扩展"; nvn_plat_log(NVN_PLAT_LOG_INFO, "mem", "管线私有内存：无此扩展（VK_KHR_pipeline_executable_properties），tick 不报"); return; }
    if (!nvn_plat_flag("nvk_pipe_stats", 1)) { g_pst_off_why = "已关"; return; }
    g_pst_props = (PFN_vkGetPipelineExecutablePropertiesKHR)vkGetDeviceProcAddr(d, "vkGetPipelineExecutablePropertiesKHR");
    g_pst_stats = (PFN_vkGetPipelineExecutableStatisticsKHR)vkGetDeviceProcAddr(d, "vkGetPipelineExecutableStatisticsKHR");
    if (!g_pst_props || !g_pst_stats) { g_pst_off_why = "取不到函数"; return; }
    g_pst_on = g_pst_ever = 1;
}
static int pst_is_mem(const char *name) {   // 名字（不分大小写）同时像「私有 / 溢出」和「字节量」
    char l[VK_MAX_DESCRIPTION_SIZE]; size_t i = 0;
    for (; name[i] && i + 1 < sizeof l; i++) l[i] = (char)((name[i] >= 'A' && name[i] <= 'Z') ? name[i] + 32 : name[i]);
    l[i] = 0;
    const int priv = strstr(l, "private") || strstr(l, "scratch") || strstr(l, "spill") || strstr(l, "pvt");
    const int mem = strstr(l, "memory") || strstr(l, "size") || strstr(l, "bytes") || strstr(l, "mem");
    return priv && mem;
}
static void pst_note(VkDevice d, VkPipeline pipe) {   // 建完一条：读统计、记表
    VkPipelineInfoKHR pi = {.sType = VK_STRUCTURE_TYPE_PIPELINE_INFO_KHR, .pipeline = pipe};
    uint32_t ne = 0;
    if (g_pst_props(d, &pi, &ne, NULL) != VK_SUCCESS || !ne) return;
    if (ne > 8) ne = 8;
    VkPipelineExecutablePropertiesKHR ep[8];
    for (uint32_t i = 0; i < ne; i++) ep[i] = (VkPipelineExecutablePropertiesKHR){.sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_PROPERTIES_KHR};
    if (g_pst_props(d, &pi, &ne, ep) < 0) return;
    const int dump = atomic_fetch_add_explicit(&g_pst_dumped, 1, memory_order_relaxed) < PST_DUMP;
    char line[1536]; int at = dump ? snprintf(line, sizeof line, "管线统计（原样，第 %llu 条）：", (unsigned long long)atomic_load(&g_pst_dumped)) : 0;
    uint64_t bytes = 0;
    for (uint32_t e = 0; e < ne; e++) {
        VkPipelineExecutableInfoKHR ei = {.sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_INFO_KHR, .pipeline = pipe, .executableIndex = e};
        uint32_t ns = 0;
        if (g_pst_stats(d, &ei, &ns, NULL) != VK_SUCCESS || !ns) continue;
        if (ns > 32) ns = 32;
        VkPipelineExecutableStatisticKHR st[32];
        for (uint32_t i = 0; i < ns; i++) st[i] = (VkPipelineExecutableStatisticKHR){.sType = VK_STRUCTURE_TYPE_PIPELINE_EXECUTABLE_STATISTIC_KHR};
        if (g_pst_stats(d, &ei, &ns, st) < 0) continue;
        if (dump && at > 0 && (size_t)at < sizeof line) at += snprintf(line + at, sizeof line - (size_t)at, " [%s]", ep[e].name);
        for (uint32_t i = 0; i < ns; i++) {
            uint64_t v = 0; int num = 1;
            switch (st[i].format) {
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_UINT64_KHR: v = st[i].value.u64; break;
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_INT64_KHR: v = st[i].value.i64 > 0 ? (uint64_t)st[i].value.i64 : 0; break;
            case VK_PIPELINE_EXECUTABLE_STATISTIC_FORMAT_FLOAT64_KHR: v = st[i].value.f64 > 0 ? (uint64_t)st[i].value.f64 : 0; break;
            default: num = 0; break;
            }
            if (num && pst_is_mem(st[i].name)) bytes += v;
            if (dump && at > 0 && (size_t)at < sizeof line) at += snprintf(line + at, sizeof line - (size_t)at, " %s=%llu", st[i].name, (unsigned long long)v);
        }
    }
    if (dump) nvn_plat_log(NVN_PLAT_LOG_INFO, "mem", line);
    atomic_fetch_add_explicit(&g_pst_q, 1, memory_order_relaxed);
    if (!bytes) return;
    atomic_fetch_add_explicit(&g_pst_nz, 1, memory_order_relaxed); atomic_fetch_add_explicit(&g_pst_all_bytes, bytes, memory_order_relaxed);
    const uint64_t h = (uint64_t)(uintptr_t)pipe;
    pthread_mutex_lock(&g_pst_mu);
    if (g_pst_nlive < PST_LIVE / 2)
        for (uint32_t i = (uint32_t)((h * 0x9E3779B97F4A7C15ull) >> 50) & (PST_LIVE - 1);; i = (i + 1) & (PST_LIVE - 1))
            if (!g_pst_live[i].h) { g_pst_live[i].h = h; g_pst_live[i].bytes = bytes; g_pst_nlive++; atomic_fetch_add_explicit(&g_pst_live_bytes, bytes, memory_order_relaxed); break; }
    pthread_mutex_unlock(&g_pst_mu);
}
static void pst_forget(VkPipeline pipe) {   // 销毁：从表里取出（后移删除）、现存减掉
    const uint64_t h = (uint64_t)(uintptr_t)pipe;
    pthread_mutex_lock(&g_pst_mu);
    uint32_t i = (uint32_t)((h * 0x9E3779B97F4A7C15ull) >> 50) & (PST_LIVE - 1);
    for (; g_pst_live[i].h && g_pst_live[i].h != h; i = (i + 1) & (PST_LIVE - 1)) {}
    atomic_fetch_add_explicit(&g_pst_del_n, 1, memory_order_relaxed);
    if (g_pst_live[i].h) {
        atomic_fetch_add_explicit(&g_pst_del_bytes, g_pst_live[i].bytes, memory_order_relaxed);
        atomic_fetch_sub_explicit(&g_pst_live_bytes, g_pst_live[i].bytes, memory_order_relaxed); g_pst_live[i].h = 0; g_pst_nlive--;
        for (uint32_t j = (i + 1) & (PST_LIVE - 1); g_pst_live[j].h; j = (j + 1) & (PST_LIVE - 1)) {
            const uint64_t eh = g_pst_live[j].h, eb = g_pst_live[j].bytes; g_pst_live[j].h = 0;
            uint32_t k = (uint32_t)((eh * 0x9E3779B97F4A7C15ull) >> 50) & (PST_LIVE - 1);
            while (g_pst_live[k].h) k = (k + 1) & (PST_LIVE - 1);
            g_pst_live[k].h = eh; g_pst_live[k].bytes = eb;
        }
    }
    pthread_mutex_unlock(&g_pst_mu);
}
static void pst_close(void) {
    pthread_mutex_lock(&g_pst_mu); memset(g_pst_live, 0, sizeof g_pst_live); g_pst_nlive = 0; atomic_store(&g_pst_live_bytes, 0); pthread_mutex_unlock(&g_pst_mu);
    g_pst_on = 0;
}
// 用例读：0 = 读到统计的管线数、1 = 有私有内存类非零项的、2 = 现存字节、3 = 累计字节、4 = 销毁条数、5 = 销毁的字节；-1 = 进程里开过没（1 / 0）
uint64_t nvn_vk_dbg_pst(int which) {
    if (which < 0) return (uint64_t)g_pst_ever;
    _Atomic uint64_t *const v[] = {&g_pst_q, &g_pst_nz, &g_pst_live_bytes, &g_pst_all_bytes, &g_pst_del_n, &g_pst_del_bytes};
    return which < 6 ? atomic_load(v[which]) : 0;
}
// 带 CAPTURE_STATISTICS 再建（复制建管线参数，只改 flags）；n 条以内用栈
#define PST_CREATE(KIND, CI_T, FN)                                                                                              \
    if (g_pst_on && n && n <= 16) {                                                                                             \
        CI_T cp[16]; memcpy(cp, ci, n * sizeof *ci);                                                                            \
        for (uint32_t i = 0; i < n; i++) cp[i].flags |= VK_PIPELINE_CREATE_CAPTURE_STATISTICS_BIT_KHR;                         \
        r = FN(d, pc, n, cp, a, p);                                                                                             \
        if (r >= 0) for (uint32_t i = 0; i < n; i++) if (p[i] != VK_NULL_HANDLE) pst_note(d, p[i]);                             \
    } else r = FN(d, pc, n, ci, a, p);
static VkResult oc_vkCreateGraphicsPipelines(VkDevice d, VkPipelineCache pc, uint32_t n, const VkGraphicsPipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {
    VkResult r;
    PST_CREATE(OBJ_GPIPE, VkGraphicsPipelineCreateInfo, vkCreateGraphicsPipelines)
    if (r >= 0) { const uint64_t m = obj_pipes_made(p, n); obj_new(OBJ_GPIPE, m); atomic_fetch_add_explicit(&g_pipe_live, m, memory_order_relaxed); }
    return r;
}
static VkResult oc_vkCreateComputePipelines(VkDevice d, VkPipelineCache pc, uint32_t n, const VkComputePipelineCreateInfo *ci, const VkAllocationCallbacks *a, VkPipeline *p) {
    VkResult r;
    PST_CREATE(OBJ_CPIPE, VkComputePipelineCreateInfo, vkCreateComputePipelines)
    if (r >= 0) { const uint64_t m = obj_pipes_made(p, n); obj_new(OBJ_CPIPE, m); atomic_fetch_add_explicit(&g_pipe_live, m, memory_order_relaxed); }
    return r;
}
static void oc_vkDestroyPipeline(VkDevice d, VkPipeline p, const VkAllocationCallbacks *a) {
    if (p != VK_NULL_HANDLE) { atomic_fetch_sub_explicit(&g_pipe_live, 1, memory_order_relaxed); if (g_pst_on) pst_forget(p); }
    vkDestroyPipeline(d, p, a);
}
#define OC_PAIR(K, T, CI)                                                                                                   \
    static VkResult oc_vkCreate##T(VkDevice d, const CI *ci, const VkAllocationCallbacks *a, Vk##T *o) {                   \
        const VkResult r = vkCreate##T(d, ci, a, o);                                                                        \
        if (r == VK_SUCCESS && o && *o != VK_NULL_HANDLE) obj_new(K, 1);                                                    \
        return r;                                                                                                           \
    }                                                                                                                       \
    static void oc_vkDestroy##T(VkDevice d, Vk##T o, const VkAllocationCallbacks *a) {                                     \
        if (o != VK_NULL_HANDLE) obj_del(K);                                                                                \
        vkDestroy##T(d, o, a);                                                                                              \
    }
// 每个描述符驱动实占字节（平台常量，按类型；下标 = VkDescriptorType 0..10）。出处：真机探针 dpprobe_1217（vivo Adreno，独立 Vulkan 进程，
//   每步后 10 秒读 dumpsys gpu --gpumem 本进程；建池按参数一次占满、删池全还、reset 复用不涨）：
//   整池组（maxSets 1，8449 图 + 1281 采样器）2.46 MiB / 池 ≈ 265 B / 个；段池（9 类各 1024）3.40 MiB ≈ 387 B；组池（9 类各 4096）13.61 MiB ≈ 387 B。
//   探针只分到池的类型组合、分不到单类，表里先全取 390（≥ 实测最大值，保守）；有单类读数再分开填。替掉的旧估算：64 B（复用层）、88 B（整池组，PSS 差推的）。
//   别的 GPU（鸿蒙 Maleoon 等）没实测前沿用同一张表。
enum { DESC_T_N = 11 };
static const uint16_t g_desc_bytes[DESC_T_N] = {390, 390, 390, 390, 390, 390, 390, 390, 390, 390, 390};
static uint64_t desc_bytes(VkDescriptorType t) { return (uint32_t)t < DESC_T_N ? g_desc_bytes[t] : 390; }
static uint64_t desc_pool_bytes(const VkDescriptorPoolSize *ps, uint32_t n) {   // 一个池按建池参数的真字节
    uint64_t b = 0; for (uint32_t i = 0; ps && i < n; i++) b += (uint64_t)ps[i].descriptorCount * desc_bytes(ps[i].type);
    return b;
}
// ---- 进程显存对账（诊断，常开）：进程里每一笔 vkAllocateMemory / vkFreeMemory 按调用点打标签记存活字节 ----
// 真机 12-17：除图像、描述符池外各类驱动对象合计 < 20 MiB（探针 objprobe_1217），图像驱动按报的大小如实记（×1.00），
//   缺口剩下的约 2 GB 只能在 vkAllocateMemory 直接分的显存里。这里按句柄记「哪一路分的、多少字节」，tick 出各路合计，与 gpu_game
//   （dumpsys gpu --gpumem 本进程）并排：gpu_game − 分配合计 − 描述符池真字节 − 交换链 = 驱动自己的私有分配。
// 各路接法：后端翻译单元在本文件下方用函数式宏接住 vkAllocateMemory、经两级回放的 NVK_OBJ_DESTROY 接住 vkFreeMemory（memacct 记的就是这一路，
//   两者应相等，对不上说明 memacct 漏了调用点）；别的翻译单元（BC 解码、直连层、上屏）经弱符号 s2a_vkmem_note / s2a_vkmem_forget
//   报进来（单独编的用例里没有这两个符号就不报）。不经本文件的：后端里比本文件先包含的探针（nvn_vk_vattr_probe.inc，建完即删）。
// 标签是跨翻译单元的约定（别处按数字报）：0 后端、1 BC 解码、2 直连、3 上屏。direct/vk_device.c 的导入探测在同一个函数里分了就删，不报。
enum { VKM_BACKEND, VKM_BCDEC, VKM_DIRECT, VKM_PRESENT, VKM_N };
static const char *const g_vkm_names[VKM_N] = {"后端", "BC解码", "直连", "上屏"};
enum { VKM_TAB = 65536 };
static struct { uint64_t h, bytes; uint8_t tag; } g_vkm[VKM_TAB]; static uint32_t g_vkm_n;
static pthread_mutex_t g_vkm_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_vkm_live[VKM_N], g_vkm_lost, g_vkm_ever;   // 各路存活字节 / 表满没记上的笔数 / 累计记过的笔数
static uint32_t vkm_slot(uint64_t h) { return (uint32_t)((h * 0x9E3779B97F4A7C15ull) >> 48) & (VKM_TAB - 1); }
void s2a_vkmem_note(int tag, uint64_t h, uint64_t bytes) {
    if (!h || tag < 0 || tag >= VKM_N) return;
    atomic_fetch_add_explicit(&g_vkm_ever, 1, memory_order_relaxed);
    pthread_mutex_lock(&g_vkm_mu);
    if (g_vkm_n < VKM_TAB / 2) {
        uint32_t i = vkm_slot(h); while (g_vkm[i].h && g_vkm[i].h != h) i = (i + 1) & (VKM_TAB - 1);
        if (g_vkm[i].h) atomic_fetch_sub_explicit(&g_vkm_live[g_vkm[i].tag], g_vkm[i].bytes, memory_order_relaxed);   // 同句柄旧项（漏了释放）：顶掉
        else g_vkm_n++;
        g_vkm[i].h = h; g_vkm[i].bytes = bytes; g_vkm[i].tag = (uint8_t)tag;
        atomic_fetch_add_explicit(&g_vkm_live[tag], bytes, memory_order_relaxed);
    } else atomic_fetch_add_explicit(&g_vkm_lost, 1, memory_order_relaxed);
    pthread_mutex_unlock(&g_vkm_mu);
}
void s2a_vkmem_forget(uint64_t h) {
    if (!h) return;
    pthread_mutex_lock(&g_vkm_mu);
    uint32_t i = vkm_slot(h);
    while (g_vkm[i].h && g_vkm[i].h != h) i = (i + 1) & (VKM_TAB - 1);
    if (g_vkm[i].h) {
        atomic_fetch_sub_explicit(&g_vkm_live[g_vkm[i].tag], g_vkm[i].bytes, memory_order_relaxed); g_vkm[i].h = 0; g_vkm_n--;
        for (uint32_t j = (i + 1) & (VKM_TAB - 1); g_vkm[j].h; j = (j + 1) & (VKM_TAB - 1)) {   // 后移删除
            const uint64_t eh = g_vkm[j].h, eb = g_vkm[j].bytes; const uint8_t et = g_vkm[j].tag; g_vkm[j].h = 0;
            uint32_t k = vkm_slot(eh); while (g_vkm[k].h) k = (k + 1) & (VKM_TAB - 1);
            g_vkm[k].h = eh; g_vkm[k].bytes = eb; g_vkm[k].tag = et;
        }
    }
    pthread_mutex_unlock(&g_vkm_mu);
}
// 用例读：0..VKM_N-1 各路存活字节、VKM_N 合计、VKM_N+1 表满没记上的笔数、VKM_N+2 累计记过的笔数
uint64_t nvn_vk_dbg_vkm(int which) {
    if (which >= 0 && which < VKM_N) return atomic_load(&g_vkm_live[which]);
    if (which == VKM_N) { uint64_t t = 0; for (int k = 0; k < VKM_N; k++) t += atomic_load(&g_vkm_live[k]); return t; }
    if (which == VKM_N + 1) return atomic_load(&g_vkm_lost);
    if (which == VKM_N + 2) return atomic_load(&g_vkm_ever);
    return 0;
}
static VkResult oc_vkAllocateMemory(VkDevice d, const VkMemoryAllocateInfo *ai, const VkAllocationCallbacks *a, VkDeviceMemory *m) {
    const VkResult r = vkAllocateMemory(d, ai, a, m);
    if (r == VK_SUCCESS && m && *m && ai) s2a_vkmem_note(VKM_BACKEND, (uint64_t)(uintptr_t)*m, ai->allocationSize);
    return r;
}
static void oc_vkFreeMemory(VkDevice d, VkDeviceMemory m, const VkAllocationCallbacks *a) {
    if (m) s2a_vkmem_forget((uint64_t)(uintptr_t)m);   // 先出账再真释放：释放后同一句柄可能马上被别的线程分到
    vkFreeMemory(d, m, a);
}
// ---- 描述符池按需定量（根修，真机 12-17 探针 dpprobe_1217）----
// 池的显存按建池参数一次占满（每个描述符约 265–387 B），和分没分出组无关。原先段池 9 类各 1024、组池 9 类各 4096 全开，一池 3.4 / 13.6 MiB，
// 绝大多数类型用不上。改成：建布局时记下每类描述符数（按句柄，dslt）；每分出一组记进累计（dmix：组数、每类描述符数）；
// 建池时每类 = max(这次请求真要的, 累计平均每组 × 池组数 × 5/4)，没用过的类不开；池组数按「一池约 DMIX_TARGET 个描述符」定
// （平均每组 m 个 → 组数 ≈ DMIX_TARGET / m，夹在请求所需和调用方给的上限之间）。目标一池 1–2 MiB。
// 请求里有不认识的布局（不经本文件建的）→ 返回 0，调用方用老参数。
enum { DSLT_N = 8192, DMIX_TARGET = 4096 };
struct dslt_ent { uint64_t h; uint32_t n[DESC_T_N]; uint8_t bad; };
static struct dslt_ent g_dslt[DSLT_N]; static uint32_t g_dslt_n;
static pthread_mutex_t g_dslt_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_dmix_sets, g_dmix_n[DESC_T_N];   // 累计：分出的组数 / 各类描述符数
static _Atomic uint64_t g_dmix_sized, g_dmix_sized_bytes, g_dmix_legacy;   // 按需建的池数 / 它们的真字节合计 / 用老参数建的池数
static uint32_t dslt_slot(uint64_t h) { return (uint32_t)((h * 0x9E3779B97F4A7C15ull) >> 51) & (DSLT_N - 1); }
static VkResult oc_vkCreateDescriptorSetLayout(VkDevice d, const VkDescriptorSetLayoutCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorSetLayout *o) {
    const VkResult r = vkCreateDescriptorSetLayout(d, ci, a, o);
    if (r != VK_SUCCESS || !o || *o == VK_NULL_HANDLE || !ci) return r;
    struct dslt_ent e; memset(&e, 0, sizeof e); e.h = (uint64_t)(uintptr_t)*o;
    for (uint32_t i = 0; i < ci->bindingCount; i++) {
        const VkDescriptorSetLayoutBinding *bd = &ci->pBindings[i];
        if ((uint32_t)bd->descriptorType >= DESC_T_N) { e.bad = 1; continue; }   // 内联块等：不按个数计池，这个布局走老参数
        e.n[bd->descriptorType] += bd->descriptorCount;
    }
    pthread_mutex_lock(&g_dslt_mu);
    if (g_dslt_n < DSLT_N / 2) {
        uint32_t i = dslt_slot(e.h); while (g_dslt[i].h) i = (i + 1) & (DSLT_N - 1);
        g_dslt[i] = e; g_dslt_n++;
    }
    pthread_mutex_unlock(&g_dslt_mu);
    return r;
}
static void oc_vkDestroyDescriptorSetLayout(VkDevice d, VkDescriptorSetLayout o, const VkAllocationCallbacks *a) {
    if (o != VK_NULL_HANDLE) {
        const uint64_t h = (uint64_t)(uintptr_t)o;
        pthread_mutex_lock(&g_dslt_mu);
        uint32_t i = dslt_slot(h);
        while (g_dslt[i].h && g_dslt[i].h != h) i = (i + 1) & (DSLT_N - 1);
        if (g_dslt[i].h) {
            g_dslt[i].h = 0; g_dslt_n--;
            for (uint32_t j = (i + 1) & (DSLT_N - 1); g_dslt[j].h; j = (j + 1) & (DSLT_N - 1)) {   // 后移删除
                const struct dslt_ent e = g_dslt[j]; g_dslt[j].h = 0;
                uint32_t k = dslt_slot(e.h); while (g_dslt[k].h) k = (k + 1) & (DSLT_N - 1);
                g_dslt[k] = e;
            }
        }
        pthread_mutex_unlock(&g_dslt_mu);
    }
    vkDestroyDescriptorSetLayout(d, o, a);
}
static int dslt_need(const VkDescriptorSetLayout *l, uint32_t n, uint64_t *need) {   // 把 n 个布局的每类描述符数加进 need；有不认识的返回 0
    int ok = 1;
    pthread_mutex_lock(&g_dslt_mu);
    for (uint32_t k = 0; k < n && ok; k++) {
        const uint64_t h = (uint64_t)(uintptr_t)l[k];
        uint32_t i = dslt_slot(h);
        while (g_dslt[i].h && g_dslt[i].h != h) i = (i + 1) & (DSLT_N - 1);
        if (!h || !g_dslt[i].h || g_dslt[i].bad) { ok = 0; break; }
        for (int t = 0; t < DESC_T_N; t++) need[t] += g_dslt[i].n[t];
    }
    pthread_mutex_unlock(&g_dslt_mu);
    return ok;
}
// 分出了 times 次「这 n 个布局各一组」：记进累计。不认识的布局不记
static void dmix_note(const VkDescriptorSetLayout *l, uint32_t n, uint32_t times) {
    uint64_t need[DESC_T_N] = {0};
    if (!times || !dslt_need(l, n, need)) return;
    atomic_fetch_add_explicit(&g_dmix_sets, (uint64_t)n * times, memory_order_relaxed);
    for (int t = 0; t < DESC_T_N; t++) if (need[t]) atomic_fetch_add_explicit(&g_dmix_n[t], need[t] * times, memory_order_relaxed);
}
// 按需定建池参数：请求 = n 个布局各 want 组；组数上限 sets_cap。ps 至少 DESC_T_N 项。1 = 定好了，0 = 有不认识的布局（用老参数）
static int dmix_pool(const VkDescriptorSetLayout *l, uint32_t n, uint32_t want, uint32_t sets_cap, VkDescriptorPoolSize *ps, uint32_t *nps, uint32_t *max_sets) {
    uint64_t need[DESC_T_N] = {0};
    if (n && !dslt_need(l, n, need)) return 0;
    const uint64_t sets = atomic_load_explicit(&g_dmix_sets, memory_order_relaxed);
    double avg[DESC_T_N], per_set = 0;
    for (int t = 0; t < DESC_T_N; t++) { avg[t] = sets ? (double)atomic_load_explicit(&g_dmix_n[t], memory_order_relaxed) / (double)sets : 0; per_set += avg[t]; }
    uint64_t req_sets = (uint64_t)n * (want ? want : 1), ms = per_set > 0 ? (uint64_t)((double)DMIX_TARGET / per_set) : sets_cap;
    if (ms > sets_cap) ms = sets_cap;
    if (ms < req_sets) ms = req_sets;
    if (ms < 1) ms = 1;
    uint32_t k = 0;
    for (int t = 0; t < DESC_T_N; t++) {
        uint64_t c = (uint64_t)(avg[t] * (double)ms * 1.25 + 0.999);
        const uint64_t r = need[t] * (want ? want : 1);
        if (c < r) c = r;
        if (!c) continue;
        ps[k].type = (VkDescriptorType)t; ps[k].descriptorCount = c > UINT32_MAX ? UINT32_MAX : (uint32_t)c; k++;
    }
    if (!k) { ps[0].type = VK_DESCRIPTOR_TYPE_SAMPLER; ps[0].descriptorCount = 1; k = 1; }   // 空布局也要一项（poolSizeCount 不能是 0）
    *nps = k; *max_sets = (uint32_t)ms;
    atomic_fetch_add_explicit(&g_dmix_sized, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&g_dmix_sized_bytes, desc_pool_bytes(ps, k), memory_order_relaxed);
    return 1;
}
static void dmix_legacy_note(void) { atomic_fetch_add_explicit(&g_dmix_legacy, 1, memory_order_relaxed); }
// 用例读：0 累计组数 1 按需建池数 2 按需池真字节合计 3 老参数建池数 4 认识的布局数
uint64_t nvn_vk_dbg_dmix(int which) {
    if (which == 0) return atomic_load(&g_dmix_sets);
    if (which == 1) return atomic_load(&g_dmix_sized);
    if (which == 2) return atomic_load(&g_dmix_sized_bytes);
    if (which == 3) return atomic_load(&g_dmix_legacy);
    if (which == 4) { pthread_mutex_lock(&g_dslt_mu); const uint64_t v = g_dslt_n; pthread_mutex_unlock(&g_dslt_mu); return v; }
    return 0;
}
// 描述符池驱动侧真字节（不进 memacct）：按句柄记每池真字节（建池参数 × 上表），现存合计。
//   驱动真建 / 真删都经 drv_dpool_create / drv_dpool_destroy（复用层的放回空闲表不算删：驱动还持着）
enum { DPD_N = 16384 };
// 每池每类描述符：建池时开了多少（cap）、分出去的组占了多少（used）。dpool_covers 按 cap − used 判这一笔装不装得下；
//   分出 / 还回 / 重置由 dpool_take / dpool_give / dpool_refill 记。只在建池时 malloc，删池时 free（表项只多一个指针）
struct dpd_cnt { uint32_t cap[DESC_T_N], used[DESC_T_N]; };
static struct { uint64_t h; uint32_t n; struct dpd_cnt *c; } g_dpd[DPD_N]; static uint32_t g_dpd_n;   // n：这个池的真字节；c：每类余量（NULL = 内存不够没记，判不了）
static pthread_mutex_t g_dpd_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_dpd_live, g_dpd_lost, g_dpd_miss;   // 现存池真字节合计 / 表满没记上的池数 / 池里某类余量不够、改换新池的次数（dpool_covers）
// 我们判装得下、驱动仍回池满 / 碎片（余量账与驱动不一致，或驱动按碎片拒）的次数；换池后仍分不出、本笔分配失败的次数。两项期望都是 0：
//   lavapipe 池不够照样分，真驱动（Adreno）回 VK_ERROR_OUT_OF_POOL_MEMORY，所以真机读数看这两项
static _Atomic uint64_t g_dpd_drv_full, g_dpd_fail;
static uint32_t dpd_slot(uint64_t h) { return (uint32_t)((h * 0x9E3779B97F4A7C15ull) >> 50) & (DPD_N - 1); }
static VkResult drv_dpool_create(VkDevice d, const VkDescriptorPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorPool *o) {
    const VkResult r = vkCreateDescriptorPool(d, ci, a, o);
    if (r != VK_SUCCESS || !o || *o == VK_NULL_HANDLE) return r;
    obj_new(OBJ_DPOOL, 1);
    uint64_t n = ci && ci->pPoolSizes ? desc_pool_bytes(ci->pPoolSizes, ci->poolSizeCount) : 0;
    if (n > UINT32_MAX) n = UINT32_MAX;
    const uint64_t h = (uint64_t)(uintptr_t)*o;
    pthread_mutex_lock(&g_dpd_mu);
    if (g_dpd_n < DPD_N / 2) {
        uint32_t i = dpd_slot(h); while (g_dpd[i].h) i = (i + 1) & (DPD_N - 1);
        struct dpd_cnt *c = calloc(1, sizeof *c);
        for (uint32_t k = 0; c && ci && ci->pPoolSizes && k < ci->poolSizeCount; k++)
            if ((uint32_t)ci->pPoolSizes[k].type < DESC_T_N) c->cap[ci->pPoolSizes[k].type] += ci->pPoolSizes[k].descriptorCount;
        g_dpd[i].h = h; g_dpd[i].n = (uint32_t)n; g_dpd[i].c = c; g_dpd_n++; atomic_fetch_add_explicit(&g_dpd_live, n, memory_order_relaxed);
    } else atomic_fetch_add_explicit(&g_dpd_lost, 1, memory_order_relaxed);
    pthread_mutex_unlock(&g_dpd_mu);
    return r;
}
static uint32_t dpd_find_locked(uint64_t h) {   // 持 g_dpd_mu；找不到返回落在空位上的下标（g_dpd[i].h == 0）
    uint32_t i = dpd_slot(h);
    while (g_dpd[i].h && g_dpd[i].h != h) i = (i + 1) & (DPD_N - 1);
    return i;
}
// 这个池此刻装不装得下「这 n 个布局各一组」：每类要的个数都 ≤ 建池时开的 − 已分出去的。池按需定量（dmix_pool）只按累计开类和个数：
//   后来才出现的类（第一次用到的 UNIFORM_BUFFER_DYNAMIC 布局）池里没有，某一类先用光而组数（maxSets）还有余，都会出现；
//   在这种池上分，规范说可以失败，有的驱动（lavapipe）照样分出来，校验层报 AllocateDescriptorSets-WrongType / VkDescriptorSetAllocateInfo-descriptorCount。
//   调用方按「池满」处理：换池。不认识的布局 / 没记上的池返回 1（判不了，照旧交给驱动）
static int dpool_covers(VkDescriptorPool p, const VkDescriptorSetLayout *l, uint32_t n) {
    uint64_t need[DESC_T_N] = {0};
    if (p == VK_NULL_HANDLE || !dslt_need(l, n, need)) return 1;
    int ok = 1;
    pthread_mutex_lock(&g_dpd_mu);
    const uint32_t i = dpd_find_locked((uint64_t)(uintptr_t)p);
    const struct dpd_cnt *c = g_dpd[i].h ? g_dpd[i].c : NULL;
    for (int t = 0; c && t < DESC_T_N && ok; t++) if (need[t] > (uint64_t)(c->cap[t] - c->used[t])) ok = 0;
    pthread_mutex_unlock(&g_dpd_mu);
    if (!ok) atomic_fetch_add_explicit(&g_dpd_miss, 1, memory_order_relaxed);
    return ok;
}
// 分出 / 还回「这 n 个布局各一组」：记进池的已用个数（dir = +1 分出、-1 还回）。不认识的布局 / 没记上的池不记
static void dpool_used_add(VkDescriptorPool p, const VkDescriptorSetLayout *l, uint32_t n, int dir) {
    uint64_t need[DESC_T_N] = {0};
    if (p == VK_NULL_HANDLE || !dslt_need(l, n, need)) return;
    pthread_mutex_lock(&g_dpd_mu);
    const uint32_t i = dpd_find_locked((uint64_t)(uintptr_t)p);
    struct dpd_cnt *c = g_dpd[i].h ? g_dpd[i].c : NULL;
    for (int t = 0; c && t < DESC_T_N; t++) {
        if (dir > 0) c->used[t] += (uint32_t)need[t];
        else c->used[t] = c->used[t] > need[t] ? c->used[t] - (uint32_t)need[t] : 0;
    }
    pthread_mutex_unlock(&g_dpd_mu);
}
static void dpool_take(VkDescriptorPool p, const VkDescriptorSetLayout *l, uint32_t n) { dpool_used_add(p, l, n, 1); }
static void dpool_give(VkDescriptorPool p, const VkDescriptorSetLayout *l, uint32_t n) { dpool_used_add(p, l, n, -1); }
// 池重置成功（vkResetDescriptorPool）：组全没了，已用清零
static void dpool_refill(VkDescriptorPool p) {
    pthread_mutex_lock(&g_dpd_mu);
    const uint32_t i = dpd_find_locked((uint64_t)(uintptr_t)p);
    if (g_dpd[i].h && g_dpd[i].c) memset(g_dpd[i].c->used, 0, sizeof g_dpd[i].c->used);
    pthread_mutex_unlock(&g_dpd_mu);
}
static void drv_dpool_destroy(VkDevice d, VkDescriptorPool o, const VkAllocationCallbacks *a) {
    if (o == VK_NULL_HANDLE) return;
    obj_del(OBJ_DPOOL);
    const uint64_t h = (uint64_t)(uintptr_t)o;
    pthread_mutex_lock(&g_dpd_mu);
    uint32_t i = dpd_slot(h);
    while (g_dpd[i].h && g_dpd[i].h != h) i = (i + 1) & (DPD_N - 1);
    if (g_dpd[i].h) {
        atomic_fetch_sub_explicit(&g_dpd_live, g_dpd[i].n, memory_order_relaxed); free(g_dpd[i].c); g_dpd[i].c = NULL; g_dpd[i].h = 0; g_dpd_n--;
        for (uint32_t j = (i + 1) & (DPD_N - 1); g_dpd[j].h; j = (j + 1) & (DPD_N - 1)) {   // 后移删除：整项一起挪（只挪句柄 / 字节会把余量留在旧位置上）
            const uint64_t eh = g_dpd[j].h; const uint32_t en = g_dpd[j].n; struct dpd_cnt *ec = g_dpd[j].c; g_dpd[j].h = 0; g_dpd[j].c = NULL;
            uint32_t k = dpd_slot(eh); while (g_dpd[k].h) k = (k + 1) & (DPD_N - 1);
            g_dpd[k].h = eh; g_dpd[k].n = en; g_dpd[k].c = ec;
        }
    }
    pthread_mutex_unlock(&g_dpd_mu);
    vkDestroyDescriptorPool(d, o, a);
}
// 用例读：0 / 1 现存池真字节、2 表满没记上的池数、3 换池、4 驱动回池满、5 分配失败
uint64_t nvn_vk_dbg_dpd(int which) {
    if (which == 0 || which == 1) return atomic_load(&g_dpd_live);
    if (which == 2) return atomic_load(&g_dpd_lost);
    if (which == 3) return atomic_load(&g_dpd_miss);
    if (which == 4) return atomic_load(&g_dpd_drv_full);
    if (which == 5) return atomic_load(&g_dpd_fail);
    return 0;
}
// 查询池：除个数外记现存总槽数（按句柄记每池槽数，销毁时减）。真机 12-17：缺口拟合要分「tick 没数的东西」，查询池槽是其一
enum { QPS_N = 8192 };
static struct { uint64_t h; uint32_t slots; } g_qps[QPS_N]; static uint32_t g_qps_n;
static pthread_mutex_t g_qps_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic uint64_t g_qps_live;   // 现存总槽数（表满后进不了表的池不计，个数照数）
static uint32_t qps_slot(uint64_t h) { return (uint32_t)((h * 0x9E3779B97F4A7C15ull) >> 51) & (QPS_N - 1); }
static VkResult oc_vkCreateQueryPool(VkDevice d, const VkQueryPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkQueryPool *o) {
    const VkResult r = vkCreateQueryPool(d, ci, a, o);
    if (r == VK_SUCCESS && o && *o != VK_NULL_HANDLE) {
        obj_new(OBJ_QPOOL, 1);
        const uint64_t h = (uint64_t)(uintptr_t)*o;
        pthread_mutex_lock(&g_qps_mu);
        if (g_qps_n < QPS_N / 2) {
            uint32_t i = qps_slot(h); while (g_qps[i].h) i = (i + 1) & (QPS_N - 1);
            g_qps[i].h = h; g_qps[i].slots = ci->queryCount; g_qps_n++; atomic_fetch_add_explicit(&g_qps_live, ci->queryCount, memory_order_relaxed);
        }
        pthread_mutex_unlock(&g_qps_mu);
    }
    return r;
}
static void oc_vkDestroyQueryPool(VkDevice d, VkQueryPool o, const VkAllocationCallbacks *a) {
    if (o != VK_NULL_HANDLE) {
        obj_del(OBJ_QPOOL);
        const uint64_t h = (uint64_t)(uintptr_t)o;
        pthread_mutex_lock(&g_qps_mu);
        uint32_t i = qps_slot(h);
        while (g_qps[i].h && g_qps[i].h != h) i = (i + 1) & (QPS_N - 1);
        if (g_qps[i].h) {
            atomic_fetch_sub_explicit(&g_qps_live, g_qps[i].slots, memory_order_relaxed); g_qps[i].h = 0; g_qps_n--;
            for (uint32_t j = (i + 1) & (QPS_N - 1); g_qps[j].h; j = (j + 1) & (QPS_N - 1)) {   // 后移删除
                const uint64_t eh = g_qps[j].h; const uint32_t es = g_qps[j].slots; g_qps[j].h = 0;
                uint32_t k = qps_slot(eh); while (g_qps[k].h) k = (k + 1) & (QPS_N - 1);
                g_qps[k].h = eh; g_qps[k].slots = es;
            }
        }
        pthread_mutex_unlock(&g_qps_mu);
    }
    vkDestroyQueryPool(d, o, a);
}
// 命令池重置：普通（驱动留住录制块）/ 带 RELEASE_RESOURCES（还给内核）次数；空闲表各池留着的录制量（绘制笔数，驱动不报字节）。
//   交换链：驱动分的图（不经我们的 vkAllocateMemory），按张数 × 宽 × 高 × 4 字节估。都随 tick 对象读数打
static _Atomic uint64_t g_cpr_plain, g_cpr_release, g_cpr_kept_draws, g_swap_est, g_swap_n;
static _Atomic uint64_t g_cpr_kept_cmds, g_cpr_kept_cmds_max, g_cpr_by_cmds, g_cpr_seg_cmds_max;
// 命令池重置耗时（本拍，tick 读后清零）：全部 / 其中带 RELEASE 的 / 其中在完成线程上预重置的（不占录制、提交线程；真机缺省走这条）。
//   取用时重置那条（nvk_seg_cmd_prereset=0）两级回放开着时只量到入队，实际重置在录制线程上做
static _Atomic uint64_t g_cpr_reset_ns, g_cpr_reset_rel_ns, g_cpr_reset_pre_ns;
static void cpr_time(VkCommandPoolResetFlags f, int pre, uint64_t ns) {
    atomic_fetch_add_explicit(&g_cpr_reset_ns, ns, memory_order_relaxed);
    if (f & VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT) atomic_fetch_add_explicit(&g_cpr_reset_rel_ns, ns, memory_order_relaxed);
    if (pre) atomic_fetch_add_explicit(&g_cpr_reset_pre_ns, ns, memory_order_relaxed);
}   // 空闲表留着的录制命令条数合计 / 最大一池 / 因命令条数放的次数 / 本拍最大一段的命令条数（tick 读后清零）
static void cpr_note(VkCommandPoolResetFlags f) { atomic_fetch_add_explicit(f & VK_COMMAND_POOL_RESET_RELEASE_RESOURCES_BIT ? &g_cpr_release : &g_cpr_plain, 1, memory_order_relaxed); }
// 用例读：0 现存查询槽、1 普通重置、2 RELEASE 重置、3 空闲表留着的绘制笔数、4 交换链估算字节、5 交换链张数、
//   6 空闲表留着的录制命令条数、7 其中最大一池、8 因命令条数放的次数
uint64_t nvn_vk_dbg_unc(int which) {
    _Atomic uint64_t *const v[] = {&g_qps_live, &g_cpr_plain, &g_cpr_release, &g_cpr_kept_draws, &g_swap_est, &g_swap_n, &g_cpr_kept_cmds, &g_cpr_kept_cmds_max, &g_cpr_by_cmds};
    return which >= 0 && which < 9 ? atomic_load(v[which]) : 0;
}
// 描述符池复用（缺省）：删池改成 vkResetDescriptorPool 放进空闲表，同一份建池参数（flags / maxSets / 各类数量，即同一种布局的池）再建时直接取回，
//   不交还驱动。真机 12-16 trMx1 / trMx2：恢复出图后 kgsl 比账多出的几 GB 每次都伴着描述符池高频建删（累计新建 +161、现存只 +10）；
//   Adreno 删池后内存不一定还给系统。复用本身就对：建了又删是白花，不管 gap 是不是它造成的。
//   只收没有扩展链、类数 ≤ DPK_NSZ、不带分配回调的池。会话收尾（nvn_gpu_close）全部真删。
//   取池：先找参数完全相同的空闲池；没有就取「装得下」的最小空闲池（同 flags、maxSets 与每类数量都不少于所要；描述符池只要容量够就能分组）。
//   封顶（真机 12-17 trMx5：复用后现存 = 累计 79 → 120 一路新建——整池组回收到 384 MB 上限就回落老路径，老路径每组一个池、不受封顶）：
//   现存 + 空闲的估算字节 ≤ nvk_dpool_cap_mb（缺省 384）。新建会越顶时：先真删空闲池腾出；腾不出（全在用）就照建，记「越顶新建」，
//   每回越顶打一行黄（回落顶下后再越顶再打；封顶是软约束）。封顶只管空闲表留多少，不挡在用的池：在用的池是在途段要的，等它还回来就是让录制线程停摆
//   （真机 12-17 trMx9w：等满 10 秒 19 次共 181 秒、开局画面连帧不动；越顶时真字节 368 MiB，离被杀线远）。
//   空闲表另封顶 DPK_FREE 个 / 总顶的一半字节，超出的真删。
//   g_obj_new / g_obj_del[OBJ_DPOOL] 只数真交给驱动的新建 / 删除；复用命中、放进空闲表另计，驱动持有的池（现存 + 空闲表）按估算字节报
//   （memacct tick「dpool-keep」段；估算 = 各类描述符数 × 平台单价（g_desc_bytes，探针 dpprobe_1217 实测），不进 memacct 合计以免混进 gap）
#define DPK_NSZ 12
#define DPK_FREE 512
#define DPK_LIVE 4096   // 现存池的建池参数表（开放寻址，按句柄）：满了的池不进表，删时照常真删
typedef struct { uint32_t flags, max_sets, n; VkDescriptorPoolSize sz[DPK_NSZ]; } dpk_key;
typedef struct { uint64_t h; dpk_key k; } dpk_ent;
static uint64_t dpk_est(const dpk_key *k) { return desc_pool_bytes(k->sz, k->n); }   // 真字节：按平台单价表（见 g_desc_bytes）
static pthread_mutex_t g_dpk_mu = PTHREAD_MUTEX_INITIALIZER;
static dpk_ent g_dpk_live[DPK_LIVE]; static uint32_t g_dpk_nlive;
static dpk_ent g_dpk_free[DPK_FREE]; static _Atomic uint32_t g_dpk_nfree;   // 持 g_dpk_mu 改；tick 原子读
static _Atomic uint64_t g_dpk_hit, g_dpk_kept, g_dpk_fit, g_dpk_evict, g_dpk_over;   // 命中 / 放回 / 取装得下的 / 为封顶真删 / 越顶新建
static int g_dpk_closed;   // 会话收尾已排空空闲表（dpk_drain）到下一会话开（dpk_open）之间：删池一律真删，不再放进空闲表（否则收尾后才删的池留在表里，关设备时漏）
static int g_dpk_breach;   // 越顶已报红：回落顶下之前不再报（持 g_dpk_mu）
uint64_t g_dpk_cap_test;   // 用例改封顶（字节，0 = 不改）
static uint64_t dpk_cap(void) { if (g_dpk_cap_test) return g_dpk_cap_test; static uint64_t cap; if (!cap) { int mb = nvn_plat_flag("nvk_dpool_cap_mb", 384); if (mb < 16 || mb > 65536) mb = 384; cap = (uint64_t)mb << 20; } return cap; }
static _Atomic uint64_t g_dpk_est_live, g_dpk_est_free;   // 估算字节：表内现存池 / 空闲表（持 g_dpk_mu 改；tick 原子读、不拿锁）
static int dpk_key_of(const VkDescriptorPoolCreateInfo *ci, dpk_key *k) {
    if (!ci || ci->pNext || ci->poolSizeCount > DPK_NSZ || (ci->poolSizeCount && !ci->pPoolSizes)) return 0;
    memset(k, 0, sizeof *k); k->flags = ci->flags; k->max_sets = ci->maxSets; k->n = ci->poolSizeCount;
    if (k->n) memcpy(k->sz, ci->pPoolSizes, k->n * sizeof k->sz[0]);
    return 1;
}
static void dpk_live_put_locked(uint64_t h, const dpk_key *k);
// 空闲池 f 装得下所要 k：同 flags，maxSets 与每类数量都不少于
static int dpk_covers(const dpk_key *f, const dpk_key *k) {
    if (f->flags != k->flags || f->max_sets < k->max_sets) return 0;
    for (uint32_t i = 0; i < k->n; i++) {
        uint64_t need = 0, have = 0;
        for (uint32_t j = 0; j < k->n; j++) if (k->sz[j].type == k->sz[i].type) need += k->sz[j].descriptorCount;
        for (uint32_t j = 0; j < f->n; j++) if (f->sz[j].type == k->sz[i].type) have += f->sz[j].descriptorCount;
        if (have < need) return 0;
    }
    return 1;
}
static int dpk_pick_locked(const dpk_key *k) {   // 先完全相同，再装得下里估算最小的；-1 没有
    int best = -1; uint64_t be = UINT64_MAX;
    for (uint32_t i = g_dpk_nfree; i-- > 0;) {
        if (!memcmp(&g_dpk_free[i].k, k, sizeof *k)) return (int)i;
        if (dpk_covers(&g_dpk_free[i].k, k)) { const uint64_t e = dpk_est(&g_dpk_free[i].k); if (e < be) { be = e; best = (int)i; } }
    }
    return best;
}
static VkDescriptorPool dpk_take_locked(int i, const dpk_key *k) {   // 从空闲表取出第 i 个，登记成现存（登记它自己的参数）
    const dpk_ent e = g_dpk_free[i]; g_dpk_est_free -= dpk_est(&e.k); g_dpk_free[i] = g_dpk_free[--g_dpk_nfree];
    dpk_live_put_locked(e.h, &e.k);
    atomic_fetch_add_explicit(memcmp(&e.k, k, sizeof *k) ? &g_dpk_fit : &g_dpk_hit, 1, memory_order_relaxed);
    return (VkDescriptorPool)(uintptr_t)e.h;
}
static uint32_t dpk_slot(uint64_t h) { return (uint32_t)((h * 0x9E3779B97F4A7C15ull) >> 52) & (DPK_LIVE - 1); }
static void dpk_live_put_locked(uint64_t h, const dpk_key *k) {   // 调用方持 g_dpk_mu；表过半就不再收（删时照常真删）
    if (g_dpk_nlive >= DPK_LIVE / 2) return;
    for (uint32_t i = dpk_slot(h);; i = (i + 1) & (DPK_LIVE - 1)) if (!g_dpk_live[i].h) { g_dpk_live[i].h = h; g_dpk_live[i].k = *k; g_dpk_nlive++; g_dpk_est_live += dpk_est(k); return; }
}
static int dpk_live_take_locked(uint64_t h, dpk_key *k) {   // 取出并删掉（后移删除，保持探测链）
    uint32_t i = dpk_slot(h);
    for (; g_dpk_live[i].h; i = (i + 1) & (DPK_LIVE - 1)) if (g_dpk_live[i].h == h) break;
    if (!g_dpk_live[i].h) return 0;
    *k = g_dpk_live[i].k; g_dpk_live[i].h = 0; g_dpk_nlive--; g_dpk_est_live -= dpk_est(k);
    for (uint32_t j = (i + 1) & (DPK_LIVE - 1); g_dpk_live[j].h; j = (j + 1) & (DPK_LIVE - 1)) {
        const dpk_ent e = g_dpk_live[j]; g_dpk_live[j].h = 0; g_dpk_nlive--; g_dpk_est_live -= dpk_est(&e.k); dpk_live_put_locked(e.h, &e.k);
    }
    return 1;
}
static VkResult oc_vkCreateDescriptorPool(VkDevice d, const VkDescriptorPoolCreateInfo *ci, const VkAllocationCallbacks *a, VkDescriptorPool *o) {
    dpk_key k; const int keyed = !a && dpk_key_of(ci, &k);
    if (keyed) {
        const uint64_t need = dpk_est(&k), cap = dpk_cap();
        pthread_mutex_lock(&g_dpk_mu);
        for (;;) {
            const int i = dpk_pick_locked(&k);
            if (i >= 0) { *o = dpk_take_locked(i, &k); pthread_mutex_unlock(&g_dpk_mu); goto took; }
            if (g_dpk_est_live + g_dpk_est_free + need <= cap) { g_dpk_breach = 0; break; }
            if (g_dpk_nfree) {   // 越顶：真删一个空闲池（取最大的，腾得最多），锁外删，再看
                uint32_t m = 0; for (uint32_t t = 1; t < g_dpk_nfree; t++) if (dpk_est(&g_dpk_free[t].k) > dpk_est(&g_dpk_free[m].k)) m = t;
                const dpk_ent e = g_dpk_free[m]; g_dpk_est_free -= dpk_est(&e.k); g_dpk_free[m] = g_dpk_free[--g_dpk_nfree];
                pthread_mutex_unlock(&g_dpk_mu);
                drv_dpool_destroy(d, (VkDescriptorPool)(uintptr_t)e.h, NULL); atomic_fetch_add_explicit(&g_dpk_evict, 1, memory_order_relaxed);
                pthread_mutex_lock(&g_dpk_mu);
                continue;
            }
            // 全在用：照建，不等（见上：封顶不挡在用的池）；每回越顶报一次红
            if (!g_dpk_breach) {
                g_dpk_breach = 1;
                char m[200]; snprintf(m, sizeof m, "【黄】描述符池越顶：在用 %.0f MiB + 要 %.0f MiB > 封顶 %.0f MiB，空闲表已空，照建（回落顶下前不再报）",
                                      (double)g_dpk_est_live / 1048576.0, (double)need / 1048576.0, (double)cap / 1048576.0);
                nvn_plat_log(NVN_PLAT_LOG_WARN, "mem", m);
            }
            atomic_fetch_add_explicit(&g_dpk_over, 1, memory_order_relaxed);
            break;
        }
        pthread_mutex_unlock(&g_dpk_mu);
    }
    {
        const VkResult r = drv_dpool_create(d, ci, a, o);
        if (r == VK_SUCCESS && o && *o != VK_NULL_HANDLE) {
            if (keyed) { pthread_mutex_lock(&g_dpk_mu); dpk_live_put_locked((uint64_t)(uintptr_t)*o, &k); pthread_mutex_unlock(&g_dpk_mu); }
        }
        return r;
    }
took:
    return VK_SUCCESS;
}
static void oc_vkDestroyDescriptorPool(VkDevice d, VkDescriptorPool o, const VkAllocationCallbacks *a) {
    if (o == VK_NULL_HANDLE) return;
    if (!a) {
        dpk_key k; pthread_mutex_lock(&g_dpk_mu);
        if (g_dpk_closed) { pthread_mutex_unlock(&g_dpk_mu); drv_dpool_destroy(d, o, a); return; }
        // 驱动调用（重置）不在锁里做：定时线程与别的建池不被它挡
        const int took = dpk_live_take_locked((uint64_t)(uintptr_t)o, &k);
        pthread_mutex_unlock(&g_dpk_mu);
        if (took && vkResetDescriptorPool(d, o, 0) == VK_SUCCESS) {
            dpool_refill(o);
            pthread_mutex_lock(&g_dpk_mu);
            if (g_dpk_nfree < DPK_FREE && g_dpk_est_free + dpk_est(&k) <= dpk_cap() / 2) {   // 空闲表封顶：个数与总顶一半字节
                const uint32_t i = g_dpk_nfree; g_dpk_free[i].h = (uint64_t)(uintptr_t)o; g_dpk_free[i].k = k; g_dpk_nfree = i + 1; g_dpk_est_free += dpk_est(&k);
                pthread_mutex_unlock(&g_dpk_mu); atomic_fetch_add_explicit(&g_dpk_kept, 1, memory_order_relaxed);
                return;
            }
            pthread_mutex_unlock(&g_dpk_mu);
        }
    }
    drv_dpool_destroy(d, o, a);
}
// 用例：空闲表里的池全部真删（经 drv_dpool_destroy：真删要从真字节里扣）
static void dpk_free_flush(VkDevice d) {
    pthread_mutex_lock(&g_dpk_mu);
    while (g_dpk_nfree) { const dpk_ent e = g_dpk_free[--g_dpk_nfree]; g_dpk_est_free -= dpk_est(&e.k); drv_dpool_destroy(d, (VkDescriptorPool)(uintptr_t)e.h, NULL); }
    pthread_mutex_unlock(&g_dpk_mu);
}
// 会话收尾：空闲表里的池真删（设备跨会话沿用，不删就漏给下一会话）
static void dpk_drain(VkDevice d) {
    pthread_mutex_lock(&g_dpk_mu);
    for (uint32_t i = 0; i < g_dpk_nfree; i++) { drv_dpool_destroy(d, (VkDescriptorPool)(uintptr_t)g_dpk_free[i].h, NULL); }
    g_dpk_nfree = 0; memset(g_dpk_live, 0, sizeof g_dpk_live); g_dpk_nlive = 0; g_dpk_est_live = g_dpk_est_free = 0;
    g_dpk_closed = 1;
    pthread_mutex_unlock(&g_dpk_mu);
}
static void dpk_open(void) { pthread_mutex_lock(&g_dpk_mu); g_dpk_closed = 0; pthread_mutex_unlock(&g_dpk_mu); }
// 用例读：0 = 复用命中（参数相同）、1 = 放进空闲表、2 = 空闲表现存、3 = 估算字节（现存 + 空闲表）、4 = 取装得下的、5 = 为封顶真删、
//   6 = 越顶等待次数、7 = 等待纳秒、8 = 越顶新建、9 = 现存估算字节
uint64_t nvn_vk_dbg_dpk(int which) {
    if (which >= 4 && which <= 6) { _Atomic uint64_t *const v[] = {&g_dpk_fit, &g_dpk_evict, &g_dpk_over}; return atomic_load(v[which - 4]); }
    if (which == 9) return atomic_load(&g_dpk_est_live);
    if (which == 3) return atomic_load(&g_dpk_est_live) + atomic_load(&g_dpk_est_free);   // 不拿锁：定时线程也读
    if (which == 2) return atomic_load(&g_dpk_nfree);
    return atomic_load_explicit(which ? &g_dpk_kept : &g_dpk_hit, memory_order_relaxed);
}
OC_PAIR(OBJ_VIEW, ImageView, VkImageViewCreateInfo)
OC_PAIR(OBJ_FB, Framebuffer, VkFramebufferCreateInfo)
OC_PAIR(OBJ_RP, RenderPass, VkRenderPassCreateInfo)
OC_PAIR(OBJ_SHMOD, ShaderModule, VkShaderModuleCreateInfo)
OC_PAIR(OBJ_SAMP, Sampler, VkSamplerCreateInfo)
OC_PAIR(OBJ_CPOOL, CommandPool, VkCommandPoolCreateInfo)
OC_PAIR(OBJ_BVIEW, BufferView, VkBufferViewCreateInfo)
#undef OC_PAIR
#define NVK_PIPE_COUNTED 1
#define vkCreateGraphicsPipelines(...) NVK_GPIPE_OUTER(__VA_ARGS__)
#define vkCreateComputePipelines(...) NVK_CPIPE_OUTER(__VA_ARGS__)
#define NVK_OBJ_DESTROY(f) oc_##f
#define vkCreateDescriptorPool(...) oc_vkCreateDescriptorPool(__VA_ARGS__)
#define vkAllocateMemory(...) oc_vkAllocateMemory(__VA_ARGS__)
#define vkCreateDescriptorSetLayout(...) oc_vkCreateDescriptorSetLayout(__VA_ARGS__)
#define vkCreateQueryPool(...) oc_vkCreateQueryPool(__VA_ARGS__)
#define vkCreateImageView(...) oc_vkCreateImageView(__VA_ARGS__)
#define vkCreateFramebuffer(...) oc_vkCreateFramebuffer(__VA_ARGS__)
#define vkCreateRenderPass(...) oc_vkCreateRenderPass(__VA_ARGS__)
#define vkCreateShaderModule(...) oc_vkCreateShaderModule(__VA_ARGS__)
#define vkCreateSampler(...) oc_vkCreateSampler(__VA_ARGS__)
#define vkCreateCommandPool(...) oc_vkCreateCommandPool(__VA_ARGS__)
#define vkCreateBufferView(...) oc_vkCreateBufferView(__VA_ARGS__)

// 用例读（t_backend_vk C197）：which 0 = 累计新建、1 = 累计销毁；k 见 OBJ_*（0 图形管线 … 8 采样器）
uint64_t nvn_vk_dbg_objs(int k, int which) {
    if (k < 0 || k >= OBJ_N) return 0;
    return atomic_load_explicit(which ? &g_obj_del[k] : &g_obj_new[k], memory_order_relaxed);
}
// memacct tick 的「objs」段：每类 现存/累计新建；管线按图形 + 计算合计现存，另列两类累计新建
static int obj_line(char *b, size_t n) {
    uint64_t nw[OBJ_N], dl[OBJ_N];
    for (int k = 0; k < OBJ_N; k++) { nw[k] = atomic_load_explicit(&g_obj_new[k], memory_order_relaxed); dl[k] = atomic_load_explicit(&g_obj_del[k], memory_order_relaxed); }
    int at = snprintf(b, n, " | objs pipe=%llu(gpipe+%llu cpipe+%llu)", (unsigned long long)atomic_load_explicit(&g_pipe_live, memory_order_relaxed),
                      (unsigned long long)nw[OBJ_GPIPE], (unsigned long long)nw[OBJ_CPIPE]);
    for (int k = OBJ_DPOOL; k < OBJ_N && at > 0 && (size_t)at < n; k++)
        at += snprintf(b + at, n - (size_t)at, " %s=%llu/%llu", g_obj_names[k], (unsigned long long)(nw[k] - dl[k]), (unsigned long long)nw[k]);
    {   // 近一拍现存增量（与 gpu_game 同期增量并排看：缺口涨时跟哪一类走）；分配合计与描述符池真字节的增量一并给
        static int64_t prev[OBJ_N + 3]; static int have;
        int64_t cur[OBJ_N + 3];
        for (int k = 0; k < OBJ_N; k++) cur[k] = (int64_t)(nw[k] - dl[k]);
        cur[OBJ_GPIPE] = (int64_t)atomic_load_explicit(&g_pipe_live, memory_order_relaxed); cur[OBJ_CPIPE] = 0;
        cur[OBJ_N] = (int64_t)nvn_vk_dbg_vkm(VKM_N); cur[OBJ_N + 1] = (int64_t)nvn_vk_dbg_dpd(1); cur[OBJ_N + 2] = (int64_t)nvn_vk_dbg_unc(1);
        if (have && at > 0 && (size_t)at < n) {
            at += snprintf(b + at, n - (size_t)at, " | 近一拍增量 分配%+.1fMiB 描述符池%+.1fMiB 命令池重置%+lld 管线%+lld",
                           (double)(cur[OBJ_N] - prev[OBJ_N]) / 1048576.0, (double)(cur[OBJ_N + 1] - prev[OBJ_N + 1]) / 1048576.0,
                           (long long)(cur[OBJ_N + 2] - prev[OBJ_N + 2]), (long long)(cur[OBJ_GPIPE] - prev[OBJ_GPIPE]));
            for (int k = OBJ_DPOOL; k < OBJ_N && at > 0 && (size_t)at < n; k++)
                at += snprintf(b + at, n - (size_t)at, " %s%+lld", g_obj_names[k], (long long)(cur[k] - prev[k]));
        }
        memcpy(prev, cur, sizeof prev); have = 1;
    }
    if (at > 0 && (size_t)at < n) {   // 进程显存对账：各路 vkAllocateMemory 存活字节（与 gpu_game 并排看）
        at += snprintf(b + at, n - (size_t)at, " | 分配合计≈%.1fMiB（", (double)nvn_vk_dbg_vkm(VKM_N) / 1048576.0);
        for (int k = 0; k < VKM_N && at > 0 && (size_t)at < n; k++)
            at += snprintf(b + at, n - (size_t)at, "%s%s %.1f", k ? "、" : "", g_vkm_names[k], (double)nvn_vk_dbg_vkm(k) / 1048576.0);
        if (at > 0 && (size_t)at < n) at += snprintf(b + at, n - (size_t)at, "%s）", nvn_vk_dbg_vkm(VKM_N + 1) ? "；表满有漏记" : "");
    }
    if (at > 0 && (size_t)at < n) {   // 描述符池按需定量：按需建的池平均多大、还有多少池走老参数
        const uint64_t ns = nvn_vk_dbg_dmix(1);
        at += snprintf(b + at, n - (size_t)at, " | 池按需 %llu 个（平均≈%.2fMiB）老参数 %llu 个", (unsigned long long)ns,
                       ns ? (double)nvn_vk_dbg_dmix(2) / (double)ns / 1048576.0 : 0.0, (unsigned long long)nvn_vk_dbg_dmix(3));
    }
    if (at > 0 && (size_t)at < n)   // 描述符池驱动侧真字节（不进 memacct，缺口里直接扣）
        at += snprintf(b + at, n - (size_t)at, " | 描述符池真字节≈%.1fMiB（按平台单价 %u B / 个%s）",
                       (double)nvn_vk_dbg_dpd(1) / 1048576.0, (unsigned)g_desc_bytes[VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE],
                       nvn_vk_dbg_dpd(2) ? "，有池没记上" : "");
    if (at > 0 && (size_t)at < n)   // 描述符分配：余量不够换池几次、驱动仍回池满几次、最终分不出几次（后两项期望 0）
        at += snprintf(b + at, n - (size_t)at, " | 描述符分配 换池 %llu 次，驱动回池满 %llu 次，分配失败 %llu 次",
                       (unsigned long long)nvn_vk_dbg_dpd(3), (unsigned long long)nvn_vk_dbg_dpd(4), (unsigned long long)nvn_vk_dbg_dpd(5));
    if (at > 0 && (size_t)at < n)
        at += snprintf(b + at, n - (size_t)at, " | dpool-keep hit=%llu fit=%llu kept=%llu free=%llu live≈%.1fMiB all≈%.1fMiB/cap %.0f evict=%llu over=%llu",
                       (unsigned long long)nvn_vk_dbg_dpk(0), (unsigned long long)nvn_vk_dbg_dpk(4), (unsigned long long)nvn_vk_dbg_dpk(1),
                       (unsigned long long)nvn_vk_dbg_dpk(2), (double)nvn_vk_dbg_dpk(9) / 1048576.0, (double)nvn_vk_dbg_dpk(3) / 1048576.0,
                       (double)dpk_cap() / 1048576.0, (unsigned long long)nvn_vk_dbg_dpk(5), (unsigned long long)nvn_vk_dbg_dpk(6));
    if (at > 0 && (size_t)at < n)   // tick 原先没数的：查询槽、命令池重置（普通 / RELEASE）与空闲表留着的录制量、交换链
        at += snprintf(b + at, n - (size_t)at, " | 查询槽 %llu | 命令池重置 普通 %llu / RELEASE %llu（因命令条数 %llu），空闲表留着 %llu 笔绘制、命令 %llu 条≈%.1fMiB（最大一池 %llu 条），本拍最大一段 %llu 条 | 交换链 %llu 张≈%.1fMiB",
                       (unsigned long long)nvn_vk_dbg_unc(0), (unsigned long long)nvn_vk_dbg_unc(1), (unsigned long long)nvn_vk_dbg_unc(2), (unsigned long long)nvn_vk_dbg_unc(8),
                       (unsigned long long)nvn_vk_dbg_unc(3), (unsigned long long)nvn_vk_dbg_unc(6), (double)nvn_vk_dbg_unc(6) * 143.0 / 1048576.0, (unsigned long long)nvn_vk_dbg_unc(7),
                       (unsigned long long)atomic_exchange(&g_cpr_seg_cmds_max, 0), (unsigned long long)nvn_vk_dbg_unc(5), (double)nvn_vk_dbg_unc(4) / 1048576.0);
    if (at > 0 && (size_t)at < n)   // 本拍命令池重置耗时：除以 tick 间隔即占一个线程的比例；完成线程那份不占录制 / 提交线程
        at += snprintf(b + at, n - (size_t)at, " | 命令池重置耗时 本拍 %.1f ms（RELEASE %.1f ms，完成线程预重置 %.1f ms）",
                       atomic_exchange(&g_cpr_reset_ns, 0) / 1e6, atomic_exchange(&g_cpr_reset_rel_ns, 0) / 1e6, atomic_exchange(&g_cpr_reset_pre_ns, 0) / 1e6);
    if (at > 0 && (size_t)at < n) {   // 管线私有内存（驱动自报）：现存 / 累计 / 读到统计的条数 / 有私有内存类非零项的条数
        if (g_pst_on) at += snprintf(b + at, n - (size_t)at, " | 管线私有内存 现存≈%.1fMiB 累计≈%.1fMiB 销毁 %llu 条≈%.1fMiB（读到 %llu 条，非零 %llu 条）",
                                     (double)nvn_vk_dbg_pst(2) / 1048576.0, (double)nvn_vk_dbg_pst(3) / 1048576.0,
                                     (unsigned long long)nvn_vk_dbg_pst(4), (double)nvn_vk_dbg_pst(5) / 1048576.0,
                                     (unsigned long long)nvn_vk_dbg_pst(0), (unsigned long long)nvn_vk_dbg_pst(1));
        else at += snprintf(b + at, n - (size_t)at, " | 管线私有内存：%s", g_pst_off_why);
    }
    return at;
}
