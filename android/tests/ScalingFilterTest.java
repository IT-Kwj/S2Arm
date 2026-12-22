// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.ArrayList;
import java.util.List;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * 「画质提升」外壳单测：逐档核「选项 → S2A_SCALING_FILTER」、旧「高画质 / 更省电」偏好的迁移、无效值，
 * 以及六种语言的下拉文案与 iOS 同名项逐字一致（第三档「锐利放大」是 iOS 那档去掉「（MetalFX）」，安卓走 EASU）。
 * 参数：android/app/src/main/res  ios/l10n
 */
public final class ScalingFilterTest {
    private static int checks;

    private static void eq(Object want, Object got, String what) {
        checks++;
        if (!want.equals(got)) throw new AssertionError(what + ": expected " + want + ", got " + got);
    }

    private static String read(Path p) throws Exception {
        return new String(Files.readAllBytes(p), StandardCharsets.UTF_8);
    }

    private static String androidString(String xml, String name) {
        Matcher m = Pattern.compile("<string name=\"" + name + "\">([^<]*)</string>").matcher(xml);
        if (!m.find()) throw new AssertionError("no string " + name);
        return m.group(1).replace("\\'", "'");
    }

    private static List<String> androidArray(String xml, String name) {
        Matcher m = Pattern.compile("<string-array name=\"" + name + "\">(.*?)</string-array>", Pattern.DOTALL).matcher(xml);
        if (!m.find()) throw new AssertionError("no string-array " + name);
        List<String> out = new ArrayList<>();
        Matcher it = Pattern.compile("<item>([^<]*)</item>").matcher(m.group(1));
        while (it.find()) out.add(it.group(1).replace("\\'", "'"));
        return out;
    }

    private static String ios(String strings, String key) {
        Matcher m = Pattern.compile("^\"" + Pattern.quote(key) + "\" = \"((?:[^\"\\\\]|\\\\.)*)\";", Pattern.MULTILINE).matcher(strings);
        if (!m.find()) throw new AssertionError("iOS has no " + key);
        return m.group(1);
    }

    public static void main(String[] args) throws Exception {
        // 逐档：下拉位置 → 存的值 → 起局环境变量值（期望值是后端 wsi_upscale_mode 认的四个字符串）
        String[] want = {"Bilinear", "Nearest", "Easu", "Fsr"};
        eq(want.length, ScalingFilter.VALUES.length, "four levels");
        for (int i = 0; i < want.length; i++) {
            String stored = ScalingFilter.value(i);
            eq(want[i], stored, "level " + i + " stored");
            eq(i, ScalingFilter.index(stored, false), "level " + i + " reads back");
            eq(i, ScalingFilter.index(stored, true), "level " + i + " wins over legacy high");
            eq(want[i], ScalingFilter.env(stored, false), "level " + i + " env");
        }
        // 没存过：旧「高画质」= 只 EASU（锐利放大），旧「更省电」/ 新装 = 标准
        eq("Easu", ScalingFilter.env(null, true), "legacy high quality");
        eq("Bilinear", ScalingFilter.env(null, false), "legacy saver / fresh install");
        // 存过的无效值（大小写不对、旧版本没有的档、空串）按标准，不透传给原生
        for (String bad : new String[] {"fsr", "MetalFX", "XEngine", "", " Fsr"}) eq("Bilinear", ScalingFilter.env(bad, true), "invalid " + bad);
        for (int bad : new int[] {-1, 4}) {
            checks++;
            try { ScalingFilter.value(bad); throw new AssertionError("accepted index " + bad); }
            catch (IllegalArgumentException expected) { }
        }
        // 六种语言：标题 + 四档文案与 iOS 同名项一致
        Path res = Path.of(args[0]), l10n = Path.of(args[1]);
        String[][] langs = {{"values", "en"}, {"values-zh", "zh-Hans"}, {"values-b+zh+Hant", "zh-Hant"},
                            {"values-es", "es"}, {"values-fr", "fr"}, {"values-ja", "ja"}};
        for (String[] l : langs) {
            String xml = read(res.resolve(l[0]).resolve("strings.xml"));
            String s = read(l10n.resolve(l[1] + ".lproj").resolve("S2ArmHost.strings"));
            eq(ios(s, "gfx.filter"), androidString(xml, "scaling_filter"), l[0] + " title");
            List<String> labels = androidArray(xml, "scaling_filter_labels");
            eq(ScalingFilter.VALUES.length, labels.size(), l[0] + " label count");
            String sharp = ios(s, "gfx.filter.metalfx").replace("（MetalFX）", "").replace(" (MetalFX)", "");
            List<String> iosLabels = List.of(ios(s, "gfx.filter.bilinear"), ios(s, "gfx.filter.nearest"), sharp, ios(s, "gfx.filter.fsr"));
            eq(iosLabels, labels, l[0] + " labels");
        }
        System.out.println("PASS ScalingFilterTest: " + checks + " checks");
    }
}
