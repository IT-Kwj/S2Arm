// 帧间隔工作组按读数进组 / 退组的判定（#3041 D-PTW9：系统把整个进程挪下性能核，USER_INTERACTIVE 的编码线程也只有 3% 在性能核；
//   诊断库 7583 局里各版本约 5–6% 的局如此）。纯函数，不碰系统接口：运行时在 runtime/src/thread.c s2a_wg_window 每个 10 秒能耗窗调一次，单测直接调。
// 为什么不常开（thread.c wg_on 注释、s2a_qos.h ③ 的真机读数）：工作组把成员线程钉在性能核高频，10-30 一款 60 帧的 2D 游戏同 60 帧整机 1.69 → 2.47 W；
//   2 个性能核的 iPhone 上 CPU 多花的功率由系统从 GPU 扣回，吃 GPU 的款帧率反降。所以只在「帧赶不上、进程被挪下性能核、瓶颈在 CPU」三条同时成立的窗口进组，
//   帧稳住连续几窗就退出，把功率还给 GPU。
#pragma once

enum {
    S2A_WG_MIN_FRAMES = 30,   // 窗口里帧数不到这个不判（菜单 / 加载 / 后台，读数没意义）
    S2A_WG_CALM_WINDOWS = 3,  // 在组里连续这么多窗慢帧 < 退组线就退
};
#define S2A_WG_ENTER_SLOW 0.20     // 进组：慢帧（> 1.5 个帧周期）占比超过它
#define S2A_WG_ENTER_PSHARE 0.10   // 且进程 CPU 时间里性能核占比低于它（被挪下性能核）
#define S2A_WG_ENTER_GPU 0.60      // 且 GPU 忙占墙钟低于它（瓶颈在 CPU；GPU 忙读不到时不看这一条）
#define S2A_WG_LEAVE_SLOW 0.02     // 退组线

typedef struct { int in, calm; } s2a_wg_guard;

// 一个窗口的读数 → 动作：1 进组、-1 退组、0 不变。frames = 窗口里上屏帧数，slow = 其中慢帧数；pshare = 性能核占进程 CPU 时间的比例；
// gpu = GPU 忙 / 墙钟（< 0 = 读不到）
static inline int s2a_wg_guard_step(s2a_wg_guard *g, int frames, int slow, double pshare, double gpu) {
    if (frames < S2A_WG_MIN_FRAMES) return 0;
    double sf = (double)slow / frames;
    if (!g->in) {
        if (sf > S2A_WG_ENTER_SLOW && pshare < S2A_WG_ENTER_PSHARE && (gpu < 0 || gpu < S2A_WG_ENTER_GPU)) { g->in = 1; g->calm = 0; return 1; }
        return 0;
    }
    g->calm = sf < S2A_WG_LEAVE_SLOW ? g->calm + 1 : 0;
    if (g->calm >= S2A_WG_CALM_WINDOWS) { g->in = 0; g->calm = 0; return -1; }
    return 0;
}
