// S2Arm（不是上游文件）：大版本首次打开的新功能大窗（11-13 维护者定：启动器首次进入默认弹出，图要大，说清是什么 / 怎么用 / 在哪用；
//   首页放海报，做成通用的多页点击 / 滚动翻页；iOS 不做）。
// 内容随包：docs/site/feature.json + feature/ 里的图；弹不弹、每期只弹一次在 pack/jobs/updater.py feature_spotlight / inbox，这里只显示。
// 每页两种版式：poster = 一张图铺满；detail = 上大图、下标题 + 是什么 / 怎么用 / 在哪用。翻页：下一步 / 上一步、点页点、滚轮或触控板、左右方向键、拖动，横向滑动。
// 关掉（×、Esc、跳过、去出包）= 这一期看过。Windows 同一份内容与布局：launchers/windows/launcher/App/FeatureSpotlight.cs。
import AppKit
import SwiftUI
import NXLauncher
import S2ArmAppleAdapter

struct FeatureSpotlightView: View {
    @ObservedObject var model: S2ArmLauncherModel
    let language: String
    @State private var index = 0
    @State private var drag: CGFloat = 0
    @State private var monitor: Any?
    @State private var wheelLock = Date.distantPast

    static let size = CGSize(width: 1040, height: 690)
    static let footer: CGFloat = 72
    private static var content: CGSize { CGSize(width: size.width, height: size.height - footer) }
    private static let gold = LauncherPalette.gold

    private func t(_ id: String) -> String { BackendText.launcherText(id, language: language) }
    private var popup: [String: Any] { model.updatePopup ?? [:] }
    private var pages: [[String: Any]] { popup["pages"] as? [[String: Any]] ?? [] }
    private var last: Bool { index >= pages.count - 1 }

    /// 一段中英文字：{zh-Hans, en}，「**…**」加粗；繁中由简中转，其他语言用英文
    private func text(_ value: Any?) -> AttributedString {
        let item = value as? [String: Any] ?? [:]
        let raw = LauncherCopy.released(item, language: language)
        return (try? AttributedString(markdown: raw)) ?? AttributedString(raw)
    }

    private func go(_ to: Int) {
        let target = min(max(to, 0), max(pages.count - 1, 0))
        withAnimation(.easeInOut(duration: 0.28)) { index = target; drag = 0 }
    }

    var body: some View {
        VStack(spacing: 0) {
            ZStack(alignment: .top) {
                HStack(spacing: 0) {
                    ForEach(pages.indices, id: \.self) { i in pageView(pages[i]).frame(width: Self.content.width, height: Self.content.height).clipped() }
                }
                .frame(width: Self.content.width, alignment: .leading)
                .offset(x: -CGFloat(index) * Self.content.width + drag)
                .gesture(DragGesture(minimumDistance: 12)
                    .onChanged { drag = $0.translation.width }
                    .onEnded { v in
                        let step = v.translation.width < -80 ? 1 : v.translation.width > 80 ? -1 : 0
                        go(index + step)
                    })
                closeButton
            }
            .frame(width: Self.content.width, height: Self.content.height).clipped()
            Rectangle().fill(LauncherTheme.Colors.border).frame(height: 1)
            footer.padding(.horizontal, 32).frame(height: Self.footer - 1)
        }
        .frame(width: Self.size.width, height: Self.size.height)
        .launcherText().background(LauncherWindowMaterial(raised: true))
        .environment(\.colorScheme, .dark)
        .accessibilityIdentifier("feature.popup")
        .onAppear(perform: watchInput)
        .onDisappear { if let monitor { NSEvent.removeMonitor(monitor) }; monitor = nil }
    }

    /// 滚轮 / 触控板横竖滑、左右方向键翻页（弹窗开着时本窗口内）。一次手势只翻一页：翻完 0.45 秒内的滚动不再算
    private func watchInput() {
        guard monitor == nil else { return }
        monitor = NSEvent.addLocalMonitorForEvents(matching: [.scrollWheel, .keyDown]) { event in
            if event.type == .keyDown {
                if event.keyCode == 124 { go(index + 1); return nil }   // →
                if event.keyCode == 123 { go(index - 1); return nil }   // ←
                return event
            }
            let delta = abs(event.scrollingDeltaX) > abs(event.scrollingDeltaY) ? event.scrollingDeltaX : event.scrollingDeltaY
            guard abs(delta) > (event.hasPreciseScrollingDeltas ? 18 : 0.5), Date() > wheelLock else { return event }
            wheelLock = Date().addingTimeInterval(0.45)
            go(index + (delta < 0 ? 1 : -1))
            return nil
        }
    }

    @ViewBuilder private func pageView(_ page: [String: Any]) -> some View {
        if page["layout"] as? String == "poster" {
            picture(page)
        } else {
            VStack(spacing: 0) {
                ZStack(alignment: .topLeading) {
                    picture(page).frame(width: Self.content.width).frame(minHeight: 280, maxHeight: .infinity).clipped()   // 下面的文字先占够高度（长语言三张卡更高），图用剩下的
                    badges.padding(.horizontal, 32).padding(.top, 20)
                }
                VStack(alignment: .leading, spacing: 0) {
                    let kicker = text(page["kicker"])
                    LauncherHeadingLine {
                        Text(text(page["title"])).font(LauncherTheme.TypeStyle.page)
                    } subtitle: {
                        if !kicker.characters.isEmpty { Text(kicker).font(LauncherTheme.TypeStyle.detailStrong).foregroundStyle(LauncherTheme.Colors.secondary).help(Text(kicker)) }
                    }
                    HStack(alignment: .top, spacing: LauncherTheme.Space.section) {
                        cell("feature.what", page["what"], page, "what"); cell("feature.how", page["how"], page, "how"); cell("feature.where", page["where"], page, "where")
                    }
                    .padding(.top, 16).fixedSize(horizontal: false, vertical: true)
                }
                .padding(.horizontal, 32).padding(.vertical, 20).frame(maxWidth: .infinity, alignment: .leading).layoutPriority(1)
            }
        }
    }

    @ViewBuilder private func picture(_ page: [String: Any]) -> some View {
        if let path = imagePath(page), let image = NSImage(contentsOfFile: path) {
            Image(nsImage: image).resizable().aspectRatio(contentMode: .fill)
        } else {
            LauncherPalette.background
        }
    }

    /// 这一页的图跟界面语言走：updater.py 给 {zh-Hans, en}（英文缺了已退回中文）；旧格式单个路径照用
    private func imagePath(_ page: [String: Any]) -> String? {
        if let paths = page["image"] as? [String: Any] { return (language.hasPrefix("zh") ? nil : paths["en"] as? String) ?? paths["zh-Hans"] as? String }
        return page["image"] as? String
    }

    private var badges: some View {
        HStack(spacing: 8) {
            // 主次：版本新功能是主角用实心；BETA 只是附注，用细框
            let badge = String(text(popup["badge"]).characters)
            if !badge.isEmpty { LauncherBadge(badge, foreground: .black, background: LauncherTheme.Colors.focus, border: .clear, font: LauncherTheme.TypeStyle.captionStrong) }
            LauncherBadge("BETA", background: .black.opacity(0.35), font: LauncherTheme.TypeStyle.micro, tracking: 1, horizontalPadding: 5, height: 16)
        }
    }

    private var closeButton: some View {
        HStack {
            Spacer()
            Button { model.closeUpdatePopup() } label: {
                Label(t("feature.close"), systemImage: "xmark")
            }
            .controllerButtonStyle(ConsoleIconButtonStyle(size: 32)).help(t("feature.close")).controllerID("feature.close")
        }
        .padding(.horizontal, 32).padding(.top, 16)
    }

    /// 三栏标题：这一页写了 labels（如快照页 where 换成「要知道」）就用它，否则用通用的是什么 / 怎么用 / 在哪用
    private func cell(_ label: String, _ value: Any?, _ page: [String: Any], _ key: String) -> some View {
        let custom = (page["labels"] as? [String: Any])?[key]
        return VStack(alignment: .leading, spacing: 4) {
            Text(custom != nil ? String(text(custom).characters) : t(label)).font(LauncherTheme.TypeStyle.section).foregroundStyle(LauncherTheme.Colors.text)
            Text(text(value)).font(LauncherTheme.TypeStyle.body).foregroundStyle(LauncherTheme.Colors.secondary).lineSpacing(3).fixedSize(horizontal: false, vertical: true)
        }
        .padding(.top, LauncherTheme.Space.medium).frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)
        .overlay(alignment: .top) { Rectangle().fill(LauncherTheme.Colors.border).frame(height: 1) }   // 三栏各一条细线，不画三个框
    }

    private var footer: some View {
        HStack(spacing: 12) {
            HStack(spacing: 8) {
                ForEach(pages.indices, id: \.self) { i in
                    Capsule(style: .circular).fill(i == index ? LauncherPalette.cream : LauncherTheme.Colors.disabled).frame(width: i == index ? 24 : 8, height: 8)
                        .contentShape(Rectangle().inset(by: -6)).onTapGesture { go(i) }
                        .accessibilityLabel("\(i + 1) / \(pages.count)").accessibilityAddTraits(.isButton)
                }
            }
            if let link = (popup["url"] as? String).flatMap(URL.init(string:)) {
                Button { NSWorkspace.shared.open(link) } label: { Text(t("feature.more")).font(LauncherTheme.TypeStyle.detail).underline() }
                    .controllerButtonStyle(.plain).foregroundStyle(LauncherPalette.cream).padding(.leading, 12).accessibilityIdentifier("feature.more").controllerShortcut(.secondary)
            }
            Spacer()
            Button(index == 0 ? t("feature.skip") : t("feature.back")) {
                if index == 0 { model.closeUpdatePopup() } else { go(index - 1) }
            }
            .controllerButtonStyle(LauncherSecondaryButtonStyle()).controllerShortcut(.back)
            .keyboardShortcut(.cancelAction).accessibilityIdentifier("feature.back")
            Button { if last { model.closeFeatureAndExport() } else { go(index + 1) } } label: {
                Text(last ? t("feature.go") : t("feature.next"))
            }
            .controllerButtonStyle(LauncherPrimaryButtonStyle()).keyboardShortcut(.defaultAction).accessibilityIdentifier("feature.next").controllerShortcut(.rightTrigger)
        }
    }
}
