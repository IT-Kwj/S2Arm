// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// Exercise the real Vulkan backend with real objects and the validation layer.
// The original fixture supplies its platform hooks and device wrappers.
#define main pool_existing_suite_main
#include "t_backend_vk.c"
#undef main
extern int nvn_gpu_vk_test_pool_live(nvn_gpu_pool_table);
extern int nvn_gpu_vk_test_pool_refs(nvn_gpu_pool_table);
extern void nvn_gpu_vk_test_pool_hook(void (*)(nvn_gpu_pool_table));
extern uint64_t nvn_gpu_vk_test_pool_sets(int which);
uint64_t nvn_vk_dbg_objs(int k, int which);   // 驱动侧对象计数（backend_vulkan_objcount.inc）：k 2 描述符池；which 0 累计真建 1 累计真删   // 整池组读数（只增不清零）：0 要的组数 1 段内备忘命中 2 新建 3 因反馈拷贝在用绕开备忘 4 整池写入的描述符项数 5 回收取到键相同的空闲组 6 取到键不同的 7 回收新建 8 没走回收 9 反馈补丁写入项数
extern void nvn_gpu_vk_test_pool_memo_refresh(void);    // 改了 nvk_pool_memo / nvk_pool_rec 的读值后，让后端下一笔绑定就重读
extern uint64_t nvn_gpu_vk_test_prs(int which);          // 整池组回收读数：0 现存组 1 其中空闲 2 没走回收：碰锁或内存不够 3 写法不同 4 到上限 5 补丁太多 6 现存估算字节 7 其中空闲的 8 淘汰累计 9 每项估多少字节
extern void nvn_gpu_vk_test_prs_limit(uint64_t cap, uint64_t keep);   // 压低 / 还原回收的封顶（字节；cap = 总量封顶，keep = 空闲封顶；cap = 0 还原缺省）
extern void nvn_gpu_vk_test_prs_trim(void);               // 销毁全部空闲的回收组（要设备空闲）
static void release_in_bind(nvn_gpu_pool_table t) { nvn_gpu_pool_release(t); }
// 让真 GPU 停在「已提交、围栏未到」：被测那次提交先扣在主机侧，放行时才真正交给驱动。
// 不用「命令缓冲开头等事件、主机再 vkSetEvent」——命令缓冲在途时主机设它正在等的事件违反
// VUID-vkSetEvent-event-09543（新版校验层报）；1.1 设备又没有时间线信号量可「先等后发」。
// 扣住期间后端看到的就是一个真实未发的围栏（vkGetFenceStatus = VK_NOT_READY），与在途等价。
#define POOL_HOLD_MAX 4
static int pool_test_hold;       // 置 1：下一次提交扣住
static int pool_test_held;       // 已扣住、未放行（等待线程也读，原子访问）
static VkFence pool_test_fence;
static VkQueue pool_hold_queue;
static uint32_t pool_hold_count;
static VkSubmitInfo pool_hold_submits[POOL_HOLD_MAX];
static VkCommandBuffer pool_hold_cbs[POOL_HOLD_MAX][8];
static VkSemaphore pool_hold_waits[POOL_HOLD_MAX][8], pool_hold_signals[POOL_HOLD_MAX][8];
static VkPipelineStageFlags pool_hold_stages[POOL_HOLD_MAX][8];
VKAPI_ATTR VkResult VKAPI_CALL __real_vkBeginCommandBuffer(VkCommandBuffer, const VkCommandBufferBeginInfo *);
VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkBeginCommandBuffer(VkCommandBuffer cb, const VkCommandBufferBeginInfo *bi) {
    return __real_vkBeginCommandBuffer(cb, bi);
}
VKAPI_ATTR VkResult VKAPI_CALL __real_vkQueueSubmit(VkQueue, uint32_t, const VkSubmitInfo *, VkFence);
VKAPI_ATTR VkResult VKAPI_CALL __wrap_vkQueueSubmit(VkQueue q, uint32_t count, const VkSubmitInfo *submits, VkFence fence) {
    if (!pool_test_hold) return __real_vkQueueSubmit(q, count, submits, fence);
    pool_test_hold = 0;
    if (count > POOL_HOLD_MAX) return VK_ERROR_OUT_OF_HOST_MEMORY;
    for (uint32_t i = 0; i < count; i++) {
        const VkSubmitInfo *si = &submits[i];
        if (si->pNext || si->commandBufferCount > 8 || si->waitSemaphoreCount > 8 || si->signalSemaphoreCount > 8)
            return VK_ERROR_OUT_OF_HOST_MEMORY;   // 扣不住的形状：让用例在 commit 处红，不静默放过
        pool_hold_submits[i] = *si;
        memcpy(pool_hold_cbs[i], si->pCommandBuffers, si->commandBufferCount * sizeof(VkCommandBuffer));
        memcpy(pool_hold_waits[i], si->pWaitSemaphores, si->waitSemaphoreCount * sizeof(VkSemaphore));
        memcpy(pool_hold_stages[i], si->pWaitDstStageMask, si->waitSemaphoreCount * sizeof(VkPipelineStageFlags));
        memcpy(pool_hold_signals[i], si->pSignalSemaphores, si->signalSemaphoreCount * sizeof(VkSemaphore));
        pool_hold_submits[i].pCommandBuffers = pool_hold_cbs[i];
        pool_hold_submits[i].pWaitSemaphores = pool_hold_waits[i];
        pool_hold_submits[i].pWaitDstStageMask = pool_hold_stages[i];
        pool_hold_submits[i].pSignalSemaphores = pool_hold_signals[i];
    }
    pool_hold_queue = q; pool_hold_count = count; pool_test_fence = fence;
    __atomic_store_n(&pool_test_held, 1, __ATOMIC_RELEASE);
    return VK_SUCCESS;
}
static int pool_fence_held(VkFence f) {
    return __atomic_load_n(&pool_test_held, __ATOMIC_ACQUIRE) && f == pool_test_fence;
}
static VkResult pool_hold_release(void) {
    if (!__atomic_load_n(&pool_test_held, __ATOMIC_ACQUIRE)) return VK_ERROR_UNKNOWN;
    // 先真正提交、再撤「扣住」：等待线程只在提交返回之后才会进驱动等这个围栏
    VkResult r = __real_vkQueueSubmit(pool_hold_queue, pool_hold_count, pool_hold_submits, pool_test_fence);
    __atomic_store_n(&pool_test_held, 0, __ATOMIC_RELEASE);
    return r;
}

// 整池组回收用例：栅栏到了不等于完成线程把这一段做完（finish_cmd 里才放回回收的整池组）。每段开始前、读总量 / 空闲量前都先等「现存组都已放回」。
static void pool_rec_settle(void) {
    for (int w = 0; w < 2000 && nvn_gpu_vk_test_prs(0) != nvn_gpu_vk_test_prs(1); w++) { struct timespec ts_w = {0, 1000000}; nanosleep(&ts_w, NULL); }
}

// 整池组备忘用例：同一段里连画两笔（两笔的差别见 mode），提交、等完，返回这一段的读数差，并核输出缓冲里的像素（来自第二笔用的那一组描述符）。
//   mode 0：两笔之间只把同样的池快照再绑一遍（回放每笔都这么做）→ 备忘开着时第二笔直接用第一笔写好的组；
//   mode 1：第二笔前把贴图池换成另一张快照（指针不同、第 64 项内容不同）→ 必须新建 + 重写，第二笔读到的是新快照；
//   mode 2：第二笔前把普通绑定（输出缓冲）换成另一块 → 必须新建，两块输出各是各自那一笔的像素。
// d 返回读数差（0..9 见 nvn_gpu_vk_test_pool_sets）。这条管线的整池数组和输出缓冲同在 0 号组（混合组）：不进跨段缓存，缓存读数应全是 0。
static uint64_t g_pool_memo_ticket = 100;
static void pool_memo_seg(nvn_gpu_pipe pipe, int mode, nvn_gpu_buf out, nvn_gpu_buf out_b, nvn_gpu_pool_table t0, nvn_gpu_pool_table t1,
                          nvn_gpu_pool_table smp, uint64_t d[16], const float *want, const float *want_b, const char *what) {
    nvn_gpu_err err = {0}; uint64_t s0[16];
    for (int i = 0; i < 16; i++) s0[i] = nvn_gpu_vk_test_pool_sets(i);
    nvn_gpu_cmd c = begin_cmd(); nvn_gpu_set_pipe(c, pipe);
    nvn_gpu_binding b = {.ent=2, .cls=NVN_GPU_RES_SSBO}; b.u.b.buf = out; b.u.b.len = 7 * 16;
    nvn_gpu_bind(c, NVN_GPU_SH_CS, &b, 1);
    nvn_gpu_rc r = nvn_gpu_pool_bind(c, NVN_GPU_SH_CS, 0, t0, &err);
    CHECK(nvn_gpu_ok(r), "%s: pool image bind: rc=%d %s", what, r.code, err.why);
    r = nvn_gpu_pool_bind(c, NVN_GPU_SH_CS, 1, smp, &err);
    CHECK(nvn_gpu_ok(r), "%s: pool sampler bind: rc=%d %s", what, r.code, err.why);
    nvn_gpu_dispatch(c, pipe, 7, 1, 1, NULL, 0);
    if (mode == 0) {
        r = nvn_gpu_pool_bind(c, NVN_GPU_SH_CS, 0, t0, &err); CHECK(nvn_gpu_ok(r), "%s: rebind image: rc=%d %s", what, r.code, err.why);
        r = nvn_gpu_pool_bind(c, NVN_GPU_SH_CS, 1, smp, &err); CHECK(nvn_gpu_ok(r), "%s: rebind sampler: rc=%d %s", what, r.code, err.why);
    } else if (mode == 1) {
        r = nvn_gpu_pool_bind(c, NVN_GPU_SH_CS, 0, t1, &err); CHECK(nvn_gpu_ok(r), "%s: replace image table: rc=%d %s", what, r.code, err.why);
    } else {
        b.u.b.buf = out_b; nvn_gpu_bind(c, NVN_GPU_SH_CS, &b, 1);
    }
    nvn_gpu_dispatch(c, pipe, 7, 1, 1, NULL, 0);
    const uint64_t ticket = g_pool_memo_ticket++;
    r = nvn_gpu_cmd_commit(c, ticket, on_done, NULL, &err);
    CHECK(nvn_gpu_ok(r), "%s: commit: rc=%d %s", what, r.code, err.why);
    if (nvn_gpu_ok(r)) {
        r = nvn_gpu_fence_wait(ticket, S2A_TEST_FENCE_NS, &err);
        CHECK(nvn_gpu_ok(r), "%s: fence: rc=%d %s", what, r.code, err.why);
        const float *got = (const float *)buf_cpu(out), *got_b = out_b ? (const float *)buf_cpu(out_b) : NULL;
        for (unsigned i = 0; i < 28; i++) {
            CHECK(got[i] >= want[i] - .01f && got[i] <= want[i] + .01f, "%s output[%u]: expected %.2f got %.2f", what, i, want[i], got[i]);
            if (mode == 2 && got_b) CHECK(got_b[i] >= want_b[i] - .01f && got_b[i] <= want_b[i] + .01f, "%s second output[%u]: expected %.2f got %.2f", what, i, want_b[i], got_b[i]);
        }
    }
    for (int i = 0; i < 16; i++) d[i] = nvn_gpu_vk_test_pool_sets(i) - s0[i];
}

// 回收封顶 / 淘汰用例：同一段里连画 n 笔，第 k 笔用各自的输出缓冲 outs[k]、贴图池快照 imgs[k]、采样器池快照 smps[k]（输出缓冲两两不同，段内备忘不会命中），
// 所以段里同时在用 n 个整池组、段完成时一起放回。提交、等完，d 返回读数差（0..15 见 nvn_gpu_vk_test_pool_sets），不核像素（像素另有用例核）。
// 表的长度要和 pipe 布局里的项数一致（count + 1 = 布局项数）。
static void pool_rec_multi(nvn_gpu_pipe pipe, unsigned n, nvn_gpu_buf *outs, nvn_gpu_pool_table *imgs, nvn_gpu_pool_table *smps, uint64_t d[16], const char *what) {
    nvn_gpu_err err = {0}; uint64_t s0[16];
    for (int i = 0; i < 16; i++) s0[i] = nvn_gpu_vk_test_pool_sets(i);
    nvn_gpu_cmd c = begin_cmd(); nvn_gpu_set_pipe(c, pipe);
    for (unsigned k = 0; k < n; k++) {
        nvn_gpu_binding b = {.ent=2, .cls=NVN_GPU_RES_SSBO}; b.u.b.buf = outs[k]; b.u.b.len = 7 * 16;
        nvn_gpu_bind(c, NVN_GPU_SH_CS, &b, 1);
        nvn_gpu_rc r = nvn_gpu_pool_bind(c, NVN_GPU_SH_CS, 0, imgs[k], &err);
        CHECK(nvn_gpu_ok(r), "%s: pool image bind #%u: rc=%d %s", what, k, r.code, err.why);
        r = nvn_gpu_pool_bind(c, NVN_GPU_SH_CS, 1, smps[k], &err);
        CHECK(nvn_gpu_ok(r), "%s: pool sampler bind #%u: rc=%d %s", what, k, r.code, err.why);
        nvn_gpu_dispatch(c, pipe, 7, 1, 1, NULL, 0);
    }
    const uint64_t ticket = g_pool_memo_ticket++;
    nvn_gpu_rc r = nvn_gpu_cmd_commit(c, ticket, on_done, NULL, &err);
    CHECK(nvn_gpu_ok(r), "%s: commit: rc=%d %s", what, r.code, err.why);
    if (nvn_gpu_ok(r)) { r = nvn_gpu_fence_wait(ticket, S2A_TEST_FENCE_NS, &err); CHECK(nvn_gpu_ok(r), "%s: fence: rc=%d %s", what, r.code, err.why); }
    for (int i = 0; i < 16; i++) d[i] = nvn_gpu_vk_test_pool_sets(i) - s0[i];
}


int main(int argc, char **argv) {
    if (argc < 2 || argc > 3) return 2;
    char why[256] = {0}; nvn_gpu_err err = {0}; nvn_gpu_pool_table retired_old = NULL;
    if (s2a_vk_device_create(&g_dev, why, sizeof why)) {
        fprintf(stderr, "pool test device unavailable: %s\n", why); return 2;
    }
    printf("device: %s\n", g_dev.properties.deviceName);
    if (!g_dev.descriptor_indexing_enabled ||
        g_dev.properties.limits.maxPerStageDescriptorSampledImages < 66 ||
        g_dev.properties.limits.maxPerStageDescriptorSamplers < 66 ||
        g_dev.properties.limits.maxDescriptorSetSampledImages < 66 ||
        g_dev.properties.limits.maxDescriptorSetSamplers < 66) {
        fprintf(stderr, "pool test requires actual descriptor indexing and 66 descriptors per kind\n");
        s2a_vk_device_destroy(&g_dev, 0); return 2;
    }
    // S2A_TEST_POOL_MAXSETS=<n>：假报 maxBoundDescriptorSets（只往小改）。= 5 时整池组不独立、整池数组和输出缓冲同在组 0（老布局，
    //   上限 < 6 的真设备走这条）：备忘「换普通绑定不得命中」只在这个布局下有意义，pool_table.sh 在这一档另跑一遍
    if (getenv("S2A_TEST_POOL_MAXSETS")) {
        const uint32_t want_max = (uint32_t)strtoul(getenv("S2A_TEST_POOL_MAXSETS"), NULL, 10);
        if (want_max && want_max < g_dev.properties.limits.maxBoundDescriptorSets) g_dev.properties.limits.maxBoundDescriptorSets = want_max;
        printf("pool test maxBoundDescriptorSets=%u\n", g_dev.properties.limits.maxBoundDescriptorSets);
    }
    memset(&g_desc, 0, sizeof g_desc); g_desc.host_device = &g_dev;
    if (!open_backend()) { s2a_vk_device_destroy(&g_dev, 0); return 2; }
    nvn_gpu_tex tex = make_tex(2, 1, NVN_FORMAT_RGBA8, NVN_GPU_TEX_SAMPLED | NVN_GPU_TEX_CPU_UPLOAD);
    nvn_gpu_tex blue = make_tex(1, 1, NVN_FORMAT_RGBA8, NVN_GPU_TEX_SAMPLED | NVN_GPU_TEX_CPU_UPLOAD);
    nvn_gpu_tex dummy = make_tex(1, 1, NVN_FORMAT_RGBA8, NVN_GPU_TEX_SAMPLED | NVN_GPU_TEX_CPU_UPLOAD);
    nvn_gpu_tex wrong = make_tex_target(1, 1, 2, NVN_TEXTURE_TARGET_3D, NVN_FORMAT_RGBA8, NVN_GPU_TEX_SAMPLED);
    nvn_gpu_tex integer = make_tex(1, 1, NVN_FORMAT_RGBA8UI, NVN_GPU_TEX_SAMPLED);
    nvn_gpu_view view = tex ? make_view(tex) : NULL, bv = blue ? make_view(blue) : NULL;
    nvn_gpu_view dv = dummy ? make_view(dummy) : NULL, wv = wrong ? make_view(wrong) : NULL;
    nvn_gpu_view iv = integer ? make_view(integer) : NULL;
    samp_par sp = {0}; sp.ws = sp.wt = sp.wr = NVN_WRAP_MODE_CLAMP_TO_EDGE;
    nvn_gpu_samp samp = NULL, linear = NULL;
    nvn_gpu_rc r = nvn_gpu_samp_create(&sp, &samp, &err);
    sp.minf = NVN_MIN_FILTER_LINEAR; sp.magf = NVN_MAG_FILTER_LINEAR;
    nvn_gpu_rc r2 = nvn_gpu_samp_create(&sp, &linear, &err);
    if (!view || !bv || !dv || !wv || !iv || !nvn_gpu_ok(r) || !nvn_gpu_ok(r2) || !samp || !linear) { fprintf(stderr, "pool fixture resource creation failed\n"); g_fail++; goto done; }
    nvn_gpu_pool_item items[65] = {{0}};
    nvn_gpu_pool_table table = NULL;
    nvn_gpu_pool_desc desc = {.kind = NVN_GPU_POOL_IMAGE, .count = 65, .items = items};
    desc.dummy.view = dv;
    items[0].state = NVN_GPU_POOL_READY; items[0].resource.view = view;
    items[3].state = NVN_GPU_POOL_READY; items[3].resource.view = wv;
    items[4].state = NVN_GPU_POOL_READY; items[4].resource.view = iv;
    items[64].state = NVN_GPU_POOL_READY; items[64].resource.view = bv;
    r = nvn_gpu_pool_create(&desc, &table, &err);
    CHECK(nvn_gpu_ok(r) && table, "pool image 65: expected snapshot, got rc=%d why=%s", r.code, err.why);
    nvn_gpu_pool_table image_table = table;
    memset(items, 0, sizeof items); items[0].state = NVN_GPU_POOL_READY; items[0].resource.samp = samp; items[64].state = NVN_GPU_POOL_READY; items[64].resource.samp = linear;
    desc.kind = NVN_GPU_POOL_SAMPLER; desc.dummy.samp = samp; table = NULL;
    r = nvn_gpu_pool_create(&desc, &table, &err);
    CHECK(nvn_gpu_ok(r) && table, "pool sampler 65: expected snapshot, got rc=%d why=%s", r.code, err.why);
    nvn_gpu_pool_table sampler_table = table;
    if (image_table && sampler_table) {
        CHECK(nvn_gpu_view_texture(view) == tex && nvn_gpu_view_texture(wv) == wrong,
              "view texture: report the underlying image");
        CHECK(nvn_gpu_pool_has_texture(image_table, tex) && nvn_gpu_pool_has_texture(image_table, blue),
              "pool membership: include live images at both ends of the table");
        CHECK(nvn_gpu_pool_has_texture(image_table, dummy) && !nvn_gpu_pool_has_texture(image_table, wrong) &&
              !nvn_gpu_pool_has_texture(image_table, integer),
              "pool membership: find the dummy in place of incompatible dimension and numeric class");
        CHECK(!nvn_gpu_pool_has_texture(sampler_table, tex), "pool membership: sampler tables contain no images");
        // Seven independently calculated reads: distinct IDs, nearest vs linear,
        // empty slot, wrong image dimension, and out-of-range sentinel.
        nvn_gpu_layout_ent ents[3] = {0};
        ents[0] = (nvn_gpu_layout_ent){.set=0, .cls=NVN_GPU_RES_TEX, .access=NVN_GPU_ACC_R, .binding=0, .count=66, .stages=1u<<NVN_GPU_SH_CS};
        ents[1] = (nvn_gpu_layout_ent){.set=0, .cls=NVN_GPU_RES_SAMP, .access=NVN_GPU_ACC_R, .binding=1, .count=66, .stages=1u<<NVN_GPU_SH_CS};
        ents[2] = (nvn_gpu_layout_ent){.set=0, .cls=NVN_GPU_RES_SSBO, .access=NVN_GPU_ACC_W, .binding=2, .count=1, .stages=1u<<NVN_GPU_SH_CS};
        ents[0].src_kind = NVN_RB_TEXP; ents[1].src_kind = NVN_RB_SAMPP;
        nvn_gpu_layout layout = {.ent=ents, .nent=3}; nvn_gpu_shader sh = NULL;
        nvn_gpu_layout_ent small[3]; memcpy(small, ents, sizeof small); small[0].count = small[1].count = 64;
        nvn_gpu_layout small_layout = {.ent=small, .nent=3};
        nvn_gpu_shader small_sh = load_one_shader(argv[1], "pool_table_small.comp", NVN_GPU_SH_CS, &small_layout);
        if (small_sh) {
            uint32_t saved = g_dev.properties.limits.maxPerStageResources;
            g_dev.properties.limits.maxPerStageResources = 64;
            nvn_gpu_stage_desc small_cs = {0}; small_cs.sh = small_sh; nvn_gpu_pipe small_pipe = NULL;
            memset(&err, 0, sizeof err);
            nvn_gpu_rc small_rc = nvn_gpu_cpipe_get(&small_cs, NVN_GPU_PIPE_SYNC, &small_pipe, &err);
            CHECK(small_rc.code == NVN_GPU_E_UNSUPPORTED && !small_pipe && strstr(err.why, "maxPerStageResources"),
                  "small pool pipeline aggregate 64 images + 1 SSBO must reject: rc=%d %s", small_rc.code, err.why);
            g_dev.properties.limits.maxPerStageResources = saved;
            nvn_gpu_shader_release(small_sh);
        }
        // 在同一着色器的首条管线入缓存前，验证 66 张图和 1 个 SSBO 超出上限。
        nvn_gpu_shader over_sh = load_one_shader(argv[1], "pool_table.comp", NVN_GPU_SH_CS, &layout);
        if (over_sh) {
            uint32_t saved = g_dev.properties.limits.maxPerStageResources;
            g_dev.properties.limits.maxPerStageResources = 66;
            nvn_gpu_stage_desc over_cs = {.sh = over_sh};
            nvn_gpu_pipe over_pipe = NULL;
            memset(&err, 0, sizeof err);
            const unsigned before = __atomic_load_n(&g_plc_rec.cp, __ATOMIC_RELAXED);
            nvn_gpu_rc over_rc = nvn_gpu_cpipe_get(&over_cs, NVN_GPU_PIPE_SYNC, &over_pipe, &err);
            const unsigned creates = __atomic_load_n(&g_plc_rec.cp, __ATOMIC_RELAXED) - before;
            g_dev.properties.limits.maxPerStageResources = saved;
            CHECK(over_rc.code == NVN_GPU_E_UNSUPPORTED && !over_pipe && creates == 0 && strstr(err.why, "maxPerStageResources"),
                  "pipeline aggregate resources must reject before Vulkan pipeline creation: rc=%d creates=%u %s",
                  over_rc.code, creates, err.why);
            printf("pool pipeline preflight: maxPerStageResources=66 resources=67 rc=%d creates=%u\n", over_rc.code, creates);
            nvn_gpu_shader_release(over_sh);
        }
        nvn_gpu_pipe pipe = mk_cpipe(argv[1], "pool_table.comp", &layout, &sh);
        if (pipe && argc == 3 && !strcmp(argv[2], "race")) {
            nvn_gpu_pool_item race_items[65] = {{0}};
            nvn_gpu_pool_desc race_desc = {.kind=NVN_GPU_POOL_IMAGE, .count=65, .items=race_items}; race_desc.dummy.view = dv;
            nvn_gpu_pool_table race_table = NULL;
            r = nvn_gpu_pool_create(&race_desc, &race_table, &err);
            CHECK(nvn_gpu_ok(r) && race_table, "race fixture table create");
            if (race_table) {
                nvn_gpu_cmd race_cmd = begin_cmd(); nvn_gpu_set_pipe(race_cmd, pipe);
                nvn_gpu_vk_test_pool_hook(release_in_bind);
                r = nvn_gpu_pool_bind(race_cmd, NVN_GPU_SH_CS, 0, race_table, &err);
                CHECK(r.code == NVN_GPU_E_ARG, "release wins bind race: rc=%d %s", r.code, err.why);
                nvn_gpu_cmd_abort(race_cmd);
            }
        }
        if (pipe) {
            uint32_t saved = g_dev.properties.limits.maxPerStageResources;
            g_dev.properties.limits.maxPerStageResources = 66;
            nvn_gpu_cmd probe = begin_cmd(); nvn_gpu_set_pipe(probe, pipe);
            memset(&err, 0, sizeof err);
            nvn_gpu_rc limit_rc = nvn_gpu_pool_bind(probe, NVN_GPU_SH_CS, 0, image_table, &err);
            CHECK(limit_rc.code == NVN_GPU_E_UNSUPPORTED && strstr(err.why, "maxPerStageResources"),
                  "aggregate stage resources 66 images + 1 SSBO exceed 66: rc=%d %s", limit_rc.code, err.why);
            nvn_gpu_cmd_abort(probe); g_dev.properties.limits.maxPerStageResources = saved;
        }
        uint32_t output_initial[28]; for (unsigned i = 0; i < 28; i++) output_initial[i] = 0x7fc00000u;
        nvn_gpu_buf output = make_buf(sizeof output_initial, NVN_GPU_MEM_SHARED, output_initial);
        nvn_gpu_buf output2 = make_buf(sizeof output_initial, NVN_GPU_MEM_SHARED, output_initial);
        nvn_gpu_pool_item replacement[65] = {{0}};
        replacement[0].state = NVN_GPU_POOL_READY; replacement[0].resource.view = view;
        replacement[3].state = NVN_GPU_POOL_READY; replacement[3].resource.view = wv;
        replacement[4].state = NVN_GPU_POOL_READY; replacement[4].resource.view = iv;
        replacement[64].state = NVN_GPU_POOL_READY; replacement[64].resource.view = view;
        nvn_gpu_pool_desc rd = {.kind=NVN_GPU_POOL_IMAGE, .count=65, .items=replacement}; rd.dummy.view = dv;
        nvn_gpu_pool_table newer = NULL; r = nvn_gpu_pool_create(&rd, &newer, &err);
        CHECK(nvn_gpu_ok(r) && newer, "replacement pool create: %d %s", r.code, err.why);
        if (pipe && output && output2 && newer) {
            pool_test_fence = VK_NULL_HANDLE; g_fence_held = pool_fence_held;
            nvn_gpu_cmd c = begin_cmd();
            const uint8_t zero[4] = {0}, gradient[8] = {255,0,0,255, 0,255,0,255}, blue_px[4] = {0,0,255,255};
            nvn_gpu_tex_upload(c, dummy, 0, 0, NULL, zero, 4, 4);
            nvn_gpu_tex_upload(c, tex, 0, 0, NULL, gradient, 8, 8);
            nvn_gpu_tex_upload(c, blue, 0, 0, NULL, blue_px, 4, 4);
            nvn_gpu_set_pipe(c, pipe);
            nvn_gpu_binding b = {.ent=2, .cls=NVN_GPU_RES_SSBO}; b.u.b.buf=output; b.u.b.len=7*16;
            nvn_gpu_bind(c, NVN_GPU_SH_CS, &b, 1);
            r = nvn_gpu_pool_bind(c, NVN_GPU_SH_CS, 0, image_table, &err);
            CHECK(nvn_gpu_ok(r), "pool image bind: rc=%d %s", r.code, err.why);
            r = nvn_gpu_pool_bind(c, NVN_GPU_SH_CS, 1, sampler_table, &err);
            CHECK(nvn_gpu_ok(r), "pool sampler bind: rc=%d %s", r.code, err.why);
            int held = nvn_gpu_vk_test_pool_refs(image_table);
            CHECK(held > 0, "pool command must hold snapshot reference");
            if (!held) { nvn_gpu_cmd_abort(c); goto gpu_done; }
            nvn_gpu_dispatch(c, pipe, 7, 1, 1, NULL, 0);
            nvn_gpu_pool_table old = image_table; retired_old = old;
            nvn_gpu_pool_release(image_table); image_table = NULL;
            nvn_gpu_view_release(bv); bv = NULL; // only the old snapshot owns this image view now
            r = nvn_gpu_pool_bind(c, NVN_GPU_SH_CS, 0, newer, &err);
            CHECK(nvn_gpu_ok(r), "replacement pool bind: rc=%d %s", r.code, err.why);
            b.u.b.buf = output2; nvn_gpu_bind(c, NVN_GPU_SH_CS, &b, 1);
            nvn_gpu_dispatch(c, pipe, 7, 1, 1, NULL, 0);
            nvn_gpu_pool_release(newer); newer = NULL;
            nvn_gpu_pool_release(sampler_table); sampler_table = NULL;
            pool_test_hold = 1;
            r = nvn_gpu_cmd_commit(c, 1, on_done, NULL, &err);
            // 异步提交下 vkQueueSubmit 在录制线程上做：等扣住标志出现（同步路径首轮即在）
            for (int w = 0; w < 2000 && !__atomic_load_n(&pool_test_held, __ATOMIC_ACQUIRE); w++) {
                struct timespec ts_w = {0, 1000000L};
                nanosleep(&ts_w, NULL);
            }
            CHECK(__atomic_load_n(&pool_test_held, __ATOMIC_ACQUIRE), "pool dispatch submit was not held");
            CHECK(pool_test_fence && vkGetFenceStatus(g_dev.device, pool_test_fence) == VK_NOT_READY,
                  "real GPU fence must be unsignaled while the submit is held");
            CHECK(nvn_gpu_fence_done() < 1 && nvn_gpu_vk_test_pool_live(old), "released old table must survive before real fence completes");
            if (pool_test_held) { VkResult hr = pool_hold_release(); CHECK(hr == VK_SUCCESS, "release held submit: %d", hr); }
            CHECK(nvn_gpu_ok(r), "pool dispatch commit: rc=%d %s", r.code, err.why);
            if (nvn_gpu_ok(r)) {
                r = nvn_gpu_fence_wait(1, S2A_TEST_FENCE_NS, &err);
                CHECK(nvn_gpu_ok(r), "pool dispatch fence: rc=%d %s", r.code, err.why);
                const float expected[28] = {0,1,0,1, .5f,.5f,0,1, 0,0,1,1, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0};
                const float *got = (const float *)buf_cpu(output);
                for (unsigned i = 0; i < 28; i++)
                    CHECK(got[i] >= expected[i] - .01f && got[i] <= expected[i] + .01f,
                          "pool dispatch output[%u]: expected %.2f got %.2f", i, expected[i], got[i]);
                const float expected2[28] = {0,1,0,1, .5f,.5f,0,1, 0,1,0,1, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0};
                got = (const float *)buf_cpu(output2);
                for (unsigned i = 0; i < 28; i++)
                    CHECK(got[i] >= expected2[i] - .01f && got[i] <= expected2[i] + .01f,
                          "replacement output[%u]: expected %.2f got %.2f", i, expected2[i], got[i]);
            }
            {   // 整池组改号（nvn_vk_pool_set.h）真的发生了：上面两次派发的读数是在整池数组挪到组 4 之后读出来的，不是老布局
                uint64_t nvn_vk_dbg_pset(int);
                const uint32_t max_sets = g_dev.properties.limits.maxBoundDescriptorSets;
                CHECK(max_sets < 6 || nvn_vk_dbg_pset(0) > 0, "整池组改号：期望 maxBoundDescriptorSets=%u ≥ 6 时改号 > 0 → 改号 %llu、不认 %llu",
                      max_sets, (unsigned long long)nvn_vk_dbg_pset(0), (unsigned long long)nvn_vk_dbg_pset(1));
                printf("pool set remap: maxBoundDescriptorSets=%u remapped=%llu skipped=%llu\n", max_sets,
                       (unsigned long long)nvn_vk_dbg_pset(0), (unsigned long long)nvn_vk_dbg_pset(1));
            }
gpu_done:
            pool_test_hold = 0;
            if (pool_test_held) (void)pool_hold_release();   // 中途失败也要把扣住的提交交出去，围栏才会到
            g_fence_held = NULL;
        }
        // ---- 整池数组组备忘（nvk_pool_memo）：同一段里「布局 + 普通绑定 + 池快照」都相同的整池组只建一次、只写一次整张表 ----
        // 修前每一笔绘制 / 派发都新建一个只装它的描述符池、分一组、把整张表重写一遍；修后键相同的第二笔直接用第一笔写好的组。
        // 键里有池快照的指针和普通绑定：换了快照或换了输出缓冲，必须重新建 + 重写（读到的是各自的内容）。
        if (pipe && tex && blue && view && dv && samp && linear) {
            g_pool_rec_flag = 0; nvn_gpu_vk_test_pool_memo_refresh();   // 备忘 / 缓存用例按「回收关着」的口径写（新建数、整池写入项数）；回收另有下面一块用例
            uint64_t nvn_vk_dbg_pset(int);
            const int pset_on = nvn_vk_dbg_pset(3) != 0;   // 整池组独立开着：整池组里没有输出缓冲（大管线 132 项、小管线 128 项，不是 133 / 129）
            nvn_gpu_view bluev = make_view(blue);
            nvn_gpu_pool_item mi[65] = {{0}}, ms[65] = {{0}};
            nvn_gpu_pool_desc mid = {.kind=NVN_GPU_POOL_IMAGE, .count=65, .items=mi}, msd = {.kind=NVN_GPU_POOL_SAMPLER, .count=65, .items=ms};
            mid.dummy.view = dv; msd.dummy.samp = samp;
            mi[0].state = NVN_GPU_POOL_READY; mi[0].resource.view = view;
            mi[64].state = NVN_GPU_POOL_READY; mi[64].resource.view = bluev;
            ms[0].state = NVN_GPU_POOL_READY; ms[0].resource.samp = samp;
            ms[64].state = NVN_GPU_POOL_READY; ms[64].resource.samp = linear;
            nvn_gpu_pool_table tx = NULL, ty = NULL, ts = NULL;   // X：第 64 项是蓝；Y：第 64 项是渐变图（和 X 只差这一项）；ts：采样器表
            r = nvn_gpu_pool_create(&mid, &tx, &err); CHECK(nvn_gpu_ok(r) && tx, "pool memo table X create: rc=%d %s", r.code, err.why);
            mi[64].resource.view = view;
            r = nvn_gpu_pool_create(&mid, &ty, &err); CHECK(nvn_gpu_ok(r) && ty, "pool memo table Y create: rc=%d %s", r.code, err.why);
            r = nvn_gpu_pool_create(&msd, &ts, &err); CHECK(nvn_gpu_ok(r) && ts, "pool memo sampler table create: rc=%d %s", r.code, err.why);
            if (bluev) nvn_gpu_view_release(bluev);   // 表 X 自己持有一份
            nvn_gpu_buf mo[6]; for (int i = 0; i < 6; i++) mo[i] = make_buf(sizeof output_initial, NVN_GPU_MEM_SHARED, output_initial);   // 每段各用各的输出缓冲，前一段的像素不会遮住后一段的错
            const float want_x[28] = {0,1,0,1, .5f,.5f,0,1, 0,0,1,1, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0};
            const float want_y[28] = {0,1,0,1, .5f,.5f,0,1, 0,1,0,1, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0};
            uint64_t d[16];
            if (tx && ty && ts && mo[0] && mo[1] && mo[2] && mo[3] && mo[4] && mo[5]) {
                // 回收关着（上面把 nvk_pool_rec 读成 0）：整池组只走段内备忘 + 老路径，回收读数必须全是 0。
#define POOL_MEMO_EXPECT(what, e0, e1, e2, e4) \
                CHECK(d[0] == (e0) && d[1] == (e1) && d[2] == (e2) && d[4] == (e4) && d[5] == 0 && d[6] == 0 && d[7] == 0 && d[8] == 0, \
                      what ": need/hit/made/elems expected %d/%d/%d/%d (rec off: no recycled sets), got %llu/%llu/%llu/%llu (rec %llu/%llu/%llu/%llu)", (e0), (e1), (e2), (e4), \
                      (unsigned long long)d[0], (unsigned long long)d[1], (unsigned long long)d[2], (unsigned long long)d[4], \
                      (unsigned long long)d[5], (unsigned long long)d[6], (unsigned long long)d[7], (unsigned long long)d[8])
                // 两笔之间只重绑同样的池快照：要 2 组、命中 1 组、新建 1 组，整池只写一次（66 张贴图 + 66 个采样器 = 132 项）
                pool_memo_seg(pipe, 0, mo[0], NULL, tx, NULL, ts, d, want_x, NULL, "pool memo same key");
                POOL_MEMO_EXPECT("pool memo same key", 2, 1, 1, 132);
                // 第二笔换了贴图池快照（只有第 64 项不同）：不得命中，必须读到新快照里的内容（输出第 2 个像素的蓝变绿）
                pool_memo_seg(pipe, 1, mo[1], NULL, tx, ty, ts, d, want_y, NULL, "pool memo table change");
                POOL_MEMO_EXPECT("pool memo table change", 2, 0, 2, 264);
                // 第二笔换了普通绑定（输出缓冲）：整池数组和输出缓冲同组时（老布局）不得命中 → 2 组；
                //   整池组独立（nvn_vk_pool_set.h，这台设备上限够就开）：输出缓冲不在整池组里，换它不碰整池组 → 只要 1 组，两块输出都对
                pool_memo_seg(pipe, 2, mo[2], mo[3], tx, NULL, ts, d, want_x, want_x, "pool memo binding change");
                if (pset_on) POOL_MEMO_EXPECT("pool memo binding change", 1, 0, 1, 132);
                else POOL_MEMO_EXPECT("pool memo binding change", 2, 0, 2, 264);
                // 开关 nvk_pool_memo=0：回到每笔都新建 + 整池重写；再开回来恢复命中
                g_pool_memo_flag = 0; nvn_gpu_vk_test_pool_memo_refresh();
                pool_memo_seg(pipe, 0, mo[4], NULL, tx, NULL, ts, d, want_x, NULL, "pool memo off");
                POOL_MEMO_EXPECT("pool memo off", 2, 0, 2, 264);
                g_pool_memo_flag = -1; nvn_gpu_vk_test_pool_memo_refresh();
                pool_memo_seg(pipe, 0, mo[5], NULL, tx, NULL, ts, d, want_x, NULL, "pool memo back on");
                POOL_MEMO_EXPECT("pool memo back on", 2, 1, 1, 132);
#undef POOL_MEMO_EXPECT
            }
            g_pool_memo_flag = -1; nvn_gpu_vk_test_pool_memo_refresh();
            // ---- 整池组回收（nvk_pool_rec）：整池组用完不销毁，按布局放回空闲串；下一笔要同样的池快照时取回来，整张表不用重写 ----
            // 修前（回收关）每一笔脏的整池组都向驱动新建单组专用池、整表重写、段完成销毁；修后键（布局 + 各池绑定的快照序号）相同的组直接取回（整池免写），
            // 键不同的拿最老的空闲组整表重写（省建池）；总量到上限、回收关闭时退回老路径。
            // 读数下标（nvn_gpu_vk_test_pool_sets）：0 要的组 1 段内备忘命中 2 老路径新建 4 整池写入项数 5 取到键相同 6 取到键不同 7 回收新建 8 没走回收。
            enum { RO_N = 44 };
            nvn_gpu_buf ro[RO_N]; int ro_ok = 1; for (int i = 0; i < RO_N; i++) { ro[i] = make_buf(sizeof output_initial, NVN_GPU_MEM_SHARED, output_initial); if (!ro[i]) ro_ok = 0; }   // 每段各用各的输出缓冲
            if (tx && ty && ts && ro_ok) {
                nvn_gpu_pool_table rs2 = NULL;   // 采样器表 2：和 ts 只差第 64 项（线性 → 最近邻）
                ms[64].resource.samp = samp;
                r = nvn_gpu_pool_create(&msd, &rs2, &err); CHECK(nvn_gpu_ok(r) && rs2, "pool rec sampler table 2 create: rc=%d %s", r.code, err.why);
                const float want_z[28] = {0,1,0,1, 0,1,0,1, 0,0,1,1, 0,0,0,0, 0,0,0,0, 0,0,0,0, 0,0,0,0};   // 第 64 号采样器是最近邻：第 2 个像素不再是线性混合
#define POOL_REC_EXPECT(what, need, hitm, olds, elems, rh, rm, rn, rf) \
                CHECK(d[0] == (need) && d[1] == (hitm) && d[2] == (olds) && d[4] == (elems) && d[5] == (rh) && d[6] == (rm) && d[7] == (rn) && d[8] == (rf), \
                      what ": need/memohit/oldnew/elems/rec-hit/miss/new/fallback expected %d/%d/%d/%d/%d/%d/%d/%d, got %llu/%llu/%llu/%llu/%llu/%llu/%llu/%llu", \
                      (need), (hitm), (olds), (elems), (rh), (rm), (rn), (rf), (unsigned long long)d[0], (unsigned long long)d[1], (unsigned long long)d[2], \
                      (unsigned long long)d[4], (unsigned long long)d[5], (unsigned long long)d[6], (unsigned long long)d[7], (unsigned long long)d[8])
                if (rs2) {
                    g_pool_rec_flag = -1; nvn_gpu_vk_test_pool_memo_refresh(); pool_rec_settle(); nvn_gpu_vk_test_prs_trim();
                    // 缺省封顶：总量 384 MB，空闲封顶与总量相等（空闲不另设「一半」：一帧用到的整池组在各段完成时一起放回空闲串，空闲封顶只有总量一半就可能比一帧的用量还小）。
                    // 会话开始时按 nvk_pool_rec_mb（缺省 384）定；这里在任何压低封顶的用例之前读。
                    CHECK(nvn_gpu_vk_test_prs(10) == ((uint64_t)384 << 20) && nvn_gpu_vk_test_prs(11) == nvn_gpu_vk_test_prs(10),
                          "pool rec default caps: total/idle caps expected 384 MB/equal, got %llu/%llu", (unsigned long long)nvn_gpu_vk_test_prs(10), (unsigned long long)nvn_gpu_vk_test_prs(11));
                    // 冷：空闲串里没有。第一笔回收新建 + 整表写（66 张贴图 + 66 个采样器 = 132 项），第二笔段内备忘命中。
                    pool_rec_settle(); pool_memo_seg(pipe, 0, ro[0], NULL, tx, NULL, ts, d, want_x, NULL, "pool rec cold");
                    POOL_REC_EXPECT("pool rec cold", 2, 1, 0, 132, 0, 0, 1, 0);
                    pool_rec_settle();
                    CHECK(nvn_gpu_vk_test_prs(0) == 1 && nvn_gpu_vk_test_prs(1) == 1, "pool rec cold: total/idle expected 1/1, got %llu/%llu",
                          (unsigned long long)nvn_gpu_vk_test_prs(0), (unsigned long long)nvn_gpu_vk_test_prs(1));
                    // 热：新的一段、同样的两张表。第一笔取回键相同的空闲组（整池免写），第二笔段内备忘命中；读到的内容还是对的。
                    pool_rec_settle(); pool_memo_seg(pipe, 0, ro[1], NULL, tx, NULL, ts, d, want_x, NULL, "pool rec warm");
                    POOL_REC_EXPECT("pool rec warm", 2, 1, 0, 0, 1, 0, 0, 0);
                    // 第二笔换了贴图池快照（Y，只有第 64 项不同）：第一笔取回 (X, ts)，第二笔键不同、空闲串已空 → 回收新建 + 整表写，读到 Y 的内容。
                    pool_rec_settle(); pool_memo_seg(pipe, 1, ro[2], NULL, tx, ty, ts, d, want_y, NULL, "pool rec table change");
                    POOL_REC_EXPECT("pool rec table change", 2, 0, 0, 132, 1, 0, 1, 0);
                    // 空闲串里现在是 (X, ts)、(Y, ts) 两个组。换采样器池 rs2：没有键相同的，拿最老的 (X, ts) 整表重写，读到最近邻采样（不是残留的线性混合）。
                    pool_rec_settle(); pool_memo_seg(pipe, 0, ro[3], NULL, tx, NULL, rs2, d, want_z, NULL, "pool rec stale sampler");
                    POOL_REC_EXPECT("pool rec stale sampler", 2, 1, 0, 132, 0, 1, 0, 0);
                    // 再要 (X, ts)：它刚被改写成 (X, rs2)，键相同的没有了，拿最老的 (Y, ts) 整表重写，读到 X 的内容（不是 Y 的残留）。
                    pool_rec_settle(); pool_memo_seg(pipe, 0, ro[4], NULL, tx, NULL, ts, d, want_x, NULL, "pool rec stale image");
                    POOL_REC_EXPECT("pool rec stale image", 2, 1, 0, 132, 0, 1, 0, 0);
                    // 估算字节：这条管线的整池组 = 66 张贴图 + 66 个采样器（老布局再加 1 个输出缓冲）= 132（133）个描述符项，每项估 nvn_gpu_vk_test_prs(9) 字节；
                    // 一段里只用一个组、放回空闲串后：现存 = 空闲 = 这一个组的估算字节。
                    pool_rec_settle(); nvn_gpu_vk_test_prs_trim();
                    pool_rec_settle(); pool_memo_seg(pipe, 0, ro[5], NULL, tx, NULL, ts, d, want_x, NULL, "pool rec bytes");
                    pool_rec_settle();
                    const uint64_t per = nvn_gpu_vk_test_prs(9), g1 = (pset_on ? 132 : 133) * per;
                    CHECK(per > 0 && nvn_gpu_vk_test_prs(6) == g1 && nvn_gpu_vk_test_prs(7) == g1, "pool rec bytes: total/idle bytes expected %llu/%llu (%d items x %llu), got %llu/%llu",
                          (unsigned long long)g1, (unsigned long long)g1, pset_on ? 132 : 133, (unsigned long long)per, (unsigned long long)nvn_gpu_vk_test_prs(6), (unsigned long long)nvn_gpu_vk_test_prs(7));
                    // 总量封顶（字节）：清空空闲串、总量封顶和空闲封顶都压到正好一个组。第一笔回收新建（总量到封顶），第二笔换了贴图池快照（Y，段内备忘不命中；
                    //   换快照而不是换输出缓冲：整池组独立时输出缓冲不在整池组里，换它不要新组）：空闲串空、放不下（没有可淘汰的空闲组）→ 退回老路径新建，读到 Y 的内容。
                    pool_rec_settle(); nvn_gpu_vk_test_prs_trim(); nvn_gpu_vk_test_prs_limit(g1, g1);
                    const uint64_t cap0 = nvn_gpu_vk_test_prs(4);
                    pool_rec_settle(); pool_memo_seg(pipe, 1, ro[6], NULL, tx, ty, ts, d, want_y, NULL, "pool rec cap");
                    POOL_REC_EXPECT("pool rec cap", 2, 0, 1, 264, 0, 0, 1, 1);
                    CHECK(nvn_gpu_vk_test_prs(4) == cap0 + 1, "pool rec cap: over-limit counter expected %llu, got %llu", (unsigned long long)(cap0 + 1), (unsigned long long)nvn_gpu_vk_test_prs(4));
                    pool_rec_settle();
                    CHECK(nvn_gpu_vk_test_prs(0) == 1 && nvn_gpu_vk_test_prs(1) == 1, "pool rec cap: total/idle expected 1/1, got %llu/%llu",
                          (unsigned long long)nvn_gpu_vk_test_prs(0), (unsigned long long)nvn_gpu_vk_test_prs(1));
                    // 空闲封顶 0：段完成就销毁，不留空闲组，字节账归零。
                    pool_rec_settle(); nvn_gpu_vk_test_prs_trim(); nvn_gpu_vk_test_prs_limit(64 * g1, 0);
                    pool_rec_settle(); pool_memo_seg(pipe, 0, ro[8], NULL, tx, NULL, ts, d, want_x, NULL, "pool rec keep");
                    pool_rec_settle();
                    CHECK(nvn_gpu_vk_test_prs(0) == 0 && nvn_gpu_vk_test_prs(1) == 0, "pool rec keep: total/idle expected 0/0, got %llu/%llu",
                          (unsigned long long)nvn_gpu_vk_test_prs(0), (unsigned long long)nvn_gpu_vk_test_prs(1));
                    CHECK(nvn_gpu_vk_test_prs(6) == 0 && nvn_gpu_vk_test_prs(7) == 0, "pool rec keep: bytes expected 0/0, got %llu/%llu",
                          (unsigned long long)nvn_gpu_vk_test_prs(6), (unsigned long long)nvn_gpu_vk_test_prs(7));
                    // 放回时淘汰最久没用的：总量封顶 3 组、空闲封顶 2 组。一段里同时用 3 个组：G1 = (tx, ts)、G2 = (ty, ts)、G3 = (tx, rs2)（三个键两两不同），
                    // 段完成按这个次序放回；放 G3 时空闲会到 3 组、超过 2 组的空闲封顶 → 淘汰最久没用的 G1，留下 G2、G3。
                    pool_rec_settle(); nvn_gpu_vk_test_prs_trim(); nvn_gpu_vk_test_prs_limit(3 * g1, 2 * g1);
                    const uint64_t ev0 = nvn_gpu_vk_test_prs(8);
                    {
                        nvn_gpu_buf o3[3] = {ro[9], ro[10], ro[11]}; nvn_gpu_pool_table i3[3] = {tx, ty, tx}, s3[3] = {ts, ts, rs2};
                        pool_rec_settle(); pool_rec_multi(pipe, 3, o3, i3, s3, d, "pool rec lru fill");
                    }
                    POOL_REC_EXPECT("pool rec lru fill", 3, 0, 0, 396, 0, 0, 3, 0);
                    pool_rec_settle();
                    CHECK(nvn_gpu_vk_test_prs(0) == 2 && nvn_gpu_vk_test_prs(1) == 2 && nvn_gpu_vk_test_prs(6) == 2 * g1 && nvn_gpu_vk_test_prs(8) == ev0 + 1,
                          "pool rec lru: total/idle/bytes/evicted expected 2/2/%llu/%llu, got %llu/%llu/%llu/%llu", (unsigned long long)(2 * g1), (unsigned long long)(ev0 + 1),
                          (unsigned long long)nvn_gpu_vk_test_prs(0), (unsigned long long)nvn_gpu_vk_test_prs(1), (unsigned long long)nvn_gpu_vk_test_prs(6), (unsigned long long)nvn_gpu_vk_test_prs(8));
                    // 留下的是最新的两个（G2、G3）：要 (tx, rs2) 取回 G3、要 (ty, ts) 取回 G2，都整池免写；被淘汰的 G1 = (tx, ts) 已经不在：键不同、拿最老的整表重写。
                    pool_rec_settle(); pool_memo_seg(pipe, 0, ro[12], NULL, tx, NULL, rs2, d, want_z, NULL, "pool rec lru keeps newest");
                    POOL_REC_EXPECT("pool rec lru keeps newest", 2, 1, 0, 0, 1, 0, 0, 0);
                    pool_rec_settle(); pool_memo_seg(pipe, 0, ro[13], NULL, ty, NULL, ts, d, want_y, NULL, "pool rec lru keeps second");
                    POOL_REC_EXPECT("pool rec lru keeps second", 2, 1, 0, 0, 1, 0, 0, 0);
                    pool_rec_settle(); pool_memo_seg(pipe, 0, ro[14], NULL, tx, NULL, ts, d, want_x, NULL, "pool rec lru dropped oldest");
                    POOL_REC_EXPECT("pool rec lru dropped oldest", 2, 1, 0, 132, 0, 1, 0, 0);
                    // 稳态：一帧用到 3 个组，总封顶 = 空闲封顶 = 3 个组。第一帧新建 3 个；第二、三帧 3 个键都取回、不新建、不淘汰、整池免写
                    // （真机读数：空闲封顶只有总封顶一半时，每帧淘汰 14–26 个组又新建，取组 + 放回 4–10 毫秒 / 帧）。
                    pool_rec_settle(); nvn_gpu_vk_test_prs_trim(); nvn_gpu_vk_test_prs_limit(3 * g1, 3 * g1);
                    const uint64_t ev3 = nvn_gpu_vk_test_prs(8);
                    for (int fr = 0; fr < 3; fr++) {
                        nvn_gpu_buf o3s[3] = {ro[24 + 3 * fr], ro[25 + 3 * fr], ro[26 + 3 * fr]}; nvn_gpu_pool_table i3s[3] = {tx, ty, tx}, s3s[3] = {ts, ts, rs2};
                        pool_rec_settle(); pool_rec_multi(pipe, 3, o3s, i3s, s3s, d, "pool rec steady");
                        if (fr == 0) POOL_REC_EXPECT("pool rec steady frame 1", 3, 0, 0, 396, 0, 0, 3, 0);
                        else POOL_REC_EXPECT("pool rec steady frame 2+", 3, 0, 0, 0, 3, 0, 0, 0);
                    }
                    pool_rec_settle();
                    CHECK(nvn_gpu_vk_test_prs(0) == 3 && nvn_gpu_vk_test_prs(1) == 3 && nvn_gpu_vk_test_prs(8) == ev3,
                          "pool rec steady: total/idle/evicted expected 3/3/%llu, got %llu/%llu/%llu", (unsigned long long)ev3,
                          (unsigned long long)nvn_gpu_vk_test_prs(0), (unsigned long long)nvn_gpu_vk_test_prs(1), (unsigned long long)nvn_gpu_vk_test_prs(8));
                    // 跨布局改用：先让空闲串里只留大管线的一个组，再把总量封顶压到一个大组的字节数。换一条贴图池 / 采样器池各短两项的小管线要一个新组：
                    // 它这个布局的空闲串是空的、总量放不下 → 改用别的布局里装得下的空闲组（大管线的那个池：重置、按小布局重分一组、整表重写），
                    // 驱动不真删、不真建（真机 12-17 trMx10h：淘汰 = 真删再真建，末段每秒建删 54–68 个约 26 MiB 的池，账外涨到 4.5 GB 被杀）。
                    // 接着换回大管线要新组：同一个池再改回来（这个池本来就按大布局建，装得下）。
                    pool_rec_settle(); nvn_gpu_vk_test_prs_trim(); nvn_gpu_vk_test_prs_limit(0, 0);
                    pool_rec_settle(); pool_memo_seg(pipe, 0, ro[15], NULL, tx, NULL, ts, d, want_x, NULL, "pool rec cross setup");
                    pool_rec_settle();
                    CHECK(nvn_gpu_vk_test_prs(0) == 1 && nvn_gpu_vk_test_prs(1) == 1 && nvn_gpu_vk_test_prs(6) == g1, "pool rec cross setup: total/idle/bytes expected 1/1/%llu, got %llu/%llu/%llu",
                          (unsigned long long)g1, (unsigned long long)nvn_gpu_vk_test_prs(0), (unsigned long long)nvn_gpu_vk_test_prs(1), (unsigned long long)nvn_gpu_vk_test_prs(6));
                    {
                        nvn_gpu_shader small_sh2 = NULL;
                        nvn_gpu_pipe small_pipe2 = mk_cpipe(argv[1], "pool_table_small.comp", &small_layout, &small_sh2);
                        nvn_gpu_pool_item sit[65] = {{0}}, sst[65] = {{0}};
                        sit[0].state = NVN_GPU_POOL_READY; sit[0].resource.view = view; sst[0].state = NVN_GPU_POOL_READY; sst[0].resource.samp = samp;
                        nvn_gpu_pool_desc sid = {.kind=NVN_GPU_POOL_IMAGE, .count=63, .items=sit}, ssd = {.kind=NVN_GPU_POOL_SAMPLER, .count=63, .items=sst};
                        sid.dummy.view = dv; ssd.dummy.samp = samp;
                        nvn_gpu_pool_table smx = NULL, sms = NULL;
                        r = nvn_gpu_pool_create(&sid, &smx, &err); CHECK(nvn_gpu_ok(r) && smx, "pool rec small image table create: rc=%d %s", r.code, err.why);
                        r = nvn_gpu_pool_create(&ssd, &sms, &err); CHECK(nvn_gpu_ok(r) && sms, "pool rec small sampler table create: rc=%d %s", r.code, err.why);
                        CHECK(small_pipe2 != NULL, "pool rec small pipeline create");
                        if (small_pipe2 && smx && sms) {
                            const uint64_t gs = (pset_on ? 128 : 129) * per;   // 小管线的整池组：64 + 64（老布局 + 1 个输出缓冲）= 128（129）项
                            nvn_gpu_vk_test_prs_limit(g1, g1);
                            const uint64_t ev1 = nvn_gpu_vk_test_prs(8);
                            nvn_gpu_buf o1[1] = {ro[16]};
                            const uint64_t dp0 = nvn_vk_dbg_objs(2, 0), dd0 = nvn_vk_dbg_objs(2, 1);
                            pool_rec_settle(); pool_rec_multi(small_pipe2, 1, o1, &smx, &sms, d, "pool rec cross reuse small");
                            POOL_REC_EXPECT("pool rec cross reuse small", 1, 0, 0, 128, 0, 0, 0, 0);
                            CHECK(d[11] == 1, "pool rec cross reuse small: cross-layout reuse expected 1, got %llu", (unsigned long long)d[11]);
                            pool_rec_settle();
                            CHECK(nvn_gpu_vk_test_prs(0) == 1 && nvn_gpu_vk_test_prs(6) == g1 && nvn_gpu_vk_test_prs(8) == ev1,
                                  "pool rec cross reuse small: total/bytes/evicted expected 1/%llu/%llu, got %llu/%llu/%llu", (unsigned long long)g1, (unsigned long long)ev1,
                                  (unsigned long long)nvn_gpu_vk_test_prs(0), (unsigned long long)nvn_gpu_vk_test_prs(6), (unsigned long long)nvn_gpu_vk_test_prs(8));
                            pool_rec_settle(); pool_memo_seg(pipe, 0, ro[17], NULL, tx, NULL, ts, d, want_x, NULL, "pool rec cross reuse big");
                            POOL_REC_EXPECT("pool rec cross reuse big", 2, 1, 0, 132, 0, 0, 0, 0);
                            CHECK(d[11] == 1, "pool rec cross reuse big: cross-layout reuse expected 1, got %llu", (unsigned long long)d[11]);
                            pool_rec_settle();
                            CHECK(nvn_gpu_vk_test_prs(0) == 1 && nvn_gpu_vk_test_prs(6) == g1 && nvn_gpu_vk_test_prs(8) == ev1,
                                  "pool rec cross reuse big: total/bytes/evicted expected 1/%llu/%llu, got %llu/%llu/%llu", (unsigned long long)g1, (unsigned long long)ev1,
                                  (unsigned long long)nvn_gpu_vk_test_prs(0), (unsigned long long)nvn_gpu_vk_test_prs(6), (unsigned long long)nvn_gpu_vk_test_prs(8));
                            // 两次换布局，驱动侧描述符池真建 / 真删都是 0（修前各 2）
                            CHECK(nvn_vk_dbg_objs(2, 0) == dp0 && nvn_vk_dbg_objs(2, 1) == dd0,
                                  "pool rec cross reuse: driver pool create/destroy expected 0/0, got %llu/%llu",
                                  (unsigned long long)(nvn_vk_dbg_objs(2, 0) - dp0), (unsigned long long)(nvn_vk_dbg_objs(2, 1) - dd0));
                            printf("pool rec 跨布局改用：两次换布局，驱动建删 %llu/%llu\n", (unsigned long long)(nvn_vk_dbg_objs(2, 0) - dp0), (unsigned long long)(nvn_vk_dbg_objs(2, 1) - dd0));
                            // 布局多于回收表容量（两个布局轮流、封顶只放一组）：连换 8 次，每次都改用同一个池，驱动建删一直是 0（修前每次各 1，8/8）
                            {
                                const uint64_t lp0 = nvn_vk_dbg_objs(2, 0), ld0 = nvn_vk_dbg_objs(2, 1); uint64_t xl = 0;
                                for (int k = 0; k < 8; k++) {
                                    pool_rec_settle();
                                    if (k & 1) pool_memo_seg(pipe, 0, ro[36 + k], NULL, tx, NULL, ts, d, want_x, NULL, "pool rec alternate big");
                                    else { nvn_gpu_buf ok1[1] = {ro[36 + k]}; pool_rec_multi(small_pipe2, 1, ok1, &smx, &sms, d, "pool rec alternate small"); }
                                    xl += d[11];
                                }
                                pool_rec_settle();
                                CHECK(xl == 8 && nvn_vk_dbg_objs(2, 0) == lp0 && nvn_vk_dbg_objs(2, 1) == ld0 && nvn_gpu_vk_test_prs(0) == 1,
                                      "pool rec alternate: reuse/driver create/destroy/total expected 8/0/0/1, got %llu/%llu/%llu/%llu", (unsigned long long)xl,
                                      (unsigned long long)(nvn_vk_dbg_objs(2, 0) - lp0), (unsigned long long)(nvn_vk_dbg_objs(2, 1) - ld0), (unsigned long long)nvn_gpu_vk_test_prs(0));
                                printf("pool rec 布局轮换 8 次（封顶 1 组）：改用 %llu，驱动建删 %llu/%llu\n", (unsigned long long)xl,
                                       (unsigned long long)(nvn_vk_dbg_objs(2, 0) - lp0), (unsigned long long)(nvn_vk_dbg_objs(2, 1) - ld0));
                            }
                            // 装不下就照旧淘汰再新建：空闲串里只留小管线的组（池按小布局建，装不下大布局），总量封顶一个大组 → 大管线要新组时淘汰小组、向驱动新建
                            pool_rec_settle(); nvn_gpu_vk_test_prs_trim(); nvn_gpu_vk_test_prs_limit(0, 0);
                            pool_rec_settle(); { nvn_gpu_buf o1c[1] = {ro[34]}; pool_rec_multi(small_pipe2, 1, o1c, &smx, &sms, d, "pool rec cross evict setup"); }
                            nvn_gpu_vk_test_prs_limit(g1, g1);
                            const uint64_t ev4 = nvn_gpu_vk_test_prs(8);
                            pool_rec_settle(); pool_memo_seg(pipe, 0, ro[35], NULL, tx, NULL, ts, d, want_x, NULL, "pool rec cross evict big");
                            POOL_REC_EXPECT("pool rec cross evict big", 2, 1, 0, 132, 0, 0, 1, 0);
                            pool_rec_settle();
                            CHECK(nvn_gpu_vk_test_prs(0) == 1 && nvn_gpu_vk_test_prs(6) == g1 && nvn_gpu_vk_test_prs(8) == ev4 + 1,
                                  "pool rec cross evict big: total/bytes/evicted expected 1/%llu/%llu, got %llu/%llu/%llu", (unsigned long long)g1, (unsigned long long)(ev4 + 1),
                                  (unsigned long long)nvn_gpu_vk_test_prs(0), (unsigned long long)nvn_gpu_vk_test_prs(6), (unsigned long long)nvn_gpu_vk_test_prs(8));
                            // 放回时跨布局淘汰「全局」最久没用的：空闲封顶 = 一个大组 + 一个小组。先放回大组 B1（最老），再放回小组 S；
                            // 然后一段里用两个小组（取回 S、新建 S2）：放回 S2 时空闲超封顶，最久没用的是大管线的 B1（不是刚放回的小组）→ 淘汰 B1，留下两个小组。
                            //   S2 用另一张小贴图池快照 smy（键不同）：整池组独立时换输出缓冲不要新组，两个组必须是不同的池快照。
                            nvn_gpu_vk_test_prs_limit(64 * g1, g1 + gs);
                            pool_rec_settle(); nvn_gpu_vk_test_prs_trim();
                            pool_rec_settle(); pool_memo_seg(pipe, 0, ro[19], NULL, tx, NULL, ts, d, want_x, NULL, "pool rec global lru big first");
                            pool_rec_settle(); { nvn_gpu_buf o1b[1] = {ro[20]}; pool_rec_multi(small_pipe2, 1, o1b, &smx, &sms, d, "pool rec global lru small second"); }
                            pool_rec_settle();
                            CHECK(nvn_gpu_vk_test_prs(0) == 2 && nvn_gpu_vk_test_prs(1) == 2 && nvn_gpu_vk_test_prs(7) == g1 + gs, "pool rec global lru setup: total/idle/idle-bytes expected 2/2/%llu, got %llu/%llu/%llu",
                                  (unsigned long long)(g1 + gs), (unsigned long long)nvn_gpu_vk_test_prs(0), (unsigned long long)nvn_gpu_vk_test_prs(1), (unsigned long long)nvn_gpu_vk_test_prs(7));
                            const uint64_t ev2 = nvn_gpu_vk_test_prs(8);
                            nvn_gpu_pool_table smy = NULL;
                            r = nvn_gpu_pool_create(&sid, &smy, &err); CHECK(nvn_gpu_ok(r) && smy, "pool rec small image table 2 create: rc=%d %s", r.code, err.why);
                            { nvn_gpu_buf o2b[2] = {ro[21], ro[22]}; nvn_gpu_pool_table i2b[2] = {smx, smy ? smy : smx}, s2b[2] = {sms, sms};
                              pool_rec_settle(); pool_rec_multi(small_pipe2, 2, o2b, i2b, s2b, d, "pool rec global lru evict"); }
                            POOL_REC_EXPECT("pool rec global lru evict", 2, 0, 0, 128, 1, 0, 1, 0);
                            pool_rec_settle();
                            CHECK(nvn_gpu_vk_test_prs(0) == 2 && nvn_gpu_vk_test_prs(1) == 2 && nvn_gpu_vk_test_prs(6) == 2 * gs && nvn_gpu_vk_test_prs(8) == ev2 + 1,
                                  "pool rec global lru evict: total/idle/bytes/evicted expected 2/2/%llu/%llu, got %llu/%llu/%llu/%llu", (unsigned long long)(2 * gs), (unsigned long long)(ev2 + 1),
                                  (unsigned long long)nvn_gpu_vk_test_prs(0), (unsigned long long)nvn_gpu_vk_test_prs(1), (unsigned long long)nvn_gpu_vk_test_prs(6), (unsigned long long)nvn_gpu_vk_test_prs(8));
                            // B1 已经被淘汰：再要大管线的 (tx, ts)，空闲串里没有键相同的、大布局的空闲串是空的 → 新建，不是取回。
                            pool_rec_settle(); pool_memo_seg(pipe, 0, ro[23], NULL, tx, NULL, ts, d, want_x, NULL, "pool rec global lru big gone");
                            POOL_REC_EXPECT("pool rec global lru big gone", 2, 1, 0, 132, 0, 0, 1, 0);
                            if (smy) nvn_gpu_pool_release(smy);
                        }
                        if (smx) nvn_gpu_pool_release(smx);
                        if (sms) nvn_gpu_pool_release(sms);
                    }
                    nvn_gpu_vk_test_prs_limit(0, 0);
                    // 开关 nvk_pool_rec=0：回到每笔新建 + 整表写；回收读数全 0。
                    g_pool_rec_flag = 0; nvn_gpu_vk_test_pool_memo_refresh();
                    pool_rec_settle(); pool_memo_seg(pipe, 0, ro[18], NULL, tx, NULL, ts, d, want_x, NULL, "pool rec off");
                    POOL_REC_EXPECT("pool rec off", 2, 1, 1, 132, 0, 0, 0, 0);
                    g_pool_rec_flag = -1; nvn_gpu_vk_test_pool_memo_refresh();
                }
#undef POOL_REC_EXPECT
                pool_rec_settle(); nvn_gpu_vk_test_prs_limit(0, 0); nvn_gpu_vk_test_prs_trim();
                if (rs2) nvn_gpu_pool_release(rs2);
                g_pool_rec_flag = -1; nvn_gpu_vk_test_pool_memo_refresh();
            }
            if (tx && ty && ts && mo[0] && !getenv("S2A_TEST_POOL_BASE_MUTATION")) {
                const int bad_before = g_fail;
                const nvn_gpu_pool_patch patch = {64, {.state = NVN_GPU_POOL_READY, .resource.view = view}};
                nvn_gpu_pool_table delta = NULL, same = NULL;
                g_pool_rec_flag = 1;
                nvn_gpu_vk_test_pool_memo_refresh();
                r = nvn_gpu_pool_update(tx, &patch, 1, &delta, &err);
                CHECK(nvn_gpu_ok(r) && delta && delta != tx, "bindless delta creates a new immutable snapshot");
                if (delta) {
                    r = nvn_gpu_pool_update(delta, &patch, 1, &same, &err);
                    CHECK(nvn_gpu_ok(r) && same == delta, "unchanged slot keeps snapshot identity");
                    pool_rec_settle();
                    nvn_gpu_vk_test_prs_trim();
                    pool_memo_seg(pipe, 0, mo[0], NULL, tx, NULL, ts, d, want_x, NULL, "bindless delta parent");
                    pool_rec_settle();
                    pool_memo_seg(pipe, 0, mo[0], NULL, delta, NULL, ts, d, want_y, NULL, "bindless delta child");
                    const uint64_t incremental = d[4];
                    pool_rec_settle();
                    pool_memo_seg(pipe, 0, mo[0], NULL, delta, NULL, ts, d, want_y, NULL, "bindless delta unchanged");
                    const uint64_t unchanged = d[4];
                    pool_rec_settle();
                    nvn_gpu_vk_test_prs_trim();
                    pool_memo_seg(pipe, 0, mo[0], NULL, tx, NULL, ts, d, want_x, NULL, "bindless delta withdrawal parent");
                    pool_rec_settle();
                    pool_memo_seg(pipe, 0, mo[0], NULL, ty, NULL, ts, d, want_y, NULL, "bindless delta withdrawal full snapshot");
                    printf("bindless Vulkan writes changed=%llu unchanged=%llu withdrawal=%llu expected=1/0/132\n",
                           (unsigned long long)incremental, (unsigned long long)unchanged, (unsigned long long)d[4]);
                    CHECK(incremental == 1 && unchanged == 0 && d[4] == 132, "bindless delta write count");
                    nvn_gpu_pool_release(delta);
                    // 前身链（B）：tx → c1 → c2 → c3，每代改一个不同的槽（64 / 10 / 20；表 65 项，1–63 是空槽装占位视图；着色器只采 0 / 64 / 2 / 3 / 4，画面仍等于 Y）。空闲组装着 tx 时要 c3：
                    //   不是直接前身、键也对不上，原先整表重写 132 项；沿链只写三代改动槽的并集 = 3 项（手算），前身链计数 +1。
                    nvn_gpu_pool_table c1 = NULL, c2 = NULL, c3 = NULL;
                    const nvn_gpu_pool_patch p64 = {64, {.state = NVN_GPU_POOL_READY, .resource.view = view}};
                    const nvn_gpu_pool_patch p1 = {10, {.state = NVN_GPU_POOL_READY, .resource.view = view}};
                    const nvn_gpu_pool_patch p2 = {20, {.state = NVN_GPU_POOL_READY, .resource.view = view}};
                    r = nvn_gpu_pool_update(tx, &p64, 1, &c1, &err);
                    CHECK(nvn_gpu_ok(r) && c1 && c1 != tx, "chain gen 1 is a new snapshot");
                    if (c1) { r = nvn_gpu_pool_update(c1, &p1, 1, &c2, &err); CHECK(nvn_gpu_ok(r) && c2 && c2 != c1, "chain gen 2 is a new snapshot"); }
                    if (c2) { r = nvn_gpu_pool_update(c2, &p2, 1, &c3, &err); CHECK(nvn_gpu_ok(r) && c3 && c3 != c2, "chain gen 3 is a new snapshot"); }
                    if (c3) {
                        pool_rec_settle();
                        nvn_gpu_vk_test_prs_trim();
                        pool_memo_seg(pipe, 0, mo[0], NULL, tx, NULL, ts, d, want_x, NULL, "pool chain holder tx");
                        const uint64_t holder = d[4];
                        pool_rec_settle();
                        pool_memo_seg(pipe, 0, mo[0], NULL, c3, NULL, ts, d, want_y, NULL, "pool chain to gen 3");
                        printf("pool chain writes holder=%llu chain=%llu chain_takes=%llu expected=132/3/1\n",
                               (unsigned long long)holder, (unsigned long long)d[4], (unsigned long long)d[10]);
                        CHECK(holder == 132 && d[4] == 3 && d[10] == 1, "pool chain writes only the union of changed slots");
                    }
                    if (c3) nvn_gpu_pool_release(c3);
                    if (c2) nvn_gpu_pool_release(c2);
                    if (c1) nvn_gpu_pool_release(c1);
                }
                pool_rec_settle();
                nvn_gpu_vk_test_prs_trim();
                g_pool_rec_flag = -1;
                nvn_gpu_vk_test_pool_memo_refresh();
                printf("bindless Vulkan incremental: failures=%d\n", g_fail - bad_before);
            }
            for (int i = 0; i < RO_N; i++) if (ro[i]) nvn_gpu_buf_release(ro[i], NULL, NULL);
            for (int i = 0; i < 6; i++) if (mo[i]) nvn_gpu_buf_release(mo[i], NULL, NULL);
            if (tx) nvn_gpu_pool_release(tx);
            if (ty) nvn_gpu_pool_release(ty);
            if (ts) nvn_gpu_pool_release(ts);
        }
        if (newer) nvn_gpu_pool_release(newer);
        if (output2) nvn_gpu_buf_release(output2, NULL, NULL);
        if (output) nvn_gpu_buf_release(output, NULL, NULL);
        if (sh) nvn_gpu_shader_release(sh);
    }
    if (image_table) nvn_gpu_pool_release(image_table);
    if (sampler_table) nvn_gpu_pool_release(sampler_table);
    int enabled = g_dev.descriptor_indexing_enabled; g_dev.descriptor_indexing_enabled = 0; table = NULL;
    memset(&err, 0, sizeof err); r = nvn_gpu_pool_create(&desc, &table, &err);
    CHECK(r.code == NVN_GPU_E_UNSUPPORTED && !table && err.why[0], "pool missing feature: expected named unsupported, got rc=%d", r.code);
    g_dev.descriptor_indexing_enabled = enabled;
    if (table) { nvn_gpu_pool_release(table); table = NULL; }
    items[3].state = NVN_GPU_POOL_UNAVAILABLE; table = NULL; memset(&err, 0, sizeof err);
    r = nvn_gpu_pool_create(&desc, &table, &err);
    CHECK(r.code == NVN_GPU_E_UNSUPPORTED && !table && strstr(err.why, "unavailable"),
          "registered unavailable resource must reject: rc=%d %s", r.code, err.why);
    if (table) { nvn_gpu_pool_release(table); table = NULL; }
    items[3].state = NVN_GPU_POOL_EMPTY;
    uint32_t saved_limit = g_dev.properties.limits.maxPerStageDescriptorSamplers;
    g_dev.properties.limits.maxPerStageDescriptorSamplers = 65;
    table = NULL; memset(&err, 0, sizeof err); r = nvn_gpu_pool_create(&desc, &table, &err);
    CHECK(r.code == NVN_GPU_E_UNSUPPORTED && !table && strstr(err.why, "limit"),
          "65 plus sentinel exceeds reduced stage sampler limit: rc=%d %s", r.code, err.why);
    g_dev.properties.limits.maxPerStageDescriptorSamplers = saved_limit;
    if (table) { nvn_gpu_pool_release(table); table = NULL; }
    uint32_t saved_resources = g_dev.properties.limits.maxPerStageResources;
    g_dev.properties.limits.maxPerStageResources = 1;
    memset(&err, 0, sizeof err); r = nvn_gpu_pool_create(&desc, &table, &err);
    CHECK(nvn_gpu_ok(r) && table, "samplers must not count against maxPerStageResources: rc=%d %s", r.code, err.why);
    g_dev.properties.limits.maxPerStageResources = saved_resources;
    if (table) nvn_gpu_pool_release(table);
    {   // 整池纹素缓冲（#2662，NVN_GPU_POOL_IMAGE_TBUF）：真 Vulkan + 校验层，按池号读 UNIFORM_TEXEL_BUFFER 数组。
        //   期望值只由写进缓冲的数手算：就绪项读到它自己缓冲的那个元素；空槽、数值类不符（R32UI 绑进浮点表）、表尾都读零缓冲 → (0,0,0,1)；
        //   改一项（nvn_gpu_pool_update）后新快照读到新视图，旧快照不变
        const int bad_before = g_fail;
        const float a_init[4] = {1.5f, 2.5f, 3.5f, 4.5f}, b_init[4] = {7.f, 8.f, 9.f, 10.f}, zero_init[4] = {0};
        const uint32_t u_init[4] = {11u, 12u, 13u, 14u};
        nvn_gpu_buf ba = make_buf(sizeof a_init, NVN_GPU_MEM_SHARED, a_init), bb = make_buf(sizeof b_init, NVN_GPU_MEM_SHARED, b_init);
        nvn_gpu_buf bz = make_buf(sizeof zero_init, NVN_GPU_MEM_SHARED, zero_init), bu = make_buf(sizeof u_init, NVN_GPU_MEM_SHARED, u_init);
        nvn_gpu_view va = NULL, vb = NULL, vz = NULL, vu = NULL;
        nvn_gpu_rc tr = {0};
        if (ba && bb && bz && bu) {
            tr = nvn_gpu_view_create_buf(ba, 0, sizeof a_init, NVN_FORMAT_R32F, &va, &err);
            if (nvn_gpu_ok(tr)) tr = nvn_gpu_view_create_buf(bb, 0, sizeof b_init, NVN_FORMAT_R32F, &vb, &err);
            if (nvn_gpu_ok(tr)) tr = nvn_gpu_view_create_buf(bz, 0, 4, NVN_FORMAT_R32F, &vz, &err);
            if (nvn_gpu_ok(tr)) tr = nvn_gpu_view_create_buf(bu, 0, sizeof u_init, NVN_FORMAT_R32UI, &vu, &err);
        }
        CHECK(va && vb && vz && vu, "tbuf pool fixture views: rc=%d %s", tr.code, err.why);
        nvn_gpu_pool_item ti[65] = {{0}};
        ti[0] = (nvn_gpu_pool_item){.state = NVN_GPU_POOL_READY, .resource.view = va};
        ti[2] = (nvn_gpu_pool_item){.state = NVN_GPU_POOL_READY, .resource.view = vu};
        ti[64] = (nvn_gpu_pool_item){.state = NVN_GPU_POOL_READY, .resource.view = vb};
        nvn_gpu_pool_desc td = {.kind = NVN_GPU_POOL_IMAGE_TBUF, .count = 65, .items = ti}; td.dummy.view = vz;
        nvn_gpu_pool_table tt = NULL, tt2 = NULL;
        if (va && vb && vz && vu) {
            memset(&err, 0, sizeof err); tr = nvn_gpu_pool_create(&td, &tt, &err);
            CHECK(nvn_gpu_ok(tr) && tt, "tbuf pool create: rc=%d %s", tr.code, err.why);
            const nvn_gpu_pool_patch up = {1, {.state = NVN_GPU_POOL_READY, .resource.view = va}};
            if (tt) { memset(&err, 0, sizeof err); tr = nvn_gpu_pool_update(tt, &up, 1, &tt2, &err); }
            CHECK(tt2 && tt2 != tt, "tbuf pool update: new snapshot rc=%d %s", tr.code, err.why);
            // 图像表的 dummy 换成缓冲视图：类别对不上要具名拒
            nvn_gpu_pool_desc wrong_dummy = {.kind = NVN_GPU_POOL_IMAGE_TBUF, .count = 65, .items = ti}; wrong_dummy.dummy.view = dv;
            nvn_gpu_pool_table wt = NULL; memset(&err, 0, sizeof err); tr = nvn_gpu_pool_create(&wrong_dummy, &wt, &err);
            CHECK(!nvn_gpu_ok(tr) && !wt && err.why[0], "tbuf pool with an image dummy must reject: rc=%d %s", tr.code, err.why);
            if (wt) nvn_gpu_pool_release(wt);
            // 设备没开纹素缓冲数组的非一致索引：整池纹素缓冲表具名拒建（图像 / 采样器表不受影响）
            const int tbuf_on = g_dev.tbuf_array_indexing_enabled; g_dev.tbuf_array_indexing_enabled = 0;
            wt = NULL; memset(&err, 0, sizeof err); tr = nvn_gpu_pool_create(&td, &wt, &err);
            g_dev.tbuf_array_indexing_enabled = tbuf_on;
            CHECK(tr.code == NVN_GPU_E_UNSUPPORTED && !wt && strstr(err.why, "TexelBufferArrayNonUniformIndexing"),
                  "tbuf pool without texel buffer non-uniform indexing must reject by name: rc=%d %s", tr.code, err.why);
            if (wt) nvn_gpu_pool_release(wt);
            CHECK(tbuf_on, "tbuf pool test device: lavapipe must enable texel buffer non-uniform indexing (vk_device.c)");
        }
        nvn_gpu_layout_ent te[2] = {0};
        te[0] = (nvn_gpu_layout_ent){.set=0, .cls=NVN_GPU_RES_TBUF, .access=NVN_GPU_ACC_R, .binding=0, .count=66, .stages=1u<<NVN_GPU_SH_CS};
        te[0].src_kind = NVN_RB_TEXP;
        te[1] = (nvn_gpu_layout_ent){.set=0, .cls=NVN_GPU_RES_SSBO, .access=NVN_GPU_ACC_W, .binding=1, .count=1, .stages=1u<<NVN_GPU_SH_CS};
        nvn_gpu_layout tl = {.ent=te, .nent=2}; nvn_gpu_shader tsh = NULL;
        nvn_gpu_pipe tp = tt && tt2 ? mk_cpipe(argv[1], "pool_tbuf.comp", &tl, &tsh) : NULL;
        CHECK(!tt || !tt2 || tp, "tbuf pool pipeline must build");
        uint32_t nan_init[20]; for (unsigned i = 0; i < 20; i++) nan_init[i] = 0x7fc00000u;
        nvn_gpu_buf to1 = make_buf(sizeof nan_init, NVN_GPU_MEM_SHARED, nan_init), to2 = make_buf(sizeof nan_init, NVN_GPU_MEM_SHARED, nan_init);
        if (tp && to1 && to2) {
            nvn_gpu_cmd c = begin_cmd(); nvn_gpu_set_pipe(c, tp);
            nvn_gpu_binding b = {.ent=1, .cls=NVN_GPU_RES_SSBO}; b.u.b.buf = to1; b.u.b.len = 5 * 16;
            nvn_gpu_bind(c, NVN_GPU_SH_CS, &b, 1);
            memset(&err, 0, sizeof err); tr = nvn_gpu_pool_bind(c, NVN_GPU_SH_CS, 0, tt, &err);
            CHECK(nvn_gpu_ok(tr), "tbuf pool bind: rc=%d %s", tr.code, err.why);
            nvn_gpu_dispatch(c, tp, 5, 1, 1, NULL, 0);
            b.u.b.buf = to2; nvn_gpu_bind(c, NVN_GPU_SH_CS, &b, 1);
            memset(&err, 0, sizeof err); tr = nvn_gpu_pool_bind(c, NVN_GPU_SH_CS, 0, tt2, &err);
            CHECK(nvn_gpu_ok(tr), "tbuf pool bind updated snapshot: rc=%d %s", tr.code, err.why);
            nvn_gpu_dispatch(c, tp, 5, 1, 1, NULL, 0);
            const uint64_t ticket = g_pool_memo_ticket++;
            tr = nvn_gpu_cmd_commit(c, ticket, on_done, NULL, &err);
            CHECK(nvn_gpu_ok(tr), "tbuf pool commit: rc=%d %s", tr.code, err.why);
            if (nvn_gpu_ok(tr)) {
                tr = nvn_gpu_fence_wait(ticket, S2A_TEST_FENCE_NS, &err);
                CHECK(nvn_gpu_ok(tr), "tbuf pool fence: rc=%d %s", tr.code, err.why);
                const float want1[20] = {2.5f,0,0,1, 0,0,0,1, 0,0,0,1, 9.f,0,0,1, 0,0,0,1};
                const float want2[20] = {2.5f,0,0,1, 1.5f,0,0,1, 0,0,0,1, 9.f,0,0,1, 0,0,0,1};
                const float *g1 = (const float *)buf_cpu(to1), *g2 = (const float *)buf_cpu(to2);
                for (unsigned i = 0; i < 20; i++) {
                    CHECK(g1[i] >= want1[i] - .001f && g1[i] <= want1[i] + .001f, "tbuf pool output[%u]: expected %.2f got %.2f", i, want1[i], g1[i]);
                    CHECK(g2[i] >= want2[i] - .001f && g2[i] <= want2[i] + .001f, "tbuf pool updated output[%u]: expected %.2f got %.2f", i, want2[i], g2[i]);
                }
            }
        }
        printf("tbuf pool table: failures=%d\n", g_fail - bad_before);
        if (to2) nvn_gpu_buf_release(to2, NULL, NULL);
        if (to1) nvn_gpu_buf_release(to1, NULL, NULL);
        if (tsh) nvn_gpu_shader_release(tsh);
        if (tt2) nvn_gpu_pool_release(tt2);
        if (tt) nvn_gpu_pool_release(tt);
        if (vu) nvn_gpu_view_release(vu);
        if (vz) nvn_gpu_view_release(vz);
        if (vb) nvn_gpu_view_release(vb);
        if (va) nvn_gpu_view_release(va);
        if (bu) nvn_gpu_buf_release(bu, NULL, NULL);
        if (bz) nvn_gpu_buf_release(bz, NULL, NULL);
        if (bb) nvn_gpu_buf_release(bb, NULL, NULL);
        if (ba) nvn_gpu_buf_release(ba, NULL, NULL);
    }
 done:
    if (linear) nvn_gpu_samp_release(linear);
    if (samp) nvn_gpu_samp_release(samp);
    if (iv) nvn_gpu_view_release(iv);
    if (wv) nvn_gpu_view_release(wv);
    if (dv) nvn_gpu_view_release(dv);
    if (bv) nvn_gpu_view_release(bv);
    if (view) nvn_gpu_view_release(view);
    if (integer) nvn_gpu_tex_release(integer);
    if (wrong) nvn_gpu_tex_release(wrong);
    if (dummy) nvn_gpu_tex_release(dummy);
    if (blue) nvn_gpu_tex_release(blue);
    if (tex) nvn_gpu_tex_release(tex);
    r = nvn_gpu_close(S2A_TEST_FENCE_NS, &err);
    CHECK(nvn_gpu_ok(r), "pool close: rc=%d why=%s", r.code, err.why);
    if (retired_old) CHECK(!nvn_gpu_vk_test_pool_live(retired_old), "old table must retire by close");
    {   // 整池组开关按最高组号算（nvn_vk_pool_set.h nvk_pool_set_fits）：同一台设备假报 maxBoundDescriptorSets = 7 / 6 / 5 各开一次会话，
        //   建同一条整池计算管线：7、6 期望改号（且本会话布局最多用的组数含脏页补丁组 ≤ 上限），5 期望不改号、退回老布局（整池在组 0）。
        //   lavapipe 的真上限不到 7 的就跳过那一档（打一行）
        uint64_t nvn_vk_dbg_pset(int);
        const uint32_t real_max = g_dev.properties.limits.maxBoundDescriptorSets;
        const uint32_t try_max[3] = {7, 6, 5};
        for (int k = 0; k < 3; k++) {
            if (try_max[k] > real_max) { printf("pool set gate max=%u: device only has %u, skipped\n", try_max[k], real_max); continue; }
            g_dev.properties.limits.maxBoundDescriptorSets = try_max[k];
            if (!open_backend()) { CHECK(0, "pool set gate max=%u: reopen failed", try_max[k]); continue; }
            const uint64_t before = nvn_vk_dbg_pset(0);
            nvn_gpu_layout_ent ge[3] = {0};
            ge[0] = (nvn_gpu_layout_ent){.set=0, .cls=NVN_GPU_RES_TEX, .access=NVN_GPU_ACC_R, .binding=0, .count=66, .stages=1u<<NVN_GPU_SH_CS};
            ge[1] = (nvn_gpu_layout_ent){.set=0, .cls=NVN_GPU_RES_SAMP, .access=NVN_GPU_ACC_R, .binding=1, .count=66, .stages=1u<<NVN_GPU_SH_CS};
            ge[2] = (nvn_gpu_layout_ent){.set=0, .cls=NVN_GPU_RES_SSBO, .access=NVN_GPU_ACC_W, .binding=2, .count=1, .stages=1u<<NVN_GPU_SH_CS};
            ge[0].src_kind = NVN_RB_TEXP; ge[1].src_kind = NVN_RB_SAMPP;
            nvn_gpu_layout gl = {.ent=ge, .nent=3}; nvn_gpu_shader gsh = NULL;
            nvn_gpu_pipe gp = mk_cpipe(argv[1], "pool_table.comp", &gl, &gsh);
            const int on = nvn_vk_dbg_pset(3) != 0, remapped = nvn_vk_dbg_pset(0) > before;
            const uint64_t hi = nvn_vk_dbg_pset(2);
            const int want = try_max[k] >= 6;
            CHECK(gp != NULL, "pool set gate max=%u: pipeline must build", try_max[k]);
            CHECK(on == want && remapped == want, "pool set gate max=%u: 期望%s → 开关 %d、改号 %d", try_max[k], want ? "开、改号" : "关、不改号", on, remapped);
            // 开：管线 5 组（0..4），这条管线写 SSBO、脏页变体建出来时补丁组再占第 6 组；关：管线 1 组，补丁组第 2 组
            CHECK(hi <= try_max[k] && (want ? hi >= 5 && hi <= 6 : hi >= 1 && hi <= 2),
                  "pool set gate max=%u: 期望布局最多 %s 组且 ≤ 上限 → %llu", try_max[k], want ? "5–6" : "1–2", (unsigned long long)hi);
            printf("pool set gate max=%u: on=%d remapped=%d layout_sets=%llu\n", try_max[k], on, remapped, (unsigned long long)hi);
            if (gsh) nvn_gpu_shader_release(gsh);
            r = nvn_gpu_close(S2A_TEST_FENCE_NS, &err);
            CHECK(nvn_gpu_ok(r), "pool set gate max=%u close: rc=%d why=%s", try_max[k], r.code, err.why);
        }
        g_dev.properties.limits.maxBoundDescriptorSets = real_max;
    }
    s2a_vk_device_destroy(&g_dev, 0);
    printf("pool table initial behavior failures=%d\n", g_fail);
    return g_fail ? 1 : 0;
}
