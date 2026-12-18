// 预热调度：把「首次使用才做」的准备工作（程序读盘/解析/建设备对象、管线创建）从回放线程搬到
// 一个有界后台线程，按上一局留下的清单在开局陆续准备；真实绘制在自己的 owner 缓存里直接命中。
//
// 蓝本：iOS graphics/nvn/gfx/nvn/nvn_mtl.m 的 warm_start / warm_prepare（:9097 / :8973，清单预热在
// 后台、首帧不等；DM_PSO_BG_THREADS 缺省 2 路）+ pso_pend（异步建管线）。
// 路数：上一局清单（程序 / 管线，有先后依赖、量小）由这一条预热线程按记录顺序做；包内规范配方（整包、冷编数分钟）交并行预热池
//   （nvk_gpl_warm.inc，与 GPL 子库预热同一套线程：路数 = 大核数 − 1、上限 4，nice 5，停局统一收齐；让路只靠配方自己的 300 毫秒规矩，
//   不用 GPL 那套「首遇排队就整体等 / 效率 <0.65 降到 1 路」——12-18 实测照用时开局 0.1 秒降到 1 路、实战中首遇一直排队，20 分钟只建 827 / 5355），
//   这条线程只等它建完再收尾落盘。
// 理由（12-18 真机，8 核安卓手机，同一开局状态 + 同一套定时按键路线：首启 → 教学 → 实战连打）：原先「游戏已占 3 核以上、两路以上抢核」
//   的前提不成立——游戏进程 CPU 实测 2.2–2.4 核 / 8 核。前 10 分钟绘制路上首遇建管线 >100 毫秒：配方一路建 125 份；
//   并池 4 路两局 51 / 52 份（20 分钟 51 / 52 份、有 >100 毫秒帧的 5 秒窗 27 / 234、33 / 232，帧率中位 59.4，第一局配方 5349 份 492 秒建完）；
//   另起独立 4 路的写法同条件一局 51 份、慢窗 26 / 231——两种写法持平，所以并进已有的池，不另养一套线程。
//
// 本模块只做时序：每条工作由 nvk_prog_warm_build / nvk_pipe_warm_build 在自己的 owner 里完成，
// 代际、去重、停局拒绝都在那两个模块里。预热线程不发命令、不碰回放状态（rp_S）、不提交。
//
// 生命周期：会话 open 成功后 start（幂等）；Stop / 收尾前 stop（请停 + 有界 join + 清单落盘 +
// 后台静默确认）。预热跑完自然退出，之后再 start 不再起线程。
// 开关：debug.s2a.nvk_warm = 0 关（缺省 1）。进度日志走 nvn_plat_log，前缀 "warm"。
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

void nvk_warm_start(void);     // 幂等；会话 open 之后调用
// 幂等；Stop / 收尾之前调用。**有界**：交互调用方只在统一截止（≤500 ms）内等「静默 + 清单落盘完成」，
// 落盘由预热线程自己执行，这里绝不做文件 IO、绝不等文件锁或慢盘。
//   返回 0 = 已静默且落盘完成；1 = 预算内没完成（后台线程继续收尾，旧文件保留，迟到结果由各 owner 丢弃）。
int  nvk_warm_stop(void);
int  nvk_warm_active(void);    // 1 = 预热线程还活着

// 验收读数：预热线程这一局做了多少、为什么退出。
struct nvk_warm_totals {
    uint64_t prog_built, prog_failed;   // 程序：发布成功 / 失败
    uint64_t pipe_built, pipe_failed;   // 管线：建好 / 失败
    uint64_t ms;                        // 预热线程存活毫秒数
    int why;                            // 0 = 清单跑完 / 1 = Stop / 2 = 关闭（debug.s2a.nvk_warm=0）/ 3 = 无清单
};
void nvk_warm_totals(struct nvk_warm_totals *out);
// 宿主读的进度 s2a_warm_progress（局内菜单「后台预热 a/b + 首遇 n」）在 nvn_warm.c 实现；声明与结构只有一份，
//   在 graphics/nvn/gfx/nvn/nvn_warm.h（与 iOS 同名同义）。JNI 出口：bridge.cpp NativeBridge.warmProgress

#ifdef __cplusplus
}
#endif
