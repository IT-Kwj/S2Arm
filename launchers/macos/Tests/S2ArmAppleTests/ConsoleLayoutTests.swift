// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
import AppKit
import SwiftUI
import XCTest
import TestPixels
@testable import NX2AppleUI
import S2ArmAppleAdapter

// 首页选中首位「S2Arm」卡时的总控台面板，在最小窗口宽度到常见宽度、中英文下都不能比窗口宽（玩家录屏 0.6.2：
//   面板与「游戏同步」各行被窗口右边缘切掉、像一大块空灰框）；卡片里的手机图标不能被搬到卡片外。
//   只离屏出图：NSHostingView 定尺寸直接排版，不进窗口、不在桌面弹窗。S2A_SNAPSHOT_OUT 给了就把每张图写出来人工看
@MainActor final class ConsoleLayoutTests: XCTestCase {
    private func makeModel(games: Int, runner: LayoutCatalogRunner? = nil) async throws -> S2ArmLauncherModel {
        _ = NSApplication.shared
        let root = FileManager.default.temporaryDirectory.appendingPathComponent("s2arm-console-layout-" + UUID().uuidString)
        addTeardownBlock { try? FileManager.default.removeItem(at: root) }
        try FileManager.default.createDirectory(at: root.appendingPathComponent("Engine/pack/jobs"), withIntermediateDirectories: true)
        try FileManager.default.createDirectory(at: root.appendingPathComponent("lib"), withIntermediateDirectories: true)
        try Data().write(to: root.appendingPathComponent("Engine/pack/jobs/main.py"))
        let model = S2ArmLauncherModel(client: JobClient(environment: JobEnvironment(privateRoot: root, resources: root,
            library: root.appendingPathComponent("lib").path, libraryId: "fixture"), runner: runner ?? LayoutCatalogRunner(count: games)))
        model.refresh()
        for _ in 0..<200 where model.games.count != games { try await Task.sleep(for: .milliseconds(10)) }
        XCTAssertEqual(model.games.count, games)
        return model
    }

    /// 没装 S2Arm、连着的一台手机；每款都「还没推 · 电脑上资源删了」（最长的那句状态）
    private func phone(_ ids: [String]) -> PhoneOverview {
        PhoneOverview(phones: [.init(device: "D1", name: "我的 iPhone", installed: false, shellCurrent: false, bundleId: "", signedAt: nil, free: true,
                                     expiresAtEstimate: nil, online: .some("D1"), lastSeen: nil, signMode: .appleId,
                                     games: ids.map { .init(gameId: $0, state: .notPushed, reasons: [], dataOnComputer: false) })])
    }

    private func render(_ model: S2ArmLauncherModel, size: CGSize, name: String) async throws -> NSHostingView<some View> {
        let host = NSHostingView(rootView: S2ArmAppleRootView(model: model, brand: "S2Arm × NX2Apple")
            .transaction { $0.animation = nil; $0.disablesAnimations = true })   // 不进窗口时动画走不完，会拍到字和图标飞到一半
        host.frame = NSRect(origin: .zero, size: size)
        host.appearance = NSAppearance(named: .darkAqua)   // App 整窗深色（LauncherView preferredColorScheme）；离屏不进窗口，外观要自己给
        // 原先固定等 250 ms + 3 × 250 ms（每次渲染 1 秒，状态用例 24 次渲染约 24 秒，11-28 定因）：改成按状态等——
        //   首页 onAppear 会把选中归到第一款，所以选首位卡后要看它留住了；再等两轮布局里内容最小宽度不变才量。30 秒兜底
        //   这里直接改 selectedID，不走点卡片那条（不会现查手机总览）：面板内容全来自模型里已有的状态，选中留住、布局稳定就是终态
        host.layoutSubtreeIfNeeded()
        var last = CGSize(width: -1, height: -1), stable = 0
        for _ in 0..<1500 {
            if !model.consoleSelected { model.selectedID = S2ArmLauncherModel.consoleID; stable = 0 }
            await Task.yield(); host.layoutSubtreeIfNeeded()
            let size = host.fittingSize
            stable = model.consoleSelected && size == last ? stable + 1 : 0; last = size
            if stable >= 2 { break }
            try await Task.sleep(for: .milliseconds(20))
        }
        XCTAssertTrue(model.consoleSelected)
        if let out = ProcessInfo.processInfo.environment["S2A_SNAPSHOT_OUT"] {
            try await Task.sleep(for: .milliseconds(800))   // 只在出图时：等选卡动画（0.3 秒）走完再拍，不拍到一半
            let bitmap = try XCTUnwrap(TestPixels.render(host))
            try XCTUnwrap(bitmap.representation(using: .png, properties: [:])).write(to: URL(fileURLWithPath: out).appendingPathComponent(name + ".png"))
        }
        return host
    }

    /// 手柄走得到首位的总控台，也走得回来：第一款往左进总控台，总控台往右回第一款；从总控台下面的内容往上，回到总控台而不是换成某款游戏
    func testDpadReachesTheConsoleCardAndComesBack() async throws {
        let model = try await makeModel(games: 3)
        model.phoneOverview = phone(model.games.map(\.id))
        let navigation = model.gamepad
        navigation.source.controllers = { [] }
        let host = NSHostingView(rootView: S2ArmAppleRootView(model: model, brand: "S2Arm")
            .transaction { $0.animation = nil; $0.disablesAnimations = true })
        let window = NSWindow(contentRect: CGRect(x: 80, y: 80, width: 1280, height: 800), styleMask: [.borderless], backing: .buffered, defer: false)
        window.isReleasedWhenClosed = false; window.contentView = host; UIStage.show(window)
        navigation.attach(window); navigation.source.stop(); navigation.source.isActive = { true }
        defer { navigation.detach(); window.close() }
        let first = "card." + model.games[0].id, console = "card." + S2ArmLauncherModel.consoleID
        let press: (LauncherPadAction, @escaping () -> Bool) async throws -> Void = { action, done in
            navigation.handle(action)
            for _ in 0..<300 where !done() { host.layoutSubtreeIfNeeded(); try await Task.sleep(for: .milliseconds(10)) }
        }
        for _ in 0..<300 where !navigation.controlTargets(in: window).contains(where: { $0.id == first }) { host.layoutSubtreeIfNeeded(); try await Task.sleep(for: .milliseconds(10)) }
        model.selectedID = model.games[0].id; navigation.focus(first)
        try await press(.left) { model.consoleSelected }
        XCTAssertEqual(navigation.focusedID, console)
        XCTAssertTrue(model.consoleSelected, "焦点到总控台就选中它，下面换成总控台的内容")
        try await press(.down) { navigation.focusedID != console }
        XCTAssertNotEqual(navigation.focusedID, console, "总控台下面的内容走得进去")
        for _ in 0..<12 where navigation.focusedID?.hasPrefix("card.") != true { try await press(.up) { true }; try await Task.sleep(for: .milliseconds(50)) }
        XCTAssertEqual(navigation.focusedID, console, "往上回到选着的总控台")
        try await press(.right) { !model.consoleSelected }
        XCTAssertEqual(navigation.focusedID, first)
    }

    func testConsoleDeviceSymbolFollowsKind() {
        // #1967：期望手写——作业认出 iPad 画 iPad；iPhone、读不到类型都画 iPhone
        XCTAssertEqual(S2ArmLauncherModel.deviceSymbol("iPad"), "ipad")
        XCTAssertEqual(S2ArmLauncherModel.deviceSymbol("iPhone"), "iphone")
        XCTAssertEqual(S2ArmLauncherModel.deviceSymbol(nil), "ipad.and.iphone")   // #1967：不知道类型不再默认 iPhone
    }

    func testConsolePanelFitsWindowWidth() async throws {
        for lang in ["zh-Hans", "en"] {
            // 设置里的语言选择只放进本进程参数域（不写盘），同 TestLanguage 固定系统语言的做法
            let d = UserDefaults.standard
            var args = d.volatileDomain(forName: UserDefaults.argumentDomain)
            let pinned = args["appLanguage"]
            args["appLanguage"] = lang
            d.setVolatileDomain(args, forName: UserDefaults.argumentDomain)
            let model = try await makeModel(games: 6)
            model.phoneOverview = phone(model.games.map(\.id))
            for width in [800.0, 900, 1000, 1200, 1280, 1440] {
                let size = CGSize(width: width, height: 760)
                let host = try await render(model, size: size, name: "console-\(lang)-\(Int(width))")
                XCTAssertLessThanOrEqual(host.fittingSize.width, width + 0.5, "\(lang) \(Int(width)) 宽：首页内容的最小宽度不能比窗口宽（否则右边被切）")
            }
            args["appLanguage"] = pinned   // 放回原值（TestLanguage 放的 ""），不是撤掉
            d.setVolatileDomain(args, forName: UserDefaults.argumentDomain)
        }
    }
}

extension ConsoleLayoutTests {
    /// 总控台各状态逐页离屏走查（0.6.2 前端走查 c）：只在 Mac 上玩（介绍卡）/ 已装好全部最新 / AltStore 装的 / 装着两个 S2Arm 要选 / 两台手机（一台没名字）。
    ///   800、1440 宽 × 中英；每张都核首页内容最小宽度不超过窗口，图写到 S2A_SNAPSHOT_OUT 人工看
    func testConsoleStatesFitAndRender() async throws {
        let ids = (0..<4).map { String(format: "%016X", $0) }
        func games(_ s: String) -> [[String: Any]] { ids.map { ["gameId": $0, "state": s, "reasons": s == "suggested" ? ["shader"] : [], "dataOnComputer": true] } }
        let soon = Date().addingTimeInterval(5 * 86400).timeIntervalSince1970
        let ok: [String: Any] = ["device": "D1", "name": "我的 iPhone 17 Pro Max", "installed": true, "shellCurrent": true, "bundleId": "io.s2arm.games.teamfixa",
                                 "free": true, "expiresAtEstimate": soon, "online": "D1", "signMode": "appleId", "games": games("latest")]
        var external = ok; external["installedBy"] = "external"; external["signMode"] = "external"
        external["actions"] = ["exportShellIpa", "pushS2arm", "exportS2arm", "handOverIdentity"]; external["games"] = games("notPushed")
        var choose = ok; choose["needsChoice"] = true; choose["games"] = games("suggested")
        choose["candidates"] = [["bundleId": "io.s2arm.games.teamfixa", "team": "TEAMFIXA", "byThisLauncher": true, "identityTeam": "TEAMFIXA"],
                                ["bundleId": "com.altstore.s2arm.TEAMFIXB", "team": "TEAMFIXB", "byThisLauncher": false]]
        var other: [String: Any] = ["device": "00008140-FIXTUREPHONE0000", "name": "", "installed": false, "shellCurrent": false, "bundleId": "",
                                    "free": true, "online": "00008140-FIXTUREPHONE0000", "signMode": "appleId", "games": games("notPushed")]
        other["games"] = games("needsData")
        var pad = ok; pad["name"] = "我的 iPad Pro"; pad["kind"] = "iPad"   // #1967：接 iPad 时卡片和页顶画 iPad
        let scenes: [(String, [[String: Any]])] = [("intro", []), ("latest", [ok]), ("external", [external]), ("choose", [choose]), ("twoPhones", [ok, other]), ("ipad", [pad])]
        for lang in ["zh-Hans", "en"] {
            let d = UserDefaults.standard
            var args = d.volatileDomain(forName: UserDefaults.argumentDomain)
            let pinned = args["appLanguage"]
            args["appLanguage"] = lang
            d.setVolatileDomain(args, forName: UserDefaults.argumentDomain)
            for (scene, phones) in scenes {
                let runner = LayoutCatalogRunner(count: 4); runner.phones = phones
                let model = try await makeModel(games: 4, runner: runner)
                model.phoneOverview = PhoneOverview(result: ["phones": phones])
                for width in [1440.0, 800] {
                    let host = try await render(model, size: CGSize(width: width, height: 900), name: "state-\(scene)-\(lang)-\(Int(width))")
                    XCTAssertLessThanOrEqual(host.fittingSize.width, width + 0.5, "\(scene) \(lang) \(Int(width)) 宽：内容最小宽度超出窗口")
                }
            }
            args["appLanguage"] = pinned   // 放回原值（TestLanguage 放的 ""），不是撤掉
            d.setVolatileDomain(args, forName: UserDefaults.argumentDomain)
        }
    }
}

private final class LayoutCatalogRunner: JobProcessRunner {
    let count: Int
    /// phoneOverview 作业回的手机（nil = 缺省那台没装 S2Arm 的）；场景测试按状态换
    var phones: [[String: Any]]?
    init(count: Int) { self.count = count }
    final class Handle: JobProcessHandle { func terminate() {} }
    func start(executable: URL, arguments: [String], environment: [String: String], onLine: @escaping (Data) -> Void,
               onStderr: @escaping (Data) -> Void, onExit: @escaping (Int32) -> Void) throws -> JobProcessHandle {
        objc_sync_enter(self); defer { objc_sync_exit(self) }
        let request = try JSONSerialization.jsonObject(with: Data(contentsOf: URL(fileURLWithPath: arguments.last!))) as! [String: Any]
        var result: [String: Any] = [:]
        if request["operation"] as? String == "phoneOverview" {   // 选中首位卡会现查一次：回同一台没装 S2Arm 的手机，每款都「还没推 · 电脑上资源删了」
            let games = (0..<count).map { ["gameId": String(format: "%016X", $0), "state": "notPushed", "reasons": [], "dataOnComputer": false] as [String: Any] }
            result = ["phones": phones ?? [["device": "D1", "name": "我的 iPhone", "installed": false, "shellCurrent": false, "bundleId": "", "free": true,
                                  "online": "D1", "signMode": "appleId", "games": games] as [String: Any]]]
        }
        if request["operation"] as? String == "catalog" {
            let names = ["The Legend of Fixture: Breath of the Long Test Name", "Fixture Kart 8 Deluxe", "霍格沃茨之遗（测试夹具）",
                         "电视台的山乡神曲风情（测试夹具）", "Original Fixture 4", "Original Fixture 5"]
            let games = (0..<count).map { i -> [String: Any] in
                ["id": String(format: "%016X", i), "name": names[i % names.count], "ready": true, "missing": [], "customCover": false,
                 "packages": [], "iphoneInstall": NSNull()]
            }
            result = ["games": games, "keys": [:]]
        }
        let event: [String: Any] = ["schema": 1, "taskId": request["taskId"] ?? "", "type": "result", "state": "succeeded", "result": result]
        DispatchQueue.main.async { onLine(try! JSONSerialization.data(withJSONObject: event)); onExit(0) }
        return Handle()
    }
}
