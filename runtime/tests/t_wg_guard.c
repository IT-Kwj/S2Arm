// 帧间隔工作组按读数进组 / 退组（runtime/include/s2a_wg_guard.h）单测：期望值按阈值手算（进组：慢帧 > 20%、性能核占比 < 10%、GPU 忙 < 60%；
//   退组：连续 3 窗慢帧 < 2%；窗口帧数 < 30 不判），不由被测实现推出。
#include "../include/s2a_wg_guard.h"
#include <stdio.h>
static int fails, checks;
#define CK(c, ...) do { checks++; if (!(c)) { fails++; printf("✗ "); printf(__VA_ARGS__); printf("\n"); } } while (0)
int main(void) {
    s2a_wg_guard g = {0};
    // ① 玩家 D-PTW9 那种窗口：300 帧里 120 慢（40%）、性能核 2%、GPU 忙 31% → 进组
    CK(s2a_wg_guard_step(&g, 300, 120, 0.02, 0.31) == 1 && g.in, "① 被挪下性能核、CPU 瓶颈：进组");
    // ② 在组里：慢帧 1%（3/300）连续 2 窗不退，第 3 窗退
    CK(s2a_wg_guard_step(&g, 300, 3, 0.60, 0.40) == 0, "② 第 1 窗平稳：不退");
    CK(s2a_wg_guard_step(&g, 300, 3, 0.60, 0.40) == 0, "② 第 2 窗平稳：不退");
    CK(s2a_wg_guard_step(&g, 300, 3, 0.60, 0.40) == -1 && !g.in, "② 第 3 窗平稳：退组");
    // ③ 平稳计数中途被打断（慢帧 3% ≥ 2%）要重数
    g = (s2a_wg_guard){0}; s2a_wg_guard_step(&g, 300, 120, 0.02, 0.31);
    s2a_wg_guard_step(&g, 300, 3, 0.6, 0.4); s2a_wg_guard_step(&g, 300, 3, 0.6, 0.4);
    CK(s2a_wg_guard_step(&g, 300, 9, 0.6, 0.4) == 0 && g.in && g.calm == 0, "③ 慢帧 3%%：平稳计数清零、仍在组");
    CK(s2a_wg_guard_step(&g, 300, 3, 0.6, 0.4) == 0 && s2a_wg_guard_step(&g, 300, 3, 0.6, 0.4) == 0 && s2a_wg_guard_step(&g, 300, 3, 0.6, 0.4) == -1, "③ 重数满 3 窗才退");
    // ④ 不进组的反例（各差一条）
    g = (s2a_wg_guard){0};
    CK(s2a_wg_guard_step(&g, 300, 60, 0.02, 0.31) == 0, "④ 慢帧正好 20%%（不超过）：不进");
    CK(s2a_wg_guard_step(&g, 300, 120, 0.10, 0.31) == 0, "④ 性能核占比正好 10%%（不低于）：不进");
    CK(s2a_wg_guard_step(&g, 300, 120, 0.02, 0.60) == 0, "④ GPU 忙 60%%（瓶颈在 GPU）：不进");
    CK(s2a_wg_guard_step(&g, 300, 120, 0.65, 0.31) == 0, "④ 性能核占比 65%%（同型号正常局那样在性能核上）：不进");
    CK(s2a_wg_guard_step(&g, 29, 29, 0.0, 0.1) == 0 && !g.in, "④ 窗口只有 29 帧：不判");
    // ⑤ GPU 读不到（-1）时只看前两条
    CK(s2a_wg_guard_step(&g, 300, 120, 0.02, -1) == 1, "⑤ GPU 读不到：慢帧 + 性能核两条成立就进");
    // ⑥ 在组里窗口帧数不足：不计平稳、不退
    CK(s2a_wg_guard_step(&g, 10, 0, 0.6, 0.4) == 0 && g.in && g.calm == 0, "⑥ 在组里窗口 10 帧：不计平稳");
    printf("%s t_wg_guard：%d 条判据，%d 条不符\n", fails ? "✗" : "✓", checks, fails);
    return fails != 0;
}
