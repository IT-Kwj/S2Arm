// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
package org.s2arm.android;

import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.nio.file.Path;
import java.util.HashSet;
import java.util.Set;
import java.util.regex.Matcher;
import java.util.regex.Pattern;

/**
 * 手柄四键布局（PadFace，#528 第 10 项「按键自定义配置」打底）的宿主回归。期望按 Mac 的口径手写：
 * - 预设同 Mac ControllerFaceMapping.swift：switchPosition = 任天堂 0xe4 / 其余 0xb1；xboxPosition = 任天堂 0xb1 / 其余 0xe4；
 *   面板上每组列「默认」+ 另一种常见布局（其余手柄 Switch、任天堂手柄 Xbox），同 ControllerFaceMappingEditor.swift；
 * - Mac input_test.m 的三组读数：0xe4 / 0xb1 / 0x4e 下按源 A / B / X / Y 分别出 {1,2,4,8} / {2,1,8,4} / {4,8,1,2}；
 * - 改键（assigning）：24 种排列 × 4 个实体键 × 4 个目标，结果仍是排列、这个键按出目标、原来按出目标的键换到这个键原来的目标、另两个不动；
 *   任意两种排列之间最多改 3 次就到（编辑器够用）；
 * - 位置：任天堂手柄 A 右 B 下 X 上 Y 左；其余手柄 A 下 B 右 X 左 Y 上（安卓键码按位置，MainActivity 记成 Switch 位置序 右 / 下 / 上 / 左 = 位 0..3）；
 * - 文案：pad_face_custom / editor_title / shared_* 中英逐字等于 Mac launchers/macos/frontend/l10n 的 s2arm.controller.faceMap.*。
 * 排列字节本身对共用头 s2a_pad_face.h 的逐值比对在 pad_face_reference_test.py（C 程序当参照）。
 * 参数：res 目录、Mac l10n 目录。
 */
public final class PadFaceTest {
    private static int checks;
    private static void eq(Object got, Object want, String what) { checks++; if (!want.equals(got)) throw new AssertionError(what + ": got " + got + " want " + want); }
    private static void demand(boolean ok, String what) { checks++; if (!ok) throw new AssertionError(what); }

    private static String xml(Path res, String dir, String name) throws Exception {
        String s = new String(Files.readAllBytes(res.resolve(dir).resolve("strings.xml")), StandardCharsets.UTF_8);
        Matcher m = Pattern.compile("<string name=\"" + name + "\">([^<]*)</string>").matcher(s);
        if (!m.find()) throw new AssertionError(dir + " has no " + name);
        return m.group(1).replace("\\'", "'").replace("&amp;", "&");
    }
    private static String mac(Path l10n, String lang, String key) throws Exception {
        String s = new String(Files.readAllBytes(l10n.resolve(lang + ".json")), StandardCharsets.UTF_8);
        Matcher m = Pattern.compile("\"" + Pattern.quote(key) + "\"\\s*:\\s*\"((?:[^\"\\\\]|\\\\.)*)\"").matcher(s);
        if (!m.find()) throw new AssertionError(lang + ".json has no " + key);
        return m.group(1).replace("\\\"", "\"");
    }

    public static void main(String[] args) throws Exception {
        // 预设（同 Mac switchPosition / xboxPosition）
        eq(PadFace.preset(PadFace.AUTO, false), 0xe4, "auto, other pads");
        eq(PadFace.preset(PadFace.AUTO, true), 0xe4, "auto, Nintendo pads");
        eq(PadFace.preset(PadFace.SWITCH, false), 0xb1, "Switch layout, other pads = 0xb1");
        eq(PadFace.preset(PadFace.SWITCH, true), 0xe4, "Switch layout, Nintendo pads = their printed letters");
        eq(PadFace.preset(PadFace.XBOX, false), 0xe4, "Xbox layout, other pads = their printed letters");
        eq(PadFace.preset(PadFace.XBOX, true), 0xb1, "Xbox layout, Nintendo pads = 0xb1");
        eq(PadFace.presets(false)[1], PadFace.SWITCH, "panel for other pads: default + Switch layout");
        eq(PadFace.presets(true)[1], PadFace.XBOX, "panel for Nintendo pads: default + Xbox layout");
        eq(PadFace.presets(false)[0], PadFace.AUTO, "panel starts with default");
        eq(PadFace.layoutOf(0xe4, false), PadFace.AUTO, "0xe4 reads as auto");
        eq(PadFace.layoutOf(0xe4, true), PadFace.AUTO, "0xe4 reads as auto on Nintendo pads too");
        eq(PadFace.layoutOf(0xb1, false), PadFace.SWITCH, "0xb1 on other pads = Switch layout");
        eq(PadFace.layoutOf(0xb1, true), PadFace.XBOX, "0xb1 on Nintendo pads = Xbox layout");
        eq(PadFace.layoutOf(0x4e, false), PadFace.CUSTOM, "anything else = custom");

        // 存值：没存过 / 不合法 → 按老的 padFace 预设换算（两组同一个预设）；合法就用存的；两组各管各的
        eq(java.util.Arrays.toString(PadFace.stored(-1, -1, PadFace.AUTO)), "[228, 228]", "nothing saved, padFace auto → 0xe4 / 0xe4");
        eq(java.util.Arrays.toString(PadFace.stored(-1, -1, PadFace.SWITCH)), "[177, 228]", "nothing saved, padFace switch → 0xb1 / 0xe4");
        eq(java.util.Arrays.toString(PadFace.stored(-1, -1, PadFace.XBOX)), "[228, 177]", "nothing saved, padFace xbox → 0xe4 / 0xb1");
        eq(java.util.Arrays.toString(PadFace.stored(0x4e, -1, PadFace.XBOX)), "[78, 177]", "saved other group kept, Nintendo group from padFace");
        eq(java.util.Arrays.toString(PadFace.stored(0x00, 0x4e, PadFace.SWITCH)), "[177, 78]", "invalid saved other group falls back, Nintendo group kept");

        // Mac input_test.m 的三组读数（按源 A / B / X / Y）
        int[][] macWant = {{1, 2, 4, 8}, {2, 1, 8, 4}, {4, 8, 1, 2}};
        int[] macMaps = {0xe4, 0xb1, 0x4e};
        for (int l = 0; l < 3; l++)
            for (int k = 0; k < 4; k++) eq(PadFace.apply(1 << k, macMaps[l]), macWant[l][k], "Mac reading map " + Integer.toHexString(macMaps[l]) + " source " + k);
        eq(PadFace.apply((1 << 7) | (1 << 2), 0xe4), (1 << 7) | 4, "shoulders and other bits pass through");

        // 排列：0..255 里恰好 24 个
        Set<Integer> perms = new HashSet<>();
        for (int m = 0; m < 256; m++) if (PadFace.valid(m)) perms.add(m);
        eq(perms.size(), 24, "24 permutations");
        for (int bad : new int[]{-1, 256, 0x100 | 0xe4}) demand(!PadFace.valid(bad), "out of range is not a permutation: " + bad);

        // 改键：对调
        for (int map : perms)
            for (int s = 0; s < 4; s++)
                for (int t = 0; t < 4; t++) {
                    int next = PadFace.assigning(map, s, t);
                    demand(PadFace.valid(next), "assigning keeps a permutation");
                    eq(PadFace.target(next, s), t, "the key now presses its new target");
                    int displaced = PadFace.source(map, t);   // 原来按出 t 的实体键
                    eq(PadFace.target(next, displaced), PadFace.target(map, s), "the displaced key takes the old target");
                    for (int o = 0; o < 4; o++)
                        if (o != s && o != displaced) eq(PadFace.target(next, o), PadFace.target(map, o), "other keys untouched");
                }
        // 任意两种排列之间最多改 3 次（依次把实体键 0、1、2 改到目标排列里的位置）
        for (int from : perms)
            for (int to : perms) {
                int now = from;
                for (int s = 0; s < 3; s++) now = PadFace.assigning(now, s, PadFace.target(to, s));
                eq(now, to, "reach " + Integer.toHexString(to) + " from " + Integer.toHexString(from) + " in three edits");
            }

        // 位置与源编号
        int[] nintendoPos = {PadFace.RIGHT, PadFace.BOTTOM, PadFace.TOP, PadFace.LEFT}, otherPos = {PadFace.BOTTOM, PadFace.RIGHT, PadFace.LEFT, PadFace.TOP};
        for (int s = 0; s < 4; s++) {
            eq(PadFace.position(s, true), nintendoPos[s], "Nintendo printed letter " + s + " position");
            eq(PadFace.position(s, false), otherPos[s], "system letter " + s + " position");
        }
        // MainActivity 记的位置序：右 = 位 0、下 = 1、上 = 2、左 = 3（KEYCODE_BUTTON_B → 0、A → 1、Y → 2、X → 3）
        int[] bitOfPosition = new int[4];
        bitOfPosition[PadFace.RIGHT] = 0; bitOfPosition[PadFace.BOTTOM] = 1; bitOfPosition[PadFace.TOP] = 2; bitOfPosition[PadFace.LEFT] = 3;
        for (boolean nintendo : new boolean[]{false, true})
            for (int s = 0; s < 4; s++)
                eq(PadFace.sources(1 << bitOfPosition[PadFace.position(s, nintendo)], nintendo), 1 << s,
                    (nintendo ? "Nintendo" : "other") + " pad: the key at source " + s + "'s position reads as source " + s);
        eq(PadFace.sources(0xfff0 | 15, false), 15, "sources keeps only the face bits");

        // 文案对 Mac
        Path res = Path.of(args[0]), l10n = Path.of(args[1]);
        String[][] fromMac = {{"pad_face_custom", "layout.custom"}, {"pad_face_editor_title", "title"},
            {"pad_face_shared_nintendo", "sharedNintendo"}, {"pad_face_shared_other", "sharedOther"}};
        for (String[] p : fromMac) {
            eq(xml(res, "values-zh", p[0]), mac(l10n, "zh", "s2arm.controller.faceMap." + p[1]), "zh " + p[0] + " = Mac " + p[1]);
            eq(xml(res, "values", p[0]), mac(l10n, "en", "s2arm.controller.faceMap." + p[1]), "en " + p[0] + " = Mac " + p[1]);
        }
        for (String own : new String[]{"pad_face_direction", "pad_face_custom_edit", "pad_face_target", "pad_face_pos_top", "pad_face_pos_bottom", "pad_face_pos_left", "pad_face_pos_right"})
            for (String dir : new String[]{"values-zh", "values"}) demand(!xml(res, dir, own).isEmpty(), dir + " " + own);
        for (String dir : new String[]{"values-zh", "values"}) {
            String row = xml(res, dir, "pad_face_row"), pick = xml(res, dir, "pad_face_pick");
            demand(row.contains("%1$s") && row.contains("%2$s") && row.contains("%3$s"), dir + " pad_face_row has three slots");
            demand(pick.contains("%1$s") && pick.contains("%2$s"), dir + " pad_face_pick has two slots");
        }
        System.out.println("PASS PadFaceTest: " + checks + " checks");
    }
}
