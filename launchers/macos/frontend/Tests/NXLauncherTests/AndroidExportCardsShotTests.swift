// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
import AppKit
import SwiftUI
import XCTest
import TestPixels
import NXCore
import NXModel
@testable import NXLauncher
import S2ArmAppleAdapter
@testable import NX2AppleUI

/// 出包页平台卡（安卓开放：Beta 小标 + 备注；勾上安卓后的「推到哪台安卓手机（可选）」行）六语各一张。纯离屏：NSHostingView 不进窗口直接画进位图，不开窗口。
/// S2A_ANDROID_SHOT=<目录> 时存整页 PNG 看样子；判据只核画得出东西、每门语言的备注有译文（不是键名回退）
@MainActor final class AndroidExportCardsShotTests: XCTestCase {
    func testShotsExportPlatformCards() throws {
        _ = NSApplication.shared
        let was = ExportPlatform.androidEnabled
        ExportPlatform.androidEnabled = true
        defer { ExportPlatform.androidEnabled = was }
        let root = FileManager.default.temporaryDirectory.appendingPathComponent("android-cards-\(UUID().uuidString)")
        try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
        defer { try? FileManager.default.removeItem(at: root) }
        let game = try XCTUnwrap(GameSummary(catalog: ["id": "0100A", "name": "Alpha"]))
        for code in ["zh", "en", "es", "fr", "ja", "zh-Hant"] {
            let lang = try XCTUnwrap(Lang.find(code), code)
            let note = BackendText.launcherText("export.note.android", language: lang.sharedCode)
            XCTAssertFalse(note.isEmpty || note.contains("export.note"), "\(code)：备注有译文")
            let model = S2ArmLauncherModel(client: JobClient(environment: JobEnvironment(privateRoot: root, resources: root, library: root.path, libraryId: "x")))
            if !model.exportTargets.contains(.android) { model.toggleExport(.android) }   // 勾上安卓：出「推到哪台安卓手机（可选）」那行（没连手机的提示）
            XCTAssertTrue(model.exportTargets.contains(.android), "\(code)：安卓勾上了")
            let none = BackendText.launcherText("export.android.none", language: lang.sharedCode)
            XCTAssertFalse(none.isEmpty || none.contains("export.android") || none.contains("APK"), "\(code)：没连手机的提示有译文、不再提 APK")
            let width: CGFloat = 1120, height: CGFloat = 760
            let page = ExportView(model: model, covers: CoverCache(), game: game)
                .environmentObject(Localizer(lang)).environmentObject(PadFocus())
                .frame(width: width, height: height, alignment: .topLeading)
                .background(Color(red: 0.07, green: 0.07, blue: 0.08)).environment(\.colorScheme, .dark)
                .transaction { $0.disablesAnimations = true; $0.animation = nil }
            let host = NSHostingView(rootView: page)
            host.appearance = NSAppearance(named: .darkAqua)
            host.frame = NSRect(x: 0, y: 0, width: width, height: height)
            host.layoutSubtreeIfNeeded()
            let rep = try XCTUnwrap(TestPixels.render(host))
            var ink = 0; let px = try XCTUnwrap(TestPixels(rep))
            for y in stride(from: 0, to: px.height, by: 4) { for x in stride(from: 0, to: px.width, by: 4) {
                if let c = px[x, y], c.red + c.green + c.blue > 0.9 { ink += 1 } } }
            XCTAssertGreaterThan(ink, 200, "\(code)：离屏画出来是空的")
            if let dir = ProcessInfo.processInfo.environment["S2A_ANDROID_SHOT"] {
                try rep.representation(using: .png, properties: [:])?.write(to: URL(fileURLWithPath: dir).appendingPathComponent("mac-export-cards-\(lang.sharedCode).png"))
            }
        }
    }
}
