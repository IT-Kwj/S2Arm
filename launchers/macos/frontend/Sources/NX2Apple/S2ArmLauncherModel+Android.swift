// S2Arm（不是上游文件）：出安卓包 + 装到已连接的安卓手机（开关后，缺省开，S2A_ANDROID_EXPORT=0 关）。作业层 pack/jobs/android_export.py：
// androidDevices（开关开没开 + adb 列出的手机）、android（出包，请求带 installSerial 就接着装）；出包走同一个 export 编排。
import Foundation
import S2ArmAppleAdapter

extension S2ArmLauncherModel {
    /// 问一次作业层：安卓出包开没开（开关只在后端读）、连着哪些手机；选过的那台不在了就清掉选择
    /// games：每台再列装了哪些游戏（只总控台要；出包页、批量页不带，省得每次都去列每台手机的游戏）
    func loadAndroidPhones(games: Bool = false) {
        backgroundReads += 1
        Task { @MainActor [weak self] in await self?.refreshAndroidPhones(games: games); self?.backgroundReads -= 1 }
    }

    /// 本机已经有 adb 了没有，不下载：同作业层 android_export.find_adb 的找法——~/.s2arm/android/platform-tools/adb、
    ///   ANDROID_HOME / ANDROID_SDK_ROOT / ~/Library/Android/sdk 下的 platform-tools/adb、PATH 上的 adb
    static func localADB(environment: [String: String] = ProcessInfo.processInfo.environment,
                         home: String = NSHomeDirectory(), exists: (String) -> Bool = { FileManager.default.isExecutableFile(atPath: $0) }) -> Bool {
        let roots = [home + "/.s2arm/android", environment["ANDROID_HOME"], environment["ANDROID_SDK_ROOT"], home + "/Library/Android/sdk"]
            .compactMap { $0 }.filter { !$0.isEmpty }.map { $0 + "/platform-tools/adb" }
        let path = (environment["PATH"] ?? "").split(separator: ":").map { String($0) + "/adb" }
        return (roots + path).contains(where: exists)
    }

    func refreshAndroidPhones(games: Bool = false) async {
        // 探测失败（没网下不到 adb、adb devices 报错）：安卓卡照常开着、手机列表清空（那一行显示「没连手机，不连也能出两个文件」，刷新可重试）；
        //   只有作业层明说 enabled = false（S2A_ANDROID_EXPORT=0）才关。出两个文件用不到 adb，不能因为 adb 拿不到就把安卓卡锁成「即将推出」
        guard let result = try? await provider.androidDevices(games: games) else { androidPhones = []; return }
        let on = result["enabled"] as? Bool != false
        ExportPlatform.androidEnabled = on
        androidEnabled = on
        var rows = result["devices"] as? [[String: Any]] ?? []
        if !games {   // 这次没要已装游戏（出包页 / 批量页刷新）：还连着的那台留着总控台上次读到的，不因为刷新手机列表就变成「看不到」
            let before = Dictionary(androidPhones.compactMap { r in (r["serial"] as? String).map { ($0, r) } }, uniquingKeysWith: { a, _ in a })
            rows = rows.map { r in
                guard let serial = r["serial"] as? String, let old = before[serial]?["games"] else { return r }
                return r.merging(["games": old]) { a, _ in a }
            }
        }
        androidPhones = rows
        if let pick = androidPhoneChoice, !rows.contains(where: { ($0["serial"] as? String) == pick }) { androidPhoneChoice = nil }
    }

    /// 只出这几款的安卓包（导出确认页「出安卓包」、总控台「推到这台安卓手机」）：不看出包页勾的平台，一款一单按出包队列排；
    ///   serial = 出好推到哪台（nil = 只出两个文件；作业层判两件套没变就只推不重出）。返回每款挡住的原因（没挡的不列）
    @discardableResult
    func exportAndroidOnly(_ ids: [String], serial: String?) -> [String: ExportBlocker] {
        var blocked: [String: ExportBlocker] = [:]
        for id in ids {
            guard let game = games.first(where: { $0.id.uppercased() == id.uppercased() }) else { continue }
            if let b = export(game, platforms: [.android], androidSerial: serial ?? "") { blocked[game.id] = b }
        }
        return blocked
    }

    /// 总控台里的安卓手机：adb 认出的（任何状态都算，没允许调试的也列出来）；安卓出包关着（S2A_ANDROID_EXPORT=0）不算
    var consoleAndroidPhones: [[String: Any]] { androidEnabled ? androidPhones : [] }
    /// 总控台出不出：有 iPhone 总览（作业 phoneOverview 回了）或 adb 认出了安卓手机，任一就出——只有安卓手机的玩家也看得到自己的手机
    var consoleShown: Bool { phoneOverview != nil || !consoleAndroidPhones.isEmpty }
    /// 没有 iPhone、只有安卓手机：总控台整页给安卓（不出「连上 iPhone 开始」那张介绍卡当主页）
    var consoleAndroidOnly: Bool { consolePhone == nil && !consoleAndroidPhones.isEmpty }
    /// 总控台这台安卓手机：选了推到哪台就是哪台 > 只连着一台可用的 > 列表第一台
    var consoleAndroidPhone: [String: Any]? {
        let phones = consoleAndroidPhones
        if let serial = androidPhone, let row = phones.first(where: { $0["serial"] as? String == serial }) { return row }
        return phones.first
    }
    static func androidPhoneName(_ row: [String: Any]) -> String {
        (row["model"] as? String).flatMap { $0.isEmpty ? nil : $0 } ?? row["serial"] as? String ?? ""
    }
    /// 安卓手机上装着的一款（androidDevices 请求带 games: true 时每台的 games 一项）：名字、出包版本、和游戏库是否一致（库目录 android.update 为空 = 一致；没给 = nil）
    struct AndroidInstalledGame: Equatable { let gameId: String; let name: String; let packedBy: String; let matchesLibrary: Bool? }
    /// 这台安卓手机上装了哪些游戏。作业层没回 games（旧作业层不认 games 开关）→ nil，界面写一句「暂时看不到」，不猜、不拿出包记录充数
    static func androidInstalled(_ row: [String: Any]?) -> [AndroidInstalledGame]? {
        guard let list = row?["games"] as? [[String: Any]] else { return nil }
        return list.compactMap { g in
            guard let id = g["gameId"] as? String, !id.isEmpty else { return nil }
            // packedBy 是出包记录原样的 {packed_by_version, packed_by_build}（作业层 android_export，同 catalog android.packedBy），界面写版本字
            let packedBy = (g["packedBy"] as? [String: Any])?["packed_by_version"] as? String ?? ""
            return AndroidInstalledGame(gameId: id.uppercased(), name: g["name"] as? String ?? "", packedBy: packedBy,
                                        matchesLibrary: g["matchesLibrary"] as? Bool)
        }
    }

    /// 出好装到哪台：玩家选的 > 只连着一台可用的就是它 > nil（只出 APK，不装）。"" = 玩家选了「不装」
    var androidPhone: String? {
        if let pick = androidPhoneChoice { return pick.isEmpty ? nil : pick }
        let ready = androidPhones.filter { ($0["state"] as? String) == "device" }
        return ready.count == 1 ? ready[0]["serial"] as? String : nil
    }

    /// 详情区安卓「更新这款」（同 iOS updateButton 三态）：没出过安卓包、或安卓出包关着 → 不出；出过、catalog android.update 空 → 灰「无需更新」；有 → 主色 + 原因
    func androidUpdateButton(_ game: GameSummary) -> UpdateButtonState {
        guard androidEnabled, game.androidReady else { return .hidden }
        return game.androidUpdate.isEmpty ? .upToDate : .update(game.androidUpdate)
    }

    /// 游戏页「出安卓包」（0.7.3）：安卓出包开着、这款还没出过安卓包 → 安卓那一格出「出安卓包」（点了同「更新这款」走 exportAndroid）；
    ///   出过以后同一格换成上面 androidUpdateButton 的三态（androidEntry）
    func androidFirstPack(_ game: GameSummary) -> Bool { androidEnabled && !game.androidReady }

    /// 游戏页安卓那一格（0.7.3）：「出安卓包」/ 安卓「更新这款」/「无需更新」占同一个固定位置（iPhone 那排下面单独一行），出过包以后只换文字和状态、不跳行
    enum AndroidEntry: Equatable { case hidden, firstPack, update([String]), upToDate }
    func androidEntry(_ game: GameSummary) -> AndroidEntry {
        if androidFirstPack(game) { return .firstPack }
        switch androidUpdateButton(game) {
        case .hidden: return .hidden
        case .upToDate: return .upToDate
        case .update(let codes): return .update(codes)
        }
    }

    /// android.update 的原因码 → 共享文案键（六种语言）；不认识的码不写句子（按钮照样主色：作业层说要重出就是要重出）
    static func androidUpdateReasonKey(_ code: String) -> String? {
        ["game", "launcher", "engine"].contains(code) ? "android.update.reason." + code : nil
    }

    /// 出这款的安卓包、有手机就推过去：游戏页安卓「更新这款」、导出确认页「出安卓包」、控制口 /android-update 都走这一个（不各写一份）。
    ///   推不推按点下时现读的手机列表定（不读已装游戏，秒回）：不先读的话，刚打开启动器、开机那次带已装游戏的读取还没回来时点，
    ///   列表是空的，只出包不推（12-05 实测）。推给哪台照旧按 androidPhone（出包页选过就按选的，选「不装」就只出包）。
    ///   现读期间这款的按钮置灰（androidUpdating），回这次推给哪台（nil = 没连手机 / 选了不装，只出包）
    @discardableResult
    func exportAndroid(_ id: String) async -> String? {
        androidUpdating.insert(id); defer { androidUpdating.remove(id) }
        await refreshAndroidPhones()
        let serial = androidPhone
        exportAndroidOnly([id], serial: serial)
        return serial
    }
}
