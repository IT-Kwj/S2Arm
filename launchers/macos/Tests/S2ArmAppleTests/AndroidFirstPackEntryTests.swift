// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
import AppKit
import SwiftUI
import XCTest
import TestPixels
@testable import NX2AppleUI
@testable import S2ArmAppleAdapter
@testable import S2ArmApple

/// 0.7.3 游戏页安卓入口 + 置灰原因：
///   ① 还没出过安卓包（catalog android = null / 旧作业层没这字段）、安卓出包开着 → 「出安卓包」；出过 → 不出这颗，换安卓「更新这款」三态；安卓出包关着 → 都不出
///   ② 游戏页这款的按钮为什么灰（entry.blocked.*）、右键「出包」为什么灰（存放位置），原因码 → 中文原句
/// 期望值都手写，不跑被测实现推导。出图全部离屏（NSHostingView 不进窗口），S2A_ANDROID_SHOT=<目录> 时存 PNG。
/// 负对照：androidFirstPack 恒 false → testFirstPackThenThreeStates 红；entryBlockKey 去掉 playHolds 那行 → testBlockReasons 红；
///   androidEntry 不认 firstPack → testAndroidEntrySlot 红；安卓那一格放回单独一行 → testAndroidSlotSharesTheActionRow 红；
///   cardMenuRows 去掉「还没有游戏文件夹」那行 → testCardMenuRows 红
@MainActor final class AndroidFirstPackEntryTests: XCTestCase {
    private var root: URL!
    private var savedLanguage: String?

    override func setUp() async throws {
        DriftingGlow.frozenTime = 0
        _ = NSApplication.shared
        savedLanguage = UserDefaults.standard.volatileDomain(forName: UserDefaults.argumentDomain)["appLanguage"] as? String
        setLanguage("zh")
        root = FileManager.default.temporaryDirectory.appendingPathComponent("s2arm-android-firstpack-" + UUID().uuidString)
        try FileManager.default.createDirectory(at: root.appendingPathComponent("Engine/pack/jobs"), withIntermediateDirectories: true)
        try Data().write(to: root.appendingPathComponent("Engine/pack/jobs/main.py"))
    }

    override func tearDown() async throws {
        setLanguage(savedLanguage)
        try? FileManager.default.removeItem(at: root)
    }

    private func setLanguage(_ lang: String?) {
        let d = UserDefaults.standard; var a = d.volatileDomain(forName: UserDefaults.argumentDomain); a["appLanguage"] = lang; d.setVolatileDomain(a, forName: UserDefaults.argumentDomain)
    }

    static let a = "0100AAAA00000000", b = "0100BBBB00000000", c = "0100CCCC00000000", d = "0100DDDD00000000"

    func testFirstPackThenThreeStates() async throws {
        let model = try await launch([AndroidLibraryStatusTests.neverPacked(Self.a, "Alpha"),
                                      AndroidLibraryStatusTests.packed(Self.b, "Beta", update: ["game"]),
                                      AndroidLibraryStatusTests.packed(Self.c, "Gamma", update: []),
                                      AndroidEntryShotTests.game(Self.d, "Delta")])
        let g = { (id: String) in model.games.first { $0.id == id }! }
        // 没出过：出「出安卓包」，安卓「更新这款」不出
        XCTAssertTrue(model.androidFirstPack(g(Self.a)), "没出过安卓包：游戏页出「出安卓包」")
        XCTAssertEqual(model.androidUpdateButton(g(Self.a)), .hidden)
        XCTAssertTrue(model.androidFirstPack(g(Self.d)), "旧作业层没 android 字段：当没出过，也出「出安卓包」")
        XCTAssertEqual(model.androidUpdateButton(g(Self.d)), .hidden)
        // 出过：不出「出安卓包」，换三态
        XCTAssertFalse(model.androidFirstPack(g(Self.b)), "出过：不再出「出安卓包」")
        XCTAssertEqual(model.androidUpdateButton(g(Self.b)), .update(["game"]))
        XCTAssertFalse(model.androidFirstPack(g(Self.c)))
        XCTAssertEqual(model.androidUpdateButton(g(Self.c)), .upToDate)
        // 安卓出包关着：都不出
        model.androidEnabled = false
        for id in [Self.a, Self.b, Self.c, Self.d] {
            XCTAssertFalse(model.androidFirstPack(g(id)), "安卓出包关着：不出「出安卓包」")
            XCTAssertEqual(model.androidUpdateButton(g(id)), .hidden)
        }
        XCTAssertEqual(BackendText.launcherText("exportgame.android.start", language: "zh-Hans"), "出安卓包")
    }

    func testBlockReasons() async throws {
        let model = try await launch([AndroidLibraryStatusTests.neverPacked(Self.a, "Alpha"), AndroidLibraryStatusTests.neverPacked(Self.b, "Beta")])
        let ga = try XCTUnwrap(model.games.first { $0.id == Self.a })
        let gb = try XCTUnwrap(model.games.first { $0.id == Self.b })
        /// 原因键非空 ⇔ 原置灰判据（mainHolds || phoneHolds）：换成按原因置灰不改变什么时候灰
        func same(_ why: String) { XCTAssertEqual(model.entryBlockKey(ga) != nil, model.mainHolds(ga.id) || model.phoneHolds(ga.id), why) }

        XCTAssertNil(model.entryBlockKey(ga, queue: true, androidCheck: true), "没事：不灰")
        same("空闲")
        model.playSession = JobSession(kind: .play, gameID: Self.a, name: "Alpha")
        XCTAssertEqual(model.entryBlockKey(ga), "entry.blocked.playing"); same("在玩")
        model.playSession = nil
        model.session = JobSession(kind: .export, gameID: Self.a, name: "Alpha")
        XCTAssertEqual(model.entryBlockKey(ga), "entry.blocked.packing"); same("在出这款")
        XCTAssertNil(model.entryBlockKey(gb), "出的是别的款：这款不灰")
        model.session = JobSession(kind: .prepare, gameID: Self.a, name: "Alpha")
        XCTAssertEqual(model.entryBlockKey(ga), "entry.blocked.packing")
        model.session = JobSession(kind: .clearCache, gameID: Self.a, name: "Alpha")
        XCTAssertEqual(model.entryBlockKey(ga), "entry.blocked.busy"); same("清缓存")
        model.session = nil
        model.phoneSession = JobSession(kind: .install, gameID: Self.a, name: "Alpha")
        XCTAssertEqual(model.entryBlockKey(ga), "entry.blocked.phone"); same("在推这款")
        model.phoneSession = nil
        // 排进出包队列（主槽在出别的款时再出这款）：只有带 queue 的入口（安卓两颗）因此灰
        var other = JobSession(kind: .export, gameID: Self.b, name: "Beta"); other.export = ExportRun(platforms: [.ios])   // 出包会话带平台队列（同真出包）
        model.session = other
        XCTAssertNil(model.export(ga, platforms: [.android]))
        XCTAssertTrue(model.exportQueue.contains { $0.game.id == Self.a })
        XCTAssertEqual(model.entryBlockKey(ga, queue: true), "entry.blocked.queued")
        XCTAssertNil(model.entryBlockKey(ga), "iPhone「更新这款」原判据不看出包队列")
        model.session = nil
        model.androidUpdating.insert(Self.a)
        XCTAssertEqual(model.entryBlockKey(ga, androidCheck: true), "entry.blocked.androidCheck")
        model.androidUpdating.remove(Self.a)

        // 右键「出包」：存放位置
        func at(_ state: String) -> GameSummary { GameSummary(id: Self.a, name: "Alpha", location: GameLocation(catalog: ["state": state])) }
        XCTAssertEqual(S2ArmLauncherModel.locationBlockKey(at("offline")), "entry.blocked.offline")
        XCTAssertEqual(S2ArmLauncherModel.locationBlockKey(at("missing")), "entry.blocked.missing")
        XCTAssertNil(S2ArmLauncherModel.locationBlockKey(at("ok")))
        XCTAssertNil(S2ArmLauncherModel.locationBlockKey(at("none")), "none 原判据不灰出包")

        // 原因码 → 中文原句（手写）；其余五种语言都有译文
        let zh: [String: String] = [
            "entry.blocked.offline": "存放位置没连上，连上后可用",
            "entry.blocked.missing": "找不到这款的游戏文件，暂时用不了",
            "entry.blocked.playing": "正在玩这款，退出游戏后可用",
            "entry.blocked.packing": "正在出这款的包，完成后可用",
            "entry.blocked.updating": "正在更新这款，完成后可用",
            "entry.blocked.phone": "这款的手机任务还没做完，完成后可用",
            "entry.blocked.queued": "这款已排进出包队列，出完后可用",
            "entry.blocked.androidCheck": "正在查看连着的安卓手机，马上就好",
            "entry.blocked.sgrade": "这款正在升级 S 级优化，完成后可用",
            "entry.blocked.import": "正在导入游戏，完成后可用",
            "entry.blocked.space": "正在释放空间，完成后可用",
            "entry.blocked.busy": "正在处理别的任务，完成后可用",
        ]
        for (key, text) in zh {
            XCTAssertEqual(BackendText.launcherText(key, language: "zh-Hans"), text)
            for lang in ["en", "zh-Hant", "ja", "es", "fr"] {
                let t = BackendText.launcherText(key, language: lang)
                XCTAssertFalse(t.isEmpty || t.hasPrefix("entry.blocked.") || (lang != "zh-Hant" && t == text), "\(lang) \(key)：缺译文")
            }
        }
    }

    /// 安卓那一格（同一个位置只换文字和状态）：没出过 → firstPack；出过要更新 → update；出过无需更新 → upToDate；安卓出包关着 → hidden
    func testAndroidEntrySlot() async throws {
        let model = try await launch([AndroidLibraryStatusTests.neverPacked(Self.a, "Alpha"),
                                      AndroidLibraryStatusTests.packed(Self.b, "Beta", update: ["engine"]),
                                      AndroidLibraryStatusTests.packed(Self.c, "Gamma", update: [])])
        let g = { (id: String) in model.games.first { $0.id == id }! }
        XCTAssertEqual(model.androidEntry(g(Self.a)), .firstPack)
        XCTAssertEqual(model.androidEntry(g(Self.b)), .update(["engine"]))
        XCTAssertEqual(model.androidEntry(g(Self.c)), .upToDate)
        model.androidEnabled = false
        for id in [Self.a, Self.b, Self.c] { XCTAssertEqual(model.androidEntry(g(id)), .hidden) }
    }

    /// 出过包前后按钮不跳行：同一款只差安卓状态（没出过 ↔ 出过无需更新）离屏各画一张，详情区（画面下半）不同的像素行只能连成一段（安卓那一格那一行）；
    func testAndroidSlotDoesNotMove() async throws {
        for width: CGFloat in [1280, 800] {
            let never = try await launch([AndroidLibraryStatusTests.neverPacked(Self.a, "Alpha Probe Game").merging(["ready": true, "iphoneReady": true]) { $1 }])
            never.selectedID = Self.a
            let packed = try await launch([AndroidLibraryStatusTests.packed(Self.a, "Alpha Probe Game", update: []).merging(["ready": true, "iphoneReady": true]) { $1 }])
            packed.selectedID = Self.a
            let a = try XCTUnwrap(TestPixels(try render(never, width: width))), b = try XCTUnwrap(TestPixels(try render(packed, width: width)))
            XCTAssertEqual(a.height, b.height)
            var rows: [Int] = []
            for y in (a.height * 55 / 100)..<a.height {
                for x in stride(from: 0, to: a.width, by: 2) {
                    if let p = a[x, y], let q = b[x, y], abs(p.red - q.red) + abs(p.green - q.green) + abs(p.blue - q.blue) > 0.12 { rows.append(y); break }
                }
            }
            var bands = 0, last = -100
            for y in rows { if y - last > 6 { bands += 1 }; last = y }
            XCTAssertFalse(rows.isEmpty, "\(width)：两种状态画出来一样（安卓那一格没变？）")
            XCTAssertEqual(bands, 1, "\(width)：详情区有 \(bands) 段不同（应只有安卓那一格一段）：\(rows.first ?? -1)…\(rows.last ?? -1)")
        }
    }

    /// 安卓那一格不另占一行：安卓出包开 / 关各画一张，标题那些行（详情区靠下对齐，多一行就会整体上移）一个像素都不变，不同处只在按钮那一排
    func testAndroidSlotSharesTheActionRow() async throws {
        for width: CGFloat in [1280, 800] {
            func shot(android: Bool) async throws -> TestPixels {
                let model = try await launch([AndroidLibraryStatusTests.neverPacked(Self.a, "Alpha Probe Game").merging(["ready": true, "iphoneReady": true]) { $1 }])
                model.selectedID = Self.a; model.androidEnabled = android
                return try XCTUnwrap(TestPixels(try render(model, width: width)))
            }
            let on = try await shot(android: true), off = try await shot(android: false)
            let rows = ((on.height * 55 / 100)..<on.height).filter { y in
                stride(from: 0, to: on.width, by: 2).contains { x in
                    guard let p = on[x, y], let q = off[x, y] else { return false }
                    return abs(p.red - q.red) + abs(p.green - q.green) + abs(p.blue - q.blue) > 0.12
                }
            }
            XCTAssertFalse(rows.isEmpty, "\(width)：安卓那一格没画出来")
            let span = CGFloat((rows.last ?? 0) - (rows.first ?? 0)) * 800 / CGFloat(on.height)
            XCTAssertLessThan(span, 60, "\(width)：开着安卓时详情区多出一行（不同处高 \(span) 点）")
        }
    }

    /// 右键菜单（同一份 cardMenuRows 画离屏核对图 CardMenuPreview）：哪项灰、灰的说明写在哪一行。期望手写
    func testCardMenuRows() async throws {
        let ok: [String: Any] = ["state": "ok", "path": "/lib/Games/Alpha", "folder": "/lib/Games/Alpha"]
        let model = try await launch([AndroidEntryShotTests.game(Self.a, "Alpha"),                                                         // 没有 location → none
                                      AndroidEntryShotTests.game(Self.b, "Beta").merging(["location": ["state": "offline", "path": "/lib2/Offline"]]) { $1 },
                                      AndroidEntryShotTests.game(Self.c, "Gamma").merging(["location": ok]) { $1 }])
        let g = { (id: String) in model.games.first { $0.id == id }! }
        func shape(_ rows: [CardMenuRow]) -> [String] {
            rows.map { r in
                switch r.kind {
                case .item(let enabled, _): return r.id + (enabled ? "" : "（灰）")
                case .note:
                    if case .shared(let k) = r.title { return "说明 " + k }
                    if r.title == .busy { return "说明 作业在跑" }
                    return "说明"
                case .divider: return "—"
                }
            }
        }
        XCTAssertEqual(shape(model.cardMenuRows(g(Self.a))),
                       ["export", "launchSettings", "—", "reveal（灰）", "move（灰）", "clearCache", "说明 entry.blocked.noFolder", "—", "delete"])
        XCTAssertEqual(shape(model.cardMenuRows(g(Self.b))),
                       ["export（灰）", "launchSettings（灰）", "说明 entry.blocked.offline", "—", "reveal", "move（灰）", "clearCache（灰）", "—", "delete"])
        XCTAssertEqual(shape(model.cardMenuRows(g(Self.c))),
                       ["export", "launchSettings", "—", "reveal", "move", "clearCache", "—", "delete"])
        model.session = JobSession(kind: .clearCache, gameID: Self.b, name: "Beta")
        XCTAssertEqual(shape(model.cardMenuRows(g(Self.c))),
                       ["export", "launchSettings", "—", "reveal", "move（灰）", "clearCache（灰）", "说明 作业在跑", "—", "delete"])
        XCTAssertEqual(BackendText.launcherText("entry.blocked.noFolder", language: "zh-Hans"), "这款还没有自己的游戏文件夹，没有东西可移动")
        XCTAssertEqual(BackendText.launcherText("entry.blocked.packingOther", language: "zh-Hans"), "正在出别的游戏的包（出包要用共用的缓存），出完后可用")
        for lang in ["en", "zh-Hant", "ja", "es", "fr"] {
            for key in ["entry.blocked.noFolder", "entry.blocked.packingOther"] {
                let t = BackendText.launcherText(key, language: lang)
                XCTAssertFalse(t.isEmpty || t.hasPrefix("entry.blocked."), "\(lang) \(key)：缺译文")
            }
        }
        // 离屏核对图：没有游戏文件夹 / 存放位置没连上 / 有作业在跑（真 busyHint 句子）
        try shotMenu(model, model.cardMenuRows(g(Self.c)), "mac_cardmenu_busy_zh")
        model.session = nil
        for (name, game) in [("noFolder", g(Self.a)), ("offline", g(Self.b))] {
            try shotMenu(model, model.cardMenuRows(game), "mac_cardmenu_\(name)_zh")
        }
    }

    /// 六语 × 两种宽度（1280 / 800 = 窗口最小宽）：最挤一排 = 开始游戏 + iPhone「更新这款」+「导出…」+ 安卓那一格（出安卓包 / 更新这款 · 安卓）+ … + ♡，始终一行
    func testShots() async throws {
        for lang in ["zh", "zh-Hant", "en", "ja", "es", "fr"] {
            setLanguage(lang)
            for (state, game) in [("firstpack", AndroidLibraryStatusTests.neverPacked(Self.a, "Alpha Probe Game")),
                                  ("update", AndroidLibraryStatusTests.packed(Self.a, "Alpha Probe Game", update: ["launcher"]))] {
                let model = try await launch([game.merging(["ready": true, "iphoneReady": true]) { $1 }])
                model.updateHints = [Self.a: ["shader"]]
                model.selectedID = Self.a
                for width: CGFloat in [1280, 800] {
                    try save(render(model, width: width), "mac_hero_android_\(state)_\(lang)_w\(Int(width))")
                }
            }
        }
    }

    private func launch(_ games: [[String: Any]]) async throws -> S2ArmLauncherModel {
        let runner = AndroidShotRunner(); runner.games = games
        let model = S2ArmLauncherModel(client: JobClient(environment: JobEnvironment(
            privateRoot: root, resources: root, library: root.appendingPathComponent("lib").path, libraryId: "android-firstpack-" + UUID().uuidString), runner: runner))
        model.runAlert = { _ in .alertFirstButtonReturn }
        model.refresh()
        for _ in 0..<300 where !model.libraryLoaded || model.games.count != games.count { try? await Task.sleep(for: .milliseconds(10)) }
        XCTAssertEqual(model.games.count, games.count)
        return model
    }

    private func render(_ model: S2ArmLauncherModel, width: CGFloat) throws -> NSBitmapImageRep {
        let view = S2ArmAppleRootView(model: model, brand: Brand.name).s2aLocalized().frame(width: width, height: 800)
            .background(Color(red: 0.11, green: 0.11, blue: 0.12)).environment(\.colorScheme, .dark)
        return try bitmap(AnyView(view), NSSize(width: width, height: 800))
    }

    private func bitmap(_ view: AnyView, _ size: NSSize) throws -> NSBitmapImageRep {
        let host = NSHostingView(rootView: view)
        host.appearance = NSAppearance(named: .darkAqua)
        host.frame = NSRect(origin: .zero, size: size)
        host.layoutSubtreeIfNeeded()
        RunLoop.main.run(until: Date().addingTimeInterval(0.4)); host.layoutSubtreeIfNeeded()
        let rep = try XCTUnwrap(TestPixels.render(host))
        return rep
    }

    private func shotMenu(_ model: S2ArmLauncherModel, _ rows: [CardMenuRow], _ name: String) throws {
        let view = CardMenuPreview(model: model, rows: rows).s2aLocalized().padding(20).frame(width: 340, height: 420, alignment: .topLeading)
            .background(Color(red: 0.11, green: 0.11, blue: 0.12)).environment(\.colorScheme, .dark)
        try save(bitmap(AnyView(view), NSSize(width: 340, height: 420)), name)
    }

    private func save(_ rep: NSBitmapImageRep, _ name: String) throws {
        if let dir = ProcessInfo.processInfo.environment["S2A_ANDROID_SHOT"] {
            try rep.representation(using: .png, properties: [:])?.write(to: URL(fileURLWithPath: dir).appendingPathComponent(name + ".png"))
        }
    }
}
