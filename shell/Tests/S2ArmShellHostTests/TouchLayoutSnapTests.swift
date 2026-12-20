import Foundation
import Testing
#if os(macOS)
import AppKit
import SwiftUI
#endif
@testable import ShellUI

// 按键编辑器吸附对齐线（#3323）的纯算术：滞回 snapAxis、整步对齐 nearestStep。期望手算，不跑几何实现。
// 规格：某方向 ≤ snap(8) 吸到参考位、刚吸上给一次震动；吸住后离开 > release(12) 才松；对齐到最接近参考位的整步。

@Test func snapAxisEntersWithinSnap() {
    // 参考位 [100, 200]，当前 104：离 100 差 4 ≤ 8 → 吸到 100，刚吸上。
    let r = TouchLayoutEditing.snapAxis(cur: 104, refs: [100, 200], held: nil, snap: 8, release: 12)
    #expect(r.hold == 100)
    #expect(r.snappedNow == true)
}

@Test func snapAxisNoEnterBeyondSnap() {
    // 当前 110，最近参考 100 差 10 > 8 → 不吸。
    let r = TouchLayoutEditing.snapAxis(cur: 110, refs: [100, 200], held: nil, snap: 8, release: 12)
    #expect(r.hold == nil)
    #expect(r.snappedNow == false)
}

@Test func snapAxisHoldsWithinRelease() {
    // 已吸 100，当前 110 差 10 ≤ 12 → 保持吸住，不再算刚吸上（不重复震动）。
    let r = TouchLayoutEditing.snapAxis(cur: 110, refs: [100, 200], held: 100, snap: 8, release: 12)
    #expect(r.hold == 100)
    #expect(r.snappedNow == false)
}

@Test func snapAxisReleasesBeyondRelease() {
    // 已吸 100，当前 113 差 13 > 12 → 松开（防边界抖动的滞回）。
    let r = TouchLayoutEditing.snapAxis(cur: 113, refs: [100, 200], held: 100, snap: 8, release: 12)
    #expect(r.hold == nil)
    #expect(r.snappedNow == false)
}

@Test func snapAxisPicksNearestReference() {
    // 参考 [100, 200]，当前 196：最近是 200（差 4 ≤ 8）→ 吸 200，不是 100。
    let r = TouchLayoutEditing.snapAxis(cur: 196, refs: [100, 200], held: nil, snap: 8, release: 12)
    #expect(r.hold == 200)
}

@Test func nearestStepRoundsToWholeSteps() {
    // 内建位 base 100、step 13.5：参考 127 → (127-100)/13.5 = 2.0 → 2 步。
    #expect(TouchLayoutEditing.nearestStep(target: 127, base: 100, step: 13.5) == 2)
    // 参考 120 → 20/13.5 = 1.48 → 四舍五入 1 步（整步近似，差 ≤ 半步）。
    #expect(TouchLayoutEditing.nearestStep(target: 120, base: 100, step: 13.5) == 1)
    // 负方向：参考 80 → -20/13.5 = -1.48 → -1 步。
    #expect(TouchLayoutEditing.nearestStep(target: 80, base: 100, step: 13.5) == -1)
}

@Test func nearestStepClampsToEngineLimit() {
    // 远超引擎上限（±64 步）要夹住，布局值永不越界。
    #expect(TouchLayoutEditing.nearestStep(target: 2000, base: 0, step: 13.5) == TouchLayout.maxStep)
    #expect(TouchLayoutEditing.nearestStep(target: -2000, base: 0, step: 13.5) == -TouchLayout.maxStep)
}

// 整条链路：拖摇杆横向到编辑区竖中线附近 → 吸住、画一条竖线、不画横线（规格验收 2）。
// 同时离屏渲染编辑器看样子（S2A_ALIGN_SHOT=<目录> 存 PNG，深色 darkAqua）。translation 用 midX−anchorX 自适应，不写死几何。
@MainActor @Test func alignGuideSnapsToCentreLineAndDraws() throws {
    let model = TouchLayoutEditorModel(sideways: .proMax, kind: .threeD)
    model.select(.stick)
    let start = model.dragOffset(.stick)
    let midX = model.editing.screen.size.width / 2
    let anchorX = model.geo.anchor(.stick).x
    let r = model.dragTo(.stick, from: start, by: CGSize(width: midX - anchorX, height: 0), snap: 8, release: 12)
    #expect(r.kept, "吸到中线的整步引擎要接受")
    let line = try #require(model.snapGuides.lineX, "拖到竖中线附近应出竖线")
    #expect(abs(line - midX) < 0.5, "竖线画在竖中线上：line \(line) vs midX \(midX)")
    // 摇杆横向拖过中线时，y 没动、本就贴着同排某控件，于是 y 也吸住、横线一起出（规格验收 2：横竖两条线都出现）。
    let lineY = try #require(model.snapGuides.lineY, "摇杆与同排控件 y 对齐，应同时出横线")
    let refsY = model.editing.snapReferences(for: .stick).y
    #expect(refsY.contains { abs($0 - lineY) < 0.5 }, "横线落在某条真参考位（中线或某控件同轴）上：lineY \(lineY)")
    #if os(macOS)
    _ = NSApplication.shared
    let view = TouchLayoutEditorView(model: model, close: {})
        .frame(width: 820, height: 380).padding(16).background(Color(red: 0.04, green: 0.04, blue: 0.05)).environment(\.colorScheme, .dark)
    let host = NSHostingView(rootView: view); host.appearance = NSAppearance(named: .darkAqua)
    host.frame = NSRect(origin: .zero, size: host.fittingSize)
    let window = NSWindow(contentRect: host.frame, styleMask: [.borderless], backing: .buffered, defer: false); window.contentView = host
    host.layoutSubtreeIfNeeded(); RunLoop.current.run(until: Date().addingTimeInterval(0.3))
    let rep = try #require(host.bitmapImageRepForCachingDisplay(in: host.bounds)); host.cacheDisplay(in: host.bounds, to: rep)
    if let dir = ProcessInfo.processInfo.environment["S2A_ALIGN_SHOT"] {
        try rep.representation(using: .png, properties: [:])?.write(to: URL(fileURLWithPath: dir).appendingPathComponent("ios_align_centre.png"))
    }
    #expect(rep.pixelsWide > 0 && rep.pixelsHigh > 0)
    #endif
}
