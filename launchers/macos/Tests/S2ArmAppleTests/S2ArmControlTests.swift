import XCTest
import AppKit
@testable import NX2AppleUI
@testable import S2ArmAppleAdapter

// 新前端（S2Arm × NX2Apple，11-07 起发版缺省）的控制口命令表：协议同旧启动器，s2armctl 不改就能连。期望按旧启动器 / s2armctl 的约定手写；
//   这里只测不起作业的分支（参数不对、即将上线、不支持、状态字段），起作业的命令走的是界面按钮背后的同一个模型方法（S2ArmLauncherModel）
@MainActor final class S2ArmControlTests: XCTestCase {
    private var root: URL!
    private var model: S2ArmLauncherModel!
    private var control: S2ArmControl!

    override func setUp() async throws {
        _ = NSApplication.shared
        root = FileManager.default.temporaryDirectory.appendingPathComponent("s2arm-ctl-apple-" + UUID().uuidString)
        try FileManager.default.createDirectory(at: root.appendingPathComponent("logs/jobs"), withIntermediateDirectories: true)
        model = S2ArmLauncherModel(client: JobClient(environment: JobEnvironment(privateRoot: root, resources: root, library: root.appendingPathComponent("lib").path)))
        control = try S2ArmControl(model: model) { XCTFail($0) }
    }
    override func tearDown() async throws { control.stop(); try? FileManager.default.removeItem(at: root) }

    func testDisplayNeedsAGame() async {
        let (code, body) = await post("/display", ["settings": ["quality": "MetalFX"]])
        XCTAssertEqual(code, 400); XCTAssertEqual(body["error"] as? String, "缺 gameId")
    }

    private func post(_ path: String, _ body: [String: Any] = [:]) async -> (Int, [String: Any]) {
        let r = await control.handle(ControlRequest(method: "POST", path: path, headers: [:], body: body))
        return (r.code, (try? JSONSerialization.jsonObject(with: r.body) as? [String: Any]) ?? [:])
    }

    func testRejectsBadArgumentsWithoutStartingJobs() async {
        for t in ["android", "harmony", "ohos"] {
            let (code, b) = await post("/build", ["gameId": "nope", "target": t])
            XCTAssertEqual(code, 400, "没有这款先报 400（\(t)）"); _ = b
        }
        do { let c = await post("/keys").0; XCTAssertEqual(c, 400) }
        do { let c = await post("/games", ["paths": []]).0; XCTAssertEqual(c, 400) }
        do { let c = await post("/prepare", ["gameId": "nope"]).0; XCTAssertEqual(c, 400) }
        do { let c = await post("/ipa", ["gameId": "nope"]).0; XCTAssertEqual(c, 400) }
        do { let c = await post("/install", ["gameId": "nope"]).0; XCTAssertEqual(c, 400) }
        do { let c = await post("/target", ["productType": "iPhone17,1", "os": 26]).0; XCTAssertEqual(c, 400, "机型表没探过不能选") }
        do { let c = await post("/diagnostics", ["action": "x"]).0; XCTAssertEqual(c, 400) }
        do { let c = await post("/cancel", ["taskId": "t"]).0; XCTAssertEqual(c, 400, "没有在跑的作业") }
        do { let c = await post("/retry", ["taskId": "t"]).0; XCTAssertEqual(c, 400) }
        do { let c = await post("/fonts", ["path": ""]).0; XCTAssertEqual(c, 409) }
        do { let c = await post("/onboarding", ["action": "finish"]).0; XCTAssertEqual(c, 200, "新界面没有引导页：忽略、不报错（旧剧本照跑）") }
        do { let c = await post("/nope").0; XCTAssertEqual(c, 404) }
        XCTAssertNil(model.session, "上面这些一个作业都没起")
    }

    /// 0.6.0 发版闸门：/update-phone 与界面手机条按钮同一条路。新手机（这台电脑没有它的装壳记录，phoneUpdate 为空）带 device → 照样装壳；
    ///   不带 device → 照旧 409（控制口往设备上装东西要说明装到哪台）
    func testUpdatePhoneInstallsOnNewPhoneWithDevice() async {
        XCTAssertNil(model.phoneUpdate)
        let none = await post("/update-phone")
        XCTAssertEqual(none.0, 409, "没记录又没说哪台：照旧 409"); XCTAssertNil(model.lastUpdateArgs)
        let (code, body) = await post("/update-phone", ["device": "NEW-UDID"])
        XCTAssertEqual(code, 200, "新手机带 device：同界面按钮直接装（修前 409）"); XCTAssertEqual(body["ok"] as? Bool, true)
        XCTAssertEqual(model.lastUpdateArgs?.device, "NEW-UDID"); XCTAssertEqual(model.lastUpdateArgs?.acceptStale, false)
    }

    /// 有装机记录（壳比本版旧）：照旧更新记录里那台，不带 device 也行
    func testUpdatePhoneWithRecordStillUpdates() async {
        model.phoneUpdates = [PhoneUpdate(catalog: ["device": "OLD-UDID", "name": "甲", "games": [], "stale": []])]
        let (code, body) = await post("/update-phone")
        XCTAssertEqual(code, 200); XCTAssertEqual(body["ok"] as? Bool, true)
        XCTAssertEqual(model.lastUpdateArgs?.device, "OLD-UDID")
    }

    func testExplicitPhoneUsesOnlyItsOwnGamesForConfirmation() async {
        let first = phoneUpdate("FIRST", game: "0100000000010000")
        let second = phoneUpdate("SECOND", game: "0100000000020000")
        model.phoneUpdates = [PhoneUpdate(catalog: first), PhoneUpdate(catalog: second)]

        let (code, body) = await post("/update-phone", ["device": "SECOND", "ask": true])
        XCTAssertEqual(code, 200)
        XCTAssertEqual((body["stale"] as? [[String: String]])?.compactMap { $0["gameId"] }, ["0100000000020000"])
        XCTAssertEqual(model.updateConfirm?.device, "SECOND")
        XCTAssertNil(model.phoneSession)
    }

    func testToolbarRefreshesUpdateTargetBeforeConfirmation() async throws {
        try FileManager.default.createDirectory(at: root.appendingPathComponent("Engine/pack/jobs"), withIntermediateDirectories: true)
        try Data().write(to: root.appendingPathComponent("Engine/pack/jobs/main.py"))
        let replacement = phoneUpdate("NEW", game: "0100000000020000")
        let runner = PhoneUpdateCatalogRunner(updates: [replacement])
        let launcher = S2ArmLauncherModel(client: JobClient(environment: JobEnvironment(
            privateRoot: root, resources: root, library: root.appendingPathComponent("lib").path, libraryId: "fixture"), runner: runner))
        launcher.runAlert = { _ in XCTFail("应读到换线后的设备"); return .alertFirstButtonReturn }
        launcher.phoneUpdates = [PhoneUpdate(catalog: phoneUpdate("OLD", game: "0100000000010000"))]
        launcher.selectedID = S2ArmLauncherModel.consoleID

        await launcher.requestPhoneUpdate(language: "zh-Hans").value

        XCTAssertEqual(launcher.phoneUpdate?.device, "NEW")
        XCTAssertEqual(launcher.updateConfirm?.stale.map(\.id), ["0100000000020000"])
        XCTAssertEqual(launcher.updateConfirm?.device, "NEW")
        XCTAssertEqual(launcher.selectedID, S2ArmLauncherModel.consoleID)
        XCTAssertNil(launcher.phoneSession)
    }

    private func phoneUpdate(_ device: String, game: String) -> [String: Any] {
        let games = [["gameId": game, "name": "Fixture"]]
        return ["device": device, "name": device, "games": games, "stale": games]
    }

    /// s2armctl dismiss（「关掉提示框」）要关得掉新功能大窗和更新弹窗，同玩家点关闭；修前只清报错、弹窗原样开着
    func testDismissClosesFeatureSpotlightAndUpdatePopup() async {
        for popup: [String: Any] in [["kind": "feature", "id": "v0.0.0-probe"], ["kind": "update", "version": "99.0.0"]] {
            model.updatePopup = popup
            let code = await post("/dismiss").0
            XCTAssertEqual(code, 200)
            XCTAssertNil(model.updatePopup, "dismiss 后 \(popup["kind"] ?? "") 弹窗应关掉")
        }
    }

    func testHelpListsTheSameCallsS2armctlUses() async {
        let r = await control.handle(ControlRequest(method: "GET", path: "/help", headers: [:], body: [:]))
        let calls = ((try? JSONSerialization.jsonObject(with: r.body) as? [String: Any])?["endpoints"] as? [[String: String]] ?? []).compactMap { $0["call"] }
        for c in ["GET /state", "GET /targets", "POST /keys {path}", "POST /games {paths:[…]}", "POST /build {gameId, target, spaceOverride?}",
                  "POST /installCheck {gameId}", "POST /install {gameId, acceptDropped?, acceptNoBackup?, acceptStale?}", "POST /delete {gameId}", "POST /launch {gameId}",
                  "POST /phone-identity {device, force?}", "POST /install-action {gameId, id}"] {
            XCTAssertTrue(calls.contains(c), c)
        }
    }

    func testStateHasTheFieldsS2armctlReadsAndJournalTasks() throws {
        try JSONSerialization.data(withJSONObject: ["id": "t1", "operation": "ipa", "gameId": "g", "state": "failed", "started": 1.0,
                                                     "diagnostics": [["code": "signing_failed", "summary": "s", "suggestion": "x", "logPath": "/tmp/l"]]])
            .write(to: root.appendingPathComponent("logs/jobs/t1.json"))
        let s = control.state()
        for k in ["selection", "showOnboarding", "onboardingStep", "keyStatus", "hasImportedKeys", "environmentReady", "checkingEnvironment",
                  "checks", "games", "tasks", "queue", "notice", "error", "installReadiness", "waitingForAccess", "cachedAt", "windows", "overlays", "presented"] {
            XCTAssertNotNil(s[k], k)
        }
        let t = (s["tasks"] as? [[String: Any]])?.first
        XCTAssertEqual(t?["id"] as? String, "t1"); XCTAssertEqual(t?["operation"] as? String, "ipa")
        XCTAssertEqual(((t?["diagnostics"] as? [[String: Any]])?.first)?["code"] as? String, "signing_failed")
    }

    // 12-05：/state 的 session 带整单进度 overall（0–1，作业事件里最新的 overall；没有为 null），测试 / 验收读它，同 Windows ControlState
    func testStateSessionCarriesOverall() {
        var session = JobSession(kind: .export, gameID: "g", name: "G")
        model.session = session
        XCTAssertTrue((control.state()["session"] as? [String: Any])?["overall"] is NSNull, "还没有 overall 的事件：null")
        session.progress.ingest(EngineEvent(ev: "progress", t: 1, code: nil, severity: .info, fields: ["type": "progress", "overall": 0.3125, "done": 5, "total": 20]))
        model.session = session
        XCTAssertEqual((control.state()["session"] as? [String: Any])?["overall"] as? Double, 0.3125)
    }

    /// 成功收尾：成功结果事件到时作业已标成结束、不再收事件，整单要靠 finish 记满，/state 读到 1（原先停在最后一条进度事件的 0.99）；失败停在原处
    func testStateSessionOverallFullOnSuccess() {
        for (state, want) in [(JobOutcome.State.completed, 1.0), (.failed, 0.99)] {
            var session = JobSession(kind: .export, gameID: "g", name: "G")
            session.progress.ingest(EngineEvent(ev: "progress", t: 1, code: nil, severity: .info, fields: ["type": "progress", "overall": 0.99, "done": 20, "total": 20]))
            model.session = session
            model.finish(state, message: "")
            XCTAssertEqual((control.state()["session"] as? [String: Any])?["overall"] as? Double, want, "\(state)")
        }
    }

    /// 出包作业每个平台出完走 endPlatform（不经 finish）：这个平台成功了整单同样记满，没成停在原处
    func testStateSessionOverallFullWhenPlatformSucceeds() {
        for (state, want) in [(JobOutcome.State.completed, 1.0), (.failed, 0.99)] {
            var session = JobSession(kind: .export, gameID: "g", name: "G")
            session.export = ExportRun(platforms: [.android])
            session.progress.ingest(EngineEvent(ev: "progress", t: 1, code: nil, severity: .info, fields: ["type": "progress", "overall": 0.99, "done": 20, "total": 20]))
            model.session = session
            model.endPlatform(.android, ExportRun.Outcome(state: state))
            XCTAssertEqual((control.state()["session"] as? [String: Any])?["overall"] as? Double, want, "\(state)")
        }
    }

    // #2333：共享 App 模式下出 iPhone 包的任务不记 ipaPath，s2armctl next / device 只能靠每款的 iphoneReady 认「已出好」；缺这个字段时一律误报「还没出 iPhone 版」
    func testGameStateCarriesIphoneReady() {
        XCTAssertEqual(S2ArmControl.gameJSON(GameSummary(id: "g", name: "G", iphoneReady: true))["iphoneReady"] as? Bool, true)
        XCTAssertEqual(S2ArmControl.gameJSON(GameSummary(id: "h", name: "H"))["iphoneReady"] as? Bool, false)
    }

    // 11-30：游戏库离线验收按 GET /state 每款的 location.state 判「置灰」；/state 原先不带 location，判据读不到、永远是 0 款 offline
    func testGameStateCarriesLocationState() {
        let g = GameSummary(id: "g", name: "G", location: GameLocation(catalog: ["state": "offline", "path": "/tmp/lib-offline"]))   // location 是 let：构造时给
        let loc = S2ArmControl.gameJSON(g)["location"] as? [String: Any]
        XCTAssertEqual(loc?["state"] as? String, "offline"); XCTAssertEqual(loc?["path"] as? String, "/tmp/lib-offline")
        XCTAssertEqual((S2ArmControl.gameJSON(GameSummary(id: "h", name: "H"))["location"] as? [String: Any])?["state"] as? String, "none")
    }

    func testAIControlSwitchPersistsAndStopsPort() throws {
        control.stop(); control = nil
        model.setAIControl(true)
        XCTAssertTrue(model.aiControl)
        let saved = try JSONSerialization.jsonObject(with: Data(contentsOf: root.appendingPathComponent("apple-frontend/launch-settings.json"))) as? [String: Any]
        XCTAssertEqual(saved?["aiControl"] as? Bool, true)
        let end = Date().addingTimeInterval(5)
        while Date() < end && !FileManager.default.fileExists(atPath: root.appendingPathComponent("control.json").path) { RunLoop.main.run(until: Date().addingTimeInterval(0.05)) }
        XCTAssertTrue(FileManager.default.fileExists(atPath: root.appendingPathComponent("control.json").path), "开了就写 control.json")
        model.setAIControl(false)
        XCTAssertFalse(model.aiControl)
        XCTAssertFalse(FileManager.default.fileExists(atPath: root.appendingPathComponent("control.json").path), "关了就删 control.json")
        control = try S2ArmControl(model: model) { XCTFail($0) }
    }
}

/// #272 连着多台时用哪台：选过且还连着的 → 它；选过但不在 → 没有（不替玩家换成别的，11-11 续签时 iPad 被装上）；没选过 → 有线第一台，否则第一台。期望手写
final class ExportDevicePickTests: XCTestCase {
    private let phone = ["id": "A", "name": "我的 iPhone", "wired": false] as [String: Any]
    private let pad = ["id": "B", "name": "iPad", "wired": true] as [String: Any]
    func testChosenWiredFirstOrNone() {
        XCTAssertEqual(S2ArmLauncherModel.pickDevice([phone, pad], chosen: "A")?["id"] as? String, "A")
        XCTAssertEqual(S2ArmLauncherModel.pickDevice([phone, pad], chosen: nil)?["id"] as? String, "B")
        XCTAssertNil(S2ArmLauncherModel.pickDevice([phone, pad], chosen: "gone"))
        XCTAssertNil(S2ArmLauncherModel.pickDevice([phone], chosen: "gone"))
        XCTAssertNil(S2ArmLauncherModel.pickDevice([], chosen: "A"))
    }

    /// 控制口 /batch 的安卓门（#3124 第 1 项 / PR #3376）：android 关 → 同 /build 回 409「即将上线」、不报「只认 mac / iphone」、不起批次；
    ///   android 开时非法平台仍 400，且错误串已带 android（证 android 进了白名单、不再被挡）。期望手写，只走校验分支、不起作业。
    @MainActor func testBatchAndroidGate() async throws {
        let r = FileManager.default.temporaryDirectory.appendingPathComponent("s2arm-ctl-batch-android-" + UUID().uuidString)
        try FileManager.default.createDirectory(at: r.appendingPathComponent("Engine/pack/jobs"), withIntermediateDirectories: true)
        try Data().write(to: r.appendingPathComponent("Engine/pack/jobs/main.py"))
        let runner = AndroidShotRunner()
        runner.games = [AndroidEntryShotTests.game("0100AAAA00000000", "Alpha")]
        let m = S2ArmLauncherModel(client: JobClient(environment: JobEnvironment(
            privateRoot: r, resources: r, library: r.appendingPathComponent("lib").path, libraryId: "ctl-batch-android"), runner: runner))
        m.refresh()
        for _ in 0..<300 where m.games.isEmpty { try? await Task.sleep(for: .milliseconds(10)) }
        XCTAssertFalse(m.games.isEmpty, "测试游戏已载入")
        let ctl = try S2ArmControl(model: m) { XCTFail($0) }
        // android 关：同 /build 的 android，回 409「即将上线」，且 409 前没起批次
        m.androidEnabled = false
        let offRep = await ctl.handle(ControlRequest(method: "POST", path: "/batch", headers: [:],
            body: ["games": [["gameId": "0100AAAA00000000", "platforms": ["android"]]]]))
        XCTAssertEqual(offRep.code, 409, "android 关：回 409")
        let offBody = (try? JSONSerialization.jsonObject(with: offRep.body) as? [String: Any]) ?? [:]
        XCTAssertEqual(offBody["comingSoon"] as? Bool, true, "同 /build 的即将上线")
        XCTAssertNil(m.batchState, "409 前没起批次")
        // android 开：非法平台仍 400，错误串已带 android（白名单已含 android）
        m.androidEnabled = true
        let badRep = await ctl.handle(ControlRequest(method: "POST", path: "/batch", headers: [:],
            body: ["games": [["gameId": "0100AAAA00000000", "platforms": ["pc"]]]]))
        XCTAssertEqual(badRep.code, 400, "非法平台 400")
        let badBody = (try? JSONSerialization.jsonObject(with: badRep.body) as? [String: Any]) ?? [:]
        XCTAssertTrue((badBody["error"] as? String ?? "").contains("android"), "错误串已带 android")
        ctl.stop()
        try? FileManager.default.removeItem(at: r)
    }
}

private struct PhoneUpdateCatalogRunner: JobProcessRunner {
    final class Handle: JobProcessHandle { func terminate() {} }
    let updates: [[String: Any]]

    func start(executable: URL, arguments: [String], environment: [String: String],
               onLine: @escaping (Data) -> Void, onStderr: @escaping (Data) -> Void,
               onExit: @escaping (Int32) -> Void) throws -> JobProcessHandle {
        let requestURL = URL(fileURLWithPath: try XCTUnwrap(arguments.last))
        let request = try XCTUnwrap(JSONSerialization.jsonObject(with: Data(contentsOf: requestURL)) as? [String: Any])
        XCTAssertEqual(request["operation"] as? String, "catalog")
        let task = try XCTUnwrap(request["taskId"] as? String)
        let event = try JSONSerialization.data(withJSONObject: [
            "schema": 1, "taskId": task, "type": "result", "state": "succeeded", "message": "",
            "result": ["phoneUpdates": updates],
        ])
        DispatchQueue.main.async { onLine(event); onExit(0) }
        return Handle()
    }
}
