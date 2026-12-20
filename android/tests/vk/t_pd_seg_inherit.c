// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
#include "t_pd_reopen_exact.c"
#ifdef PUBLISH_OBSERVER
int segment_ok(nvn_gpu_cmd c, int hit, int k) {
    const unsigned end=k==OVERLAP ? 0 : NVK_PD_W_ATTACH | (k==STORE ? NVK_PD_W_GSTORE : 0);
    return c->pd_inherited==hit && c->gstore_cs_dirty==(!hit || k==STORE) &&
           pd_get(c->cb)==(hit ? end : PD_ALL) && !atomic_load(&g_pd_inherit_valid);
}
int insert_submit(void) {
    pthread_mutex_lock(&g_submit_mu);
    VkResult r=vkQueueSubmit(g.queue,0,NULL,VK_NULL_HANDLE);
    pthread_mutex_unlock(&g_submit_mu);
    return r==VK_SUCCESS;
}
#else
int segment_ok(nvn_gpu_cmd c, int hit, int k);
int insert_submit(void);
static nvn_gpu_cmd next_segment(nvn_gpu_cmd c, int k, nvn_gpu_tex a, nvn_gpu_view av) {
    if (k==OVERLAP) nvn_gpu_barrier(c,~0u);
    atomic_store(&hold,1);
    submit(c,1);
    if (k==INSERT) CHECK(insert_submit(), "insert");
    c=begin_cmd();
    int hit=inherit && k!=INSERT;
    CHECK(segment_ok(c,hit,k), "segment state hit=%d",hit);
    if (k!=STORE && exact) CHECK(publish_stamped(c,a)==(hit && k!=OVERLAP),"generation hit=%d",hit);
    // 0x32 自身的计算/传输发布也能接上通道出口依赖。直接采样单独检验代次传递。
    if (k==DIRECT) return c;
    if (k==LATE) CHECK(insert_submit(), "late insert");
    if (k==OVERLAP) {
        nvn_gpu_cmd pre=begin_cmd();
        CHECK(segment_ok(pre,0,k), "concurrent begin");
        // 主段已继承空表，前置段才写 A。主段没有可触发重开的 pending，靠提交点补交。
        nvn_gpu_pass_desc pass={.w=N,.h=N,.layers=1,.ncolor=1};
        pass.color[0].view=av; pass.color[0].load=NVN_GPU_LOAD_CLEAR;
        pass.color[0].store=NVN_GPU_STORE_STORE; pass.color[0].clear.f[1]=pass.color[0].clear.f[3]=1;
        nvn_gpu_pass_begin(pre,&pass);
        nvn_gpu_pass_end(pre);
        submit(pre,2);
        return c;
    }
    struct publish_state before=publish_snapshot(c);
    nvn_gpu_barrier(c,0x32);
    struct publish_state after=publish_snapshot(c);
    unsigned publish=split && hit && k!=STORE;
    CHECK(after.owed==publish && (!diag || after.barriers-before.barriers==1+publish),
          "publish route expected=%u",publish);
    return c;
}
#endif
