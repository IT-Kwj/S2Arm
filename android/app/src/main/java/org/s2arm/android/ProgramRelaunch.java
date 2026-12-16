// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

import android.content.Context;
import android.content.Intent;
import android.os.Bundle;
import android.system.ErrnoException;
import android.system.Os;
import java.io.File;

/**
 * 换程序 / 同程序重启（游戏 ExecuteProgram / RestartProgram；多程序合集与会自己重启的单款）。
 * 安卓不做进程内重建：原生 s2a_host_restart（host_android.c）发停局 S2A_HOST_STOP_RELAUNCH、detail = 下一局序号；
 * :game 按正常收局结束，收局前把原局的起局参数加上序号交给库页（主进程），库页等旧进程退出后照这些参数重新起局。
 * ExecuteProgram 的序号、上一序号与 UnpopToUserChannel 的数据由服务层写进通道交接文件（services ChannelHandoff.cs），新进程起局读回。
 */
final class ProgramRelaunch {
    /** 这一局起哪一支程序（0 = 根，n = programs/&lt;n&gt;/）。 */
    static final String PROGRAM_EXTRA = "s2arm.program_index";
    /** 这一局是上一局要求的重新起局（通道交接文件留着给服务层读）。 */
    static final String RELAUNCHED_EXTRA = "s2arm.relaunched";
    /** :game → 库页：要重新起局，值是原局的起局参数（Bundle，已带上序号）。 */
    static final String LIBRARY_EXTRA = "org.s2arm.android.RELAUNCH";
    static final int STOP_RELAUNCH = 4;   // runtime/include/s2a_hostapi.h S2A_HOST_STOP_RELAUNCH
    static final int MAX_PROGRAMS = 16;   // runtime/include/s2a_programs.h
    static final String HANDOFF_ENV = "S2A_CHANNEL_HANDOFF";   // services ChannelHandoff.Variable
    static final String HANDOFF_FILE = "channel_handoff.bin";

    private ProgramRelaunch() {}

    static int program(Intent intent) {
        return intent == null ? 0 : intent.getIntExtra(PROGRAM_EXTRA, 0);
    }

    /** 停局 detail → 下一局序号；不是 0..15 的十进制数回 -1。 */
    static int parse(String detail) {
        if (detail == null || detail.isEmpty() || detail.length() > 2) return -1;
        for (int i = 0; i < detail.length(); i++) if (detail.charAt(i) < '0' || detail.charAt(i) > '9') return -1;
        int n = Integer.parseInt(detail);
        return n < MAX_PROGRAMS ? n : -1;
    }

    /** :game 起宿主前调一次：告诉服务层交接文件在哪；不是重新起局的话删掉残留（上一次换程序没走完留下的），不让它冒充这一局的通道。 */
    static void apply(File cacheDir, Intent intent) throws ErrnoException {
        File handoff = new File(cacheDir, HANDOFF_FILE);
        if (intent == null || !intent.getBooleanExtra(RELAUNCHED_EXTRA, false)) {
            if (handoff.exists() && !handoff.delete()) android.util.Log.w("S2Arm", "Cannot delete stale channel handoff " + handoff);
        }
        Os.setenv(HANDOFF_ENV, handoff.getAbsolutePath(), true);
    }

    /** 原局起局参数 + 序号 → 新一局的起局参数（同一款、同样的设置，只换序号并标明是重新起局）。 */
    static Bundle nextLaunch(Intent game, int program) {
        Bundle extras = game != null && game.getExtras() != null ? new Bundle(game.getExtras()) : new Bundle();
        extras.remove(GameActivity.SWITCH_EXTRA);
        extras.remove(GameResume.EXTRA);
        extras.putInt(PROGRAM_EXTRA, program);
        extras.putBoolean(RELAUNCHED_EXTRA, true);
        return extras;
    }

    /**
     * 换程序两跳（:game → 库页、库页 → 新 :game）的起页选项：不放系统的切换动画（vivo 等会把旧页缩成卡片滑走、新页滑进来；
     * 两页不在同一个任务里，是跨任务切换，只给 0 号动画资源拦不住，两跳的 intent 还要带 FLAG_ACTIVITY_NO_ANIMATION），
     * 起页的系统启动窗（Splash Screen）只铺纯色，不放图标；纯色取各页主题的 windowSplashScreenBackground（values-v31/styles.xml：
     * 库页同 App 底色、游戏页黑）。没设时系统按缺省铺白底，真机录屏里换程序时白屏闪约 0.4 秒、正常起局白屏约 1 秒。
     */
    static Bundle quietStart(Context context) {
        android.app.ActivityOptions options = android.app.ActivityOptions.makeCustomAnimation(context, 0, 0);
        if (android.os.Build.VERSION.SDK_INT >= 33) options.setSplashScreenStyle(android.window.SplashScreen.SPLASH_SCREEN_STYLE_SOLID_COLOR);
        return options.toBundle();
    }

    /** :game 收局前发给库页的 intent。 */
    static Intent toLibrary(Context context, Intent game, int program) {
        Intent library = new Intent(context, LibraryActivity.class);
        library.putExtra(LIBRARY_EXTRA, nextLaunch(game, program));
        library.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK | Intent.FLAG_ACTIVITY_SINGLE_TOP | Intent.FLAG_ACTIVITY_NO_ANIMATION);
        return library;
    }
}
