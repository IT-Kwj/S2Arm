// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

import android.content.Context;
import android.content.SharedPreferences;
import android.util.Log;
import java.io.File;
import java.io.IOException;
import java.nio.file.Files;
import java.nio.file.LinkOption;

/**
 * 包身份从应用号换成程序本体号（#3306）后，按旧号存的每款设置跟着迁到新号：社区补丁、满屏、帧率、游戏语言（SharedPreferences，
 * 值都是字符串）与震动档位（files/game_rumble/<号>）。存档根与事务目录由 GameInstall.migrateIdentity 在装包锁里迁。
 * 口径同存档：新号上已经有的不覆盖（玩家在新号上改过的为准），迁过去的从旧号删掉；旧号上没有的不动。
 */
final class GameIdentityPrefs {
    private GameIdentityPrefs() {}

    static final String[] PREFS = {
        CommunityPatchSettings.PREFS, CommunityPatchSettings.FULLSCREEN, CommunityPatchSettings.FPS, GameLanguageSettings.PREFS };

    /** 返回迁了几项（日志用）。from / to 为空或相同什么都不做。 */
    static int migrate(Context context, String from, String to) {
        if (context == null || from == null || to == null || from.isEmpty() || from.equalsIgnoreCase(to)) return 0;
        int moved = 0;
        for (String name : PREFS) {
            SharedPreferences p = context.getSharedPreferences(name, Context.MODE_PRIVATE);
            String v = p.getString(from, null);
            if (v == null) continue;
            if (p.getString(to, null) == null) { p.edit().putString(to, v).remove(from).apply(); moved++; }
        }
        File oldRumble = GameRumble.file(context.getFilesDir(), from), newRumble = GameRumble.file(context.getFilesDir(), to);
        if (oldRumble != null && newRumble != null && Files.isRegularFile(oldRumble.toPath(), LinkOption.NOFOLLOW_LINKS)
                && !Files.exists(newRumble.toPath(), LinkOption.NOFOLLOW_LINKS)) {
            try { Files.move(oldRumble.toPath(), newRumble.toPath()); moved++; }
            catch (IOException e) { Log.i("S2Arm", "Rumble setting for " + from + " was not migrated: " + e.getMessage()); }
        }
        if (moved > 0) Log.i("S2Arm", "Per-game settings migrated " + from + " -> " + to + ": " + moved);
        return moved;
    }
}
