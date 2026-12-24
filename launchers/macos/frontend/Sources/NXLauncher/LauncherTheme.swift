// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
import AppKit
import SwiftUI

package enum LauncherCopy {
    /// UI descriptions omit a final full stop; log and data strings keep their original bytes.
    package static func note(_ text: String) -> String {
        let value = text.trimmingCharacters(in: .whitespacesAndNewlines)
        if value.hasSuffix("。") || (value.hasSuffix(".") && !value.hasSuffix("...")) { return String(value.dropLast()) }
        return value
    }

    /// The system transform converts characters only; these make the words match the Traditional Chinese buttons (匯出, 設定…). Longer words first.
    private static let hantWords: [(String, String)] = [
        ("啓", "啟"), ("里", "裡"), ("公裡", "公里"), ("裡程", "里程"), ("文件夾", "資料夾"), ("文件", "檔案"), ("導出", "匯出"), ("導入", "匯入"), ("導進", "匯進"),
        ("設置", "設定"), ("登錄", "登入"), ("緩存", "快取"), ("菜單", "選單"), ("圖標", "圖示"), ("主屏", "主畫面"), ("默認", "預設"), ("軟件", "軟體"),
        ("數據線", "傳輸線"), ("數據", "資料"), ("顯卡", "顯示卡"), ("手柄", "手把"),
    ]

    /// Release content ships only as {zh-Hans, en}: Traditional Chinese is converted from the Simplified text, other languages read English.
    package static func released(_ item: [String: Any], language: String) -> String {
        let hans = item["zh-Hans"] as? String ?? ""
        switch language {
        case "zh-Hans", "zh": return hans
        case "zh-Hant":
            let hant = hans.applyingTransform(StringTransform("Hans-Hant"), reverse: false) ?? hans
            return hantWords.reduce(hant) { $0.replacingOccurrences(of: $1.0, with: $1.1) }
        default: return item["en"] as? String ?? hans
        }
    }
}

/// The Home palette and typeface, with one scale for every utility page and sheet.
package enum LauncherTheme {
    /// 间距只用这几档；其他数字先归到最近一档（LauncherStyleTests 会查）
    package enum Space {
        /// 标题和旁边的 ⓘ：点按范围自己已经带了留白
        package static let info: CGFloat = 2
        package static let xSmall: CGFloat = 4
        package static let small: CGFloat = 8
        package static let medium: CGFloat = 12
        package static let large: CGFloat = 16
        package static let xLarge: CGFloat = 20
        package static let section: CGFloat = 24
        package static let page: CGFloat = 32
        package static let wide: CGFloat = 48
    }
    /// 圆角：小零件、控件、卡片、整块面板各一档；胶囊用 Capsule(style: .circular)
    package enum Radius {
        package static let small: CGFloat = 6
        package static let control: CGFloat = 10
        package static let card: CGFloat = 14
        package static let large: CGFloat = 20
    }
    /// 图标：按旁边放什么选，不按「想醒目一点」选
    package enum IconSize {
        /// 箭头、关闭、角标里的小图形
        package static let tiny: CGFloat = 10
        /// 跟着 12~13 点说明文字
        package static let small: CGFloat = 12
        /// 按钮里
        package static let button: CGFloat = 14
        /// 列表行、卡片打头
        package static let row: CGFloat = 18
        /// 结果标题前的状态图标，和标题字差不多高
        package static let status: CGFloat = 22
        /// 空状态、引导页；全站最大就到这里
        package static let large: CGFloat = 32
    }
    package enum Metrics {
        package static let settingsWidth: CGFloat = 820
        package static let formWidth: CGFloat = 680
        package static let compactWidth: CGFloat = 560
        /// 整页内容（作业进度、手机总控台）的最大宽度：大窗口里进度条和说明不拉成一整条
        package static let pageWidth: CGFloat = 860
        package static let settingsHeight: CGFloat = 700
        package static let readingPaneHeight: CGFloat = 320
        package static let readingPaneMinHeight: CGFloat = 80
        package static let cardRadius: CGFloat = Radius.card
        /// 列表行左右的留白：指到时的亮框比文字宽出这么多
        package static let rowInset: CGFloat = Space.medium
        /// 进度条全站一样细
        package static let progressHeight: CGFloat = 4
        /// 首页卡片上的进度条占卡片宽度的多少；放在字的正下方
        package static let cardProgress: CGFloat = 0.56
        package static let controlRadius: CGFloat = Radius.control
        package static let controlHeight: CGFloat = 36
        package static let prominentControlHeight: CGFloat = 48
        package static let controlWidth: CGFloat = 220
        package static let compactChoiceWidth: CGFloat = 124
        package static let switchWidth: CGFloat = 40
        package static let switchHeight: CGFloat = 24
        package static let navigationWidth: CGFloat = 300
        /// 顶栏左边让开窗口的红绿灯
        package static let trafficLights: CGFloat = 90
        package static let stepMark: CGFloat = 24   // 步骤的编号圆圈
        package static let libraryInset: CGFloat = 48
        package static let actionMinWidth: CGFloat = 80
        package static let icon: CGFloat = IconSize.row
        /// 结果标题前的状态图标（成功 / 失败 / 提醒）：和标题字差不多高，不抢标题
        package static let statusIcon: CGFloat = IconSize.status
        /// 页顶设备图、空状态、引导页的图：全站图标最大就到这里
        package static let largeIcon: CGFloat = IconSize.large
    }
    /// 手柄焦点框的统一主题令牌：全站线宽、外扩、圆角与留白均从此处取用
    package enum Focus {
        package static let lineWidth: CGFloat = 2
        /// 鼠标指到时的亮框，比手柄焦点框细一点
        package static let hoverWidth: CGFloat = 1.5
        package static let creamOutset: CGFloat = 3
        package static let checkboxRadius: CGFloat = 4
        package static let checkboxOutset: CGFloat = 2
        package static let radioOutset: CGFloat = 0
        package static let plainPaddingX: CGFloat = 8
        package static let plainPaddingY: CGFloat = 5
        package static let plainRadius: CGFloat = 8
        package static let rowRadius: CGFloat = 8
    }
    /// 按钮形状令牌：全站按钮与控件统一从此取用，避免同一排混用方按钮与胶囊
    package enum ButtonShape: Equatable, Sendable {
        case rounded
        case capsule
    }
    /// 按钮尺寸档位令牌：集中管理高度、字号、内边距、图标尺寸、图标间距与最小宽度
    package enum ButtonSize: Equatable, Sendable {
        case compact
        case regular
        case prominent
        case hero
    }
    package struct ButtonSpec: Sendable {
        package let height: CGFloat
        package let horizontalPadding: CGFloat
        package let font: Font
        package let iconSize: CGFloat
        package let iconSpacing: CGFloat
        package let minWidth: CGFloat
    }
    /// 页底和弹窗底的大按钮是胶囊；行里的小按钮跟旁边的下拉框、输入框同一个圆角
    package static func defaultShape(_ size: ButtonSize, capsule: Bool) -> ButtonShape {
        capsule || size == .prominent || size == .hero ? .capsule : .rounded
    }
    package static func buttonSpec(_ size: ButtonSize, primary: Bool = false) -> ButtonSpec {
        switch size {
        case .compact:
            return ButtonSpec(height: 30, horizontalPadding: Space.medium,
                              font: TypeStyle.buttonSmall, iconSize: 13, iconSpacing: 6, minWidth: 0)
        case .regular:
            return ButtonSpec(height: Metrics.controlHeight, horizontalPadding: Space.large,
                              font: TypeStyle.button, iconSize: 14, iconSpacing: Space.small, minWidth: Metrics.actionMinWidth)
        case .prominent:
            return ButtonSpec(height: Metrics.prominentControlHeight, horizontalPadding: Space.large,
                              font: TypeStyle.buttonLarge, iconSize: 16, iconSpacing: Space.small, minWidth: Metrics.actionMinWidth)
        case .hero:
            return ButtonSpec(height: 52, horizontalPadding: primary ? 24 : 20,
                              font: primary ? TypeStyle.card : TypeStyle.buttonLarge,
                              iconSize: 17, iconSpacing: Space.small, minWidth: primary ? 92 : 0)
        }
    }
    /// 全站字体系统：按用途选，不按大小选。界面代码只能用这里的名字，不直接写字号（LauncherStyleTests 会查）。
    ///   标题最重到 bold：中文字体最粗只有 semibold，heavy 会让中英混排一粗一细。小字只有「一般 / 加重」两种粗细；同一档里再分主次，用深浅，不加新字号
    package enum TypeStyle {
        // 大字
        /// 进度百分比、宽窗口的游戏名和介绍页标题
        package static let display = Font.manrope(44, .bold)
        /// 引导页标题、窄窗口的游戏名
        package static let hero = Font.manrope(36, .bold)
        /// 就地改名的输入框：内嵌的可变字体在 AppKit 的编辑格里会往上飘，编辑时用系统字体同字号
        package static let heroField = Font.system(size: 36, weight: .bold)
        // 标题
        /// 整页的标题（批量出包、作业页、介绍页）
        package static let page = Font.manrope(28, .bold)
        /// 弹窗标题、结果标题
        package static let title = Font.manrope(22, .bold)
        /// 弹出面板标题、成果数字
        package static let panelTitle = Font.manrope(18, .bold)
        /// 卡片标题
        package static let card = Font.manrope(16, .bold)
        /// 行内小标题、列表里的名字、正在做的那一步（字号不变，步骤换行时不跳）
        package static let section = Font.manrope(14, .semibold)
        // 正文
        /// 大标题下的一句介绍
        package static let lead = Font.manrope(16)
        /// 要用户读、要用户照做的话
        package static let body = Font.manrope(14)
        /// 单独成段、要照着做的说明
        package static let detail = Font.manrope(13)
        package static let detailStrong = Font.manrope(13, .semibold)
        /// 弹窗副标题、行名下面的说明、附注
        package static let caption = Font.manrope(12)
        package static let captionStrong = Font.manrope(12, .semibold)
        /// 日志；要抄写或念给别人听的代码
        package static let log = Font.system(size: 12, design: .monospaced)
        package static let code = Font.system(size: 22, weight: .semibold, design: .monospaced)
        // 控件与标记
        package static let button = detailStrong
        package static let buttonSmall = captionStrong
        package static let buttonLarge = Font.manrope(16, .semibold)
        /// 角标里的字（BETA、新功能）
        package static let badge = Font.manrope(11, .semibold)
        /// 顶栏署名、版本号、键帽旁的小字；要用户读的内容不用这一档
        package static let micro = Font.manrope(11)
        /// 画在图形里、跟着图形缩放的字（进度圈里的百分比、卡片封面字）
        package static func glyph(_ size: CGFloat) -> Font { .manrope(size, .bold) }
    }
    package enum Colors {
        package static let text = Color.white.opacity(0.94)
        package static let secondary = Color.white.opacity(0.72)
        package static let tertiary = Color.white.opacity(0.5)
        package static let disabled = Color.white.opacity(0.32)
        /// 奶油底、亮色底上的字
        package static let onAccent = Color.black.opacity(0.85)
        /// 卡片里的分隔线，比外框更淡
        package static let divider = Color.white.opacity(0.06)
        package static let border = Color.white.opacity(0.10)
        /// 悬停、叠在封面或背景图上的边
        package static let borderStrong = Color.white.opacity(0.20)
        package static let card = Color.white.opacity(0.045)
        package static let control = Color.white.opacity(0.065)
        package static let hover = Color.white.opacity(0.11)
        /// 按下、选中
        package static let active = Color.white.opacity(0.16)
        /// 指到、手柄焦点、输入框正在输入：亮白框。奶油色只给主按钮、开关、勾选和进度
        package static let focus = Color.white.opacity(0.92)
        /// 正在做：进度条、转圈、运行中的状态点。琥珀色只留给要用户处理的事
        package static let progress = LauncherPalette.cream
        /// 压在封面和背景图上的深色底
        package static let scrim = Color.black.opacity(0.55)
    }
}

package enum LauncherSheetSize {
    case settings, form, compact
    package var width: CGFloat {
        switch self {
        case .settings: return LauncherTheme.Metrics.settingsWidth
        case .form: return LauncherTheme.Metrics.formWidth
        case .compact: return LauncherTheme.Metrics.compactWidth
        }
    }
    /// 弹窗窗口高度上限：AppKit beginSheet 在弹窗高度 <= 父窗口高度 - 136 pt 时才会以父窗口中心垂直居中（留出顶栏 + 对称底边距），
    ///   所以有父窗口时按它裁（不低于 360）；还不知道父窗口时按屏幕高度留 100
    package static func maxWindowHeight(parent: CGFloat?, screen: CGFloat) -> CGFloat {
        parent.map { max(360, $0 - 136) } ?? (screen - 100)
    }
    package func fitted(to screen: CGSize, height: CGFloat?) -> (width: CGFloat, height: CGFloat?) {
        (min(width, screen.width - 64), height.map { min($0, screen.height - 100) })
    }
}

extension View {
    /// 窗口、弹窗、弹出面板的最外层都套这个：正文、次要、更次要三级深浅全站一样（不套时系统按所在容器推算，弹窗里比首页暗），多行说明的行距也在这里定
    package func launcherText() -> some View {
        foregroundStyle(LauncherTheme.Colors.text, LauncherTheme.Colors.secondary, LauncherTheme.Colors.tertiary).lineSpacing(3)
    }
    /// 弹窗：尺寸、柔光底、字体、颜色一次给齐；内容直接放在底上，不再垫卡片
    package func launcherSheet(_ size: LauncherSheetSize = .settings, height: CGFloat? = LauncherTheme.Metrics.settingsHeight) -> some View {
        modifier(LauncherSheetPresentation(size: size, height: height))
    }

    /// 浮在页面上的东西（提示、菜单、弹出面板）；贴在页面里的卡片不加阴影
    package func launcherFloatingShadow() -> some View { shadow(color: .black.opacity(0.45), radius: 16, y: 8) }

    /// 游戏封面、压在背景图上的字和按钮
    package func launcherArtShadow() -> some View { shadow(color: .black.opacity(0.35), radius: 10, y: 4) }
}

private struct LauncherSheetPresentation: ViewModifier {
    let size: LauncherSheetSize
    let height: CGFloat?
    /// 先用弹出时最前面的窗口（就是要挂上的父窗口）定高：原先为 nil，第一帧按整屏高排、挂上后才缩，打开时会跳一下（缩掉的那段内容先出现又不见）
    @State private var parentHeight: CGFloat? = NSApp.keyWindow?.frame.height

    func body(content: Content) -> some View {
        let screen = NSScreen.main?.visibleFrame.size ?? CGSize(width: 1440, height: 900)
        let dimensions = size.fitted(to: screen, height: height)
        // 若只按屏幕高度裁剪，在常见 630~750 pt 外窗口上会把弹窗顶到最底边（规则见 LauncherSheetSize.maxWindowHeight）
        let maxWindowHeight = LauncherSheetSize.maxWindowHeight(parent: parentHeight, screen: screen.height)
        let fittedHeight = dimensions.height.map { min($0, maxWindowHeight) }
        let page = content
            .frame(width: dimensions.width, height: fittedHeight)
            .frame(maxHeight: fittedHeight ?? min(screen.height - 100, maxWindowHeight))   // 定了高的弹窗底色和内容一样高，不在上下露出空带
            .background(LauncherWindowMaterial(raised: true))
            .background(SheetParentTracker(parentHeight: $parentHeight))
            .font(LauncherTheme.TypeStyle.detail)
            .launcherText()
            .preferredColorScheme(.dark)
            .tint(LauncherPalette.cream)
            .labelStyle(LauncherLabelStyle())
            .launcherDropdownHost()
        if #available(macOS 13.3, *) {
            page.presentationBackground { LauncherWindowMaterial(raised: true) }
        } else {
            page
        }
    }
}

/// 追踪弹窗所在的父窗口高度，并在父窗口大小变化或刚挂上时让弹窗保持垂直居中、不贴底边。
private struct SheetParentTracker: NSViewRepresentable {
    @Binding var parentHeight: CGFloat?

    func makeCoordinator() -> Coordinator { Coordinator(parentHeight: $parentHeight) }
    func makeNSView(context: Context) -> Host {
        let host = Host()
        host.onWindowChange = { [weak coordinator = context.coordinator] window in
            coordinator?.attach(to: window)
        }
        return host
    }
    func updateNSView(_ view: Host, context: Context) {
        context.coordinator.parentHeight = $parentHeight
        context.coordinator.attach(to: view.window)
    }

    final class Host: NSView {
        var onWindowChange: ((NSWindow?) -> Void)?
        override func hitTest(_ point: NSPoint) -> NSView? { nil }
        override func isAccessibilityElement() -> Bool { false }
        override func viewDidMoveToWindow() {
            super.viewDidMoveToWindow()
            onWindowChange?(window)
        }
    }

    @MainActor final class Coordinator {
        var parentHeight: Binding<CGFloat?>
        private weak var trackedParent: NSWindow?
        private weak var trackedSheet: NSWindow?
        private var observer: NSObjectProtocol?

        init(parentHeight: Binding<CGFloat?>) {
            self.parentHeight = parentHeight
        }

        func attach(to sheet: NSWindow?) {
            guard let sheet else { return }
            guard let parent = sheet.sheetParent, parent !== sheet else {
                // SwiftUI 的 sheet host 可能在 beginSheet 绑定 sheetParent 前先进入窗口层级，下一主线程周期再检查一次。
                DispatchQueue.main.async { [weak self, weak sheet] in
                    guard let self, let sheet, let parent = sheet.sheetParent, parent !== sheet else { return }
                    self.bind(sheet: sheet, parent: parent)
                }
                return
            }
            bind(sheet: sheet, parent: parent)
        }

        private func bind(sheet: NSWindow, parent: NSWindow) {
            trackedSheet = sheet
            if trackedParent !== parent {
                if let observer { NotificationCenter.default.removeObserver(observer) }
                trackedParent = parent
                observer = NotificationCenter.default.addObserver(forName: NSWindow.didResizeNotification, object: parent, queue: .main) { [weak self] _ in
                    MainActor.assumeIsolated { self?.sync() }
                }
            }
            sync()
        }

        private func sync() {
            guard let parent = trackedParent else { return }
            let h = parent.frame.height
            if abs((parentHeight.wrappedValue ?? 0) - h) > 0.5 {
                DispatchQueue.main.async { [weak self] in
                    self?.parentHeight.wrappedValue = h
                    self?.centerSheet()
                }
            } else {
                centerSheet()
            }
        }

        private func centerSheet() {
            guard let parent = trackedParent, let sheet = trackedSheet else { return }
            guard sheet.frame.height <= parent.frame.height - 20 else { return }
            let targetOrigin = NSPoint(
                x: round(parent.frame.midX - sheet.frame.width / 2),
                y: round(parent.frame.midY - sheet.frame.height / 2)
            )
            if abs(sheet.frame.origin.y - targetOrigin.y) > 1 || abs(sheet.frame.origin.x - targetOrigin.x) > 1 {
                sheet.setFrameOrigin(targetOrigin)
            }
        }

        deinit {
            if let observer { NotificationCenter.default.removeObserver(observer) }
        }
    }
}

package extension View {
    /// 标签：说下面这组、这个框是什么（「手柄」「可以删除」「密码」）。小一号、淡一点，不抢眼；亮的、大的留给行名和内容
    func launcherLabel() -> some View {
        font(LauncherTheme.TypeStyle.captionStrong).foregroundStyle(LauncherTheme.Colors.secondary).accessibilityAddTraits(.isHeader)
    }
}

/// Window and page subtitles follow their title on one shared text baseline.
package struct LauncherHeadingLine<Title: View, Subtitle: View>: View {
    let title: Title
    let subtitle: Subtitle
    package init(@ViewBuilder title: () -> Title, @ViewBuilder subtitle: () -> Subtitle) {
        self.title = title(); self.subtitle = subtitle()
    }
    package var body: some View {
        VStack(alignment: .leading, spacing: LauncherTheme.Space.xSmall) {   // 说明自成一行、放不下就折行：不和标题抢宽度，也不截断
            title.lineLimit(1).truncationMode(.tail)
            subtitle.multilineTextAlignment(.leading).fixedSize(horizontal: false, vertical: true)
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }
}

package struct LauncherSheetHeading: View {
    let title: String
    let subtitle: String
    /// 标题下最多一句；其余说明放到底栏左侧（LauncherSheetNote）或它说的那块内容旁边
    package init(_ title: String, subtitle: String = "") {
        self.title = title; self.subtitle = subtitle
    }
    package var body: some View {
        VStack(alignment: .leading, spacing: LauncherTheme.Space.xSmall) {   // 副标题贴着标题、小得多：两行是一件事
            Text(title).font(LauncherTheme.TypeStyle.title).fixedSize(horizontal: false, vertical: true).accessibilityAddTraits(.isHeader)
            if !subtitle.isEmpty {   // 自成一行、放不下就折行：不和标题抢宽度，也不截断
                Text(subtitle).font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
            }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
    }
}

package extension View {
    /// 弹窗页头（标题、说明、切换条）：统一边距，下边一条和底栏相同的细线；固定不滚。
    /// 下面直接就是底栏时 `rule: false`，免得两条线叠成一条粗线
    func launcherSheetHeader(rule: Bool = true) -> some View {
        frame(maxWidth: .infinity, alignment: .leading)
            .padding(.horizontal, LauncherTheme.Space.page).padding(.top, LauncherTheme.Space.section).padding(.bottom, LauncherTheme.Space.large)
            .overlay(alignment: .bottom) { if rule { LauncherSheetRule() } }
    }

    /// 弹窗里不滚动的内容（页头和底栏之间）
    func launcherSheetBody() -> some View {
        frame(maxWidth: .infinity, alignment: .leading)
            .padding(.horizontal, LauncherTheme.Space.page).padding(.top, LauncherTheme.Space.xLarge).padding(.bottom, LauncherTheme.Space.section)
    }

    /// 页头下面、滚动内容上面的一句结果或报错
    func launcherSheetBanner() -> some View {
        frame(maxWidth: .infinity, alignment: .leading)
            .padding(.horizontal, LauncherTheme.Space.page).padding(.top, LauncherTheme.Space.large)
    }
}

private struct LauncherSheetRule: View {
    var body: some View { Rectangle().fill(LauncherTheme.Colors.border).frame(height: 1) }
}

/// 弹窗中间那段滚动内容：统一边距；上下边缘淡出，字和按钮不会被页头或底栏从中间切断。
/// 淡出的宽度不超过内容自己的上下留白，滚到头时首尾内容完整显示。
package struct LauncherSheetScroll<Content: View>: View {
    let content: Content
    package init(@ViewBuilder _ content: () -> Content) { self.content = content() }
    package var body: some View {
        ScrollView {
            content.frame(maxWidth: .infinity, alignment: .leading)
                .padding(.horizontal, LauncherTheme.Space.page)
                .padding(.top, LauncherTheme.Space.xLarge).padding(.bottom, LauncherTheme.Space.section)
        }
        .launcherScrollFade()
    }
}

/// 底栏左侧的一句说明，占满按钮左边的空间
package struct LauncherSheetNote: View {
    let text: String
    package init(_ text: String) { self.text = LauncherCopy.note(text) }
    package var body: some View {
        Text(text).font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary)
            .fixedSize(horizontal: false, vertical: true).frame(maxWidth: .infinity, alignment: .leading)
    }
}

package struct LauncherSheetFooter<Content: View>: View {
    let content: Content
    package init(@ViewBuilder _ content: () -> Content) { self.content = content() }
    package var body: some View {
        HStack(spacing: LauncherTheme.Space.medium) { content }
            .padding(.horizontal, LauncherTheme.Space.page).padding(.vertical, LauncherTheme.Space.large)
            .frame(maxWidth: .infinity)
            .overlay(alignment: .top) { LauncherSheetRule() }
    }
}

/// 内容贴满滚动区时，滚动条会压在右边的字上：滚动区往右多出一条空白给滚动条，内容的左右缘不变。
/// 滚动区里的内容用 `launcherScrollContent()`，滚动区（含淡出遮罩）最外面用 `launcherScrollGutter()`，两个一起用。
extension View {
    package func launcherScrollContent() -> some View { padding(.trailing, LauncherTheme.Space.large) }
    package func launcherScrollGutter() -> some View { padding(.trailing, -LauncherTheme.Space.large) }

    /// 滚动区上下边缘淡出，不把一行从中间切断。内容自己的上下留白不能比淡出窄，滚到头时首尾才完整
    package func launcherScrollFade(top: CGFloat = LauncherTheme.Space.medium, bottom: CGFloat = LauncherTheme.Space.section) -> some View {
        mask {
            VStack(spacing: 0) {
                LinearGradient(colors: [.clear, .black], startPoint: .top, endPoint: .bottom).frame(height: top)
                Rectangle()
                LinearGradient(colors: [.black, .clear], startPoint: .top, endPoint: .bottom).frame(height: bottom)
            }
        }
    }
}

/// Short explanations use their natural height; long ones scroll without displacing the actions.
package struct LauncherReadingPane<Content: View>: View {
    let content: Content
    package init(@ViewBuilder _ content: () -> Content) { self.content = content() }
    package var body: some View {
        ReadingPaneLayout {
            ScrollView {
                content.frame(maxWidth: .infinity, alignment: .leading).fixedSize(horizontal: false, vertical: true)
                    .padding(.bottom, LauncherTheme.Space.small)   // 滚到底时最后一行不落在淡出里
                    .launcherScrollContent()
            }
            .launcherScrollFade(top: 0, bottom: LauncherTheme.Space.small)
        }
        .launcherScrollGutter()
    }
}

/// 高度在排版当下就按内容定（最高 readingPaneHeight），不先撑满再缩：弹窗打开时不跳
private struct ReadingPaneLayout: Layout {
    func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
        guard let pane = subviews.first else { return .zero }
        let natural = pane.sizeThatFits(ProposedViewSize(width: proposal.width, height: nil))
        let most = min(natural.height, LauncherTheme.Metrics.readingPaneHeight)
        let least = min(most, LauncherTheme.Metrics.readingPaneMinHeight)
        return CGSize(width: proposal.width ?? natural.width, height: min(most, max(least, proposal.height ?? most)))
    }
    func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
        subviews.first?.place(at: bounds.origin, proposal: ProposedViewSize(bounds.size))
    }
}

/// Two short actions side by side at the trailing end of a row, each as wide as its label.
package struct LauncherRowActions<Content: View>: View {
    let content: Content
    package init(@ViewBuilder _ content: () -> Content) { self.content = content() }
    package var body: some View { HStack(spacing: LauncherTheme.Space.small) { content } }
}

/// Symbols of different intrinsic widths occupy an equal slot and share the text's visual centre.
package struct LauncherLabelStyle: LabelStyle {
    package var iconSize: CGFloat = 14
    package var spacing: CGFloat = LauncherTheme.Space.small
    package init(iconSize: CGFloat = 14, spacing: CGFloat = LauncherTheme.Space.small) {
        self.iconSize = iconSize; self.spacing = spacing
    }
    package func makeBody(configuration: Configuration) -> some View {
        HStack(alignment: .center, spacing: spacing) {
            configuration.icon
                .font(.system(size: iconSize, weight: .semibold))
                .frame(width: iconSize + 2, height: iconSize + 2)
                .accessibilityHidden(true)
            configuration.title
        }
    }
}

/// 胶囊标签（如「有新版」「BETA」）：统一使用 .circular 胶囊，避免 .continuous 在小高度下出现左右竖线破图。
package struct LauncherBadge: View {
    package let text: String
    package var foreground: Color = LauncherTheme.Colors.text
    package var background: Color = LauncherTheme.Colors.control
    package var border: Color = LauncherTheme.Colors.borderStrong
    package var font: Font = LauncherTheme.TypeStyle.detail
    package var tracking: CGFloat = 0
    package var horizontalPadding: CGFloat = 10
    package var height: CGFloat = 24
    package init(_ text: String, foreground: Color = LauncherTheme.Colors.text, background: Color = LauncherTheme.Colors.control,
                 border: Color = LauncherTheme.Colors.borderStrong, font: Font = LauncherTheme.TypeStyle.detail,
                 tracking: CGFloat = 0, horizontalPadding: CGFloat = 10, height: CGFloat = 24) {
        self.text = text; self.foreground = foreground; self.background = background; self.border = border
        self.font = font; self.tracking = tracking; self.horizontalPadding = horizontalPadding; self.height = height
    }
    package var body: some View {
        Text(text)
            .font(font).tracking(tracking).lineLimit(1).fixedSize()
            .foregroundStyle(foreground)
            .padding(.horizontal, horizontalPadding)
            .frame(height: height)
            .background(background, in: Capsule(style: .circular))
            .overlay(Capsule(style: .circular).strokeBorder(border, lineWidth: 1))
    }
}

/// 可自动换行的按钮行：多个长文案按钮并排时自动折行，杜绝超出容器挤压破图。
package struct LauncherFlowRow: Layout {
    package var spacing: CGFloat = LauncherTheme.Space.medium
    package var rowSpacing: CGFloat = LauncherTheme.Space.small
    package init(spacing: CGFloat = LauncherTheme.Space.medium, rowSpacing: CGFloat = LauncherTheme.Space.small) {
        self.spacing = spacing; self.rowSpacing = rowSpacing
    }

    package func sizeThatFits(proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) -> CGSize {
        let maxWidth = proposal.width ?? .infinity
        var x: CGFloat = 0, y: CGFloat = 0, rowH: CGFloat = 0, usedW: CGFloat = 0
        for subview in subviews {
            let s = subview.sizeThatFits(ProposedViewSize(width: maxWidth.isFinite ? maxWidth : nil, height: nil))
            if x > 0 && x + s.width > maxWidth {
                y += rowH + rowSpacing
                x = 0; rowH = 0
            }
            x += (x > 0 ? spacing : 0) + s.width
            usedW = max(usedW, x)
            rowH = max(rowH, s.height)
        }
        return CGSize(width: usedW, height: y + rowH)
    }

    package func placeSubviews(in bounds: CGRect, proposal: ProposedViewSize, subviews: Subviews, cache: inout ()) {
        var x = bounds.minX, y = bounds.minY, rowH: CGFloat = 0
        for subview in subviews {
            let s = subview.sizeThatFits(ProposedViewSize(width: bounds.width, height: nil))
            if x > bounds.minX && x + s.width > bounds.maxX + 0.5 {
                y += rowH + rowSpacing
                x = bounds.minX; rowH = 0
            }
            subview.place(at: CGPoint(x: x, y: y), anchor: .topLeading,
                          proposal: ProposedViewSize(width: min(s.width, bounds.width), height: s.height))
            x += min(s.width, bounds.width) + spacing
            rowH = max(rowH, s.height)
        }
    }
}

package struct LauncherControlShape: InsettableShape {
    package let capsule: Bool
    private var insetAmount: CGFloat = 0
    package init(capsule: Bool = false) { self.capsule = capsule }
    package func inset(by amount: CGFloat) -> Self {
        var copy = self
        copy.insetAmount += amount
        return copy
    }
    package func path(in rect: CGRect) -> Path {
        if capsule {
            return Capsule(style: .circular).inset(by: insetAmount).path(in: rect)
        }
        return RoundedRectangle(cornerRadius: LauncherTheme.Metrics.controlRadius, style: .continuous)
            .inset(by: insetAmount).path(in: rect)
    }
}

package struct LauncherPrimaryButtonStyle: ButtonStyle {
    package init(fill: Bool = false, prominent: Bool = false, capsule: Bool = false,
                 size: LauncherTheme.ButtonSize? = nil, shape: LauncherTheme.ButtonShape? = nil) {
        self.fill = fill
        self.size = size ?? (prominent ? .prominent : .regular)
        self.shape = shape ?? LauncherTheme.defaultShape(self.size, capsule: capsule)
    }
    package var fill = false
    package var size: LauncherTheme.ButtonSize = .regular
    package var shape: LauncherTheme.ButtonShape = .rounded
    package var prominent: Bool { size == .prominent }
    package var capsule: Bool { shape == .capsule }
    @Environment(\.isEnabled) private var enabled
    @State private var hovered = false
    package func makeBody(configuration: Configuration) -> some View {
        let spec = LauncherTheme.buttonSpec(size, primary: true)
        let controlShape = LauncherControlShape(capsule: capsule)
        configuration.label
            .font(spec.font)
            .labelStyle(LauncherLabelStyle(iconSize: spec.iconSize, spacing: spec.iconSpacing))
            .lineLimit(1)
            .minimumScaleFactor(LauncherControl.minimumLabelScale)
            .padding(.horizontal, spec.horizontalPadding)
            .frame(height: spec.height)
            .frame(minWidth: spec.minWidth)
            .frame(maxWidth: fill ? .infinity : nil)
            // 停用时退回中性底：奶油色整块降透明会变成浑浊的土黄，字看不清又最抢眼
            .foregroundStyle(enabled ? LauncherPalette.background : LauncherTheme.Colors.tertiary)
            .background(enabled ? LauncherPalette.cream.opacity(configuration.isPressed ? 0.8 : 1) : LauncherTheme.Colors.control, in: controlShape)
            .overlay { if !enabled { controlShape.strokeBorder(LauncherTheme.Colors.border) } }
            .launcherCreamHover(controlShape, on: hovered && enabled)
            .contentShape(controlShape)
            .onHover { hovered = $0 }
    }
}

package struct LauncherTextFieldStyle: TextFieldStyle {
    private let verticalInset: CGFloat   // 多行输入框：上下和左右留一样的边
    package init(verticalInset: CGFloat = 0) { self.verticalInset = verticalInset }
    package func _body(configuration: TextField<Self._Label>) -> some View {
        configuration.textFieldStyle(.plain).padding(.vertical, verticalInset).modifier(LauncherFocusableField())
    }
}

private struct LauncherFocusableField: ViewModifier {
    @FocusState private var focused: Bool
    func body(content: Content) -> some View {
        content.focused($focused).modifier(LauncherFieldChrome(focused: focused))
            .controllerTextField(radius: LauncherTheme.Metrics.controlRadius)
    }
}

private struct LauncherFieldChrome: ViewModifier {
    var focused = false
    @Environment(\.isEnabled) private var enabled
    func body(content: Content) -> some View {
        content
            .padding(.horizontal, LauncherTheme.Space.medium)
            .frame(minHeight: LauncherTheme.Metrics.controlHeight)
            .background(LauncherTheme.Colors.control, in: RoundedRectangle(cornerRadius: LauncherTheme.Metrics.controlRadius))
            .overlay(RoundedRectangle(cornerRadius: LauncherTheme.Metrics.controlRadius)
                .strokeBorder(focused ? LauncherTheme.Colors.focus : LauncherTheme.Colors.border, lineWidth: focused ? LauncherTheme.Focus.hoverWidth : 1))
            .opacity(enabled ? 1 : 0.55)
    }
}

package struct LauncherSearchField: View {
    let title: String
    let clearTitle: String
    @Binding var text: String
    @FocusState private var focused: Bool
    package init(_ title: String, text: Binding<String>, clearTitle: String) {
        self.title = title; self._text = text; self.clearTitle = clearTitle
    }
    package var body: some View {
        HStack(spacing: LauncherTheme.Space.small) {
            Image(systemName: "magnifyingglass").foregroundStyle(.secondary)
                .frame(width: LauncherTheme.Metrics.icon).accessibilityHidden(true)
            TextField("", text: $text)
                .overlay(alignment: .leading) {   // 自己画提示字：输入框的 prompt 会被外层的文字颜色盖成和正文一样亮
                    if text.isEmpty { Text(title).foregroundStyle(LauncherTheme.Colors.tertiary).lineLimit(1).allowsHitTesting(false).accessibilityHidden(true) }
                }
                .textFieldStyle(.plain).focused($focused).accessibilityLabel(title).controllerTextField(radius: LauncherTheme.Radius.small)
            if !text.isEmpty {
                Button { text = "" } label: {
                    Image(systemName: "xmark.circle.fill").foregroundStyle(.secondary)
                        .frame(width: 24, height: 28).contentShape(Rectangle())
                }
                .controllerButtonStyle(.plain).controllerRingRadius(LauncherTheme.Radius.small).accessibilityLabel(clearTitle)
            }
        }
        .font(LauncherTheme.TypeStyle.detail).modifier(LauncherFieldChrome(focused: focused))
    }
}

package struct LauncherIconButtonStyle: ButtonStyle {
    package init(size: CGFloat = LauncherControl.height, cornerRadius: CGFloat = LauncherTheme.Metrics.controlRadius) {
        self.size = size; self.cornerRadius = cornerRadius
    }
    package var size: CGFloat = LauncherControl.height
    package var cornerRadius: CGFloat = LauncherTheme.Metrics.controlRadius
    @Environment(\.isEnabled) private var enabled
    @State private var hovered = false
    package func makeBody(configuration: Configuration) -> some View {
        let shape = RoundedRectangle(cornerRadius: cornerRadius, style: .continuous)
        configuration.label.font(.system(size: 14, weight: .medium))
            .frame(width: size, height: size)
            .foregroundStyle(enabled ? Color.white.opacity(0.92) : .gray)
            .background(configuration.isPressed ? LauncherTheme.Colors.active : hovered ? LauncherTheme.Colors.hover : LauncherTheme.Colors.control,
                        in: shape)
            .overlay(shape.strokeBorder(hovered && enabled ? LauncherTheme.Colors.focus : LauncherTheme.Colors.border, lineWidth: hovered && enabled ? LauncherTheme.Focus.hoverWidth : 1))
            .contentShape(shape)
            .opacity(enabled ? 1 : 0.45).onHover { hovered = $0 }
    }
}

/// 全站唯一的步骤样式：左边编号圆圈，一条细线连到下一步，右边是这一步的内容。引导页、表单、照着做的说明都用它
package struct LauncherStep<Content: View>: View {
    package enum State { case pending, current, done }
    let number: Int, state: State, last: Bool, gap: CGFloat
    let content: Content
    /// `gap`：到下一步的距离
    package init(_ number: Int, state: State = .current, last: Bool = false, gap: CGFloat = LauncherTheme.Space.xLarge, @ViewBuilder content: () -> Content) {
        self.number = number; self.state = state; self.last = last; self.gap = gap; self.content = content()
    }
    package var body: some View {
        HStack(alignment: .top, spacing: LauncherTheme.Space.medium) {
            ZStack {
                Circle().fill(state == .done ? LauncherPalette.ready : state == .current ? LauncherTheme.Colors.active : LauncherTheme.Colors.control)
                if state == .done {
                    Image(systemName: "checkmark").font(.system(size: LauncherTheme.IconSize.small, weight: .bold)).foregroundStyle(.black)
                        .transition(.scale(scale: 0.3).combined(with: .opacity))
                } else {
                    Text(String(number)).font(LauncherTheme.TypeStyle.detailStrong).monospacedDigit()
                        .foregroundStyle(state == .current ? LauncherTheme.Colors.text : LauncherTheme.Colors.secondary)
                }
            }
            .frame(width: LauncherTheme.Metrics.stepMark, height: LauncherTheme.Metrics.stepMark)
            .accessibilityHidden(true)
            content.frame(maxWidth: .infinity, alignment: .leading)
        }
        .padding(.bottom, last ? 0 : gap)
        .background(alignment: .topLeading) {
            if !last {
                Rectangle().fill(LauncherTheme.Colors.border).frame(width: 1).frame(maxHeight: .infinity)
                    .padding(.top, LauncherTheme.Metrics.stepMark + LauncherTheme.Space.xSmall).padding(.bottom, LauncherTheme.Space.xSmall)
                    .padding(.leading, LauncherTheme.Metrics.stepMark / 2 - 0.5)
                    .accessibilityHidden(true)
            }
        }
    }
}

/// 一步一步往下填的表单里的一步：比选项大一级的标题，内容缩进到标题下面
package struct LauncherFormStep<Trailing: View, Content: View>: View {
    let number: Int, title: String, last: Bool
    let trailing: Trailing, content: Content
    /// title 带着编号写（「① 签名方式」「1  Signing」）：编号画成圆圈，文案不用改
    package init(_ title: String, last: Bool = false, @ViewBuilder trailing: () -> Trailing, @ViewBuilder content: () -> Content) {
        number = title.first?.wholeNumberValue ?? 0
        self.title = number > 0 ? title.dropFirst().trimmingCharacters(in: .whitespaces) : title
        self.last = last; self.trailing = trailing(); self.content = content()
    }
    package var body: some View {
        LauncherStep(number, last: last) {
            VStack(alignment: .leading, spacing: LauncherTheme.Space.medium) {
                HStack(spacing: LauncherTheme.Space.medium) {
                    Text(title).font(LauncherTheme.TypeStyle.card).accessibilityAddTraits(.isHeader)
                    Spacer(minLength: 0)
                    trailing
                }
                .frame(minHeight: LauncherTheme.Metrics.stepMark)
                content
            }
        }
    }
}
extension LauncherFormStep where Trailing == EmptyView {
    package init(_ title: String, last: Bool = false, @ViewBuilder content: () -> Content) { self.init(title, last: last, trailing: { EmptyView() }, content: content) }
}

/// 照着做的几步说明：一步一句话，折行的字对齐在圆圈右边
package struct LauncherGuideSteps: View {
    let texts: [String]
    let link: (step: Int, title: String, url: URL, id: String)?   // 某一步要点开的网页，跟着那一步写
    package init(_ texts: [String], link: (step: Int, title: String, url: URL, id: String)? = nil) { self.texts = texts; self.link = link }
    package var body: some View {
        VStack(alignment: .leading, spacing: 0) {
            ForEach(Array(texts.enumerated()), id: \.offset) { k, text in
                LauncherStep(k + 1, last: k == texts.count - 1, gap: LauncherTheme.Space.large) {
                    let parts = text.split(separator: "\n", maxSplits: 1).map(String.init)   // 「做什么」换行「怎么做」：第一行是标题
                    VStack(alignment: .leading, spacing: LauncherTheme.Space.xSmall) {
                        if parts.count > 1 { Text(parts[0]).font(LauncherTheme.TypeStyle.section).frame(minHeight: LauncherTheme.Metrics.stepMark) }
                        Text(parts.last ?? "").font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary)
                            .frame(minHeight: parts.count > 1 ? 0 : LauncherTheme.Metrics.stepMark)
                        if let link, link.step == k + 1 {
                            Link(destination: link.url) { Label { Text(link.title).underline() } icon: { Image(systemName: "arrow.up.right.square") } }
                                .font(LauncherTheme.TypeStyle.detailStrong).padding(.top, LauncherTheme.Space.xSmall).controllerID(link.id)
                        }
                    }
                    .fixedSize(horizontal: false, vertical: true)
                }
            }
        }
    }
}

// 手柄焦点框画在控件自己的边框上：各样式报自己的圆角
extension LauncherPrimaryButtonStyle: PadRingShaped {   // 奶油底：贴边的奶油框看不见，改外扩同心圆角
    package var padRingRadius: CGFloat { capsule ? .infinity : LauncherTheme.Metrics.controlRadius }
    package var padRingOutset: CGFloat { LauncherTheme.Focus.creamOutset }
}
extension LauncherIconButtonStyle: PadRingShaped { package var padRingRadius: CGFloat { cornerRadius } }
