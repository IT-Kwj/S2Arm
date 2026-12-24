// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
import AppKit

/// 离屏出图固定 2× 倍率，与这台机器接的屏幕无关（同 launchers/macos/frontend/Tests/TestPixels 的 render；本包不依赖那个包，各留一份）。
///   bitmapImageRepForCachingDisplay 按主屏倍率出位图，拔掉 Retina 屏后像素只剩四分之一，按像素数下的判据会跟着变（12-23 门禁 testDetailAreaStates 连红）
@MainActor func renderOffscreen(_ view: NSView, scale: CGFloat = 2) -> NSBitmapImageRep? {
    let b = view.bounds
    guard b.width > 0, b.height > 0, let rep = NSBitmapImageRep(
        bitmapDataPlanes: nil, pixelsWide: Int((b.width * scale).rounded()), pixelsHigh: Int((b.height * scale).rounded()),
        bitsPerSample: 8, samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)
    else { return nil }
    rep.size = b.size
    view.cacheDisplay(in: b, to: rep)
    return rep
}
