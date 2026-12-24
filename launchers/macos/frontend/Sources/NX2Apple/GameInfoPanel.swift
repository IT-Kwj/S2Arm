// S2Arm（不是上游文件）：出包页共用的游戏信息（11-08 维护者）：图标、名称、版本、本体 / 更新 / DLC、原包大小、程序号。
// 所有项都来自游戏库 catalog；没有封面（比如解包好的文件夹）用 S2Arm 自己的图标。
import AppKit
import SwiftUI
import NXCore
import NXModel
import NXLauncher
import S2ArmAppleAdapter

/// 游戏封面；没有封面放 S2Arm 图标。
/// 没封面时的透明底白字字标（只放深色底，启动器固定深色）。
enum BrandArt {
    static let wordmark = image("wordmark-transparent")
    static let sGold = image("s-gold")

    /// 应用包里的图。单测和截图不在应用包里跑，调试构建改读源码目录，截图里的图标才和正式版一样
    private static func image(_ name: String) -> NSImage {
        var url = Bundle.main.url(forResource: name, withExtension: "png")
        #if DEBUG
        url = url ?? URL(fileURLWithPath: #filePath).appendingPathComponent("../../../../Branding/\(name).png").standardizedFileURL
        #endif
        return url.flatMap(NSImage.init(contentsOf:)) ?? NSImage()
    }
}

struct GameArtwork: View {
    @ObservedObject var covers: CoverCache
    let cover: String?
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    var body: some View {
        let image = covers.image(cover)
        ZStack {
            LauncherPalette.emptyArt   // 一直垫在下面：封面淡入途中不透出页面背景
            if let image {
                CoverFill(image: image).transition(.opacity.combined(with: .scale(scale: 1.06)))
            } else {
                GeometryReader { g in
                    Image(nsImage: BrandArt.wordmark).resizable().interpolation(.high).scaledToFit()
                        .frame(width: g.size.width * 0.68, height: g.size.height * 0.68)
                        .frame(width: g.size.width, height: g.size.height)
                }
                .transition(.opacity)
            }
        }
        .clipped()
        .animation(reduceMotion ? nil : .easeOut(duration: 0.5), value: image == nil)   // 封面后到（刚导入、后台抓的横图）时淡入，不突然闪出来
        .accessibilityHidden(true)
    }
}

struct GameInfoPanel: View {
    @ObservedObject var covers: CoverCache
    @EnvironmentObject var loc: Localizer
    let game: GameSummary

    private func t(_ id: String) -> String { BackendText.launcherText("export.info." + id, language: loc.lang.sharedCode) }

    private var dlc: String {
        guard game.dlcCount > 0 else { return t("none") }
        // 版本 0 又没显示版本 = DLC 没带版本信息（常见于卡带），只写个数，不写「v0」
        guard let latest = game.packages.filter({ $0.type == "dlc" }).max(by: { $0.version < $1.version }), latest.version > 0 || !latest.display.isEmpty,
              let version = game.version("dlc") else { return t("dlcCount").replacingOccurrences(of: "{0}", with: "\(game.dlcCount)") }
        return t("dlcValue").replacingOccurrences(of: "{0}", with: "\(game.dlcCount)").replacingOccurrences(of: "{1}", with: version)
    }

    var body: some View {
        VStack(alignment: .leading, spacing: 12) {
            GameArtwork(covers: covers, cover: game.cover)
                .aspectRatio(1, contentMode: .fit)
                .clipShape(RoundedRectangle(cornerRadius: LauncherTheme.Radius.card))
                .overlay(RoundedRectangle(cornerRadius: LauncherTheme.Radius.card).strokeBorder(LauncherTheme.Colors.border))
                .launcherArtShadow()
            Text(game.name).font(LauncherTheme.TypeStyle.title).lineLimit(3).fixedSize(horizontal: false, vertical: true)
            VStack(spacing: 0) {
                row(t("version"), game.display.isEmpty ? (game.version("base") ?? "-") : game.display)
                row(t("base"), game.version("base") ?? "-")
                row(t("update"), game.version("update") ?? t("none"))
                row(t("dlc"), dlc)
                row(t("size"), game.totalBytes > 0 ? ByteCountFormatter.string(fromByteCount: game.totalBytes, countStyle: .file) : "-")
                row(t("program"), game.id, mono: true)
            }
        }
    }

    /// 六行一直都在：不知道的写淡色「-」，玩家看得出是没读到，不是没有这一项
    private func row(_ label: String, _ value: String, mono: Bool = false) -> some View {
        HStack(alignment: .firstTextBaseline, spacing: 12) {
            Text(label).font(LauncherTheme.TypeStyle.detail).foregroundStyle(.secondary)
            Spacer(minLength: 8)
            Text(value).font(mono ? .mono(11) : LauncherTheme.TypeStyle.detailStrong).monospacedDigit().lineLimit(1).truncationMode(.middle)
                .foregroundStyle(value == "-" ? LauncherTheme.Colors.tertiary : LauncherTheme.Colors.text)
        }
        .padding(.vertical, 6)
        .overlay(alignment: .top) { Rectangle().fill(LauncherTheme.Colors.divider).frame(height: 1) }   // 线在上面：最后一行下面不悬着一条
    }
}

/// 进行中的那段进度条上一道缓慢掠过的光：只在作业真的在跑时出现。
struct ProgressSweep: View {
    @State private var moving = false
    var body: some View {
        GeometryReader { g in
            LinearGradient(colors: [.clear, Color.white.opacity(0.55), .clear], startPoint: .leading, endPoint: .trailing)
                .frame(width: max(40, g.size.width * 0.35))
                .offset(x: moving ? g.size.width : -max(40, g.size.width * 0.35))
        }
        .clipped()
        .allowsHitTesting(false)
        .onAppear { withAnimation(.linear(duration: 1.7).repeatForever(autoreverses: false)) { moving = true } }
    }
}

/// 当前步骤前面呼吸的小圆点。
struct PulseDot: View {
    var color = LauncherTheme.Colors.progress   // 和上面的状态点同色
    @State private var on = false
    var body: some View {
        ZStack {
            Circle().fill(color.opacity(on ? 0 : 0.35)).frame(width: on ? 16 : 8, height: on ? 16 : 8)
            Circle().fill(color).frame(width: 8, height: 8)
        }
        .frame(width: 16, height: 16)   // 和旁边的勾、空心圆一样大，左缘对齐
        .onAppear { withAnimation(.easeOut(duration: 1.4).repeatForever(autoreverses: false)) { on = true } }
    }
}

/// 出包成功的封章：绿底对勾弹出，外圈一道光环扩散一次。
struct SuccessSeal: View {
    private let side = LauncherTheme.Metrics.statusIcon
    @State private var shown = LauncherMotion.still
    var body: some View {
        ZStack {
            Circle().fill(LauncherPalette.ready.opacity(shown ? 0.35 : 0)).frame(width: side, height: side).blur(radius: 6)   // 光只在对勾周围，不铺到别的区域
            Circle().strokeBorder(LauncherPalette.ready.opacity(shown ? 0 : 0.7), lineWidth: 1.5).frame(width: side, height: side).scaleEffect(shown ? 2.1 : 1)
            Circle().fill(LauncherPalette.ready).frame(width: side, height: side).scaleEffect(shown ? 1 : 0.4)
            Image(systemName: "checkmark").font(.system(size: side * 0.45, weight: .bold)).foregroundStyle(.black).scaleEffect(shown ? 1 : 0.2).opacity(shown ? 1 : 0)
        }
        .frame(width: side, height: side)
        .accessibilityHidden(true)
        .onAppear { withAnimation(.spring(response: 0.55, dampingFraction: 0.58)) { shown = true } }
    }
}
