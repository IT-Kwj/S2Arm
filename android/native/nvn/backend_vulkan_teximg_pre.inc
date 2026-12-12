// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 空白图像 / 渲染目标跨局异步预建（teximg_pre.tsv）+ 局内专用 RT 配对复用池（Step 2D4-A）：
//   1. 跨局异步预建：空白 (VkImage, VkDeviceMemory, VkImageView) 在 UNDEFINED 布局下无客体地址 / 像素内容依赖，
//      仅由精确的 VkImageCreateInfo + 默认视图标量 Key（struct teximg_key）决定；
//      记录专用 RT（>=64 KiB）与 >4 MiB 大图的峰值并发数与累计耗时，下局 nvn_gpu_open 后台线程在 MemAvailable
//      与 VK_EXT_memory_budget 双水位保护下按「预计节省的前台耗时与首用时间」异步预建并绑定（100% 保留 Mali AFBC /
//      VkMemoryDedicatedAllocateInfo 语义），未认领项 60 秒 TTL 自动回收；未认领前严禁挂入 g_newimg 或 g.texs。
//   2. 局内专用 RT 配对复用池：Vulkan 规范禁止将 dedicated VkDeviceMemory 重绑至其他 VkImage，因此原 texmem_give
//      无法复用专用 RT 显存；在 destroy_tex_locked（refs==0 且 pc_drop_view 已拆帧缓冲）把已绑定的整对
//      (VkImage, VkDeviceMemory, VkImageView) 留在有界 FIFO 池中，同描述符复用时重新入 g_newimg（UNDEFINED->GENERAL）
//      合法丢弃旧像素并重置 AFBC 元数据。
//   3. 开关与门控：nvk_teximg_pre（缺省 1；0 = 彻底关闭，零线程零盘零池），nvk_teximg_pre_mb（缺省 256 MiB，上限 512）；
//      nvk_texmem=0 时自动旁路，不影响要求 1:1 显存分配计数的既有契约夹具。

#define TIP_MIB               (1024ull * 1024ull)
#define TIP_MIN_DED_BYTES     (64ull << 10)
#define TIP_MAX_SINGLE_BYTES  (64ull * TIP_MIB)
#define TIP_MAX_ROWS          192u
#define TIP_MAX_PER_KEY       12u
#define TIP_MAX_READY         384u
#define TIP_POOL_MAX_ITEMS    32u
#define TIP_POOL_MAX_BYTES    (96ull * TIP_MIB)
#define TIP_TTL_NS            UINT64_C(60000000000)
#define TIP_SAVE_DEBOUNCE_NS  UINT64_C(2000000000)
#define TIP_MAX_V1_SCORE_NS   UINT64_C(3600000000000)
#define TIP_MAX_SAMPLE_NS     UINT64_C(60000000000)
#define TIP_MAX_DEMAND        65535u
#define TIP_RT_USAGE_MASK     (VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT)

struct tip_handle {
    struct teximg_key key;
    uint64_t hash;
    VkImage image;
    VkDeviceMemory memory;
    VkImageView view;
    VkDeviceSize mem_size;
    uint32_t mem_type;
    uint8_t memory_dedicated;
    uint64_t created_ns;
};

struct tip_row {
    struct teximg_key key;
    uint64_t hash;
    uint64_t req_bytes;
    uint64_t alloc_ns;   // 真实前台建图耗时的移动平均
    uint32_t first_use_ms, demand;
    uint32_t live_cnt;
    uint32_t peak_cnt;
    uint32_t manifest_cnt;
    uint8_t is_ded;
    uint8_t used;
};

enum {
    TIP_STAT_MANIFEST_ROWS,
    TIP_STAT_PRE_OK,
    TIP_STAT_PRE_SKIP_MEM,
    TIP_STAT_PRE_HIT,
    TIP_STAT_POOL_PUT,
    TIP_STAT_POOL_HIT,
    TIP_STAT_EXPIRED,
    TIP_STAT_HELD_BYTES,
    TIP_STAT_N
};

int nvn_gpu_memory_budget(uint64_t *usage, uint64_t *budget);

static pthread_mutex_t g_tip_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_tip_cv;
static int g_tip_cv_ready;
static pthread_t g_tip_thread;
static int g_tip_on;
static int g_tip_started, g_tip_running, g_tip_stopping, g_tip_load_manifest;
static int g_tip_dirty;
static uint64_t g_tip_dirty_since;
static uint64_t g_tip_budget_bytes, g_tip_open_ns;
static char g_tip_dir[512], g_tip_path[544], g_tip_scope[128];

static struct tip_row g_tip_rows[TIP_MAX_ROWS];
static uint32_t g_tip_nrow;

static struct tip_handle g_tip_ready[TIP_MAX_READY];
static uint32_t g_tip_ready_n;
static uint64_t g_tip_ready_bytes;

static struct tip_handle g_tip_pool[TIP_POOL_MAX_ITEMS];
static uint32_t g_tip_pool_n;
static uint64_t g_tip_pool_bytes;

struct tip_plan_entry {
    struct teximg_key key;
    uint64_t hash;
    uint64_t req_bytes;
    uint64_t alloc_ns;
    uint32_t want;
    uint32_t built;
    uint32_t fg_cold;
    uint8_t failed;
};
static struct tip_plan_entry g_tip_plan[TIP_MAX_ROWS];
static uint32_t g_tip_plan_n;
static int g_tip_refill_on;
static int g_tip_refill_need;
static uint64_t g_tip_refill_ok;
#ifdef S2A_TEXIMG_PRE_TEST
static _Atomic int g_tip_test_mem_reject;
#endif

static _Atomic uint32_t g_tip_avail_atomic;   // g_tip_ready_n + g_tip_pool_n（无锁快路跳过）
static uint64_t g_tip_stat[TIP_STAT_N];

enum tip_miss_reason {
    TIP_MISS_NONE, TIP_MISS_UNLEARNED, TIP_MISS_QUOTA, TIP_MISS_DEPLETED,
    TIP_MISS_NEAR, TIP_MISS_PENDING, TIP_MISS_BUILD, TIP_MISS_EXPIRED, TIP_MISS_INELIGIBLE,
    TIP_MISS_SLOTS, TIP_MISS_MEM_AVAIL, TIP_MISS_HEAP85, TIP_MISS_ACTUAL_OVER
};
struct tip_miss {
    enum tip_miss_reason reason;
    int field;
};
static int g_tip_diag;
static unsigned g_tip_diag_version, g_tip_diag_nplan, g_tip_diag_nmiss, g_tip_diag_dropped;
static int g_tip_diag_scanned, g_tip_diag_slots_full;
static struct {
    struct teximg_key key;
    uint32_t built, expired;
    uint8_t limited, failed;
} g_tip_diag_plan[TIP_MAX_ROWS];
static struct tip_miss_row {
    struct teximg_key key;
    struct tip_miss miss;
    uint64_t ns;
    unsigned count;
} g_tip_diag_miss[TIP_MAX_ROWS];

static uint64_t teximg_key_hash(const struct teximg_key *k) {
    const uint32_t *w = (const uint32_t *)(const void *)k;
    const size_t n = sizeof(*k) / sizeof(uint32_t);
    uint64_t h = 0x9e3779b97f4a7c15ull;
    for (size_t i = 0; i < n; i++) {
        h ^= (uint64_t)w[i] + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
    }
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    return h;
}

static int teximg_key_eq(const struct teximg_key *a, const struct teximg_key *b) {
    return memcmp(a, b, sizeof *a) == 0;
}

static int tip_diag_plan_index(const struct teximg_key *key) {
    for (unsigned i = 0; i < g_tip_diag_nplan; i++)
        if (teximg_key_eq(key, &g_tip_diag_plan[i].key)) return (int)i;
    return -1;
}

static void tip_diag_build_locked(const struct teximg_key *key, enum tip_miss_reason reason) {
    if (!g_tip_diag) return;
    const int i = tip_diag_plan_index(key);
    if (i < 0) return;
    switch (reason) {
        case TIP_MISS_NONE: g_tip_diag_plan[i].built++; g_tip_diag_plan[i].limited = 0; break;
        case TIP_MISS_QUOTA: case TIP_MISS_SLOTS: case TIP_MISS_MEM_AVAIL:
        case TIP_MISS_HEAP85: case TIP_MISS_ACTUAL_OVER:
            g_tip_diag_plan[i].limited = (uint8_t)reason; break;
        case TIP_MISS_BUILD: g_tip_diag_plan[i].failed = 1; break;
        case TIP_MISS_EXPIRED: g_tip_diag_plan[i].expired++; break;
        default: break;
    }
}

static struct tip_miss tip_diag_reason_locked(const struct teximg_key *key) {
    if (!g_tip_budget_bytes) return (struct tip_miss){TIP_MISS_QUOTA, -1};
    if (!g_tip_diag_scanned)
        return (struct tip_miss){g_tip_running ? TIP_MISS_PENDING : TIP_MISS_UNLEARNED, -1};
    const int exact = tip_diag_plan_index(key);
    if (exact >= 0) {
        if (g_tip_diag_plan[exact].built > g_tip_diag_plan[exact].expired)
            return (struct tip_miss){TIP_MISS_DEPLETED, -1};
        if (g_tip_diag_plan[exact].limited)
            return (struct tip_miss){g_tip_diag_plan[exact].limited, -1};
        if (g_tip_diag_slots_full && !g_tip_diag_plan[exact].built)
            return (struct tip_miss){TIP_MISS_SLOTS, -1};
        if (g_tip_diag_plan[exact].failed) return (struct tip_miss){TIP_MISS_BUILD, -1};
        if (g_tip_diag_plan[exact].expired) return (struct tip_miss){TIP_MISS_EXPIRED, -1};
        return (struct tip_miss){TIP_MISS_PENDING, -1};
    }
    // 字段差异只用来说明为何未命中，认领始终要求完整结构相同。
    uint32_t wanted[sizeof *key / sizeof(uint32_t)];
    memcpy(wanted, key, sizeof wanted);
    for (unsigned i = 0; i < g_tip_diag_nplan; i++) {
        uint32_t candidate[sizeof wanted / sizeof wanted[0]];
        memcpy(candidate, &g_tip_diag_plan[i].key, sizeof candidate);
        int field = -1;
        for (unsigned j = 0; j < sizeof wanted / sizeof wanted[0]; j++) {
            if (wanted[j] == candidate[j]) continue;
            if (field >= 0) { field = -1; break; }
            field = (int)j;
        }
        if (field >= 0) return (struct tip_miss){TIP_MISS_NEAR, field};
    }
    return (struct tip_miss){TIP_MISS_UNLEARNED, -1};
}

static void tip_diag_note_miss(const struct teximg_key *key, struct tip_miss miss, uint64_t ns) {
    pthread_mutex_lock(&g_tip_mu);
    unsigned i = 0;
    for (; i < g_tip_diag_nmiss; i++) {
        struct tip_miss_row *r = &g_tip_diag_miss[i];
        if (miss.reason == r->miss.reason && miss.field == r->miss.field && teximg_key_eq(key, &r->key)) break;
    }
    if (i < TIP_MAX_ROWS) {
        if (i == g_tip_diag_nmiss) {
            g_tip_diag_miss[i] = (struct tip_miss_row){.key = *key, .miss = miss};
            g_tip_diag_nmiss++;
        }
        g_tip_diag_miss[i].ns += ns;
        g_tip_diag_miss[i].count++;
    } else g_tip_diag_dropped++;
    pthread_mutex_unlock(&g_tip_mu);
}

int nvn_vk_teximg_pre_hitch_take(char *line, size_t n) {
    static const char *const reasons[] = {
        "none", "unlearned", "quota", "depleted", "key-diff", "pending", "build-failed", "expired", "ineligible",
        "slots", "mem_avail", "heap85", "actual_over"
    };
    static const char *const fields[] = {
        "type", "format", "sample-format", "view-type", "width", "height", "depth", "levels", "layers",
        "samples", "usage", "flags", "format-count", "format-list[0]", "format-list[1]", "format-list[2]",
        "aspect", "view-usage"
    };
    _Static_assert(sizeof(struct teximg_key) == sizeof(uint32_t) * (sizeof fields / sizeof fields[0]),
                   "teximg diagnostics cover each key field");
    struct tip_miss_row top[3];
    unsigned ntop = 0, version, dropped;
    uint64_t budget, held;
    pthread_mutex_lock(&g_tip_mu);
    version = g_tip_diag_version;
    dropped = g_tip_diag_dropped;
    budget = g_tip_budget_bytes;
    held = g_tip_ready_bytes;
    if (line && n) {
        for (unsigned i = 0; i < g_tip_diag_nmiss; i++) {
            const struct tip_miss_row *r = &g_tip_diag_miss[i];
            unsigned j = ntop;
            while (j && r->ns > top[j - 1].ns) j--;
            if (j == 3) continue;
            if (ntop < 3) ntop++;
            for (unsigned k = ntop - 1; k > j; k--) top[k] = top[k - 1];
            top[j] = *r;
        }
    }
    g_tip_diag_nmiss = g_tip_diag_dropped = 0;
    pthread_mutex_unlock(&g_tip_mu);
    if (!ntop) return 0;
    int written = snprintf(line, n, "长帧建图未命中：manifest=V%u budget=%.1fMiB ready=%.1fMiB dropped=%u",
                           version, (double)budget / TIP_MIB, (double)held / TIP_MIB, dropped);
    for (unsigned i = 0; i < ntop && written >= 0 && (size_t)written < n; i++) {
        const struct tip_miss_row *r = &top[i];
        const struct teximg_key *k = &r->key;
        written += snprintf(line + written, n - (size_t)written,
                            " #%016llx %ux%ux%u fmt=%u usage=%#x %s%s%s %.2fms/%u",
                            (unsigned long long)teximg_key_hash(k), k->w, k->h, k->d, k->fmt, k->usage,
                            reasons[r->miss.reason], r->miss.field >= 0 ? ":" : "",
                            r->miss.field >= 0 ? fields[r->miss.field] : "", r->ns / 1e6, r->count);
    }
    return 1;
}

static void tip_sync_avail_locked(void) {
    atomic_store_explicit(&g_tip_avail_atomic, g_tip_ready_n + g_tip_pool_n, memory_order_release);
    __atomic_store_n(&g_tip_stat[TIP_STAT_HELD_BYTES], g_tip_ready_bytes + g_tip_pool_bytes, __ATOMIC_RELAXED);
}

static void tip_destroy_handle_unlocked(VkDevice d, const struct tip_handle *h) {
    if (!h) return;
    if (h->view) vkDestroyImageView(d, h->view, NULL);
    if (h->image) vkDestroyImage(d, h->image, NULL);
    if (h->memory) vkFreeMemory(d, h->memory, NULL);
}

static int tip_plan_find_locked(uint64_t h, const struct teximg_key *key) {
    for (uint32_t i = 0; i < g_tip_plan_n; i++)
        if (g_tip_plan[i].hash == h && teximg_key_eq(&g_tip_plan[i].key, key)) return (int)i;
    return -1;
}

static enum tip_miss_reason tip_mem_headroom_reason(uint64_t need) {
#ifdef S2A_TEXIMG_PRE_TEST
    const int inj = atomic_load_explicit(&g_tip_test_mem_reject, memory_order_acquire);
    if (inj == 1) return TIP_MISS_MEM_AVAIL;
    if (inj == 2) return TIP_MISS_HEAP85;
#endif
    FILE *f = fopen("/proc/meminfo", "r");
    if (f) {
        uint64_t total_b = 0, avail_b = 0;
        char line[160];
        while (fgets(line, sizeof line, f)) {
            unsigned long long kb = 0;
            if (!total_b && sscanf(line, "MemTotal: %llu kB", &kb) == 1) total_b = kb * 1024ull;
            else if (!avail_b && sscanf(line, "MemAvailable: %llu kB", &kb) == 1) avail_b = kb * 1024ull;
            if (total_b && avail_b) break;
        }
        fclose(f);
        if (total_b > 0) {
            uint64_t headroom = total_b / 12ull;
            if (headroom < 512ull * TIP_MIB) headroom = 512ull * TIP_MIB;
            if (headroom > 1024ull * TIP_MIB) headroom = 1024ull * TIP_MIB;
            if (avail_b < headroom + need) return TIP_MISS_MEM_AVAIL;
        }
    }
    uint64_t usage = 0, budget = 0;
    if (nvn_gpu_memory_budget(&usage, &budget) && budget > 0) {
        if (usage + need > (budget * 85ull) / 100ull) return TIP_MISS_HEAP85;
    }
    return TIP_MISS_NONE;
}

// 后台线程按精确描述符建空白 (VkImage, VkDeviceMemory, VkImageView)，严禁持 g_tip_mu 或触碰 g_newimg / g.texs。
static int tip_build_handle(const struct teximg_key *k, struct tip_handle *out) {
    memset(out, 0, sizeof *out);
    VkImageCreateInfo ci;
    memset(&ci, 0, sizeof ci);
    ci.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ci.imageType = (VkImageType)k->itype;
    ci.format = (VkFormat)k->fmt;
    ci.extent = (VkExtent3D){k->w, k->h, k->itype == VK_IMAGE_TYPE_3D ? k->d : 1u};
    ci.mipLevels = k->levels;
    ci.arrayLayers = k->layers;
    ci.samples = (VkSampleCountFlagBits)k->samples;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = (VkImageUsageFlags)k->usage;
    ci.flags = (VkImageCreateFlags)k->flags;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkImageFormatListCreateInfo fl;
    VkFormat flist[3];
    if (k->fmt_n > 0 && k->fmt_n <= 3) {
        memset(&fl, 0, sizeof fl);
        fl.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO;
        fl.viewFormatCount = k->fmt_n;
        for (uint32_t i = 0; i < k->fmt_n; i++) flist[i] = (VkFormat)k->fmt_list[i];
        fl.pViewFormats = flist;
        ci.pNext = &fl;
    }

    VkImage img = VK_NULL_HANDLE;
    if (vkCreateImage(g.d, &ci, NULL, &img) != VK_SUCCESS) return 0;

    VkMemoryDedicatedRequirements dedicated_req = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_REQUIREMENTS,
    };
    VkMemoryRequirements2 requirements = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_REQUIREMENTS_2, .pNext = &dedicated_req,
    };
    if (g.image_requirements2) {
        const VkImageMemoryRequirementsInfo2 query = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_REQUIREMENTS_INFO_2, .image = img,
        };
        g.image_requirements2(g.d, &query, &requirements);
    } else {
        vkGetImageMemoryRequirements(g.d, img, &requirements.memoryRequirements);
    }
    const VkMemoryRequirements req = requirements.memoryRequirements;
    if (!req.size || req.size > TIP_MAX_SINGLE_BYTES) {
        vkDestroyImage(g.d, img, NULL);
        return 0;
    }
    uint32_t type = s2a_vk_memory_type(g.dev, req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, NULL);
    if (type == UINT32_MAX) type = s2a_vk_memory_type(g.dev, req.memoryTypeBits, 0, NULL);
    if (type == UINT32_MAX) {
        vkDestroyImage(g.d, img, NULL);
        return 0;
    }

    const int required = dedicated_req.requiresDedicatedAllocation != 0;
    const int preferred = g.dedicated_rt_alloc && dedicated_req.prefersDedicatedAllocation &&
        (k->usage & TIP_RT_USAGE_MASK);
    VkMemoryAllocateInfo ai;
    memset(&ai, 0, sizeof ai);
    ai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = type;

    VkDeviceMemory mem = VK_NULL_HANDLE;
    uint8_t is_ded = 0;
    if (required || preferred) {
        const VkMemoryDedicatedAllocateInfo dedicated = {
            .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO, .image = img,
        };
        VkMemoryAllocateInfo exact = ai;
        exact.pNext = &dedicated;
        if (vkAllocateMemory(g.d, &exact, NULL, &mem) == VK_SUCCESS) {
            is_ded = 1;
            texsub_note_vk_alloc(1);
        }
    }
    if (!mem && !required) {
        if (vkAllocateMemory(g.d, &ai, NULL, &mem) == VK_SUCCESS) {
            texsub_note_vk_alloc(0);
        }
    }
    if (!mem || vkBindImageMemory(g.d, img, mem, 0) != VK_SUCCESS) {
        vkDestroyImage(g.d, img, NULL);
        if (mem) vkFreeMemory(g.d, mem, NULL);
        return 0;
    }

    VkImageViewCreateInfo vi;
    memset(&vi, 0, sizeof vi);
    vi.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vi.image = img;
    vi.viewType = (VkImageViewType)k->vtype;
    vi.format = (VkFormat)k->sample_fmt;
    VkImageViewUsageCreateInfo vu;
    if (k->view_usage) {
        memset(&vu, 0, sizeof vu);
        vu.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO;
        vu.usage = (VkImageUsageFlags)k->view_usage;
        vi.pNext = &vu;
    }
    vi.subresourceRange = (VkImageSubresourceRange){
        (VkImageAspectFlags)k->view_aspect, 0, k->levels, 0, k->itype == VK_IMAGE_TYPE_3D ? 1u : k->layers
    };
    VkImageView view = VK_NULL_HANDLE;
    if (vkCreateImageView(g.d, &vi, NULL, &view) != VK_SUCCESS) {
        vkDestroyImage(g.d, img, NULL);
        vkFreeMemory(g.d, mem, NULL);
        return 0;
    }

    out->key = *k;
    out->hash = teximg_key_hash(k);
    out->image = img;
    out->memory = mem;
    out->view = view;
    out->mem_size = req.size;
    out->mem_type = type;
    out->memory_dedicated = is_ded;
    out->created_ns = now_ns();
    return 1;
}

static uint64_t tip_priority(const struct tip_row *r) {
    // 预测单位显存（每 MiB）跨局节省的前台耗时：兼顾早期优先，且对进景中段（>15s）封顶避免过度衰减。
    const uint64_t work = r->alloc_ns * (uint64_t)r->demand;
    uint64_t time_div = 1u + (uint64_t)(r->first_use_ms / 1000u);
    if (time_div > 16u) time_div = 16u;
    const uint64_t bytes = r->req_bytes > TIP_MIB ? r->req_bytes : TIP_MIB;
    const uint64_t kib = (bytes + 1023ull) >> 10;
    return ((work / time_div) * 1024ull) / (kib ? kib : 1ull);
}

static int tip_row_cmp(const void *pa, const void *pb) {
    const struct tip_row *a = pa, *b = pb;
    const uint64_t as = tip_priority(a), bs = tip_priority(b);
    if (as != bs) return as > bs ? -1 : 1;
    if (a->first_use_ms != b->first_use_ms) return a->first_use_ms < b->first_use_ms ? -1 : 1;
    if (a->is_ded != b->is_ded) return a->is_ded ? -1 : 1;
    if (a->req_bytes != b->req_bytes) return a->req_bytes > b->req_bytes ? -1 : 1;
    return 0;
}

static uint32_t tip_read_manifest(struct tip_row out[TIP_MAX_ROWS], unsigned *version) {
    if (!g_tip_path[0]) return 0;
    FILE *f = fopen(g_tip_path, "r");
    if (!f) return 0;
    char line[384], header[192];
    unsigned ver = 0;
    if (fgets(line, sizeof line, f)) {
        for (unsigned v = 1; v <= 2; v++) {
            snprintf(header, sizeof header, "S2A_TEXIMG_PRE_V%u\t%s\n", v, g_tip_scope);
            if (!strcmp(line, header)) ver = v;
        }
    }
    if (!ver) {
        fclose(f);
        return 0;
    }
    uint32_t n = 0;
    while (n < TIP_MAX_ROWS && fgets(line, sizeof line, f)) {
        struct teximg_key k;
        memset(&k, 0, sizeof k);
        unsigned peak = 0, is_ded = 0;
        unsigned long long req_b = 0, tot_ns = 0;
        int end = -1;
        int got = sscanf(line,
            "%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%x\t%x\t%u\t%u\t%u\t%u\t%x\t%x\t%u\t%llu\t%llu\t%u%n",
            &k.itype, &k.fmt, &k.sample_fmt, &k.vtype,
            &k.w, &k.h, &k.d, &k.levels, &k.layers, &k.samples,
            &k.usage, &k.flags, &k.fmt_n, &k.fmt_list[0], &k.fmt_list[1], &k.fmt_list[2],
            &k.view_aspect, &k.view_usage,
            &peak, &req_b, &tot_ns, &is_ded, &end);
        unsigned first_ms = 0, demand = peak;
        if (got == 22 && end >= 0 && ver == 2) {
            const char *tail = line + end;
            int extra = -1;
            if (sscanf(tail, "\t%u\t%u%n", &first_ms, &demand, &extra) == 2 && extra >= 0)
                end += extra;
            else
                got = 0;
        }
        if (got != 22 || end < 0 || strcmp(line + end, "\n") != 0 ||
            !k.w || !k.h || !k.levels || !k.layers || !k.samples || k.fmt_n > 3 ||
            peak == 0 || peak > TIP_MAX_PER_KEY || req_b == 0 || req_b > TIP_MAX_SINGLE_BYTES || is_ded > 1 ||
            !demand || demand > TIP_MAX_DEMAND) {
            memset(out, 0, TIP_MAX_ROWS * sizeof *out);
            fclose(f);
            return 0;
        }
        struct tip_row *r = &out[n++];
        memset(r, 0, sizeof *r);
        r->key = k;
        r->hash = teximg_key_hash(&k);
        r->req_bytes = req_b;
        // V1 的累计耗时曾误记为运行时长。保留形状和需求，清掉这种分数。
        if (ver == 1) tot_ns = tot_ns > TIP_MAX_V1_SCORE_NS ? 0 : tot_ns / peak;
        r->alloc_ns = tot_ns <= TIP_MAX_SAMPLE_NS ? tot_ns : 0;
        r->first_use_ms = first_ms;
        r->demand = demand;
        r->manifest_cnt = peak;
        r->peak_cnt = peak;
        r->is_ded = (uint8_t)is_ded;
        r->used = 1;
    }
    if (ferror(f)) {
        memset(out, 0, TIP_MAX_ROWS * sizeof *out);
        n = 0;
    }
    fclose(f);
    if (n) *version = ver;
    if (n > 1) qsort(out, n, sizeof out[0], tip_row_cmp);
    return n;
}

static int tip_cache_mkdir(void) {
    if (!g_tip_dir[0]) return 0;
    if (mkdir(g_tip_dir, 0700) == 0 || errno == EEXIST) return 1;
    if (errno != ENOENT) return 0;
    char parent[sizeof g_tip_dir];
    memcpy(parent, g_tip_dir, sizeof parent);
    char *slash = strrchr(parent, '/');
    if (!slash || slash == parent) return 0;
    *slash = 0;
    if (mkdir(parent, 0700) != 0 && errno != EEXIST) return 0;
    return mkdir(g_tip_dir, 0700) == 0 || errno == EEXIST;
}

static void tip_write_manifest(struct tip_row rows[TIP_MAX_ROWS], uint32_t nrow) {
    if (!g_tip_path[0] || !nrow || !tip_cache_mkdir()) return;
    if (nrow > 1) qsort(rows, nrow, sizeof rows[0], tip_row_cmp);
    char tmp[sizeof g_tip_path + 16];
    snprintf(tmp, sizeof tmp, "%s.tmp.XXXXXX", g_tip_path);
    int fd = mkstemp(tmp);
    if (fd < 0) return;
    FILE *f = fdopen(fd, "w");
    if (!f) { close(fd); unlink(tmp); return; }
    int ok = fprintf(f, "S2A_TEXIMG_PRE_V2\t%s\n", g_tip_scope) > 0;
    for (uint32_t i = 0; ok && i < nrow; i++) {
        const struct tip_row *r = &rows[i];
        if (!r->used || !r->peak_cnt || !r->req_bytes) continue;
        const struct teximg_key *k = &r->key;
        uint32_t cnt = r->peak_cnt > TIP_MAX_PER_KEY ? TIP_MAX_PER_KEY : r->peak_cnt;
        ok = fprintf(f,
            "%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%u\t%x\t%x\t%u\t%u\t%u\t%u\t%x\t%x\t%u\t%llu\t%llu\t%u\t%u\t%u\n",
            k->itype, k->fmt, k->sample_fmt, k->vtype,
            k->w, k->h, k->d, k->levels, k->layers, k->samples,
            k->usage, k->flags, k->fmt_n, k->fmt_list[0], k->fmt_list[1], k->fmt_list[2],
            k->view_aspect, k->view_usage,
            cnt, (unsigned long long)r->req_bytes, (unsigned long long)r->alloc_ns, (unsigned)r->is_ded,
            r->first_use_ms, r->demand) > 0;
    }
    ok = ok && fflush(f) == 0 && fsync(fd) == 0;
    if (fclose(f) != 0) ok = 0;
    if (!ok || rename(tmp, g_tip_path) != 0) {
        unlink(tmp);
        return;
    }
    int dir = open(g_tip_dir, O_RDONLY);
    if (dir >= 0) { (void)fsync(dir); close(dir); }
}

static int tip_prewarm_one(const struct tip_row *r, int *out_stop, int *out_full) {
    pthread_mutex_lock(&g_tip_mu);
    const int stop = g_tip_stopping;
    const int full = g_tip_ready_n >= TIP_MAX_READY;
    const int over_mem = g_tip_ready_bytes + r->req_bytes > g_tip_budget_bytes;
    if (g_tip_diag && full) g_tip_diag_slots_full = 1;
    if (full || over_mem) tip_diag_build_locked(&r->key, full ? TIP_MISS_SLOTS : TIP_MISS_QUOTA);
    pthread_mutex_unlock(&g_tip_mu);
    if (stop) { *out_stop = 1; return 0; }
    if (full) {
        *out_full = 1;
        __atomic_fetch_add(&g_tip_stat[TIP_STAT_PRE_SKIP_MEM], 1, __ATOMIC_RELAXED);
        return 0;
    }
    const enum tip_miss_reason headroom = over_mem ? TIP_MISS_NONE : tip_mem_headroom_reason(r->req_bytes);
    if (over_mem || headroom) {
        if (headroom && g_tip_diag) {
            pthread_mutex_lock(&g_tip_mu);
            tip_diag_build_locked(&r->key, headroom);
            pthread_mutex_unlock(&g_tip_mu);
        }
        __atomic_fetch_add(&g_tip_stat[TIP_STAT_PRE_SKIP_MEM], 1, __ATOMIC_RELAXED);
        return 0;
    }
    struct tip_handle h;
    if (!tip_build_handle(&r->key, &h)) {
        pthread_mutex_lock(&g_tip_mu);
        const int pi = tip_plan_find_locked(r->hash, &r->key);
        if (pi >= 0) g_tip_plan[pi].failed = 1;
        if (g_tip_diag) tip_diag_build_locked(&r->key, TIP_MISS_BUILD);
        pthread_mutex_unlock(&g_tip_mu);
        return 0;
    }
    pthread_mutex_lock(&g_tip_mu);
    if (g_tip_stopping || g_tip_ready_n >= TIP_MAX_READY || g_tip_ready_bytes + h.mem_size > g_tip_budget_bytes) {
        const int st = g_tip_stopping;
        const int fl = g_tip_ready_n >= TIP_MAX_READY;
        if (!st) {
            if (g_tip_diag && fl) g_tip_diag_slots_full = 1;
            tip_diag_build_locked(&r->key, fl ? TIP_MISS_SLOTS : TIP_MISS_ACTUAL_OVER);
        }
        pthread_mutex_unlock(&g_tip_mu);
        tip_destroy_handle_unlocked(g.d, &h);
        if (st) { *out_stop = 1; return 0; }
        if (fl) *out_full = 1;
        __atomic_fetch_add(&g_tip_stat[TIP_STAT_PRE_SKIP_MEM], 1, __ATOMIC_RELAXED);
        return 0;
    }
    tip_diag_build_locked(&r->key, TIP_MISS_NONE);
    g_tip_ready[g_tip_ready_n++] = h;
    g_tip_ready_bytes += h.mem_size;
    {
        const int pi = tip_plan_find_locked(r->hash, &r->key);
        if (pi >= 0) g_tip_plan[pi].built++;
    }
    tip_sync_avail_locked();
    __atomic_fetch_add(&g_tip_stat[TIP_STAT_PRE_OK], 1, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&g_tip_mu);
    return 1;
}

static void *tip_worker(void *unused) {
    (void)unused;
    pthread_mutex_lock(&g_tip_mu);
    const int load_manifest = g_tip_load_manifest;
    g_tip_load_manifest = 0;
    pthread_mutex_unlock(&g_tip_mu);
    struct tip_row *disk = load_manifest ? calloc(TIP_MAX_ROWS, sizeof *disk) : NULL;
    uint32_t n_disk = 0;
    if (disk) {
        unsigned version = 0;
        n_disk = tip_read_manifest(disk, &version);
        if (version == 1) tip_write_manifest(disk, n_disk);
        __atomic_store_n(&g_tip_stat[TIP_STAT_MANIFEST_ROWS], n_disk, __ATOMIC_RELAXED);

        pthread_mutex_lock(&g_tip_mu);
        g_tip_plan_n = n_disk;
        for (uint32_t i = 0; i < n_disk; i++) {
            g_tip_plan[i].key = disk[i].key;
            g_tip_plan[i].hash = disk[i].hash;
            g_tip_plan[i].req_bytes = disk[i].req_bytes;
            g_tip_plan[i].alloc_ns = disk[i].alloc_ns;
            g_tip_plan[i].want = disk[i].manifest_cnt > TIP_MAX_PER_KEY ? TIP_MAX_PER_KEY : disk[i].manifest_cnt;
            g_tip_plan[i].built = 0;
            g_tip_plan[i].fg_cold = 0;
            g_tip_plan[i].failed = 0;
        }
        if (g_tip_diag) {
            g_tip_diag_version = version;
            g_tip_diag_scanned = 1;
            g_tip_diag_nplan = n_disk;
            for (unsigned i = 0; i < n_disk; i++) g_tip_diag_plan[i].key = disk[i].key;
        }
        for (uint32_t i = 0; i < n_disk && g_tip_nrow < TIP_MAX_ROWS; i++) {
            int found = 0;
            for (uint32_t j = 0; j < g_tip_nrow; j++) {
                if (g_tip_rows[j].hash == disk[i].hash && teximg_key_eq(&g_tip_rows[j].key, &disk[i].key)) {
                    found = 1;
                    break;
                }
            }
            if (!found) {
                g_tip_rows[g_tip_nrow] = disk[i];
                g_tip_rows[g_tip_nrow].live_cnt = 0;
                g_tip_rows[g_tip_nrow].demand = 0;
                g_tip_rows[g_tip_nrow].first_use_ms = 0;
                g_tip_rows[g_tip_nrow].peak_cnt = 0;   // 本局按真实使用重建峰值，避免永久残留废弃项
                g_tip_nrow++;
            }
        }
        pthread_mutex_unlock(&g_tip_mu);

        // 第一阶段（两遍预建）：
        //   Pass 1：每键先保底预建 1 张（确保全部专用 RT 键与高耗时 gt4m 键优先覆盖，不被单个 peak=12 小键吃光预算/槽位）；
        //   Pass 2：按预计节省的前台建图耗时与首用时间在剩余预算与槽位内补齐到 peak_cnt。
        uint8_t built_p1[TIP_MAX_ROWS] = {0};
        int stop = 0, full = 0;
        for (uint32_t i = 0; i < n_disk; i++) {
            if (tip_prewarm_one(&disk[i], &stop, &full)) built_p1[i] = 1;
            if (stop || full) break;
        }
        if (!stop && !full) {
            for (uint32_t i = 0; i < n_disk; i++) {
                if (!built_p1[i]) continue;
                const uint32_t want = disk[i].manifest_cnt > TIP_MAX_PER_KEY ? TIP_MAX_PER_KEY : disk[i].manifest_cnt;
                for (uint32_t c = 1; c < want; c++) {
                    const int ok = tip_prewarm_one(&disk[i], &stop, &full);
                    if (stop || full) break;
                    if (!ok) break;
                }
                if (stop || full) break;
            }
        }
        free(disk);
    }

    // 第二阶段：定时回收 60 秒 TTL 到期未认领项 + 防抖落盘清单（force-stop 亦保留清单）。
    pthread_mutex_lock(&g_tip_mu);
    for (;;) {
        const uint64_t now = now_ns();
        // 1) 淘汰到期未认领项（锁外销毁）
        int evicted = 0;
        uint64_t next_wake = UINT64_MAX;
        for (uint32_t i = 0; i < g_tip_ready_n; i++) {
            const uint64_t exp = add_sat(g_tip_ready[i].created_ns, TIP_TTL_NS);
            if (now >= exp) {
                struct tip_handle drop = g_tip_ready[i];
                tip_diag_build_locked(&drop.key, TIP_MISS_EXPIRED);
                g_tip_ready[i] = g_tip_ready[--g_tip_ready_n];
                g_tip_ready_bytes -= drop.mem_size;
                if (g_tip_refill_on && g_tip_plan_n) g_tip_refill_need = 1;
                tip_sync_avail_locked();
                __atomic_fetch_add(&g_tip_stat[TIP_STAT_EXPIRED], 1, __ATOMIC_RELAXED);
                pthread_mutex_unlock(&g_tip_mu);
                tip_destroy_handle_unlocked(g.d, &drop);
                pthread_mutex_lock(&g_tip_mu);
                evicted = 1;
                break;
            }
            if (exp < next_wake) next_wake = exp;
        }
        if (evicted) continue;

        // 1.5) 滚动预算续建（Step 2D12-A）：前台认领或 TTL 回收释放 g_tip_ready_bytes 后，按 Pass 1 -> Pass 2
        //      顺序补建之前因 quota 延后的未满足键，死守并发常驻 <= g_tip_budget_bytes + MemAvailable/heap85 门禁。
        if (g_tip_refill_on && g_tip_refill_need && !g_tip_stopping) {
            g_tip_refill_need = 0;
            uint64_t min_hr_fail = UINT64_MAX;
            for (int pass = 0; pass < 2 && !g_tip_stopping; pass++) {
                for (uint32_t i = 0; i < g_tip_plan_n && !g_tip_stopping; ) {
                    const struct tip_plan_entry *pe = &g_tip_plan[i];
                    const int eligible = pe->alloc_ns > 0 && !pe->failed &&
                        (pass == 0 ? (pe->built == 0 && pe->fg_cold == 0)
                                   : (pe->built + pe->fg_cold < pe->want));
                    if (!eligible || pe->req_bytes >= min_hr_fail) { i++; continue; }
                    if (g_tip_ready_n >= TIP_MAX_READY) {
                        if (g_tip_diag) {
                            g_tip_diag_slots_full = 1;
                            tip_diag_build_locked(&pe->key, TIP_MISS_SLOTS);
                        }
                        pass = 2;
                        break;
                    }
                    if (g_tip_ready_bytes + pe->req_bytes > g_tip_budget_bytes) { i++; continue; }
                    const struct teximg_key key_copy = pe->key;
                    const uint64_t req_b = pe->req_bytes;
                    pthread_mutex_unlock(&g_tip_mu);

                    const enum tip_miss_reason hr = tip_mem_headroom_reason(req_b);
                    if (hr != TIP_MISS_NONE) {
                        pthread_mutex_lock(&g_tip_mu);
                        if (g_tip_diag) tip_diag_build_locked(&key_copy, hr);
                        __atomic_fetch_add(&g_tip_stat[TIP_STAT_PRE_SKIP_MEM], 1, __ATOMIC_RELAXED);
                        if (req_b < min_hr_fail) min_hr_fail = req_b;
                        i++;
                        continue;
                    }
                    struct tip_handle h;
                    const int built_ok = tip_build_handle(&key_copy, &h);
                    pthread_mutex_lock(&g_tip_mu);
                    if (!built_ok) {
                        g_tip_plan[i].failed = 1;
                        if (g_tip_diag) tip_diag_build_locked(&key_copy, TIP_MISS_BUILD);
                        i++;
                        continue;
                    }
                    const int still_needed = g_tip_plan[i].built + g_tip_plan[i].fg_cold < g_tip_plan[i].want;
                    if (g_tip_stopping || !still_needed || g_tip_ready_n >= TIP_MAX_READY ||
                        g_tip_ready_bytes + h.mem_size > g_tip_budget_bytes) {
                        const int st = g_tip_stopping;
                        const int fl = g_tip_ready_n >= TIP_MAX_READY;
                        if (!st && still_needed) {
                            if (g_tip_diag && fl) g_tip_diag_slots_full = 1;
                            tip_diag_build_locked(&key_copy, fl ? TIP_MISS_SLOTS : TIP_MISS_ACTUAL_OVER);
                            __atomic_fetch_add(&g_tip_stat[TIP_STAT_PRE_SKIP_MEM], 1, __ATOMIC_RELAXED);
                        }
                        pthread_mutex_unlock(&g_tip_mu);
                        tip_destroy_handle_unlocked(g.d, &h);
                        pthread_mutex_lock(&g_tip_mu);
                        if (st) break;
                        if (fl) { pass = 2; break; }
                        i++;
                        continue;
                    }
                    tip_diag_build_locked(&key_copy, TIP_MISS_NONE);
                    g_tip_ready[g_tip_ready_n++] = h;
                    g_tip_ready_bytes += h.mem_size;
                    g_tip_plan[i].built++;
                    tip_sync_avail_locked();
                    __atomic_fetch_add(&g_tip_stat[TIP_STAT_PRE_OK], 1, __ATOMIC_RELAXED);
                    __atomic_fetch_add(&g_tip_refill_ok, 1, __ATOMIC_RELAXED);
                    if (pass == 0) i++;
                }
            }
            if (!g_tip_stopping && g_tip_refill_need) continue;
        }

        // 2) 清单防抖落盘（关闭时立刻落盘）
        if (g_tip_dirty) {
            const uint64_t flush_at = add_sat(g_tip_dirty_since, TIP_SAVE_DEBOUNCE_NS);
            if (g_tip_stopping || now >= flush_at) {
                const uint32_t snap_n = g_tip_nrow;
                struct tip_row *snap = snap_n ? malloc(snap_n * sizeof *snap) : NULL;
                if (snap) memcpy(snap, g_tip_rows, snap_n * sizeof *snap);
                g_tip_dirty = 0;
                pthread_mutex_unlock(&g_tip_mu);
                if (snap) {
                    tip_write_manifest(snap, snap_n);
                    free(snap);
                }
                pthread_mutex_lock(&g_tip_mu);
                continue;
            }
            if (flush_at < next_wake) next_wake = flush_at;
        }

        if (g_tip_stopping) break;
        if (next_wake == UINT64_MAX) {
            pthread_cond_wait(&g_tip_cv, &g_tip_mu);
        } else {
            const uint64_t wait_ns = next_wake > now ? next_wake - now : 1000000ull;
            struct timespec ts;
            deadline_after(&ts, wait_ns);
            pthread_cond_timedwait(&g_tip_cv, &g_tip_mu, &ts);
        }
    }
    g_tip_running = 0;
    pthread_cond_broadcast(&g_tip_cv);
    pthread_mutex_unlock(&g_tip_mu);
    return NULL;
}

static void tip_ensure_worker_locked(void) {
    if (g_tip_started || g_tip_stopping || !g_tip_path[0]) return;
    g_tip_running = 1;
    if (pthread_create(&g_tip_thread, NULL, tip_worker, NULL) == 0) {
        g_tip_started = 1;
    } else {
        g_tip_running = 0;
    }
}

static void tip_open(const char *cache_dir) {
    pthread_mutex_lock(&g_tip_mu);
    if (!g_tip_cv_ready) {
        pthread_condattr_t ca;
        pthread_condattr_init(&ca);
        pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
        pthread_cond_init(&g_tip_cv, &ca);
        pthread_condattr_destroy(&ca);
        g_tip_cv_ready = 1;
    }
    memset(g_tip_rows, 0, sizeof g_tip_rows);
    g_tip_nrow = 0;
    memset(g_tip_ready, 0, sizeof g_tip_ready);
    g_tip_ready_n = 0;
    g_tip_ready_bytes = 0;
    memset(g_tip_pool, 0, sizeof g_tip_pool);
    g_tip_pool_n = 0;
    g_tip_pool_bytes = 0;
    memset(g_tip_plan, 0, sizeof g_tip_plan);
    g_tip_plan_n = 0;
    g_tip_refill_need = 0;
    __atomic_store_n(&g_tip_refill_ok, 0, __ATOMIC_RELAXED);
    memset(g_tip_stat, 0, sizeof g_tip_stat);
    tip_sync_avail_locked();
    g_tip_started = g_tip_running = g_tip_stopping = g_tip_load_manifest = g_tip_dirty = 0;
    g_tip_dirty_since = 0;
    g_tip_dir[0] = g_tip_path[0] = 0;

    g_tip_on = nvn_plat_flag("nvk_teximg_pre", 1) != 0;
    g_tip_refill_on = g_tip_on && nvn_plat_flag("nvk_teximg_pre_refill", 1) != 0;
    g_tip_diag = g_tip_on && nvn_plat_flag("nvk_hitch_log", 0);
    g_tip_diag_version = g_tip_diag_nplan = g_tip_diag_nmiss = g_tip_diag_dropped = 0;
    g_tip_diag_scanned = g_tip_diag_slots_full = 0;
    if (g_tip_diag) memset(g_tip_diag_plan, 0, sizeof g_tip_diag_plan);
    int mb = nvn_plat_flag("nvk_teximg_pre_mb", 256);
    if (mb < 0) mb = 0;
    if (mb > 512) mb = 512;
    g_tip_budget_bytes = (uint64_t)mb * TIP_MIB;
    g_tip_open_ns = g_tip_on ? now_ns() : 0;
    snprintf(g_tip_scope, sizeof g_tip_scope, "%04x:%04x:%08x:%u",
             (unsigned)g.dev->properties.vendorID,
             (unsigned)g.dev->properties.deviceID,
             (unsigned)g.dev->properties.driverVersion,
             (unsigned)g.dedicated_rt_alloc);

    if (g_tip_on && cache_dir && cache_dir[0] && g_tip_budget_bytes > 0) {
        snprintf(g_tip_dir, sizeof g_tip_dir, "%s", cache_dir);
        snprintf(g_tip_path, sizeof g_tip_path, "%s/teximg_pre.tsv", cache_dir);
        if (access(g_tip_path, R_OK) == 0) {
            g_tip_load_manifest = 1;
            tip_ensure_worker_locked();
        } else if (g_tip_diag) {
            g_tip_diag_scanned = 1;
        }
    }
    pthread_mutex_unlock(&g_tip_mu);
}

static int tip_stop_until(uint64_t deadline) {
    pthread_mutex_lock(&g_tip_mu);
    if (!g_tip_started) {
        g_tip_stopping = 1;
        struct tip_row *snap = NULL;
        uint32_t snap_n = 0;
        if (g_tip_dirty && g_tip_path[0] && g_tip_nrow) {
            snap_n = g_tip_nrow;
            snap = malloc(snap_n * sizeof *snap);
            if (snap) memcpy(snap, g_tip_rows, snap_n * sizeof *snap);
            g_tip_dirty = 0;
        }
        pthread_mutex_unlock(&g_tip_mu);
        if (snap) {
            tip_write_manifest(snap, snap_n);
            free(snap);
        }
        return 1;
    }
    g_tip_stopping = 1;
    pthread_cond_broadcast(&g_tip_cv);
    while (g_tip_running) {
        const uint64_t now = now_ns();
        if (now >= deadline) {
            pthread_mutex_unlock(&g_tip_mu);
            return 0;
        }
        struct timespec ts;
        deadline_after(&ts, deadline - now);
        pthread_cond_timedwait(&g_tip_cv, &g_tip_mu, &ts);
    }
    pthread_t th = g_tip_thread;
    g_tip_started = 0;
    pthread_mutex_unlock(&g_tip_mu);
    pthread_join(th, NULL);
    return 1;
}

static void tip_drain(VkDevice d) {
    struct tip_handle *r_drop = NULL;
    struct tip_handle p_drop[TIP_POOL_MAX_ITEMS];
    uint32_t rn = 0, pn = 0;
    uint64_t st[TIP_STAT_N];

    pthread_mutex_lock(&g_tip_mu);
    rn = g_tip_ready_n;
    if (rn) {
        r_drop = malloc(rn * sizeof *r_drop);
        if (r_drop) memcpy(r_drop, g_tip_ready, rn * sizeof *r_drop);
        else {
            for (uint32_t i = 0; i < rn; i++) tip_destroy_handle_unlocked(d, &g_tip_ready[i]);
            rn = 0;
        }
    }
    g_tip_ready_n = 0;
    g_tip_ready_bytes = 0;

    pn = g_tip_pool_n;
    if (pn) memcpy(p_drop, g_tip_pool, pn * sizeof p_drop[0]);
    g_tip_pool_n = 0;
    g_tip_pool_bytes = 0;

    tip_sync_avail_locked();
    for (int i = 0; i < TIP_STAT_N; i++) st[i] = __atomic_load_n(&g_tip_stat[i], __ATOMIC_RELAXED);
    const int was_on = g_tip_on;
    pthread_mutex_unlock(&g_tip_mu);

    for (uint32_t i = 0; i < rn; i++) tip_destroy_handle_unlocked(d, &r_drop[i]);
    free(r_drop);
    for (uint32_t i = 0; i < pn; i++) tip_destroy_handle_unlocked(d, &p_drop[i]);

    if (was_on && (st[TIP_STAT_MANIFEST_ROWS] || st[TIP_STAT_PRE_OK] || st[TIP_STAT_PRE_HIT] ||
                   st[TIP_STAT_POOL_PUT] || st[TIP_STAT_POOL_HIT])) {
        char b[272];
        snprintf(b, sizeof b,
                 "summary: manifest=%llu pre_ok=%llu refill_ok=%llu skip_mem=%llu pre_hit=%llu pool_put=%llu pool_hit=%llu expired=%llu",
                 (unsigned long long)st[TIP_STAT_MANIFEST_ROWS],
                 (unsigned long long)st[TIP_STAT_PRE_OK],
                 (unsigned long long)__atomic_load_n(&g_tip_refill_ok, __ATOMIC_RELAXED),
                 (unsigned long long)st[TIP_STAT_PRE_SKIP_MEM],
                 (unsigned long long)st[TIP_STAT_PRE_HIT],
                 (unsigned long long)st[TIP_STAT_POOL_PUT],
                 (unsigned long long)st[TIP_STAT_POOL_HIT],
                 (unsigned long long)st[TIP_STAT_EXPIRED]);
        nvn_plat_log(NVN_PLAT_LOG_INFO, "teximg_pre", b);
    }
}

// 前台 nvn_gpu_tex_create 认领：先查局内专用 RT 配对池（LIFO 命中热缓存），再查跨局异步预建表。
static int tip_claim(const struct teximg_key *key, struct tip_handle *out, struct tip_miss *miss) {
    if (!g_tip_on || !texmem_on()) return 0;
    if (!miss && atomic_load_explicit(&g_tip_avail_atomic, memory_order_acquire) == 0) return 0;
    const uint64_t h = teximg_key_hash(key);
    int hit = 0;
    pthread_mutex_lock(&g_tip_mu);
    // 1) 局内专用 RT 配对复用池（从新到旧找匹配）
    for (int i = (int)g_tip_pool_n - 1; i >= 0; i--) {
        if (g_tip_pool[i].hash == h && teximg_key_eq(&g_tip_pool[i].key, key)) {
            *out = g_tip_pool[i];
            for (uint32_t j = (uint32_t)i; j + 1 < g_tip_pool_n; j++) g_tip_pool[j] = g_tip_pool[j + 1];
            g_tip_pool_n--;
            g_tip_pool_bytes -= out->mem_size;
            tip_sync_avail_locked();
            __atomic_fetch_add(&g_tip_stat[TIP_STAT_POOL_HIT], 1, __ATOMIC_RELAXED);
            hit = 1;
            break;
        }
    }
    // 2) 跨局异步预建就绪表
    if (!hit) {
        for (uint32_t i = 0; i < g_tip_ready_n; i++) {
            if (g_tip_ready[i].hash == h && teximg_key_eq(&g_tip_ready[i].key, key)) {
                *out = g_tip_ready[i];
                g_tip_ready[i] = g_tip_ready[--g_tip_ready_n];
                g_tip_ready_bytes -= out->mem_size;
                if (g_tip_refill_on && g_tip_plan_n) {
                    g_tip_refill_need = 1;
                    pthread_cond_signal(&g_tip_cv);
                }
                tip_sync_avail_locked();
                __atomic_fetch_add(&g_tip_stat[TIP_STAT_PRE_HIT], 1, __ATOMIC_RELAXED);
                hit = 2;
                break;
            }
        }
    }
    if (!hit && miss) *miss = tip_diag_reason_locked(key);
    pthread_mutex_unlock(&g_tip_mu);
    return hit;
}

static void tip_note_live(const struct teximg_key *key, uint64_t req_bytes, uint64_t alloc_ns, int is_ded) {
    if (!g_tip_on || !req_bytes || req_bytes > TIP_MAX_SINGLE_BYTES) return;
    const uint64_t h = teximg_key_hash(key);
    pthread_mutex_lock(&g_tip_mu);
    struct tip_row *row = NULL;
    for (uint32_t i = 0; i < g_tip_nrow; i++) {
        if (g_tip_rows[i].hash == h && teximg_key_eq(&g_tip_rows[i].key, key)) {
            row = &g_tip_rows[i];
            break;
        }
    }
    int changed = 0;
    if (!row && g_tip_nrow < TIP_MAX_ROWS) {
        row = &g_tip_rows[g_tip_nrow++];
        memset(row, 0, sizeof *row);
        row->key = *key;
        row->hash = h;
        row->req_bytes = req_bytes;
        row->is_ded = (uint8_t)(is_ded ? 1 : 0);
        row->used = 1;
        changed = 1;
    }
    if (row) {
        row->live_cnt++;
        if (row->live_cnt > row->peak_cnt) {
            row->peak_cnt = row->live_cnt > TIP_MAX_PER_KEY ? TIP_MAX_PER_KEY : row->live_cnt;
            changed = 1;
        }
        if (!row->demand) {
            const uint64_t ms = (now_ns() - g_tip_open_ns) / 1000000ull;
            row->first_use_ms = ms < UINT32_MAX ? (uint32_t)ms : UINT32_MAX;
        }
        if (row->demand < TIP_MAX_DEMAND) { row->demand++; changed = 1; }
        if (alloc_ns && alloc_ns <= TIP_MAX_SAMPLE_NS) {
            row->alloc_ns = row->alloc_ns ? (3 * row->alloc_ns + alloc_ns) / 4 : alloc_ns;
            changed = 1;
        }
        if (req_bytes > row->req_bytes) { row->req_bytes = req_bytes; changed = 1; }
        if (is_ded && !row->is_ded) { row->is_ded = 1; changed = 1; }
    }
    if (alloc_ns) {
        const int pi = tip_plan_find_locked(h, key);
        if (pi >= 0) g_tip_plan[pi].fg_cold++;
    }
    if (changed && g_tip_path[0] && !g_tip_stopping) {
        if (!g_tip_dirty) {
            g_tip_dirty = 1;
            g_tip_dirty_since = now_ns();
        }
        tip_ensure_worker_locked();
        pthread_cond_signal(&g_tip_cv);
    }
    pthread_mutex_unlock(&g_tip_mu);
}

static void tip_note_destroy(const struct teximg_key *key) {
    if (!g_tip_on) return;
    const uint64_t h = teximg_key_hash(key);
    pthread_mutex_lock(&g_tip_mu);
    for (uint32_t i = 0; i < g_tip_nrow; i++) {
        if (g_tip_rows[i].hash == h && teximg_key_eq(&g_tip_rows[i].key, key)) {
            if (g_tip_rows[i].live_cnt > 0) g_tip_rows[i].live_cnt--;
            break;
        }
    }
    pthread_mutex_unlock(&g_tip_mu);
}

// 局内专用 RT 配对复用池：在 destroy_tex_locked（refs==0、pc_drop_view 已调、非关闭）接收整对已绑定句柄。
// 若超上限则 FIFO 逐出最老项并在锁外销毁。返回 1 = 已收进池（调用方清空 t->image/memory/view 不销毁）。
static int tip_pool_put(VkDevice d, const struct teximg_key *key, VkImage img, VkDeviceMemory mem,
                        VkImageView view, VkDeviceSize mem_size, uint32_t mem_type) {
    if (!g_tip_on || !texmem_on() || !img || !mem || !view) return 0;
    if (mem_size < TIP_MIN_DED_BYTES || mem_size > TIP_POOL_MAX_BYTES) return 0;
    struct tip_handle evict[TIP_POOL_MAX_ITEMS];
    uint32_t nev = 0;
    const uint64_t h = teximg_key_hash(key);

    pthread_mutex_lock(&g_tip_mu);
    if (g_tip_stopping) {
        pthread_mutex_unlock(&g_tip_mu);
        return 0;
    }
    while (g_tip_pool_n > 0 && (g_tip_pool_n >= TIP_POOL_MAX_ITEMS || g_tip_pool_bytes + mem_size > TIP_POOL_MAX_BYTES)) {
        evict[nev++] = g_tip_pool[0];
        g_tip_pool_bytes -= g_tip_pool[0].mem_size;
        for (uint32_t j = 0; j + 1 < g_tip_pool_n; j++) g_tip_pool[j] = g_tip_pool[j + 1];
        g_tip_pool_n--;
    }
    struct tip_handle *dst = &g_tip_pool[g_tip_pool_n++];
    dst->key = *key;
    dst->hash = h;
    dst->image = img;
    dst->memory = mem;
    dst->view = view;
    dst->mem_size = mem_size;
    dst->mem_type = mem_type;
    dst->memory_dedicated = 1;
    dst->created_ns = now_ns();
    g_tip_pool_bytes += mem_size;
    tip_sync_avail_locked();
    __atomic_fetch_add(&g_tip_stat[TIP_STAT_POOL_PUT], 1, __ATOMIC_RELAXED);
    pthread_mutex_unlock(&g_tip_mu);

    for (uint32_t i = 0; i < nev; i++) tip_destroy_handle_unlocked(d, &evict[i]);
    return 1;
}

void nvn_vk_teximg_pre_stats(uint64_t out[TIP_STAT_N]) {
    if (!out) return;
    for (int i = 0; i < TIP_STAT_N; i++) out[i] = __atomic_load_n(&g_tip_stat[i], __ATOMIC_RELAXED);
}

uint64_t nvn_vk_teximg_pre_refill_count(void) {
    return __atomic_load_n(&g_tip_refill_ok, __ATOMIC_RELAXED);
}

#ifdef S2A_TEXIMG_PRE_TEST
void nvn_vk_teximg_pre_test_expire(void) {
    pthread_mutex_lock(&g_tip_mu);
    const uint64_t past = now_ns() > TIP_TTL_NS ? now_ns() - TIP_TTL_NS - 1000000ull : 0;
    for (uint32_t i = 0; i < g_tip_ready_n; i++) g_tip_ready[i].created_ns = past;
    pthread_cond_broadcast(&g_tip_cv);
    pthread_mutex_unlock(&g_tip_mu);
}

void nvn_vk_teximg_pre_test_mem_guard(int mode) {
    atomic_store_explicit(&g_tip_test_mem_reject, mode, memory_order_release);
}
#endif
