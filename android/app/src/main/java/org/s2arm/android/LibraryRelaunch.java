// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

import android.app.Activity;
import android.content.Intent;
import android.os.Bundle;
import android.os.Handler;
import android.view.View;
import android.view.ViewGroup;
import android.widget.FrameLayout;
import java.util.function.Consumer;

/**
 * 库页这一半的换程序 / 同程序重启（ProgramRelaunch）：上一局要求重新起局时，等它的进程退出，按它交来的起局参数（同一款、带序号）重新起局；
 * 20 秒还没退就如实说。交来的参数从库页 intent 上取下，之后玩家在库页点别的款不会带上序号。
 * 单列一个类：它连着加载页（MainActivity.loadPage）与 ProgramRelaunch（android.system），库页的导入单测（android/tests/game_library_import_test.py）
 * 只编库页本身，这里换成桩。
 */
final class LibraryRelaunch {
    private final Activity page;
    private final Handler ui;
    private final Consumer<String> say;    // 状态行照常说一句
    private final Consumer<String> fail;   // 状态行标红说原因
    private View cover;   // 重新起局时盖住库页；回到库页 / 没起成时撤掉

    LibraryRelaunch(Activity page, Handler ui, Consumer<String> say, Consumer<String> fail) {
        this.page = page; this.ui = ui; this.say = say; this.fail = fail;
    }

    /** 库页每次回到前台调一次（新建或 onNewIntent 之后都走到这里；取一次就从 intent 上摘掉）。 */
    void ifAsked() {
        Intent intent = page.getIntent();
        Bundle next = intent == null ? null : intent.getBundleExtra(ProgramRelaunch.LIBRARY_EXTRA);
        if (next == null) { hideCover(); return; }
        intent.removeExtra(ProgramRelaunch.LIBRARY_EXTRA);
        page.setIntent(intent);
        String titleId = next.getString(GameActivity.TITLE_EXTRA);
        if (titleId == null) { android.util.Log.e("S2Arm", "【红】Relaunch request without a title id"); return; }
        Intent options = new Intent();
        options.putExtras(next);
        String name = next.getString(GameActivity.NAME_EXTRA, titleId);
        say.accept(page.getString(R.string.library_relaunch_waiting, name));
        // 等旧进程退出的这一段（真机约 1.5 秒）不露出库页：盖一张和游戏加载页同样子的「正在重新启动…」，玩家看到的是
        //   游戏 → 加载页 → 游戏；新一局的加载页接着说同一句。没起成（超时 / 起局失败）就撤掉，露出状态行里的原因
        hideCover();
        cover = MainActivity.loadPage(page, next.getString(GameActivity.NAME_EXTRA), R.string.load_restarting);
        ((ViewGroup) page.findViewById(android.R.id.content)).addView(cover, new FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT));
        waitThenRelaunch(options, titleId, name, 0);
    }

    private void hideCover() {
        if (cover == null) return;
        ((ViewGroup) cover.getParent()).removeView(cover);
        cover = null;
    }

    private void waitThenRelaunch(Intent options, String titleId, String name, int tries) {
        if (page.isDestroyed()) return;
        if (GameActivity.runningPid(page) == 0) {
            try {
                page.startActivity(GameActivity.launch(page, options, titleId).addFlags(Intent.FLAG_ACTIVITY_NO_ANIMATION), ProgramRelaunch.quietStart(page));
            } catch (RuntimeException error) {
                android.util.Log.e("S2Arm", "Game relaunch failed: " + error);
                hideCover();
                fail.accept(PlayerError.text(page, R.string.player_err_start, error));
            }
            return;
        }
        if (tries >= 40) {
            hideCover();
            fail.accept(page.getString(R.string.library_relaunch_timeout, name));
            return;
        }
        ui.postDelayed(() -> waitThenRelaunch(options, titleId, name, tries + 1), 500);
    }
}
