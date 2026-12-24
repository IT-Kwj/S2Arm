// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
import SwiftUI
import NXLauncher

struct ControllerFaceMappingEditor: View {
    static let width: CGFloat = 356   // 比面板（380）两边各窄一点，看得出是浮在上面的一层
    @ObservedObject var store: ControllerFaceMapStore
    let family: ControllerFaceFamily
    let lang: String   // 界面语言代码（Lang.code），文案走 l10n 的 s2arm.controller.faceMap.*
    private func t(_ key: String) -> String { NS2LauncherController.text("s2arm.controller.faceMap." + key, lang) }
    private var mapping: ControllerFaceMapping { store.mapping(for: family) }

    /// 「四键布局」选单：默认（照键上字母）、另一种常见布局（非任天堂手柄 = Switch 布局右键确认；任天堂手柄 = Xbox 布局下键确认）、
    ///   自定义。自定义不是一种排列：四键不等于前两种时自动显示成它；选它本身不改键位
    private var presets: [(value: String, mapping: ControllerFaceMapping)] {
        [("default", .identity), family == .nintendo ? ("xbox", .xboxPosition(for: family)) : ("switch", .switchPosition(for: family))]
    }
    private var layoutSelection: String { presets.first { $0.mapping == mapping }?.value ?? "custom" }

    var body: some View {
        // 对照清单：左列是手里这只手柄的键，右列是游戏里当成哪个键，和别的设置一样一行一项、右边改。
        //   共用范围和游戏内怎么看收在标题旁的 ⓘ 里
        VStack(alignment: .leading, spacing: LauncherTheme.Space.small) {
            HStack(spacing: LauncherTheme.Space.xSmall) {
                Text(t("title")).font(LauncherTheme.TypeStyle.section).lineLimit(1).minimumScaleFactor(0.85).accessibilityAddTraits(.isHeader)
                LauncherInfoTip(text: t(family == .nintendo ? "sharedNintendo" : "sharedOther") + "\n" + t("hint"), id: "controller.face.info")
                Spacer(minLength: LauncherTheme.Space.small)
                LauncherDropdown(options: presets.map { ($0.value, t("layout." + $0.value)) } + [("custom", t("layout.custom"))],
                                 selection: layoutSelection, label: t("title"), fill: true, artwork: nil) { value in
                    if let preset = presets.first(where: { $0.value == value }) { store.set(preset.mapping, for: family) }
                }
                .frame(width: Self.choiceWidth).controllerID("controller.face.layout")
            }
            VStack(spacing: 0) {
                divider
                HStack(spacing: 0) {
                    Text(t("columnPad")); Spacer(minLength: LauncherTheme.Space.small)
                    Text(t("columnGame")).frame(width: Self.choiceWidth, alignment: .leading)
                }
                .font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary).lineLimit(1).padding(.top, LauncherTheme.Space.medium).padding(.bottom, LauncherTheme.Space.xSmall)
                ForEach(0..<4, id: \.self) { source in
                    if source > 0 { divider }
                    binding(source)
                }
            }
            if let problem = store.problem {
                Text(t("problem").replacingOccurrences(of: "{0}", with: problem)).font(LauncherTheme.TypeStyle.caption).foregroundStyle(LauncherPalette.danger)
                    .fixedSize(horizontal: false, vertical: true)
            }
        }.accessibilityElement(children: .contain).accessibilityIdentifier("controller.face-mapping")
    }
    private static let choiceWidth: CGFloat = 144
    private var divider: some View { Rectangle().fill(LauncherTheme.Colors.divider).frame(height: 1).accessibilityHidden(true) }
    private func binding(_ source: Int) -> some View {
        HStack(spacing: 0) {
            ControllerFaceButton(family: family, source: source, size: 28)
            Spacer(minLength: LauncherTheme.Space.small)
            LauncherDropdown(options: ControllerFaceMapping.labels.enumerated().map { (String($0.offset), $0.element) },
                selection: String(mapping.target(for: source)), label: family.label(source: source), fill: true,
                artwork: { value in AnyView(ControllerFaceButton(family: .nintendo, source: Int(value) ?? 0, size: 28)
                    .overlay(Circle().strokeBorder(LauncherTheme.Colors.borderStrong))) }) { target in
                if let target = Int(target) { store.set(mapping.assigning(source: source, to: target), for: family) }
            }.frame(width: Self.choiceWidth).controllerID("controller.face.\(source)")
        }
        .padding(.vertical, LauncherTheme.Space.xSmall)
    }
}
