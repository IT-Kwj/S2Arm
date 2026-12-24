// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
import AppKit
import SwiftUI
import XCTest
import TestPixels
@testable import NX2AppleUI
@testable import S2ArmAppleAdapter
@testable import S2ArmApple

/// 0.7.0 安卓（Beta）口径的界面对照图：首页（欢迎页大标题 / 副句 / 底部一行、品牌）、出包页（鸿蒙卡「计划中」）、批量出包清单与结果。
///   全部离屏（NSHostingView 不进窗口、darkAqua，同 MacWalkthroughTests），S2A_ANDROID_SHOT=<目录> 时存 PNG；不给也照跑，只核每张画出了东西。
///   只用改动前后都有的接口，同一份能在改动前的树上出「改前」图
@MainActor final class AndroidEntryShotTests: XCTestCase {
    private var root: URL!
    private var savedLanguage: String?

    override func setUp() async throws {
        _ = NSApplication.shared
        savedLanguage = UserDefaults.standard.volatileDomain(forName: UserDefaults.argumentDomain)["appLanguage"] as? String
        do { let d = UserDefaults.standard; var a = d.volatileDomain(forName: UserDefaults.argumentDomain); a["appLanguage"] = "zh"; d.setVolatileDomain(a, forName: UserDefaults.argumentDomain) }
        root = FileManager.default.temporaryDirectory.appendingPathComponent("s2arm-android-shot-" + UUID().uuidString)
        try FileManager.default.createDirectory(at: root.appendingPathComponent("Engine/pack/jobs"), withIntermediateDirectories: true)
        try Data().write(to: root.appendingPathComponent("Engine/pack/jobs/main.py"))
    }

    override func tearDown() async throws {
        do { let d = UserDefaults.standard; var a = d.volatileDomain(forName: UserDefaults.argumentDomain); a["appLanguage"] = savedLanguage; d.setVolatileDomain(a, forName: UserDefaults.argumentDomain) }
        try? FileManager.default.removeItem(at: root)
    }

    static let a = "0100AAAA00000000", b = "0100BBBB00000000"

    private func launch(_ games: [[String: Any]], checks: [[String: Any]] = []) async throws -> S2ArmLauncherModel {
        let runner = AndroidShotRunner(); runner.games = games; runner.checks = checks
        let model = S2ArmLauncherModel(client: JobClient(environment: JobEnvironment(
            privateRoot: root, resources: root, library: root.appendingPathComponent("lib").path, libraryId: "android-shot"), runner: runner))
        model.runAlert = { _ in .alertFirstButtonReturn }
        model.refresh()
        for _ in 0..<300 where !model.libraryLoaded || model.games.count != games.count { try? await Task.sleep(for: .milliseconds(10)) }
        _ = try render(model)
        RunLoop.main.run(until: Date().addingTimeInterval(0.4))
        return model
    }

    private func render(_ model: S2ArmLauncherModel) throws -> NSBitmapImageRep {
        let view = S2ArmAppleRootView(model: model, brand: Brand.name).s2aLocalized().frame(width: 1280, height: 800)
            .background(Color(red: 0.11, green: 0.11, blue: 0.12)).environment(\.colorScheme, .dark)
        let host = NSHostingView(rootView: AnyView(view))
        host.appearance = NSAppearance(named: .darkAqua)
        host.frame = NSRect(x: 0, y: 0, width: 1280, height: 800)
        host.layoutSubtreeIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.3)); host.layoutSubtreeIfNeeded()
        let rep = try XCTUnwrap(TestPixels.render(host))
        return rep
    }

    private func shot(_ model: S2ArmLauncherModel, _ name: String) throws {
        let rep = try render(model)
        var ink = 0; let px = try XCTUnwrap(TestPixels(rep))
        for y in stride(from: 0, to: px.height, by: 6) { for x in stride(from: 0, to: px.width, by: 6) {
            if let c = px[x, y], c.red + c.green + c.blue > 0.9 { ink += 1 } } }
        XCTAssertGreaterThan(ink, 100, "\(name)：离屏画出来是空的")
        if let dir = ProcessInfo.processInfo.environment["S2A_ANDROID_SHOT"] {
            try rep.representation(using: .png, properties: [:])?.write(to: URL(fileURLWithPath: dir).appendingPathComponent(name + ".png"))
        }
    }

    static func game(_ id: String, _ name: String) -> [String: Any] { ["id": id, "name": name, "ready": false, "missing": [], "display": "1.0.0"] }

    func testHomeWelcome() async throws {
        let model = try await launch([])
        XCTAssertTrue(model.showsWelcome)
        try shot(model, "mac_home_welcome")
    }

    /// 新 Mac 只差 Xcode / Metal（只在出 iPhone / Mac 包时用）：欢迎页第 1 步照常打勾往下走，两项留作提示
    func testHomeWelcomeAppleToolsMissing() async throws {
        let model = try await launch([], checks: Self.appleToolsMissing)
        model.checkEnvironment()
        for _ in 0..<300 where model.checks.isEmpty || model.checking { try? await Task.sleep(for: .milliseconds(10)) }
        try shot(model, "mac_home_welcome_xcode_metal_missing")
    }

    /// 六语欢迎页大标题断行
    func testHomeWelcomeTitleSixLanguages() async throws {
        for lang in ["zh", "en", "es", "fr", "ja", "zh-Hant"] {
            do { let d = UserDefaults.standard; var a = d.volatileDomain(forName: UserDefaults.argumentDomain); a["appLanguage"] = lang; d.setVolatileDomain(a, forName: UserDefaults.argumentDomain) }
            let model = try await launch([])
            try shot(model, "mac_home_welcome_title_" + lang)
        }
    }

    static let appleToolsMissing: [[String: Any]] = [
        ["id": "python", "name": "Python", "ok": true, "requiredFor": ["prepare", "launch"]],
        ["id": "xcode", "name": "Xcode", "ok": false, "action": "appStoreXcode", "requiredFor": ["prepare", "launch"]],
        ["id": "metal", "name": "Metal 编译组件", "ok": false, "requiredFor": ["prepare", "launch"]]]

    func testExportPage() async throws {
        let model = try await launch([Self.game(Self.a, "Alpha Probe Game")])
        model.exportFor = Self.a
        try shot(model, "mac_export_page")
    }

    func testBatchDraftAndDone() async throws {
        let model = try await launch([Self.game(Self.a, "Alpha Probe Game"), Self.game(Self.b, "Beta Probe Game")])
        if !model.exportTargets.contains(.android) { model.toggleExport(.android) }   // 出包页上次勾了安卓：清单里安卓默认跟着勾
        model.openBatch([Self.a, Self.b])
        for _ in 0..<300 where model.androidPhones.isEmpty { try? await Task.sleep(for: .milliseconds(10)) }   // 改动前的树不问手机：等满 3 秒照出图
        RunLoop.main.run(until: Date().addingTimeInterval(0.4))
        try shot(model, "mac_batch_draft")
        let done = """
        {"batch":{"schema":1,"location":null,"paused":null,"items":[
         {"gameId":"0100AAAA00000000","name":"Alpha Probe Game","platforms":["iphone","android"],"results":{"iphone":{"state":"completed","output":"/tmp/a.ipa"},"android":{"state":"completed","output":"/tmp/lib/Android/0100AAAA00000000"}}},
         {"gameId":"0100BBBB00000000","name":"Beta Probe Game","platforms":["android"],"results":{"android":{"state":"failed","message":"安卓包已出好，装到手机没成功。","code":"android_install_failed"}}}]},
         "next":null,"summary":{"total":2,"completed":2,"failed":0,"cancelled":0,"pending":0,"unsent":1,"done":true}}
        """
        model.batchState = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(done.utf8)) as? [String: Any])
        model.batchDraft = []
        try shot(model, "mac_batch_done")
    }
}

/// 假作业进程：catalog 回给定的几款；androidDevices 回开关开 + 一台手机；其余作业一律成功、结果为空
final class AndroidShotRunner: JobProcessRunner {
    final class Handle: JobProcessHandle { func terminate() {} }
    var games: [[String: Any]] = []
    var checks: [[String: Any]] = []   // preflight（环境检查）回的检查项
    var plans: [[String: Any]] = []    // 起过的出包编排作业（export）的计划，按起的顺序
    var androidRequests: [[String: Any]] = []   // androidDevices 作业的请求（核带没带 games: true）
    func start(executable: URL, arguments: [String], environment: [String: String],
               onLine: @escaping (Data) -> Void, onStderr: @escaping (Data) -> Void,
               onExit: @escaping (Int32) -> Void) throws -> JobProcessHandle {
        objc_sync_enter(self); defer { objc_sync_exit(self) }
        var request: [String: Any] = [:]
        if let last = arguments.last, last.hasSuffix(".json"), let data = try? Data(contentsOf: URL(fileURLWithPath: last)),
           let r = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any] { request = r }
        var result: [String: Any] = [:]
        switch request["operation"] as? String {
        case "catalog": result = ["games": games, "keys": [:]]
        case "preflight": result = ["checks": checks]
        case "locations": result = ["locations": [["id": "default", "path": NSHomeDirectory() + "/S2Arm", "default": true, "connected": true, "freeBytes": 183_000_000_000]], "last": "default"]
        case "export": if let plan = request["plan"] as? [String: Any] { plans.append(plan) }
        case "androidDevices":   // 旧作业层的样子：不认 games 开关、不回 games
            androidRequests.append(request)
            result = ["enabled": true, "devices": [["serial": "R5CT00PROBE", "state": "device", "model": "Pixel Probe"]]]
        default: break
        }
        let event: [String: Any] = ["schema": 1, "taskId": request["taskId"] as? String ?? "", "type": "result", "state": "succeeded", "result": result, "message": ""]
        DispatchQueue.main.async { onLine(try! JSONSerialization.data(withJSONObject: event)); onExit(0) }
        return Handle()
    }
}
