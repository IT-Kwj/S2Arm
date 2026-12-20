// 宿主单测：android/native/nvn/nvn_vk_pass_dep.h（通道外部依赖只挡片元后，开通道前哪些情况必须补一道到顶点阶段的屏障）。
// 期望按 Vulkan 同步语义手算：顶点前各阶段要读的东西，此前有写、而且这些写还没经过一道到顶点阶段的屏障，就必须补。
#include <stdio.h>
#include "nvn_vk_pass_dep.h"

static int fails, checks;
#define CHECK(id, cond) do { checks++; if (!(cond)) { printf("FAIL %s: %s\n", id, #cond); fails++; } } while (0)

#ifdef TEST_PD_SLOTS
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
typedef uintptr_t VkCommandBuffer;
static _Atomic int phase;
static void pause_after_lookup(void) {
    atomic_store(&phase, 1);
    while (atomic_load(&phase) != 2) sched_yield();
}
#include "pd_slots.inc"
static void *competing_registration(void *unused) {
    (void)unused;
    while (atomic_load(&phase) != 1) sched_yield();
    for (unsigned i=2; i<=PD_SLOTS+1; ++i) {
        pd_register_val(i, 0);
        pd_frag_clear(i);
        pd_note_cb(i, NVK_PD_W_XFER);
    }
    atomic_store(&phase, 2);
    return NULL;
}
static void check_slot_ownership(void) {
    pthread_t worker;
    pd_register_val(1, NVK_PD_W_XFER);
    if (pthread_create(&worker, NULL, competing_registration, NULL)) { fails++; return; }
    pd_clear_bits(1, NVK_PD_W_XFER);
    pthread_join(worker, NULL);
    CHECK("原命令缓冲仍然持有槽", pd_get(1)==0);
    for (unsigned i=2; i<=PD_SLOTS+1; ++i) {
        CHECK("并发命令缓冲的顶点写未被误清", pd_get(i) & NVK_PD_W_XFER);
        CHECK("并发命令缓冲的片元写未被误清", pd_frag_get(i) & NVK_PD_W_XFER);
    }
    CHECK("槽满保守处理", pd_get(PD_SLOTS+1)==PD_ALL);
    pd_unregister(1);
    pd_register_val(PD_SLOTS+2, NVK_PD_W_ATTACH);
    CHECK("回收后重新注册", pd_get(PD_SLOTS+2)==NVK_PD_W_ATTACH && pd_get(1)==PD_ALL);
}
#endif

int main(void) {
#ifdef TEST_PD_SLOTS
    check_slot_ownership();
#endif
    // ① 传输写顶点缓冲（上传 / 拷贝）后紧接着画：顶点输入要读 → 必须补
    { nvk_pd_track t = {0}; nvk_pd_note_write(&t, NVK_PD_W_XFER);
      CHECK("①", nvk_pd_pass_begin(&t, NVK_PD_U_VTX_INPUT | NVK_PD_U_VS_BUF) == 1); }
    // ② 计算写间接参数后画：取间接参数要读 → 必须补
    { nvk_pd_track t = {0}; nvk_pd_note_write(&t, NVK_PD_W_COMPUTE);
      CHECK("②", nvk_pd_pass_begin(&t, NVK_PD_U_INDIRECT | NVK_PD_U_VTX_INPUT) == 1); }
    // ③ 顶点着色器采样上一个通道的附件：上一通道收时记了附件写 → 必须补
    { nvk_pd_track t = {0}; nvk_pd_pass_end(&t, 0);
      CHECK("③", nvk_pd_pass_begin(&t, NVK_PD_U_VTX_INPUT | NVK_PD_U_VS_TEX) == 1); }
    // ④ 不用补：后处理链，上一通道只写了附件，这一通道顶点阶段只读顶点 / 常量缓冲、不采样贴图（采样在片元，外部依赖照旧挡）
    { nvk_pd_track t = {0}; nvk_pd_pass_end(&t, 0);
      CHECK("④", nvk_pd_pass_begin(&t, NVK_PD_U_VTX_INPUT | NVK_PD_U_VS_BUF) == 0); }

    // 其余边界
    // ⑤ 什么写都没有：不补
    { nvk_pd_track t = {0}; CHECK("⑤", nvk_pd_pass_begin(&t, NVK_PD_U_UNKNOWN | NVK_PD_U_VS_WRITE | NVK_PD_U_VS_TEX) == 0); }
    // ⑥ 用法没看全：只要有待可见的写就补（按最坏算）
    { nvk_pd_track t = {0}; nvk_pd_pass_end(&t, 0); CHECK("⑥", nvk_pd_pass_begin(&t, NVK_PD_U_UNKNOWN) == 1); }
    // ⑦ 顶点前着色器有写：和此前的附件写也要排先后 → 补
    { nvk_pd_track t = {0}; nvk_pd_pass_end(&t, 0); CHECK("⑦", nvk_pd_pass_begin(&t, NVK_PD_U_VS_WRITE) == 1); }
    // ⑧ 上一通道片元有存储写（如写存储缓冲），这一通道顶点读缓冲 → 补；只写附件则 ④ 不补
    { nvk_pd_track t = {0}; nvk_pd_pass_end(&t, 1); CHECK("⑧", nvk_pd_pass_begin(&t, NVK_PD_U_VS_BUF) == 1); }
    // ⑨ 补过一次就清零：紧接着再开一个只读顶点缓冲的通道，此间没有新写 → 不再补
    { nvk_pd_track t = {0}; nvk_pd_note_write(&t, NVK_PD_W_XFER);
      int a = nvk_pd_pass_begin(&t, NVK_PD_U_VTX_INPUT); int b = nvk_pd_pass_begin(&t, NVK_PD_U_VTX_INPUT);
      CHECK("⑨", a == 1 && b == 0); }
    // ⑩ 游戏屏障（落成 full_barrier，能到顶点阶段）之后此前的写都可见 → 不补
    { nvk_pd_track t = {0}; nvk_pd_note_write(&t, NVK_PD_W_XFER | NVK_PD_W_COMPUTE); nvk_pd_note_vertex_barrier(&t);
      CHECK("⑩", nvk_pd_pass_begin(&t, NVK_PD_U_VTX_INPUT | NVK_PD_U_INDIRECT) == 0); }
    // ⑪ 附件写被后来的传输写叠上：附件 + 传输都待可见，这一通道只读顶点缓冲 → 因传输写要补
    { nvk_pd_track t = {0}; nvk_pd_pass_end(&t, 0); nvk_pd_note_write(&t, NVK_PD_W_XFER);
      CHECK("⑪", nvk_pd_pass_begin(&t, NVK_PD_U_VTX_INPUT) == 1); }
    // ⑫ 链式后处理：连续 5 个通道都只写附件、顶点阶段都不采样 → 一次都不补（这正是排空省下来的地方）
    { nvk_pd_track t = {0}; int n = 0;
      for (int i = 0; i < 5; i++) { n += nvk_pd_pass_begin(&t, NVK_PD_U_VTX_INPUT | NVK_PD_U_VS_BUF); nvk_pd_pass_end(&t, 0); }
      CHECK("⑫", n == 0); }

    // ⑬ 只写图像的传输（贴图上传 / 清图）：图像不会被当顶点 / 索引 / 间接参数 / 常量缓冲读到，顶点前阶段只读缓冲 → 不补；
    //   顶点前着色器采样图像 → 补；写缓冲的传输照旧挡顶点输入
    { nvk_pd_track t = {0}; nvk_pd_note_write(&t, NVK_PD_W_XFER_IMG);
      CHECK("⑬a", nvk_pd_pass_begin(&t, NVK_PD_U_VTX_INPUT | NVK_PD_U_INDIRECT | NVK_PD_U_VS_BUF) == 0);
      CHECK("⑬b", nvk_pd_pass_begin(&t, NVK_PD_U_VS_TEX) == 1);
      nvk_pd_note_write(&t, NVK_PD_W_XFER);
      CHECK("⑬c", nvk_pd_pass_begin(&t, NVK_PD_U_VTX_INPUT) == 1); }
    // ⑭ 只写图像的传输遇到顶点前着色器写 / 用法没看全：一律补
    { nvk_pd_track t = {0}; nvk_pd_note_write(&t, NVK_PD_W_XFER_IMG); CHECK("⑭a", nvk_pd_pass_begin(&t, NVK_PD_U_VS_WRITE) == 1);
      nvk_pd_note_write(&t, NVK_PD_W_XFER_IMG); CHECK("⑭b", nvk_pd_pass_begin(&t, NVK_PD_U_UNKNOWN) == 1); }
    // ⑮ 可留到通道里再补的写正好是附件写和只写图像的传输两种（后端 pd_pass_begin 按这个掩码决定先不补）
    CHECK("⑮", NVK_PD_W_IMG_ONLY == (NVK_PD_W_ATTACH | NVK_PD_W_XFER_IMG) && !(NVK_PD_W_IMG_ONLY & (NVK_PD_W_XFER | NVK_PD_W_COMPUTE | NVK_PD_W_GSTORE)));

    // ⑯ 只读深度模板留在原通道（nvk_fb_read_keep_ds）。位：颜色 bit0..7、深度模板 bit8。期望按「留下后与当前只读面完全一致才留」手算。
    { const uint16_t DS = 1u << 8, C0 = 1u << 0, C1 = 1u << 1;
      // a 典型乒乓：当前只读深度，本笔不采样不写深度 → 留，不拆
      CHECK("⑯a", nvk_fb_read_keep_ds(DS, 0, 0) == DS);
      // b 本笔写深度（深度测试 + 写，或模板有写）→ 不留，按重建结果拆回可写
      CHECK("⑯b", nvk_fb_read_keep_ds(DS, 0, DS) == 0);
      // c 本笔只写颜色、不碰深度 → 留
      CHECK("⑯c", nvk_fb_read_keep_ds(DS, 0, C0 | C1) == DS);
      // d 当前通道深度可写（不在只读态）→ 不凭空进只读
      CHECK("⑯d", nvk_fb_read_keep_ds(0, 0, 0) == 0 && nvk_fb_read_keep_ds(C0, 0, 0) == 0);
      // e 本笔本来就采样深度 → 原样
      CHECK("⑯e", nvk_fb_read_keep_ds(DS, DS, 0) == DS && nvk_fb_read_keep_ds(0, DS | C0, 0) == (DS | C0));
      // f 颜色面变了、反正要拆：不带只读深度进新通道
      CHECK("⑯f", nvk_fb_read_keep_ds(DS | C0, 0, 0) == 0 && nvk_fb_read_keep_ds(DS, C1, 0) == C1);
      // g 颜色只读面不变、只差深度 → 留
      CHECK("⑯g", nvk_fb_read_keep_ds(DS | C0, C0, C1) == (DS | C0)); }

    if (fails) { printf("nvk_pass_dep_test：%d / %d 条不通过\n", fails, checks); return 1; }
    printf("PASS: nvk_pass_dep %d 条\n", checks);
    return 0;
}
