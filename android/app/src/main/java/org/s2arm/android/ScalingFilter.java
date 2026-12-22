// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

/**
 * 玩家「画质提升」（同 iOS 设置里的同名项，四档同名同序）：设置页选的档位 → 宿主创建前设的 S2A_SCALING_FILTER。
 * 存在 display 偏好 {@link #PREF}（字符串，存的就是环境变量值）；游戏进程起局时由 MainActivity 读、经
 * NativeBridge.configureScalingFilter 设，后端上屏按它定放大模式（android/native/nvn/backend_vulkan_wsi.inc wsi_upscale_mode）：
 * Bilinear = 缩放拷贝双线性、Nearest = 最近邻（2D 游戏）、Easu = 只 EASU（锐利放大）、Fsr = EASU + RCAS 锐化（AMD FSR 1）。
 * 旧版只有「高画质 / 更省电」两档（布尔偏好 {@link #LEGACY_PREF}，高画质 = 只 EASU）：没存过新档位时按它迁过来，玩家原来的选择不变。
 * 纯 Java，不碰 Android 类，单测 android/tests/ScalingFilterTest.java 逐档核。
 */
final class ScalingFilter {
    static final String PREF = "scaling_filter";
    static final String LEGACY_PREF = "quality_high";
    /** 设置页下拉的顺序 = R.array.scaling_filter_labels 的顺序（单测逐语言核项数和 iOS 文案）。 */
    static final String[] VALUES = {"Bilinear", "Nearest", "Easu", "Fsr"};
    static final int STANDARD = 0, SHARP = 2;

    private ScalingFilter() { }

    /** 存过的档位（没存过为 null）+ 旧布尔偏好 → 下拉里的位置。存过的值不在四档里按「标准」（同 iOS：无效值清除）。 */
    static int index(String stored, boolean legacyHigh) {
        if (stored == null) return legacyHigh ? SHARP : STANDARD;
        for (int i = 0; i < VALUES.length; i++) if (VALUES[i].equals(stored)) return i;
        return STANDARD;
    }

    /** 起局要设的 S2A_SCALING_FILTER（每次都显式设，不留给原生缺省）。 */
    static String env(String stored, boolean legacyHigh) {
        return VALUES[index(stored, legacyHigh)];
    }

    /** 下拉第 which 项 → 要存的偏好值。 */
    static String value(int which) {
        if (which < 0 || which >= VALUES.length) throw new IllegalArgumentException("scaling filter index " + which);
        return VALUES[which];
    }
}
