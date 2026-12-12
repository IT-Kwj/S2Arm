// 上屏类测试（t_fps_limit / t_present_residency / t_present_settings）的被测窗口提到屏保层（12-12）：
//   门禁机的桌面有人在用是常态（维护者：桌面有人和 AI 在用，不能耽误门禁），桌面上别的 App 窗口盖住被测窗口时系统不回呈现回调，
//   一天 9 次「实际显示 0 次」红都是 occluded=1。提到屏保层（高于普通 App 窗口），别的窗口盖不住它；
//   只 orderFrontRegardless，不 makeKey / 不 activate，不抢键盘焦点、不打断正在用桌面的人。
//   每个测试进程只跑一格、几秒就退出，窗口随进程消失＝测完即复原。S2A_TEST_WINDOW_TOP=0 关（本机手调时用）。
//   调用方先声明 void *s2a_mac_front_layer(void)；在主线程调（生产窗口刚出图层、开测之前）
static void test_window_top(void) {
    const char *e = getenv("S2A_TEST_WINDOW_TOP");
    if (e && !strcmp(e, "0")) return;
    for (NSWindow *w in NSApp.windows) {
        if ((__bridge void *)w.contentView.layer != s2a_mac_front_layer()) continue;
        w.level = NSScreenSaverWindowLevel; [w orderFrontRegardless];
        printf("被测窗口提到屏保层（level %ld），不取键盘焦点；本进程 active=%d\n", (long)w.level, NSApp.isActive);
        fflush(stdout);
    }
}
