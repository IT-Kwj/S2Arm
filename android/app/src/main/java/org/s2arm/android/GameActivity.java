package org.s2arm.android;

import android.content.Context;
import android.content.Intent;

/** One Activity/session per :game process; the existing native shutdown retires all guest resources. */
public final class GameActivity extends MainActivity {
    static final String LIFECYCLE_TEST_EXTRA = "s2arm.lifecycle_test";
    static final String TITLE_EXTRA = "s2arm.title_id";
    /** 库页起局时带上这款的显示名：游戏局的加载页显示它（不带就只显示「正在启动…」）。 */
    static final String NAME_EXTRA = "s2arm.game_name";
    /** 跳板回局的控制标记：bare intent 无 s2arm.* 会被 isLaunch 当起局、替换库局被
        判 mismatch stopGame；带它在 CONTROL_EXTRAS 里 → 控制 intent、不动会话（#1474）。 */
    static final String ICON_RESUME_EXTRA = "s2arm.icon_resume";

    /** 玩家在库页确认「结束当前游戏、启动另一款」：正在跑的那局收到后走正常收局（不在调试参数名单里，正式包可用）。 */
    static final String SWITCH_EXTRA = "org.s2arm.android.SWITCH_GAME";

    static Intent launch(Context context, Intent options, String titleId) {
        Intent intent = new Intent(context, GameActivity.class);
        if (options != null && options.getExtras() != null) intent.putExtras(options.getExtras());
        AndroidLdnSettings.copyToLaunch(context, intent);
        CommunityPatchSettings.copyToLaunch(context, intent, titleId);   // #528 第 13 项：这款的社区补丁选择（没选过不带）
        GameLanguageSettings.copyToLaunch(context, intent, titleId);     // 这款的游戏语言（跟随系统不带）
        intent.putExtra(TITLE_EXTRA, titleId);
        intent.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK);
        return intent;
    }

    /** #1474：跳板把 bare intent 投进缓存的 :game 进程、activity 已被裁只剩进程时——
        新起实例无 title 且进程无活会话 → 转库页；活会话或畸形 title 维持原红屏。 */
    static boolean libraryRoute(Intent intent, boolean sessionRunning) {
        return intent.getStringExtra(TITLE_EXTRA) == null && !sessionRunning;
    }

    static int runningPid(Context context) {
        android.app.ActivityManager manager = context.getSystemService(android.app.ActivityManager.class);
        java.util.List<android.app.ActivityManager.RunningAppProcessInfo> processes = manager.getRunningAppProcesses();
        if (processes != null) for (var process : processes)
            if ((context.getPackageName() + ":game").equals(process.processName)) return process.pid;
        return 0;
    }

    /** 调试收局转发：本类不导出，adb 的 am start（含 run-as）只进得了主进程的 MainActivity，那里没有游戏。
        主进程收到 s2arm.finish / s2arm.request_stop、:game 进程在跑时，转给那局（应用起自己的未导出 Activity 是允许的），
        只带这两个控制参数：不带 title，onNewIntent 按控制 intent 处理、不当起局。只在调试门开着时转——s2arm.finish
        不在调试参数名单里，正式包里外部应用不能借导出的 MainActivity 结束玩家正在玩的游戏。 */
    static boolean forwardStop(Context context, Intent intent) {
        if (intent == null || !DebugGate.open()) return false;
        Intent forward = new Intent(context, GameActivity.class);
        boolean any = false;
        if (intent.getBooleanExtra("s2arm.finish", false)) { forward.putExtra("s2arm.finish", true); any = true; }
        if (intent.hasExtra("s2arm.request_stop")) {
            forward.putExtra("s2arm.request_stop", intent.getIntExtra("s2arm.request_stop", 3));
            any = true;
        }
        if (!any || runningPid(context) == 0) return false;
        android.util.Log.i("S2Arm", "debug stop forwarded to the :game process");
        context.startActivity(forward.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK));
        return true;
    }
}
