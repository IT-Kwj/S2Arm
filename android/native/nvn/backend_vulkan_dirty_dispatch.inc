// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors

static VkShaderModule dirty_shader_module(const struct nvn_gpu_shader_s *sh, const uint32_t *code,
                                          size_t words, uint8_t covered[DP_MAX_BINDINGS], uint32_t *set_index) {
    const VkPhysicalDeviceLimits *lim = &g.dev->properties.limits;
    uint32_t set = 0, bindings = 0, storage = 0;
    for (uint32_t i = 0; i < sh->nent; i++) {
        const nvn_gpu_layout_ent *e = &sh->ents[i];
        if (set <= e->set) set = e->set + 1;
        const uint32_t count = e->count ? e->count : 1;
        bindings += count;
        if (e->cls == NVN_GPU_RES_SSBO) storage += count;
    }
    if (set >= lim->maxBoundDescriptorSets || storage >= lim->maxPerStageDescriptorStorageBuffers ||
        storage >= lim->maxDescriptorSetStorageBuffers || bindings >= lim->maxPerStageResources)
        return VK_NULL_HANDLE;
    size_t rewritten_words;
    uint32_t *rewritten = dp_rewrite(code, words, sh->ents, sh->nent, set, g.dirty_subgroup, covered, &rewritten_words);
    if (!rewritten) return VK_NULL_HANDLE;
    VkShaderModule mod = VK_NULL_HANDLE;
    VkShaderModuleCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = rewritten_words * sizeof *rewritten, .pCode = rewritten,
    };
    if (vkCreateShaderModule(g.d, &ci, NULL, &mod) != VK_SUCCESS) mod = VK_NULL_HANDLE;
    if (mod) { *set_index = set; pset_note_sets(set + 1); }   // 补丁组号 = 最高组号 + 1：算进本会话用到的组数
    free(rewritten);
    return mod;
}

static void dirty_shader_prepare(struct nvn_gpu_shader_s *sh, const VkShaderModuleCreateInfo *ci) {
    uint8_t covered[DP_MAX_BINDINGS] = {0};
    sh->dirty_module = dirty_shader_module(sh, ci->pCode, ci->codeSize / 4, covered, &sh->dirty_set_index);
    if (!sh->dirty_module) return;
    sh->dirty_covered = malloc(sh->nent);
    if (sh->dirty_covered) memcpy(sh->dirty_covered, covered, sh->nent);
}

// 半精度与普通变体共用这份布局。只在装布局时串行，锁外各自编译管线。
static int dirty_ensure_layout(struct nvn_gpu_pipe_s *p, uint32_t set_index) {
    // 附加布局与绑定的组号必须和该模块实际写入的 DescriptorSet 一致。
    assert(set_index == p->nset);
    if (set_index != p->nset) return 0;
    if (!p->dirty_layout) {
        p->dirty_dsl = dirty_set_layout(1);
        if (!p->dirty_dsl) return 0;
        VkDescriptorSetLayout sets[NVK_NSET + 1];
        memcpy(sets, p->dsl, p->nset * sizeof *sets);
        sets[p->nset] = p->dirty_dsl;
        const struct nvn_gpu_shader_s *sh = p->cshader;
        VkPushConstantRange push = {VK_SHADER_STAGE_COMPUTE_BIT, sh->push_off, sh->push_bytes};
        VkPipelineLayoutCreateInfo layout = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
            .setLayoutCount = p->nset + 1, .pSetLayouts = sets,
            .pushConstantRangeCount = sh->push_bytes != 0, .pPushConstantRanges = &push,
        };
        if (vkCreatePipelineLayout(g.d, &layout, NULL, &p->dirty_layout) != VK_SUCCESS) {
            p->dirty_layout = VK_NULL_HANDLE;   // 创建失败时输出未定义，另一变体仍可重试
            vkDestroyDescriptorSetLayout(g.d, p->dirty_dsl, NULL);
            p->dirty_dsl = VK_NULL_HANDLE;
            return 0;
        }
    }
    return 1;
}
static VkPipeline dirty_make_pipeline(struct nvn_gpu_pipe_s *p, VkShaderModule module, uint32_t set_index) {
    if (!module) return VK_NULL_HANDLE;
    static pthread_mutex_t layout_mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_mutex_lock(&layout_mu);
    const int ready = dirty_ensure_layout(p, set_index);
    pthread_mutex_unlock(&layout_mu);
    if (!ready) return VK_NULL_HANDLE;
    VkComputePipelineCreateInfo ci = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
                  .stage = VK_SHADER_STAGE_COMPUTE_BIT, .module = module, .pName = p->cshader->entry},
        .layout = p->dirty_layout,
    };
    VkPipeline result = VK_NULL_HANDLE;
    const uint64_t dvb_t0 = now_ns();   // 驱动编译：前台 / 后台分别计（g_dvb）
    const VkResult dvb_r = plc_create_aux_compute(&ci, &result);
    dvb_note(now_ns() - dvb_t0);
    if (dvb_r != VK_SUCCESS) {
        if (result) vkDestroyPipeline(g.d, result, NULL);
        return VK_NULL_HANDLE;
    }
    return result;
}

#ifdef S2A_GPU_LAND_TEST
static void (*dirty_test_prepare_gate)(int);
void nvn_gpu_vk_test_dirty_prepare_gate(void (*gate)(int)) { dirty_test_prepare_gate = gate; }
static int dirty_test_builds;   // 宿主单测：脏页记录变体真建了几次
int nvn_gpu_vk_test_dirty_builds(void) { return __atomic_load_n(&dirty_test_builds, __ATOMIC_ACQUIRE); }
void nvn_gpu_vk_test_dirty_state(nvn_gpu_pipe p, int st) { __atomic_store_n(&p->dirty_state, st, __ATOMIC_RELEASE); }   // 模拟「后台在建」
#endif
// 脏页记录变体只建一次、谁先认领谁建（dirty_state 0 → 1 → 2）。返回 1 = 本线程建完；0 = 别人认领过（在建或已建完）。
//   布局 / 组布局 / 管线（dirty_make_pipeline 懒建 p->dirty_layout、p->dirty_dsl）全写完才 release 发布 2，读侧 acquire。
static int dirty_claim_build(struct nvn_gpu_pipe_s *p) {
    int expect = 0;
    if (!__atomic_compare_exchange_n(&p->dirty_state, &expect, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return 0;
#ifdef S2A_GPU_LAND_TEST
    __atomic_add_fetch(&dirty_test_builds, 1, __ATOMIC_RELEASE);
#endif
    p->dirty_pipeline = dirty_make_pipeline(p, p->cshader->dirty_module, p->cshader->dirty_set_index);
    atomic_fetch_add_explicit(&g_dvb_results[p->dirty_pipeline ? DVB_OK : DVB_FAIL], 1, memory_order_relaxed);
    __atomic_store_n(&p->dirty_state, 2, __ATOMIC_RELEASE);
    return 1;
}

// 后台备脏页变体（12-17 vivo trMx6p：提交线程驱动编译样本 89.8% 在 dirty_make_pipeline——基础计算管线已由首遇推演挪到后台，
//   变体还在第一次可测写出的派发时当场在提交线程上编，同一份着色器在驱动里第二遍从头编）。推演的后台线程建完基础管线
//   （pk_cs_done / nvk_pipe_warm_build）后调这里，在同一条后台线程上把变体也建好。只给有可测写出的着色器（dirty_module 非空）建；
//   计算管线只在会话收尾销毁（g.pipes），调用方持的指针整局有效。弱链接[replay]：rp_peek.inc 调用
void nvn_gpu_cpipe_prepare_dirty(nvn_gpu_pipe p) {
    // 持久化预热与推演都可能在收尾时到达。准入前不能读管线，发布变体后才能归还计数。
    if (!p || !pipe_call_enter(NULL)) return;
    if (!p->is_gfx && p->cshader) {
        atomic_fetch_add_explicit(&g_dvb_results[DVB_BASE], 1, memory_order_relaxed);
#ifdef S2A_GPU_LAND_TEST
        if (dirty_test_prepare_gate) {
            pthread_mutex_lock(&g_mu);
            const int active = g.pipe_calls_active;
            pthread_mutex_unlock(&g_mu);
            dirty_test_prepare_gate(active);
        }
#endif
        if (g.dirty_on && p->cshader->dirty_module) (void)dirty_claim_build(p);
    }
    pipe_call_leave();
}

static VkPipeline dirty_half_variant(struct nvn_gpu_pipe_s *p, const uint32_t *code, size_t words) {
    if (!p->cshader->dirty_covered) return VK_NULL_HANDLE;
    uint8_t covered[DP_MAX_BINDINGS] = {0};
    uint32_t set_index = 0;
    VkShaderModule mod = dirty_shader_module(p->cshader, code, words, covered, &set_index);
    if (!mod) return VK_NULL_HANDLE;
    VkPipeline result = VK_NULL_HANDLE;
    if (!memcmp(covered, p->cshader->dirty_covered, p->cshader->nent))
        result = dirty_make_pipeline(p, mod, set_index);
    vkDestroyShaderModule(g.d, mod, NULL);
    return result;
}

static struct nvn_gpu_dirty_submit dirty_incomplete = {.incomplete = 1};

#ifdef S2A_GPU_LAND_TEST
static uint32_t dirty_max_pages = DP_MAX_PAGES;
void nvn_gpu_vk_test_dirty_max_pages(uint32_t cap) { dirty_max_pages = cap ? cap : DP_MAX_PAGES; }
#else
enum { dirty_max_pages = DP_MAX_PAGES };
#endif

static void dirty_select_writers(struct nvn_gpu_cmd_s *c, struct nvn_gpu_pipe_s *p,
                                 const struct half_store_variant *half, VkPipeline *pipeline) {
    const struct nvn_gpu_shader_s *sh = p->cshader;
    struct dirty_writer writers[64];
    struct {
        uint32_t ent, first, limit, bias, word;
    } config[64];
    uint32_t n = 0, measured = 0, words = sh->nent * DP_BINDING_WORDS;
    for (uint32_t i = 0; i < c->nbinds[NVN_GPU_SH_CS]; i++) {
        const nvn_gpu_binding *b = &c->binds[NVN_GPU_SH_CS][i].b;
        if (b->cls != NVN_GPU_RES_SSBO || b->ent >= sh->nent || !b->u.b.buf || !b->u.b.buf->mapped) continue;
        const nvn_gpu_layout_ent *e = &sh->ents[b->ent];
        if (!dp_candidate(e)) continue;
        bool replaced = false;
        for (uint32_t j = i + 1; j < c->nbinds[NVN_GPU_SH_CS]; j++) {
            const nvn_gpu_binding *next = &c->binds[NVN_GPU_SH_CS][j].b;
            if (next->ent == b->ent && next->elem == b->elem) { replaced = true; break; }
        }
        if (replaced) continue;
        const uint64_t len = b->u.b.len;
        if (!buf_range(b->u.b.buf, b->u.b.off, len)) continue;
        const uint64_t skip = b->u.b.land_skip;
        const uint64_t effective = b->u.b.land_bytes;
        const bool noted = effective && skip <= len && effective <= len - skip;
        const uint64_t lo = b->u.b.off + (noted ? skip : 0);
        const uint64_t hi = noted ? lo + effective : b->u.b.off + len;
        writers[n] = (struct dirty_writer){.src = b->u.b.buf, .lo = lo, .hi = hi};
        config[n].word = 0;
        const uint64_t pages = ((hi - 1) >> DP_PAGE_SHIFT) - (lo >> DP_PAGE_SHIFT) + 1;
        const bool eligible = noted && effective >= DP_MIN_BYTES;
        if (eligible) {
            c->dirty_eligible++;
            if (pages > dirty_max_pages) c->dirty_capped++;
        }
        if (eligible && !(b->u.b.off & 3) && pages <= dirty_max_pages &&
            sh->dirty_covered && sh->dirty_covered[b->ent]) {
            config[n].ent = b->ent;
            config[n].first = (uint32_t)(skip / 4);
            // 若最后一个字仅部分落在描述符内，也要保守标记它与回写界相交的部分。
            config[n].limit = (uint32_t)((skip + effective + 3) / 4);
            config[n].bias = (uint32_t)(lo % DP_PAGE_BYTES) / 4;
            config[n].word = words;
            words += (uint32_t)(pages + 31) / 32;
            measured++;
        }
        n++;
    }
    if (!n) return;
    if (!c->dirty) {
        c->dirty = calloc(1, sizeof *c->dirty);
        if (!c->dirty) c->dirty = &dirty_incomplete;
    }
    struct nvn_gpu_dirty_submit *d = c->dirty;
    if (d->incomplete) return;
    enum { MAX_WRITERS = 8192 };
    if (n > MAX_WRITERS - d->count) { d->incomplete = 1; return; }
    if (d->count + n > d->capacity) {
        uint32_t cap = d->capacity ? d->capacity * 2 : 64;
        while (cap < d->count + n) cap *= 2;
        struct dirty_writer *ptr = realloc(d->writers, cap * sizeof *ptr);
        if (!ptr) { d->incomplete = 1; return; }
        d->writers = ptr;
        d->capacity = cap;
    }
    struct dirty_writer *records = d->writers + d->count;
    memcpy(records, writers, n * sizeof *writers);
    d->count += n;
    if (!measured) return;
    VkPipeline variant = half ? half->dirty_pipeline : VK_NULL_HANDLE;
    if (!half) {
        // 后台建完就用；后台在建不等，本笔不测（下面 !variant 返回：这些写出照整段回写，同变体建不出时的保守路）；
        //   没人建过（推演没推到的）才在本线程建，同原行为
        int st = __atomic_load_n(&p->dirty_state, __ATOMIC_ACQUIRE);
        if (st == 0 && dirty_claim_build(p)) st = 2;
        if (st == 2) variant = p->dirty_pipeline;   // 在建跳过的那些照算进读数的 uncovered（eligible − capped − instrumented）
    }
    if (!variant) return;
    VkDescriptorSet ds = dirty_set_take(c, p->dirty_dsl);
    if (!ds) return;
    uint32_t word;
    uint32_t *data = dirty_arena_alloc(c, words, &word);
    if (!data) return;
    for (uint32_t i = 0; i < n; i++) {
        if (!config[i].word) continue;
        uint32_t *at = data + config[i].ent * DP_BINDING_WORDS;
        at[0] = config[i].first;
        at[1] = config[i].limit;
        at[2] = config[i].bias;
        at[3] = config[i].word;
        records[i].bit_word = word + config[i].word;
    }
    VkDescriptorBufferInfo buffer = {d->slot->buf->buffer, word * 4, words * 4};
    dirty_update_set(ds, &buffer, 1);
    // 游戏的描述符前缀与 push ranges 和原布局完全相同：仅失效 N=p->nset 及以上，保留 [0, N) 兼容用户组。
    assert(sh->dirty_set_index == p->nset);
    vkCmdBindDescriptorSets(c->cb, VK_PIPELINE_BIND_POINT_COMPUTE, p->dirty_layout, p->nset, 1, &ds, 0, NULL);
    const uint32_t keep_mask = p->nset ? ((1u << p->nset) - 1u) : 0u;
    c->bound[1].valid_mask &= keep_mask;
    if (!c->bound[1].valid_mask) memset(&c->bound[1], 0, sizeof c->bound[1]);
    *pipeline = variant;
    c->dirty_instrumented += measured;
}
