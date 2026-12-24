// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
import AppKit

/// 单测读像素：一次把位图画进固定格式（RGBA8、不预乘读出）的缓冲，之后按字节取。
///   不逐像素调 NSBitmapImageRep.colorAt + usingColorSpace：每个像素都新建一个 NSColor 再走一遍色彩空间转换，
///   一次 600×400 的扫描要 0.5–0.7 秒（11-28 取样：自签页布局用例 41% 的时间在这上面，一个用例扫 24 次）。
///   坐标同 colorAt：x 从左、y 从上，单位是位图像素。取值是 0…1 的分量，已按 alpha 还原（不预乘）
public struct TestPixels {
    public let width: Int
    public let height: Int
    private let bytes: [UInt8]

    /// space：要读出的色彩空间（原先 usingColorSpace(.sRGB) 的用 .sRGB，usingColorSpace(.deviceRGB) 的用 .deviceRGB）
    public init?(_ rep: NSBitmapImageRep, space: Space = .sRGB) {
        guard let image = rep.cgImage else { return nil }
        self.init(image, space: space)
    }

    public init?(_ image: CGImage, space: Space = .sRGB) {
        let w = image.width, h = image.height
        guard w > 0, h > 0 else { return nil }
        var buffer = [UInt8](repeating: 0, count: w * h * 4)
        let drawn = buffer.withUnsafeMutableBytes { raw -> Bool in
            guard let ctx = CGContext(data: raw.baseAddress, width: w, height: h, bitsPerComponent: 8, bytesPerRow: w * 4,
                                      space: space.cg, bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue) else { return false }
            ctx.draw(image, in: CGRect(x: 0, y: 0, width: w, height: h))   // 位图上下文的内存第 0 行就是图的最上一行
            return true
        }
        guard drawn else { return nil }
        width = w; height = h; bytes = buffer
    }

    /// 把视图画进固定倍率的位图：像素数 = 点数 × scale，与这台机器接的屏幕无关。
    ///   bitmapImageRepForCachingDisplay 按主屏的倍率出位图（Retina 2×、普通屏 1×），同一视图在拔掉 Retina 屏后像素只剩四分之一；
    ///   按像素数算阈值的用例（「墨量 > N」）因此跟着机器的显示器变红 / 变绿（12-23 门禁机拔掉外接屏后 testDetailAreaStates 连红）
    public static func render(_ view: NSView, scale: CGFloat = 2) -> NSBitmapImageRep? {
        let b = view.bounds
        guard b.width > 0, b.height > 0, let rep = NSBitmapImageRep(
            bitmapDataPlanes: nil, pixelsWide: Int((b.width * scale).rounded()), pixelsHigh: Int((b.height * scale).rounded()),
            bitsPerSample: 8, samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)
        else { return nil }
        rep.size = b.size   // 点数不变、像素按 scale：cacheDisplay 按 size 与像素之比画（同 Retina 屏上的位图）
        view.cacheDisplay(in: b, to: rep)
        return rep
    }

    /// 把视图按当前样子画进位图再读（同 bitmapImageRepForCachingDisplay + cacheDisplay；倍率随主屏，按像素数下判据的用 render(_:scale:)）
    public init?(view: NSView, space: Space = .sRGB) {
        guard let rep = view.bitmapImageRepForCachingDisplay(in: view.bounds) else { return nil }
        view.cacheDisplay(in: view.bounds, to: rep)
        self.init(rep, space: space)
    }

    public struct RGBA: Equatable {
        public let red: CGFloat, green: CGFloat, blue: CGFloat, alpha: CGFloat
        // 与 NSColor 同名，原先读 NSColor 分量的断言不用改写
        public var redComponent: CGFloat { red }
        public var greenComponent: CGFloat { green }
        public var blueComponent: CGFloat { blue }
        public var alphaComponent: CGFloat { alpha }
    }

    /// (x, y) 处的颜色；越界返回 nil（同 colorAt）
    public subscript(x: Int, y: Int) -> RGBA? {
        guard x >= 0, y >= 0, x < width, y < height else { return nil }
        let i = (y * width + x) * 4
        let a = CGFloat(bytes[i + 3]) / 255
        guard a > 0 else { return RGBA(red: 0, green: 0, blue: 0, alpha: 0) }
        func c(_ v: UInt8) -> CGFloat { min(1, CGFloat(v) / 255 / a) }
        return RGBA(red: c(bytes[i]), green: c(bytes[i + 1]), blue: c(bytes[i + 2]), alpha: a)
    }

    public enum Space {
        case sRGB, deviceRGB
        var cg: CGColorSpace { self == .sRGB ? CGColorSpace(name: CGColorSpace.sRGB)! : CGColorSpaceCreateDeviceRGB() }
    }
}
