// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
import SwiftUI
import AppKit

// 全站的底和面都在这里：柔光背景、无框列表行、选项块、提醒条、底线分页。
// 界面代码不自己画卡片框（LauncherStyleTests 会查）。

// ---- 柔光背景 ----

private struct LauncherGlowArtKey: EnvironmentKey { static var defaultValue: NSImage? { LauncherGlow.current } }
extension EnvironmentValues {
    /// 当前这款游戏的画面，窗口最外层给一次；整页和弹窗的底都从它取柔光，没有就用默认的深蓝
    package var launcherGlowArt: NSImage? {
        get { self[LauncherGlowArtKey.self] }
        set { self[LauncherGlowArtKey.self] = newValue }
    }
}

/// 整页和弹窗共用的底：游戏画面化开成一片柔光，压到够暗，上面不用再垫卡片也看得清字
package struct LauncherWindowMaterial: View {
    private let raised: Bool
    @Environment(\.launcherGlowArt) private var art
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    /// `raised`：弹窗比它下面那页亮一点点，看得出浮在上面
    package init(raised: Bool = false) { self.raised = raised }
    package var body: some View {
        let glow = art.flatMap(LauncherGlow.image)
        ZStack {
            LauncherPalette.background
            if let glow {
                Color.clear.overlay { Image(nsImage: glow).resizable().interpolation(.high).aspectRatio(contentMode: .fill) }
                    .clipped().id(ObjectIdentifier(glow)).transition(.opacity)
            } else {
                GeometryReader { g in
                    let r = max(g.size.width, g.size.height)
                    RadialGradient(colors: [Color(red: 0.13, green: 0.21, blue: 0.38), .clear], center: .init(x: 0.85, y: 0), startRadius: 0, endRadius: r * 0.9)
                    RadialGradient(colors: [Color(red: 0.08, green: 0.13, blue: 0.26), .clear], center: .init(x: 0, y: 1), startRadius: 0, endRadius: r * 0.8)
                }
            }
            LinearGradient(colors: [LauncherPalette.background.opacity(0.15), LauncherPalette.background.opacity(0.55)], startPoint: .top, endPoint: .bottom)
            if raised { Color.white.opacity(0.025) }
        }
        .animation(reduceMotion ? nil : .easeInOut(duration: 0.32), value: glow.map(ObjectIdentifier.init))
        .ignoresSafeArea()
        .allowsHitTesting(false)
        .accessibilityHidden(true)
    }
}

package extension View {
    /// 浮在页面或弹窗上的一层（下拉、选单、浮动提示、四键布局）：和弹窗同一套柔光，再亮一阶。不用系统材质和中性灰，那样会和周围不是一个色调
    func launcherFloatingSurface(radius: CGFloat = LauncherTheme.Metrics.cardRadius) -> some View {
        let shape = RoundedRectangle(cornerRadius: radius, style: .continuous)
        return background { LauncherWindowMaterial(raised: true).overlay(Color.white.opacity(0.04)).clipShape(shape) }
    }
}

/// 把一张封面化成柔光：缩到很小、糊开、压到固定亮度以下。每张图只算一次，之后只是放大一张小图
package enum LauncherGlow {
    /// 当前这款的画面。独立窗口（手柄面板、悬停提示、小横幅）不在主窗口的视图树里，环境传不过去，从这里取
    package static var current: NSImage?
    /// 化开以后最亮的地方也不超过这个亮度：纯白封面上，次要文字的对比度仍够 4.5:1
    package static let peak: Float = 0.34
    private static let width = 48, height = 27
    private static let cache: NSCache<NSImage, NSImage> = { let c = NSCache<NSImage, NSImage>(); c.countLimit = 32; return c }()

    package static func image(_ source: NSImage) -> NSImage? {
        if let done = cache.object(forKey: source) { return done }
        guard let cg = source.cgImage(forProposedRect: nil, context: nil, hints: nil), let made = blurred(cg) else { return nil }
        let image = NSImage(cgImage: made, size: NSSize(width: width, height: height))
        cache.setObject(image, forKey: source)
        return image
    }

    package static func blurred(_ cg: CGImage) -> CGImage? {
        var bytes = [UInt8](repeating: 0, count: width * height * 4)
        let space = CGColorSpace(name: CGColorSpace.sRGB)!, info = CGImageAlphaInfo.noneSkipLast.rawValue
        let fit = max(CGFloat(width) / CGFloat(cg.width), CGFloat(height) / CGFloat(cg.height))
        let size = CGSize(width: CGFloat(cg.width) * fit, height: CGFloat(cg.height) * fit)
        let drawn = bytes.withUnsafeMutableBytes { raw -> Bool in
            guard let context = CGContext(data: raw.baseAddress, width: width, height: height, bitsPerComponent: 8, bytesPerRow: width * 4, space: space, bitmapInfo: info) else { return false }
            context.interpolationQuality = .high
            context.draw(cg, in: CGRect(x: (CGFloat(width) - size.width) / 2, y: (CGFloat(height) - size.height) / 2, width: size.width, height: size.height))
            return true
        }
        guard drawn else { return nil }
        var channels = (0..<3).map { c in (0..<width * height).map { Float(bytes[$0 * 4 + c]) / 255 } }
        for c in 0..<3 { for _ in 0..<3 { channels[c] = box(channels[c], radius: 4, step: 1, line: width, count: height, next: width); channels[c] = box(channels[c], radius: 4, step: width, line: height, count: width, next: 1) } }
        let brightest = channels.compactMap { $0.max() }.max() ?? 0
        let scale = brightest > peak ? peak / brightest : 1
        for i in 0..<width * height { for c in 0..<3 { bytes[i * 4 + c] = UInt8(min(max(channels[c][i] * scale, 0), 1) * 255) }; bytes[i * 4 + 3] = 255 }
        guard let provider = CGDataProvider(data: Data(bytes) as CFData) else { return nil }
        return CGImage(width: width, height: height, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: width * 4, space: space,
                       bitmapInfo: CGBitmapInfo(rawValue: info), provider: provider, decode: nil, shouldInterpolate: true, intent: .defaultIntent)
    }

    /// 沿一个方向取平均，边上重复最外那一格
    private static func box(_ v: [Float], radius: Int, step: Int, line: Int, count: Int, next: Int) -> [Float] {
        var out = v
        for l in 0..<count {
            for i in 0..<line {
                var sum: Float = 0
                for k in -radius...radius { sum += v[l * next + min(max(i + k, 0), line - 1) * step] }
                out[l * next + i * step] = sum / Float(2 * radius + 1)
            }
        }
        return out
    }
}

// ---- 列表 ----

/// 一行（或一个选项块）：平时没有框，指到时亮白框加一层淡底；选中的选项块底色一直留着，不靠框来分
private struct LauncherHighlight: ViewModifier {
    let selected: Bool
    let interactive: Bool
    let radius: CGFloat
    var rest: Color = .clear
    @Environment(\.isEnabled) private var enabled
    @State private var hovered = false
    func body(content: Content) -> some View {
        let shape = RoundedRectangle(cornerRadius: radius, style: .continuous)
        let hot = hovered && interactive && enabled
        content
            .background(selected ? LauncherTheme.Colors.active : hot ? LauncherTheme.Colors.hover : rest, in: shape)
            .overlay(shape.strokeBorder(hot ? LauncherTheme.Colors.focus : .clear, lineWidth: LauncherTheme.Focus.hoverWidth).allowsHitTesting(false))
            .contentShape(shape)
            .onHover { hovered = $0 }
            .animation(.easeOut(duration: 0.12), value: hovered)
    }
}

package extension View {
    /// 列表里的一行：文字、分隔线和标题共用同一条左右缘，只有指到时的亮框往两侧伸出去。放在 `launcherList()` 里；行与行之间放 `CardDivider()`。
    ///   选中由行里的勾选框 / 圆点表示，不垫底色：底色比分隔线宽，看起来就是没对齐
    ///   `interactive`：整行就是一个按钮（展开、勾选）时才给；右边有按钮、下拉、开关的行不给，亮框在那个控件上
    func launcherRow(interactive: Bool = false, vertical: CGFloat = LauncherTheme.Space.medium) -> some View {
        frame(maxWidth: .infinity, alignment: .leading)
            .padding(.horizontal, LauncherTheme.Metrics.rowInset).padding(.vertical, vertical)
            .modifier(LauncherHighlight(selected: false, interactive: interactive, radius: LauncherTheme.Focus.rowRadius))
    }

    /// 装行的一列：把行左右那点留白抵回去，行里的字就和上面的标题对齐
    func launcherList() -> some View { padding(.horizontal, -LauncherTheme.Metrics.rowInset) }

    /// 下拉、按键格这类自己画底的控件：指到时和按钮一样亮白框
    func launcherControlHover() -> some View {
        modifier(LauncherHighlight(selected: false, interactive: true, radius: LauncherTheme.Metrics.controlRadius))
    }

    /// 并排的几个选项（安装方式、出包平台）：一层淡底，没有框；指到和选中的样子和列表行一样
    func launcherTile(selected: Bool = false, interactive: Bool = true) -> some View {
        modifier(LauncherHighlight(selected: selected, interactive: interactive, radius: LauncherTheme.Metrics.cardRadius, rest: LauncherTheme.Colors.card))
    }

    /// 要用户看一眼或动手的话：左边一道色条。琥珀 = 要你处理，红 = 出错了；别的内容不用
    func launcherNotice(_ color: Color = LauncherPalette.warning) -> some View {
        frame(maxWidth: .infinity, alignment: .leading)
            .padding(.leading, LauncherTheme.Space.large).padding(.vertical, LauncherTheme.Space.small)
            .overlay(alignment: .leading) { Capsule(style: .circular).fill(color).frame(width: 3).accessibilityHidden(true) }
    }
}

/// 一组内容：标题（右边可以放这一组的动作）、一条细线、内容。不画框
package struct LauncherSection<Actions: View, Content: View>: View {
    let title: String
    let note: String
    let actions: Actions
    let content: Content
    package init(_ title: String, note: String = "", @ViewBuilder actions: () -> Actions, @ViewBuilder content: () -> Content) {
        self.title = title; self.note = note; self.actions = actions(); self.content = content()
    }
    package var body: some View {
        VStack(alignment: .leading, spacing: LauncherTheme.Space.medium) {
            ViewThatFits(in: .horizontal) {   // 放不下时动作换到标题下面
                HStack(spacing: LauncherTheme.Space.large) { heading.frame(idealWidth: 280, maxWidth: .infinity, alignment: .leading); actions }
                VStack(alignment: .leading, spacing: LauncherTheme.Space.medium) { heading; actions }
            }
            Rectangle().fill(LauncherTheme.Colors.border).frame(height: 1).accessibilityHidden(true)
            content
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }
    private var heading: some View {
        VStack(alignment: .leading, spacing: LauncherTheme.Space.xSmall) {
            Text(title).launcherLabel()
            if !note.isEmpty { Text(LauncherCopy.note(note)).font(LauncherTheme.TypeStyle.caption).foregroundStyle(LauncherTheme.Colors.tertiary).fixedSize(horizontal: false, vertical: true) }
        }
    }
}

package extension LauncherSection where Actions == EmptyView {
    init(_ title: String, note: String = "", @ViewBuilder content: () -> Content) { self.init(title, note: note, actions: { EmptyView() }, content: content) }
}

// ---- 分页 ----

/// 分页名下面那条线：首页的分类和弹窗里的分页同一条
package struct LauncherTabUnderline: View {
    let on: Bool
    package init(_ on: Bool) { self.on = on }
    package var body: some View {
        Capsule(style: .circular).fill(on ? LauncherTheme.Colors.text : .clear).frame(height: 2).accessibilityHidden(true)
    }
}

/// 同一个弹窗里切换几页：图标 + 字，选中的那页字变白、下面一条线。在一行设置里选一个值用 LauncherSegmented
package struct LauncherTabs: View {
    let options: [(value: String, label: String)]
    let selection: String
    let idPrefix: String
    let symbols: [String: String]
    let dots: [String: Color]
    let choose: (String) -> Void
    @State private var hovered: String?
    /// `idPrefix` + 值 = 手柄和辅助功能用的编号；`dots`：字后面的状态点
    package init(options: [(value: String, label: String)], selection: String, idPrefix: String, symbols: [String: String] = [:],
                 dots: [String: Color] = [:], choose: @escaping (String) -> Void) {
        self.options = options; self.selection = selection; self.idPrefix = idPrefix; self.symbols = symbols; self.dots = dots; self.choose = choose
    }
    package var body: some View {
        HStack(spacing: LauncherTheme.Space.section) {
            ForEach(options, id: \.value) { o in
                let on = o.value == selection
                Button { withAnimation(.easeOut(duration: 0.15)) { choose(o.value) } } label: {
                    HStack(spacing: 6) {
                        if let symbol = symbols[o.value] { Image(systemName: symbol).font(.system(size: LauncherTheme.IconSize.button, weight: .semibold)).accessibilityHidden(true) }
                        ZStack {   // 加重的字一直占着宽度，换页时旁边的不挪
                            Text(o.label).font(LauncherTheme.TypeStyle.section).hidden()
                            Text(o.label).font(on ? LauncherTheme.TypeStyle.section : LauncherTheme.TypeStyle.body)
                        }
                        .lineLimit(1).minimumScaleFactor(0.85)
                        if let dot = dots[o.value] { Circle().fill(dot).frame(width: 6, height: 6) }
                    }
                    .foregroundStyle(on || hovered == o.value ? LauncherTheme.Colors.text : LauncherTheme.Colors.secondary)
                    .frame(height: LauncherControl.height)
                    .overlay(alignment: .bottom) { LauncherTabUnderline(on) }
                    .contentShape(Rectangle())
                }
                .controllerButtonStyle(.plain)
                .controllerID(idPrefix + o.value).accessibilityIdentifier(idPrefix + o.value)
                .accessibilityAddTraits(on ? .isSelected : [])
                .onHover { hovered = $0 ? o.value : (hovered == o.value ? nil : hovered) }
            }
        }
    }
}
