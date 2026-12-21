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

/// #3374（D-AY2J）登录过期（Apple 1100 session expired）失败卡：续签复用的旧登录态失效时，失败卡的「下一步」按平台给两份文案——
/// Mac 通用壳指向启动器自带的「登录 Apple ID / 换一个 Apple ID」+ 双重认证、不提 Impactor；Windows 走自带 Impactor（移除 / 添加账号）。
/// 纯离屏：NSHostingView 不进窗口直接画进位图，不开窗口（与 AndroidExportCardsShotTests 同法）。S2A_LOGIN_SHOT=<目录> 存两张 PNG 看样子；
/// 判据：两张都画得出东西；Mac 文案不得出现 Impactor、Windows 文案走 Impactor（和 pack/jobs/errors.py 的 RECOVERY/WINDOWS_RECOVERY 逐字一致，errors 侧单测守一致性）。
@MainActor final class AppleLoginExpiredCardShotTests: XCTestCase {
    static let macText = "Apple ID 登录已过期：你点的「续签」用的是旧的登录状态，苹果已经不认（会提示 session expired），续签多少次都不会成。请做一次完整的重新登录——点「登录 Apple ID」，已登录的账号那一行写的是「换一个 Apple ID」（导出页、设置 →「签名身份」下面、失败这一行都有），用同一个 Apple ID 重新填邮箱和密码，并完成你苹果设备上弹出的双重认证验证码，再点这台的「重试」。密码只用于这次向 Apple 登录，S2Arm 不保存。"
    static let winText = "Apple ID 登录已过期，请重新登录后再装：在导出页点「打开 Impactor」→「设置」，选中你的 Apple ID 点「移除账号」，再点「添加账号」用同一个 Apple ID 重新登录（邮箱、密码、手机上的验证码，输入前切到英文输入法），然后回来点这台的「重试」。密码只在 Impactor 里输，S2Arm 不经手。"

    func testShotFailureCardPerPlatform() throws {
        _ = NSApplication.shared
        XCTAssertFalse(Self.macText.contains("Impactor"), "Mac 文案不得提 Impactor")
        XCTAssertTrue(Self.winText.contains("Impactor") && Self.winText.contains("移除账号"), "Windows 文案走 Impactor")
        let lang = try XCTUnwrap(Lang.find("zh"))
        let shotDir = ProcessInfo.processInfo.environment["S2A_LOGIN_SHOT"]
        for (tag, text) in [("mac", Self.macText), ("windows", Self.winText)] {
            let root = FileManager.default.temporaryDirectory.appendingPathComponent("login-card-\(UUID().uuidString)")
            try FileManager.default.createDirectory(at: root, withIntermediateDirectories: true)
            defer { try? FileManager.default.removeItem(at: root) }
            let model = S2ArmLauncherModel(client: JobClient(environment: JobEnvironment(privateRoot: root, resources: root, library: root.path, libraryId: "x")))
            var session = JobSession(kind: .install, gameID: "0100A", name: "Alpha")
            session.phase = .finished(.failed)
            session.failureCode = "apple_session_expired"
            session.message = "Apple ID 登录已过期"
            session.suggestion = text
            let width: CGFloat = 820, height: CGFloat = 640
            let page = PhoneJobPanel(model: model, session: session)
                .environmentObject(Localizer(lang)).environmentObject(PadFocus())
                .frame(width: width, height: height, alignment: .topLeading)
                .background(Color(red: 0.07, green: 0.07, blue: 0.08)).environment(\.colorScheme, .dark)
                .transaction { $0.disablesAnimations = true; $0.animation = nil }
            let host = NSHostingView(rootView: page)
            host.appearance = NSAppearance(named: .darkAqua)
            host.frame = NSRect(x: 0, y: 0, width: width, height: height)
            host.layoutSubtreeIfNeeded()
            let rep = try XCTUnwrap(host.bitmapImageRepForCachingDisplay(in: host.bounds)); host.cacheDisplay(in: host.bounds, to: rep)
            var ink = 0; let px = try XCTUnwrap(TestPixels(rep))
            for y in stride(from: 0, to: px.height, by: 4) { for x in stride(from: 0, to: px.width, by: 4) {
                if let c = px[x, y], c.red + c.green + c.blue > 0.9 { ink += 1 } } }
            XCTAssertGreaterThan(ink, 200, "\(tag)：离屏画出来是空的")
            if let shotDir { try rep.representation(using: .png, properties: [:])?.write(to: URL(fileURLWithPath: shotDir).appendingPathComponent("mac-login-expired-\(tag).png")) }
        }
    }
}
