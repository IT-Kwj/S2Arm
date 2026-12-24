// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
import SwiftUI
import NXLauncher
import S2ArmAppleAdapter

/// The banner is the default artwork; a cover the player customized takes precedence (the player's choice wins).
struct HomeBackdrop: View {
    let game: GameSummary?
    @ObservedObject var covers: CoverCache
    var fetching: Bool = false   // 后台正在抓图（S2ArmLauncherModel.fetchingArtwork）
    @Environment(\.accessibilityReduceMotion) private var reduceMotion

    /// 换游戏、或这款的图后到（刚导入、后台抓的横图）时都淡入淡出
    private var artworkKey: String {
        (game?.id ?? "") + (covers.image(game?.banner) == nil && covers.image(game?.cover) == nil ? "" : "+art")
    }

    /// 横图还在抓：原背景（占位渐变或这款自己的封面）不变，上面有几团柔光慢慢流动
    private var awaitingBanner: Bool { fetching && game != nil && game?.banner == nil && game?.customCover != true }

    var body: some View {
        GeometryReader { geometry in
            ZStack {
                artwork(size: geometry.size)
                    .id(artworkKey)
                    .transition(.opacity)
                if awaitingBanner { DriftingGlow().transition(.opacity) }   // 放在暗角上面：压在下面就看不见了
            }
            .frame(width: geometry.size.width, height: geometry.size.height)
            .clipped()
            .animation(reduceMotion ? nil : .easeInOut(duration: 0.32), value: artworkKey)
            .animation(reduceMotion ? nil : .easeInOut(duration: 0.8), value: awaitingBanner)
        }
        .ignoresSafeArea()
        .allowsHitTesting(false)
        .accessibilityHidden(true)
    }

    @ViewBuilder private func artwork(size: CGSize) -> some View {
        if let image = Self.art(game, covers) {
            ZStack {
                LauncherPalette.background
                CoverFill(image: image).frame(width: size.width, height: size.height)
                LinearGradient(stops: [
                    .init(color: .black.opacity(0.65), location: 0),
                    .init(color: .black.opacity(0.28), location: 0.38),
                    .init(color: .clear, location: 0.75)
                ], startPoint: .leading, endPoint: .trailing)
                LinearGradient(stops: [
                    .init(color: .black.opacity(0.62), location: 0),
                    .init(color: .black.opacity(0.32), location: 0.18),
                    .init(color: .black.opacity(0.08), location: 0.42),
                    .init(color: .black.opacity(0.30), location: 0.62),
                    .init(color: .black.opacity(0.88), location: 1)
                ], startPoint: .top, endPoint: .bottom)
            }
            .overlay(alignment: .topTrailing) {
                // 柔和暗角衬出无底色的标题栏图标，浅色海报也能看清。
                RadialGradient(colors: [.black.opacity(0.38), .clear], center: .topTrailing,
                               startRadius: 0, endRadius: 360)
                    .frame(width: 360, height: 360)
            }
        } else {
            ZStack { LauncherWindowMaterial(); if !awaitingBanner { DriftingGlow.quiet } }   // 没有图：和其他页同一套深蓝柔光；本来就暗，不再压暗角
        }
    }

    /// 这款用哪张图当背景；整页和弹窗的柔光（launcherGlowArt）也取这一张
    static func art(_ game: GameSummary?, _ covers: CoverCache) -> NSImage? {
        // Try decoding each source independently: an unavailable banner must not hide a valid cover.
        // 玩家自己换过封面：大图也用玩家的封面（主线游戏库同一规则，玩家的选择优先于自带横幅）
        if let custom = game?.customCover == true ? covers.image(game?.cover) : nil { return custom }
        if let banner = covers.image(game?.banner) { return trimBannerLetterbox(banner) }
        return covers.image(game?.cover)
    }

    private static let trimmedCache: NSCache<NSImage, NSImage> = {
        let c = NSCache<NSImage, NSImage>()
        c.countLimit = 32
        return c
    }()

    /// 部分游戏自带横幅底部带有纯灰/纯黑留边（如 1920x1080 底部 80px 灰条），裁掉纯色边缘条以保证壁纸真正铺满窗口。
    static func trimBannerLetterbox(_ image: NSImage) -> NSImage {
        if let cached = trimmedCache.object(forKey: image) { return cached }
        guard let cg = image.cgImage(forProposedRect: nil, context: nil, hints: nil) else { return image }
        let w = cg.width, h = cg.height
        guard w >= 64, h >= 64 else { return image }
        let rep = NSBitmapImageRep(cgImage: cg)
        let maxTrim = Int(Double(h) * 0.18)
        let xs = [w / 8, w / 4, w / 2, (w * 3) / 4, (w * 7) / 8]
        func isMonochromeRow(_ y: Int) -> Bool {
            var r0: CGFloat = 0, g0: CGFloat = 0, b0: CGFloat = 0
            for (idx, x) in xs.enumerated() {
                guard let c = rep.colorAt(x: x, y: y)?.usingColorSpace(.sRGB) else { return false }
                let r = c.redComponent, g = c.greenComponent, b = c.blueComponent
                if abs(r - g) > 0.03 || abs(g - b) > 0.03 { return false }
                if idx == 0 { r0 = r; g0 = g; b0 = b }
                else if abs(r - r0) > 0.03 || abs(g - g0) > 0.03 || abs(b - b0) > 0.03 { return false }
            }
            return true
        }
        var trimBottom = 0
        for y in stride(from: h - 1, through: max(0, h - maxTrim), by: -1) {
            if isMonochromeRow(y) { trimBottom += 1 } else { break }
        }
        let result: NSImage
        if trimBottom > 4, trimBottom < maxTrim, let cropped = cg.cropping(to: CGRect(x: 0, y: 0, width: w, height: h - trimBottom)) {
            result = NSImage(cgImage: cropped, size: NSSize(width: w, height: h - trimBottom))
        } else {
            result = image
        }
        trimmedCache.setObject(result, forKey: image)
        return result
    }
}

/// 几团柔光慢慢流动，中间飘着细小的光点，原背景本身不变。首页抓横图时用；没有清晰封面的整页用淡一些的 `quiet`，一直在。开着「减弱动态效果」时停在一帧、不飘光点；
///   窗口不在前面时暂停，不白耗电
struct DriftingGlow: View {
    static var quiet: some View { DriftingGlow().opacity(0.6).allowsHitTesting(false).accessibilityHidden(true) }
    /// 逐像素比两张画面的测试把它停在固定时刻；App 里一直是 nil
    @MainActor static var frozenTime: Double?
    @Environment(\.controlActiveState) private var windowState
    @Environment(\.accessibilityReduceMotion) private var reduceMotion
    var body: some View {
        if let time = Self.frozenTime {
            FetchingLight(time: time)
        } else if reduceMotion {
            FetchingLight(time: 0, dots: false)
        } else {
            TimelineView(.animation(minimumInterval: 1 / 30, paused: windowState == .inactive)) { FetchingLight(time: $0.date.timeIntervalSinceReferenceDate) }
        }
    }
}

/// 某一时刻的样子。每团光、每个光点都按自己的周期走，合起来看不出从头再来
struct FetchingLight: View {
    let time: Double
    var dots = true
    /// 位置和半径按画面宽度算；周期单位是秒
    private static let glows: [(x: Double, y: Double, radius: Double, period: Double, alpha: Double, color: Color)] = [
        (0.34, 0.42, 0.46, 19, 0.24, Color(red: 0.36, green: 0.56, blue: 1)),
        (0.80, 0.26, 0.44, 23, 0.32, Color(red: 0.52, green: 0.50, blue: 1)),
        (0.68, 0.76, 0.46, 29, 0.24, Color(red: 0.30, green: 0.70, blue: 0.95))
    ]
    private static let dotCount = 44

    var body: some View {
        Canvas { canvas, size in
            for (i, g) in Self.glows.enumerated() {
                let angle = time / g.period * 2 * .pi + Double(i) * 2.1, r = size.width * g.radius
                let center = CGPoint(x: size.width * (g.x + 0.13 * cos(angle)), y: size.height * (g.y + 0.16 * sin(angle * 0.8)))
                canvas.fill(Path(ellipseIn: CGRect(x: center.x - r, y: center.y - r, width: r * 2, height: r * 2)),
                            with: .radialGradient(Gradient(stops: [.init(color: g.color.opacity(g.alpha), location: 0), .init(color: g.color.opacity(g.alpha * 0.42), location: 0.45),
                                                                   .init(color: g.color.opacity(0), location: 1)]), center: center, startRadius: 0, endRadius: r))
            }
            guard dots else { return }
            for i in 0..<Self.dotCount {
                // 用编号算出固定的起点、速度和大小：每一帧都一样，不用存状态
                let a = Self.fraction(Double(i) * 0.6180339), b = Self.fraction(Double(i) * 0.7548776), c = Self.fraction(Double(i) * 0.5698402)
                let rise = Self.fraction(b - time * (0.008 + 0.012 * c))   // 走完一屏约 50～125 秒
                let x = size.width * a + 14 * sin(time * 0.25 + Double(i)), y = size.height * rise
                let edge = min(rise, 1 - rise, 0.12) / 0.12   // 上下边缘淡入淡出，不会突然冒出来
                let alpha = (0.20 + 0.30 * (0.5 + 0.5 * sin(time * (0.4 + 0.5 * a) + Double(i) * 1.7))) * edge
                let side = 1.6 + 2.0 * c
                canvas.fill(Path(ellipseIn: CGRect(x: x, y: y, width: side, height: side)), with: .color(.white.opacity(alpha)))
            }
        }
    }

    private static func fraction(_ v: Double) -> Double { v - v.rounded(.down) }
}
