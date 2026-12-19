// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 复用回放测试的真实录制格式和受控后端；不把已提交误当 GPU 已完成。
#define main replay_other_tests_main
#define nvn_gpu_fence_wait fixture_fence_wait
#include "t_nvn_replay.c"
#undef nvn_gpu_fence_wait
#undef main

static int wait_calls;
static uint64_t fail_on_wait;
static int wait_error = NVN_GPU_E_FAILED;
static int stage_readback;
int nvn_gpu_readback_cmd_enabled(nvn_gpu_cmd c) { (void)c; return stage_readback; }
uint64_t nvn_gpu_readback_record(nvn_gpu_cmd c, nvn_gpu_readback_span *spans, uint32_t count) {
    (void)c;
    CHECK(count == 1 && spans[0].src && spans[0].bytes == 4);
    spans[0].readback_offset = 0;
    return spans[0].bytes;
}
nvn_gpu_rc nvn_gpu_fence_wait(uint64_t v, uint64_t ns, nvn_gpu_err *err) {
    wait_calls++;
    if (v <= g_fdone) return (nvn_gpu_rc){NVN_GPU_OK};
    if (ns && fail_on_wait == v) {
        // 后端先发布失败值，再执行一次失败回调，最后唤醒正在等的调用者。
        g_fake_failed = v;
        fail_on_wait = 0;
        fake_complete(NVN_GPU_DONE_FAILED);
    }
    if (g_fake_failed && v >= g_fake_failed) return (nvn_gpu_rc){wait_error};
    return fixture_fence_wait(v, ns, err);
}
static void put_sync(stream *s, uint32_t op, const sync_t *sync) {
    if (op != OP_FENCE_SYNC) { memcpy(put(s, op, sizeof sync), &sync, sizeof sync); return; }
    // 栅栏记录 {同步对象, 录时的活表代号}（hle_nvn.c nvnCommandBufferFenceSync）；夹具的同步对象视为游戏已 Initialize 过（没登记就登记）
    uint32_t g = sync_gen(sync); if (!g) g = sync_reg(sync);
    uint8_t *r = put(s, op, 16); const uint64_t g64 = g; memcpy(r, &sync, 8); memcpy(r + 8, &g64, 8);
}
static void after_marker(stream *s, float x) {
    p_alpha_ref *a = put(s, OP_ALPHA_REF, sizeof *a); a->ref = x; end(s);
}
static void submit_queue(stream *s, void *queue) {
    uint64_t h = (uint64_t)(uintptr_t)s->b;
    nvn_be_submit(queue, &h, 1);
}
static void wait_prior_submission(void) {
    sync_t sync = {0}; stream producer = {0}, consumer = {0};
    int queue_a, queue_b;
    nvn_unimpl_reset(); wait_calls = 0;
    put_sync(&producer, OP_FENCE_SYNC, &sync); end(&producer); submit_queue(&producer, &queue_a);
    uint64_t fence = 0; CHECK(sync_published(&sync, &fence));
    CHECK(g_npend == 1 && g_fdone < fence); // 已发布但没有完成证明
    put_sync(&consumer, OP_WAIT_SYNC, &sync); after_marker(&consumer, 0.25f); submit_queue(&consumer, &queue_b);
    CHECK(g_npend == 2 && g_pend[0].signal == fence && g_pend[1].signal > fence);
    CHECK(wait_calls == 0 && rp_S.alpha_ref == 0.25f);
    CHECK(nvn_unimpl_count("op", "OP_WAIT_SYNC") == 0 && nvn_unimpl_kinds() == 0);
    fake_complete(NVN_GPU_DONE_OK);
}
static void wait_same_submission(void) {
    sync_t sync = {0}; stream s = {0}; nvn_unimpl_reset(); wait_calls = 0;
    put_sync(&s, OP_FENCE_SYNC, &sync); put_sync(&s, OP_WAIT_SYNC, &sync); after_marker(&s, 0.5f);
    submit1(&s);
    uint64_t fence = 0; CHECK(sync_published(&sync, &fence));
    CHECK(g_npend == 1 && g_pend[0].signal == fence && g_fdone < fence);
    CHECK(wait_calls == 0 && rp_S.alpha_ref == 0.5f && nvn_unimpl_kinds() == 0);
    fake_complete(NVN_GPU_DONE_OK);
}
static void wait_invalid_or_external(void) {
    sync_t absent = {0}, external = {0}, already_signaled = {0}; stream s = {0};
    sync_publish_ext(&external, 0, (void *)(uintptr_t)1, 7);
    sync_publish(&already_signaled, 0); // 初始化自已完成的外部服务栅栏也有合法值 0
    nvn_unimpl_reset(); wait_calls = 0;
    put_sync(&s, OP_WAIT_SYNC, &absent); put_sync(&s, OP_WAIT_SYNC, NULL);
    put_sync(&s, OP_WAIT_SYNC, &external); put_sync(&s, OP_WAIT_SYNC, &already_signaled);
    after_marker(&s, 0.75f); submit1(&s);
    CHECK(nvn_unimpl_count("sync", "wait_sync_unpublished") == 2);
    CHECK(nvn_unimpl_count("sync", "wait_sync_external") == 1);
    CHECK(nvn_unimpl_count("op", "OP_WAIT_SYNC") == 0 && nvn_unimpl_kinds() == 2);
    CHECK(wait_calls == 0 && rp_S.alpha_ref == 0.75f);
    fake_complete(NVN_GPU_DONE_OK);
}
static void wait_failed_submission(void) {
    stream prior = {0}, failing = {0};
    end(&prior); submit1(&prior);
    const uint64_t completed = nvn_be_last_fence();
    fake_complete(NVN_GPU_DONE_OK);

    volatile uint32_t event = 19;
    volatile uint32_t *ptr = &event;
    const uint32_t value = 20;
    uint8_t *op = put(&failing, OP_SIGNAL_EVENT, 16);
    // 有回写副作用，禁止未完成时提前放行。put 已把 mode 清为 0。
    memcpy(op, &ptr, sizeof ptr);
    memcpy(op + 12, &value, sizeof value);
    sync_t sync = {0};
    put_sync(&failing, OP_FENCE_SYNC, &sync);
    end(&failing); submit1(&failing);
    uint64_t f = 0;
    CHECK(sync_published(&sync, &f) && f > completed);
    fail_on_wait = f;
    CHECK(nvn_be_wait(f, 0) == 0);
    // 失败回调完成了清理，等待仍然失败；此前成功的栅栏不受影响。
    CHECK(nvn_be_wait(f, UINT64_MAX) == -1);
    CHECK(g_fake_failed == f && event == 19);
    CHECK(nvn_be_wait(f, 0) == -1);
    CHECK(!rp_fence_done(f));
    CHECK(nvn_be_wait(completed, 0) == 1);
    g_fake_failed = 0;
}
static void wait_incomplete_readback(void) {
    const uint64_t base = (uint64_t)(uintptr_t)g_pmem;
    nvn_gpu_buf mirror = NULL;
    g_buf_cpu_auto = 1;
    stage_readback = 1;
    memset(g_pmem, 0x11, sizeof g_pmem);
    nvn_be_pool_add(g_pmem, sizeof g_pmem);
    nvn_be_sub_begin();
    CHECK(rp_buf_resolve(&g_fake_cmd, base, PG, &mirror, NULL) && mirror && mirror->cpu);
    if (!mirror || !mirror->cpu) return;
    memset(mirror->cpu, 0xaa, 4);
    CHECK(rp_post_gpu_write(base, 4));
    const uint64_t fence = nvn_be_sub_commit();
    const int before = g_red_lines;
    fake_complete(NVN_GPU_DONE_OK);  // record 承诺 4 字节，回调故意不交付。
    CHECK(g_red_lines == before + 1 && strstr(g_last_red, "回写暂存"));
    CHECK(!rp_fence_done(fence) && nvn_be_wait(fence, 0) == -1);
    CHECK(g_pmem[0] == 0x11 && rp_buf_gpu_write_pending(base, 4) == 0);

    volatile uint32_t event = 19;
    volatile uint32_t *ptr = &event;
    uint32_t value = 20;
    stream later = {0};
    uint8_t *op = put(&later, OP_SIGNAL_EVENT, 16);
    memcpy(op, &ptr, sizeof ptr);
    memcpy(op + 12, &value, sizeof value);
    end(&later); submit1(&later); fake_complete(NVN_GPU_DONE_OK);
    CHECK(event == 19 && g_red_lines == before + 1);
    CHECK(!rp_fence_done(nvn_be_last_fence()) && nvn_be_wait(nvn_be_last_fence(), 0) == -1);
    nvn_be_pool_del(g_pmem);
    nvn_be_shutdown_session();
    stage_readback = 0;
    submit1(&later); fake_complete(NVN_GPU_DONE_OK);
    CHECK(event == 20 && g_red_lines == before + 1);
    CHECK(rp_fence_done(nvn_be_last_fence()) && nvn_be_wait(nvn_be_last_fence(), 0) == 1);
}
int main(void) {
    wait_prior_submission(); wait_same_submission(); wait_invalid_or_external();
    wait_failed_submission();
    wait_error = NVN_GPU_E_DEVICE; wait_failed_submission();
    wait_incomplete_readback();
    printf("%s t_nvn_wait_sync：%d 项检查，%d 项不通\n", g_fail ? "✗" : "✓", g_checks, g_fail);
    return g_fail ? 1 : 0;
}
