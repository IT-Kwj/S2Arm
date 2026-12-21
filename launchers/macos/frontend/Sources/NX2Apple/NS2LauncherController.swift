// S2Arm（不是上游文件）：系统手柄与 Switch 2 Pro 连接状态。系统手柄由 GameController 枚举和通知更新，不接管游戏的输入回调；
//   Switch 手柄启动并监看启动器旁的 S2ArmNS2Connection 进程（独占蓝牙连接，游戏经本机通道读输入），
//   持久化「开启 S2Arm 时自动连接」「关闭游戏后自动断开」「记住这台设备」三个开关（docs/mac-switch2-pro.md）。
import AppKit
import Combine
import Foundation
import GameController
import CoreBluetooth
import NXCore

@MainActor
final class NS2LauncherController: ObservableObject {
    enum Phase: Equatable {
        case off, starting, scanning, connecting, initializing, ready, failed, handedOff
    }

    @Published private(set) var autoConnectOnOpen: Bool
    @Published private(set) var disconnectAfterGame: Bool
    /// 记住这台设备（#521）：长按 SYNC 连上的手柄写入本机地址，之后按任一键即可重连。一律开、面板不给开关（#520 UI 稿）
    @Published private(set) var rememberDevice: Bool
    @Published private(set) var phase: Phase = .off
    @Published private var helperDetail = ""
    @Published private(set) var systemControllerName: String?
    @Published private(set) var deviceName = "Switch 2 Pro"
    /// 连接程序报的对外输出型号（ns2_kind：1 Pro、2 Joy-Con 左、3 右、4 左右一对；0 = 没连 / 旧连接程序没报）
    @Published private(set) var kind = 0
    /// 连接程序报的玩家数（两只 Joy-Con 各一位玩家时 2；旧连接程序没这个字段时当 1）
    @Published private(set) var players = 1
    /// 每位玩家的型号（P1 起，同 kind 的编号；面板「玩家」列表）。旧连接程序没报时用 kind 当 P1
    @Published private(set) var playerKinds: [Int] = []
    /// 连着的 NS2 手柄有几只（一对 Joy-Con 算 2 只；连接程序报 devices，旧的没报时按型号推）
    @Published private(set) var deviceCount = 0
    nonisolated static func deviceCount(from object: [String: Any]) -> Int {
        if let devices = object["devices"] as? [Any] { return devices.count }
        switch Self.kind(from: object) { case 0: return 0; case 4: return 2; default: return 1 }
    }
    /// 分配玩家（#520 E）：开着时状态是「搜索中」（继续搜更多手柄），面板下面换成分配块
    @Published private(set) var assigning = false
    /// 玩家分配（存偏好、跨次保留；接上 / 断开手柄自动整理，PlayerAssignment.reconcile）
    @Published private(set) var assignment = PlayerAssignment() {
        // 分配中玩家位一变（拆 / 拼 / 搬 / ×）手柄上的灯马上跟着变，不等按「完成」（平时由 persist 发）
        didSet { if assigning, oldValue.lightMasks() != assignment.lightMasks() { sendLights() } }
    }
    private var beforeAssign = PlayerAssignment()
    /// 游戏打开了系统的手柄设置画面（front_mac.m s2a_vpad_assign 写 assign-request.json）：面板要弹出来、直接进分配玩家
    @Published var panelRequested = false
    private var gameAssignToken: String?
    private var requestTimer: Timer?
    private let requestURL: URL
    /// 连着的 NS2 手柄（连接程序 devices）
    @Published private(set) var devices: [PlayerAssignment.Device] = []
    private var systemKeys: [PlayerAssignment.SystemKey] = []
    private var gen1Devices: [PlayerAssignment.Gen1Device] = []   // 按设备看到的一代 Joy-Con（D2，SystemControllers.gen1）
    /// 连接程序的 devices 加上通道玩家号：拆开时种类同 kinds[0] 的是这一组的玩家 0、另一只玩家 1；拼着 / Pro 都是玩家 0。group 1（第二个连接程序）的 +2
    nonisolated static func devices(from object: [String: Any], group: Int = 0) -> [PlayerAssignment.Device] {
        let split = players(from: object) >= 2
        let first = playerKinds(from: object).first ?? 0
        return (object["devices"] as? [[String: Any]] ?? []).compactMap { d in
            guard let id = d["id"] as? String, !id.isEmpty else { return nil }
            let kind = (d["kind"] as? NSNumber)?.intValue ?? 0
            return PlayerAssignment.Device(id: id, kind: kind, player: group * 2 + (split && kind != first ? 1 : 0), group: group)
        }
    }
    /// 两个连接程序的手柄合起来（最多 4 只）
    var allDevices: [PlayerAssignment.Device] { devices + extras.flatMap(\.devices) + simulatedDevices }
    /// 模拟的 Joy-Con 2（本地 / 自测构建的 App 菜单「模擬手把」，ControllerColorSimulator）：只进分配，不发给连接程序
    private var simulatedDevices: [PlayerAssignment.Device] { ControllerColorSimulator.allowed ? ControllerColorSimulator.shared.ns2Devices : [] }
    private var playerOf: [String: Int] { Dictionary(allDevices.map { ($0.id, $0.player) }, uniquingKeysWith: { a, _ in a }) }

    /// 顶栏提示 / 读屏用的手柄名（#901）：两条通道合并看——Switch 2 连着（hasSystemController 这时为假）写 Switch 2 的标题，否则系统手柄连着写它的名字
    func title(lang: String) -> String {
        if hasSystemController, let systemControllerName { return systemControllerName }   // #901：只有系统手柄连着时写它的真实名字（顶栏按钮用）
        return switch2Title(lang: lang)
    }
    /// 面板顶部那一块只讲 Switch 2 手柄（#1151）：状态点是 Switch 2 连接的状态，标题不能借系统手柄的名字——
    ///   系统手柄在下面自己那一块写「已连接」，原先顶部同时写它的名字 +「未连接」，同一只两种状态
    ///   一只写型号；一对 Joy-Con 2 合成一位写「Joy-Con 2 (L + R)」；其余两只以上写「N 个 Switch 2 手柄」；没连 / 不知道型号写「Joy-Con 2 · Pro 2」
    func switch2Title(lang: String) -> String {
        let mergedPair = kind == 4 && players == 1
        let count = max(deviceCount, 0) + extras.reduce(0) { $0 + $1.devices.count }
        if count >= 2 && !(mergedPair && count == 2) { return Self.text("s2arm.controller.countTitle", lang).replacingOccurrences(of: "{0}", with: "\(count)") }
        return Self.title(kind: kind, lang: lang)
    }
    /// 手柄面板文字（frontend/l10n 的 s2arm.controller.*）；lang 是界面语言代码（Lang.code：zh / en / 以后加的语言），单测可直接传字符串
    nonisolated static func text(_ key: String, _ lang: String) -> String { L10n.string(key, Lang(lang)) }
    nonisolated static func players(from object: [String: Any]) -> Int { max(1, (object["players"] as? NSNumber)?.intValue ?? 1) }
    nonisolated static func playerKinds(from object: [String: Any]) -> [Int] {
        if let kinds = object["kinds"] as? [NSNumber] { return kinds.map(\.intValue).filter { $0 > 0 } }
        let kind = Self.kind(from: object)
        return kind > 0 ? [kind] : []
    }
    /// 状态行里的型号；连接程序报的是 ns2_kind 数字，旧连接程序没这个字段时当 0
    nonisolated static func kind(from object: [String: Any]) -> Int {
        (object["kind"] as? NSNumber)?.intValue ?? 0
    }
    nonisolated static func title(kind: Int, lang: String) -> String {
        switch kind {
        case 1: return "Switch 2 Pro"
        case 2: return "Joy-Con 2 (L)"
        case 3: return "Joy-Con 2 (R)"
        case 4: return "Joy-Con 2 (L + R)"
        default: return Self.text("s2arm.controller.generic", lang)   // 型号名不翻：各语言都是「Joy-Con 2 · Pro 2」
        }
    }

    private let defaults: UserDefaults
    private let systemControllers: () -> [GCController]
    private let bluetoothAuthorization: () -> CBManagerAuthorization
    private let notifications: NotificationCenter
    private var observers: [NSObjectProtocol] = []
    let socketURL: URL
    let faceMaps: ControllerFaceMapStore
    private var process: Process?
    private var output: Pipe?
    private var input: Pipe?   // 运行中改设定（两只怎么用）经 stdin 一行命令交给连接程序，不用重连
    private var buffer = Data()
    private var intentionalStop = false
    let helperLog: NS2HelperLog

    private let orderFileURL: URL
    /// defaults / orderFile 单测换成临时的（不碰本机真的分配与顺序表）；两个都没有缺省值：漏传会把正在玩的那局的玩家表清空
    init(socketURL: URL, store: UserDefaults?, orderFile: URL, watchGame: Bool = false,
         systemControllers: @escaping () -> [GCController] = { GCController.controllers() }, notifications: NotificationCenter = .default,
         bluetoothAuthorization: @escaping () -> CBManagerAuthorization = { CBManager.authorization }) {
        self.bluetoothAuthorization = bluetoothAuthorization
        self.socketURL = socketURL
        helperLog = NS2HelperLog(socketURL: socketURL)
        faceMaps = ControllerFaceMapStore(fileURL: orderFile.deletingPathExtension().appendingPathExtension("face.json"))
        self.systemControllers = systemControllers
        self.notifications = notifications
        orderFileURL = orderFile
        requestURL = orderFile.deletingLastPathComponent().appendingPathComponent("assign-request.json")
        defaults = store ?? UserDefaults(suiteName: "org.s2arm.macos.game") ?? .standard
        autoConnectOnOpen = defaults.object(forKey: "S2AMacNS2AutoConnectOnOpen") as? Bool ?? false
        disconnectAfterGame = defaults.object(forKey: "S2AMacNS2DisconnectAfterGame") as? Bool ?? false
        // 记住这台设备一律开（#520 UI 稿没有这个开关）：长按 SYNC 连过一次，之后按任一键就重连。以前存过的「关」不再读
        rememberDevice = true
        if let data = defaults.data(forKey: "S2AMacNS2PlayerAssignment"), let saved = try? JSONDecoder().decode(PlayerAssignment.self, from: data) { assignment = saved }
        if watchGame {
            requestTimer = Timer.scheduledTimer(withTimeInterval: 0.3, repeats: true) { [weak self] _ in Task { @MainActor in self?.checkGameRequest() } }
        }
        // 系统手柄（#901）：GameController 连接 / 断开 / 回前台时更新顶栏的名字和状态；不接管游戏的输入回调
        for name in [Notification.Name.GCControllerDidConnect, .GCControllerDidDisconnect, NSApplication.didBecomeActiveNotification] {
            observers.append(notifications.addObserver(forName: name, object: nil, queue: .main) { [weak self] note in
                let connected = note.name == .GCControllerDidConnect ? note.object as? GCController : nil
                let disconnected = note.name == .GCControllerDidDisconnect ? note.object as? GCController : nil
                let becameActive = note.name == NSApplication.didBecomeActiveNotification
                Task { @MainActor [weak self] in
                    self?.refreshSystemControllers(connected: connected, disconnected: disconnected)
                    if becameActive { self?.retryAfterPermissionChange(); self?.checkPermissionDismissed() }
                }
            })
        }
        refreshSystemControllers()
        // 键盘登记过的玩家位跨次保留（玩家自己排的优先，同其他玩家位）：要换顺序 / 撤掉在「分配玩家」里改；没登记时照旧并进 P1
    }
    deinit {
        for observer in observers { notifications.removeObserver(observer) }
    }

    // #901：游戏在 Switch 专用通道就绪时优先用它（front_mac.m sample_input）；其余时候顶栏照系统手柄显示「已连接」
    var hasSystemController: Bool { systemControllerName != nil && phase != .ready && phase != .handedOff }
    var detail: String { helperDetail }   // 只写 Switch 2 通道；系统手柄不覆盖
    private func refreshSystemControllers(connected: GCController? = nil, disconnected: GCController? = nil) {
        systemControllerName = SystemControllers.snapshot(systemControllers(), connected: connected, disconnected: disconnected).first?.name
    }

    /// 面板状态（#520 UI 稿「连接状态」：固定 7 种，状态行只写这几个词；细节放下面一行）
    enum Status: Equatable { case notConnected, searching, connecting, connected, inUse, failed, bluetoothUnavailable }
    var status: Status {
        if assigning { return .searching }
        if idleAfterScan { return .notConnected }   // 扫完没找到 / 只剩等记住的手柄：灰点「未连接」，不是错误（红点只给真的出错）
        switch phase {
        case .off: return .notConnected
        case .starting, .scanning: return .searching
        case .connecting, .initializing: return .connecting
        case .ready: return .connected
        case .handedOff: return .inUse
        case .failed: return bluetoothUnavailable ? .bluetoothUnavailable : .failed
        }
    }
    /// 连接程序报过蓝牙不可用（状态 6：关着 / 没给权限）；下次启动连接程序清掉
    @Published private(set) var bluetoothUnavailable = false
    /// 扫描窗口过了还没连上（扫完没找到，或只剩直连等记住的手柄）：显示灰点「未连接」。下一行状态 / 重起连接程序清掉
    @Published private(set) var idleAfterScan = false
    private var connectingTimer: Timer?
    /// 搜索 / 连接中显示橙点多久：照连接程序实际扫描的秒数（状态行 scanSeconds = 编进去的 NS2_SCAN_SECONDS，
    ///   Mac 是 launchers/macos/build.mk 的 60 秒），过了还没连上才显示灰点「未连接」（使用者 11-16：原先 10 秒太短，扫描还在跑就说没找到）。
    ///   旧连接程序没报这个字段时用 defaultScanSeconds。有记住的手柄时之后还会一直直连等它，按 SYNC / 按手柄任一键仍会连上
    static let defaultScanSeconds: TimeInterval = 60
    private(set) var scanSeconds: TimeInterval = NS2LauncherController.defaultScanSeconds
    private func startScanWindow() {
        guard connectingTimer == nil else { return }
        connectingTimer = Timer.scheduledTimer(withTimeInterval: scanSeconds, repeats: false) { [weak self] _ in
            Task { @MainActor in self?.connectingWindowEnded() }
        }
    }
    func connectingWindowEnded() {
        connectingTimer = nil
        guard phase == .connecting || phase == .scanning else { return }
        idleAfterScan = true
        helperDetail = "没找到手柄。按手柄任一键即可连上；没反应时长按 SYNC，再点「连接」搜一次。"
    }

    /// 玩家在系统弹窗选过「不允许」：macOS 之后不会再弹，App 也没法再要一次——只能去「隐私与安全性 › 蓝牙」打开。
    ///   这时主按钮改成「允许蓝牙」、点了直接开那一页；回到 S2Arm 时权限已打开就自动重新连接
    ///   两个来源取「或」：连接程序自己报的蓝牙状态（state 3 = unauthorized，它才是真的去用蓝牙的那个），和本进程读到的授权
    var bluetoothDenied: Bool {
        helperReportedUnauthorized || systemDeniedBluetooth || (bluetoothAuthorization() == .notDetermined && permissionDismissedThisSession)
    }
    /// 系统记的授权是「不允许」（或被管理限制）：系统不会再弹授权框
    private var systemDeniedBluetooth: Bool { let a = bluetoothAuthorization(); return a == .denied || a == .restricted }
    /// 单测 / 面板截图跑在 xctest 里：一问授权，TCC 会直接终止 xctest
    private static var runningUnderXCTest: Bool { NSClassFromString("XCTestCase") != nil }
    /// 连接程序报的「Bluetooth unavailable (state N)」里 N 是 CBManagerState；3 = unauthorized（这句不翻译，格式固定）
    @Published private(set) var helperReportedUnauthorized = false
    nonisolated static func reportedUnauthorized(_ message: String?) -> Bool {
        guard let message, let r = message.range(of: #"\(state (\d+)\)"#, options: .regularExpression) else { return false }
        return Int(message[r].filter(\.isNumber)) == CBManagerState.unauthorized.rawValue
    }
    private var awaitingBluetoothPermission = false
    nonisolated static func openBluetoothPrivacy() {
        if let url = URL(string: "x-apple.systempreferences:com.apple.preference.security?Privacy_Bluetooth") { NSWorkspace.shared.open(url) }
    }
    private func retryAfterPermissionChange() {
        // 连接程序报的旧状态要等重连后才更新：回到前台只看本进程的授权（权限一开就重连，连接程序会重报）
        guard awaitingBluetoothPermission, !systemDeniedBluetooth else { return }
        awaitingBluetoothPermission = false
        retry()
    }

    nonisolated static func statusText(_ status: Status, lang: String, bluetoothDenied: Bool = false) -> String {
        if status == .bluetoothUnavailable && bluetoothDenied { return Self.text("s2arm.controller.status.bluetoothDenied", lang) }
        switch status {
        case .notConnected: return Self.text("s2arm.controller.status.notConnected", lang)
        case .searching: return Self.text("s2arm.controller.status.searching", lang)
        case .connecting: return Self.text("s2arm.controller.status.connecting", lang)
        case .connected: return Self.text("s2arm.controller.status.connected", lang)
        case .inUse: return Self.text("s2arm.controller.status.inUse", lang)
        case .failed: return Self.text("s2arm.controller.status.failed", lang)
        case .bluetoothUnavailable: return Self.text("s2arm.controller.status.bluetoothUnavailable", lang)
        }
    }
    /// 连接 / 断开合并成一个主按钮（稿）：未连接「连接」、搜索 / 连接中「停止」、连着「断开」、失败「重新连接」
    nonisolated static func mainButton(_ status: Status, lang: String, bluetoothDenied: Bool = false) -> String {
        if status == .bluetoothUnavailable && bluetoothDenied { return Self.text("s2arm.controller.button.allowBluetooth", lang) }
        switch status {
        case .notConnected: return Self.text("s2arm.controller.button.connect", lang)
        case .searching, .connecting: return Self.text("s2arm.controller.button.stop", lang)
        case .connected, .inUse: return Self.text("s2arm.controller.button.disconnect", lang)
        case .failed, .bluetoothUnavailable: return Self.text("s2arm.controller.button.reconnect", lang)
        }
    }
    func mainAction() {
        switch status {
        case .notConnected: stoppedWhilePanelOpen = false; if process != nil { retry() } else { connectManually() }   // 连接程序还在（等记住的手柄）：重起再扫一轮
        case .searching, .connecting, .connected, .inUse: stoppedWhilePanelOpen = panelScanTimer != nil; disconnectManually()
        case .failed: retry()
        case .bluetoothUnavailable:
            let a = bluetoothAuthorization()
            if a == .notDetermined { askBluetoothPermission() }   // 上次没选就关了：再弹一次授权框
            else if bluetoothDenied { awaitingBluetoothPermission = true; Self.openBluetoothPrivacy() }   // 选过不允许：系统不再弹，去设置页打开，回来自动重连
            else { retry() }   // 蓝牙关着：照常重连
        }
    }

    /// 顶栏（#901）：两条通道合并——任一通道有手柄连着就「已连接」、绿点；面板里 Switch 2 区块仍照它自己的状态（status）
    var buttonStatus: String { hasSystemController ? "已连接" : Self.statusText(status, lang: "zh") }
    /// 状态点颜色（稿：灰 #8a857e 未连接、橙 #f0a43a 搜索 / 连接中、绿 #5fd068 已连接 / 游戏使用中、红 #e5534b 失败 / 蓝牙不可用）
    var buttonColor: NSColor { hasSystemController ? .systemGreen : Self.dotColor(status) }
    nonisolated static func dotColor(_ status: Status) -> NSColor {
        switch status {
        case .notConnected: return NSColor(srgbRed: 0x8a / 255, green: 0x85 / 255, blue: 0x7e / 255, alpha: 1)
        case .searching, .connecting: return NSColor(srgbRed: 0xf0 / 255, green: 0xa4 / 255, blue: 0x3a / 255, alpha: 1)
        case .connected, .inUse: return NSColor(srgbRed: 0x5f / 255, green: 0xd0 / 255, blue: 0x68 / 255, alpha: 1)
        case .failed, .bluetoothUnavailable: return NSColor(srgbRed: 0xe5 / 255, green: 0x53 / 255, blue: 0x4b / 255, alpha: 1)
        }
    }

    var hasConnectionProcess: Bool { process != nil }

    func startIfEnabled() {
        // 系统手柄连着也照玩家的「开启 S2Arm 时自动连接」走：Switch 2 Pro 系统认不到，两只都在时要靠它连
        guard autoConnectOnOpen else {
            phase = .off
            helperDetail = "手柄未连接。需要时可在上方手动连接。"
            return
        }
        // 还没问过蓝牙权限：一打开 S2Arm 不弹系统授权框，等玩家打开手柄面板时再问（panelDidOpen），允许后照常连接
        if bluetoothAuthorization() == .notDetermined {
            phase = .off
            return
        }
        connectManually()
    }

    private var permissionRequest: BluetoothPermissionRequest?
    private var permissionDone: (@MainActor () -> Void)?
    /// 系统蓝牙授权框开着
    @Published private(set) var requestingBluetoothPermission = false
    /// 这次开着 S2Arm 时，授权框没选「允许 / 不允许」就关了：本次当「不允许」显示（按「允许蓝牙」再问一次）；
    ///   只记在内存，下次打开 S2Arm 照样先问（不当成拒绝存下来）
    @Published private(set) var permissionDismissedThisSession = false

    /// 点顶栏「手柄」：还没问过蓝牙权限就先弹系统授权框、不开面板（授权框会抢焦点把面板关掉，开开合合）；选完再开面板
    var shouldAskBluetoothFirst: Bool {
        bluetoothAuthorization() == .notDetermined && !permissionDismissedThisSession && permissionRequest == nil && !Self.runningUnderXCTest
    }
    /// 弹系统蓝牙授权框；选了允许 / 不允许就更新面板状态再调 done（顶栏用它打开面板）；没选就关掉不调 done（不开面板）
    func askBluetoothPermission(then done: (@MainActor () -> Void)? = nil) {
        guard permissionRequest == nil else { return }
        guard !Self.runningUnderXCTest else { done?(); return }
        requestingBluetoothPermission = true
        permissionDone = done
        permissionRequest = BluetoothPermissionRequest { [weak self] in self?.bluetoothPermissionAnswered() }
    }
    /// 授权框有了结果：允许 → 直接开始连接（面板「搜索中 / 连接中」）；不允许、或没选就关掉 → 「蓝牙权限未允许 / 允许蓝牙」
    func bluetoothPermissionAnswered() {
        permissionRequest = nil
        requestingBluetoothPermission = false
        let a = bluetoothAuthorization()
        let done = permissionDone
        permissionDone = nil
        NSLog("S2Arm 蓝牙授权结果：%ld", a.rawValue)
        if a == .notDetermined {
            // 没选就关了：不开面板；本次当不允许，下次点「手柄」开面板时显示「允许蓝牙」（点了再问）
            permissionDismissedThisSession = true
            showBluetoothDenied()
            return
        }
        if systemDeniedBluetooth { showBluetoothDenied() }
        else { permissionDismissedThisSession = false; connectManually() }
        // 授权框刚关，S2Arm 可能还不在前台：这时开面板（popover）会被系统马上收掉——先把 S2Arm 拉回前台，再开
        guard let done else { return }
        if NSApp?.isActive ?? true { done(); return }
        NSApp?.activate(ignoringOtherApps: true)
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.25) { done() }
    }
    /// 回到 S2Arm 时授权框已经不在：等 1 秒还没收到 CoreBluetooth 回调就自己收尾——
    ///   权限仍没问过 = 没选就关了（当这次不允许）；已有结果（回调没来）照结果走
    private func checkPermissionDismissed() {
        guard requestingBluetoothPermission else { return }
        DispatchQueue.main.asyncAfter(deadline: .now() + 1) { [weak self] in
            guard let self, self.requestingBluetoothPermission else { return }
            self.bluetoothPermissionAnswered()
        }
    }
    /// 手柄面板打开：已经被拒（或这次没选就关了）、又没在连，面板直接显示「允许蓝牙」
    /// 手柄面板开着时一直搜：蓝牙已允许、「自动连接」开着就自动开始连接（关着时按「连接」才连）；已连着手柄（按钮是「断开」）也照样搜，好让别的手柄接上（使用者 11-16）。
    ///   连着手柄的连接程序不重扫（NS2Transport rescan 会略过），新手柄由空着的那个连接程序（syncSecond 总留一个）接。每轮扫完再搜，关面板就停
    private var panelScanTimer: Timer?
    private var stoppedWhilePanelOpen = false   // 面板开着时玩家自己按了「停止 / 断开」：这次不再自动连回去，关面板后重置
    func panelDidOpen() {
        if bluetoothDenied && process == nil && status == .notConnected { showBluetoothDenied(); return }
        guard bluetoothAuthorization() == .allowedAlways else { return }
        scanWhilePanelOpen()
        panelScanTimer?.invalidate()
        panelScanTimer = Timer.scheduledTimer(withTimeInterval: scanSeconds, repeats: true) { [weak self] _ in
            Task { @MainActor in self?.scanWhilePanelOpen() }
        }
    }
    func panelDidClose() {
        panelScanTimer?.invalidate(); panelScanTimer = nil
        stoppedWhilePanelOpen = false
        if assigning { cancelAssign() }
    }
    private func scanWhilePanelOpen() {
        guard !assigning, phase != .handedOff, !stoppedWhilePanelOpen else { return }   // 分配中自己会搜；游戏用着手柄时不动；玩家刚自己断开的不连回去
        // 「自动连接」关着、又还没连手柄：打开面板不主动连（按「连接」才连）。已连着就照样搜，好让别的手柄接上
        guard autoConnectOnOpen || !allDevices.isEmpty else { return }
        if process == nil { connectManually(); return }
        send("scan\n")
        extras.forEach { $0.send("scan\n") }
    }
    private func showBluetoothDenied() {
        phase = .failed
        bluetoothUnavailable = true
        helperDetail = "蓝牙权限未允许。请在「隐私与安全性 › 蓝牙」打开 S2Arm。"
    }

    func setAutoConnectOnOpen(_ value: Bool) {
        autoConnectOnOpen = value
        defaults.set(value, forKey: "S2AMacNS2AutoConnectOnOpen")
    }

    func setDisconnectAfterGame(_ value: Bool) {
        disconnectAfterGame = value
        defaults.set(value, forKey: "S2AMacNS2DisconnectAfterGame")
    }


    /// 交给连接程序的环境变量：偏好域、通道路径、旁路 socket；开了「记住这台设备」再加 S2A_NS2_REMEMBER_DEVICE=1（macos/ns2_connection_helper.m）；
    ///   关着时连继承来的同名变量也去掉。两只 Joy-Con 拼 / 拆由分配玩家定（assign done），不经环境变量
    nonisolated static func helperEnvironment(base: [String: String], socketPath: String, rememberDevice: Bool) -> [String: String] {
        var environment = base
        environment["S2A_NS2_DEFAULTS_SUITE"] = "org.s2arm.macos.game"
        environment["S2A_NS2_SOCKET"] = socketPath
        if rememberDevice { environment["S2A_NS2_REMEMBER_DEVICE"] = "1" } else { environment.removeValue(forKey: "S2A_NS2_REMEMBER_DEVICE") }
        // 旁路 socket：第二个连接程序（第二组手柄）接到这里（与游戏通道同目录）
        environment["S2A_NS2_SIDE_SOCKET"] = URL(fileURLWithPath: socketPath).deletingLastPathComponent().appendingPathComponent("ns2-relay-2.sock").path
        environment.removeValue(forKey: "S2A_NS2_UPSTREAM")
        return environment
    }

    /// 连接中（状态 2）的说明：开了「记住这台设备」时，连接程序可能正挂着直连等绑定过的手柄按键唤醒
    nonisolated static func connectingDetail(rememberDevice: Bool) -> String {
        rememberDevice ? "正在等手柄。按手柄任一键即可连上；没反应时长按顶部 SYNC。" : "已找到手柄，正在连接。"
    }

    func connectManually() {
        guard process == nil else { return }
        startProcess()
    }

    func disconnectManually(then done: (@MainActor () -> Void)? = nil) {
        stopProcess(then: done)
        phase = .off
        helperDetail = "手柄已断开。开始游戏不受影响。"
    }

    func retry() {
        guard process != nil else { connectManually(); return }
        disconnectManually { [weak self] in self?.connectManually() }   // 旧连接程序退干净（放开蓝牙）再起新的
    }

    /// 通道路径固定，开局时手柄还没连也照样交给游戏：游戏没接上时每秒重试，玩家开局后再连手柄，游戏也会接回
    ///   （以前没连接程序就不给，游戏开着时再连手柄，游戏这边一直没反应）。连接本身始终留在 S2Arm 的连接程序内。
    func relaySocketForGame() -> String? {
        socketURL.path
    }

#if DEBUG
    /// 单测（面板截图）：直接摆到某个阶段，不起连接程序
    func setPhaseForTesting(_ value: Phase) { phase = value }
    func setAssignmentForTesting(_ value: PlayerAssignment) { assignment = value; assigning = true }
#endif

    /// 游戏在跑：多人时给断开的手柄留原位（PlayerAssignment.holdSlots）；分配画面开着时不留
    private var gameRunning = false { didSet { updateHoldSlots() } }
    private func updateHoldSlots() {
        let hold = gameRunning && !assigning
        guard assignment.holdSlots != hold else { return }
        assignment.holdSlots = hold
        if !hold { assignment.releaseHeldSlots() }
    }
    func gameDidStart() {
        gameRunning = true
        guard process != nil && phase == .ready else { return }
        phase = .handedOff
        helperDetail = "游戏正在使用 Switch 2 Pro；关闭游戏后连接会保留。"
    }

    func gameDidExit() {
        gameRunning = false
        guard process != nil else {
            phase = .off
            helperDetail = "手柄未连接。需要时可在上方手动连接。"
            return
        }
        if disconnectAfterGame {
            stopProcess()
            phase = .off
            helperDetail = "游戏已关闭，已按设置断开手柄。"
        } else if phase == .handedOff {
            phase = .ready
            helperDetail = "\(deviceName) 仍保持连接，可以继续使用。"
        }
    }

    func shutdown() {
        stopProcess(wait: true)   // 启动器退出：就地等（有上限），不留没退的连接程序
    }

    private func startProcess() {
        guard let helper = helperURL else {
            phase = .failed
            helperDetail = "找不到启动器的手柄连接组件。"
            return
        }
        phase = .starting
        helperDetail = "正在启动蓝牙连接。首次使用时，请在 macOS 提示中允许。"
        deviceName = "Switch 2 Pro"
        kind = 0
        players = 1
        players = 1
        playerKinds = []
        deviceCount = 0
        bluetoothUnavailable = false
        idleAfterScan = false
        connectingTimer?.invalidate(); connectingTimer = nil
        buffer.removeAll(keepingCapacity: true)
        intentionalStop = false

        let task = Process()
        let pipe = Pipe()
        task.executableURL = helper
        task.environment = Self.helperEnvironment(base: ProcessInfo.processInfo.environment, socketPath: socketURL.path, rememberDevice: rememberDevice)
        let commands = Pipe()
        // 连接程序先退了再写也只是写失败（EPIPE），不给启动器发 SIGPIPE
        _ = fcntl(commands.fileHandleForWriting.fileDescriptor, F_SETNOSIGPIPE, 1)
        task.standardInput = commands
        task.standardOutput = pipe
        task.standardError = pipe
        process = task
        output = pipe
        input = commands
        pipe.fileHandleForReading.readabilityHandler = { [weak self] handle in
            let data = handle.availableData
            guard !data.isEmpty else { return }
            Task { @MainActor [weak self] in self?.consume(data) }
        }
        task.terminationHandler = { [weak self] finished in
            Task { @MainActor [weak self] in
                guard let self, self.process === finished else { return }
                self.process = nil
                self.extras.forEach { $0.stop() }; self.extras = []
                self.kind = 0
                self.players = 1
                self.devices = []
                self.reconcile()
                self.playerKinds = []
                self.deviceCount = 0
                self.input = nil
                self.output?.fileHandleForReading.readabilityHandler = nil
                self.output = nil
                if !self.intentionalStop {
                    self.phase = .failed
                    self.helperDetail = "连接程序已停止，请手动重新连接。"
                }
            }
        }
        do {
            try task.run()
        } catch {
            process = nil
            output = nil
            phase = .failed
            helperDetail = error.localizedDescription
        }
    }

    /// 停连接程序（剃刀 M16）：原先主线程上 terminate 后 waitUntilExit() 不设上限，连接程序不退出时整个启动器冻住。
    ///   现在后台等（stopGrace 秒），不退就 SIGKILL；done 在确认退出后回主线程调。wait = true（启动器退出）就地等同样有上限
    private func stopProcess(wait: Bool = false, then done: (@MainActor () -> Void)? = nil) {
        intentionalStop = true
        extras.forEach { $0.stop() }; extras = []
        kind = 0
        players = 1
        devices = []
        defer { reconcile() }   // 断开：NS2 手柄让出玩家位
        players = 1
        playerKinds = []
        input = nil
        output?.fileHandleForReading.readabilityHandler = nil
        output = nil
        guard let task = process else { done?(); return }
        process = nil
        task.terminationHandler = nil
        if wait { Self.terminate(task, grace: Self.stopGrace); done?(); return }
        DispatchQueue.global(qos: .userInitiated).async {
            Self.terminate(task, grace: Self.stopGrace)
            Task { @MainActor in done?() }
        }
    }

    static let stopGrace: TimeInterval = 3
    /// SIGTERM → 最多等 grace 秒 → 还在就 SIGKILL 并收尸。回来时进程一定已退出；返回是否动用了 SIGKILL。不要在主线程调
    @discardableResult nonisolated static func terminate(_ task: Process, grace: TimeInterval) -> Bool {
        guard task.isRunning else { return false }
        task.terminate()
        let deadline = Date().addingTimeInterval(grace)
        while task.isRunning && Date() < deadline { usleep(20_000) }
        guard task.isRunning else { return false }
        kill(task.processIdentifier, SIGKILL)
        task.waitUntilExit()
        return true
    }

    private func consume(_ data: Data) {
        buffer.append(data)
        var plain: [Data] = []
        defer { helperLog.append(plain, group: 0) }
        while let newline = buffer.firstIndex(of: 10) {
            let line = buffer[..<newline]
            buffer.removeSubrange(...newline)
            guard let object = try? JSONSerialization.jsonObject(with: Data(line)) as? [String: Any] else { plain.append(Data(line)); continue }
            if let event = object["assign"] as? [String: Any] { receiveAssign(event); continue }
            if let event = object["press"] as? [String: Any] { receivePress(event); continue }
            if let event = object["colors"] as? [String: Any] { receiveColors(event); continue }
            guard let code = (object["status"] as? NSNumber)?.intValue else { continue }
            apply(status: code, object)
        }
    }

    // —— 分配玩家（#520 E）——
    /// 蓝牙手柄变了（SystemControllers.pads）
    private var systemSeen = false
    func updateSystem(_ keys: [PlayerAssignment.SystemKey]) {
        guard keys != systemKeys || !systemSeen else { return }   // 第一次（启动时）一定对一次：上次存的分配里没连着的拿掉
        systemSeen = true
        systemKeys = keys
        reconcile()
    }
    /// 一代 Joy-Con 按设备变了（连上 / 断开；几套各认各的）
    func updateGen1(_ devices: [PlayerAssignment.Gen1Device]) {
        guard devices != gen1Devices else { return }
        gen1Devices = devices
        if systemSeen { reconcile() }   // 启动时等系统手柄第一次对过再一起对
    }
    /// 导航读系统给的一代 Joy-Con 时用：那只里哪几侧已拆成单只玩家（横握）；paired = 哪几侧已登记成一对（竖握）
    func gen1Sideways(_ key: PlayerAssignment.SystemKey, paired: Bool = false) -> Set<Int> {
        assignment.gen1Sideways(key, system: systemKeys, gen1: gen1Devices, paired: paired)
    }
    /// 照连着的手柄整理分配（新连上的排后面、断开的拿掉），变了就存、写顺序表给游戏；两只 Joy-Con 拆 / 拼跟分配对齐
    func reconcile() {
        // 分配中也照排：新连上的手柄直接排进下一个空位（#520 讨论：分配时接上手柄也自动分一个）；存偏好 / 发计划等完成时再做
        if assigning {
            var merged: Set<Int> = []
            if kind == 4 && players == 1 { merged.insert(0) }
            for extra in extras where extra.kind == 4 && extra.players == 1 { merged.insert(extra.group) }
            if ControllerColorSimulator.allowed { merged.formUnion(ControllerColorSimulator.shared.ns2MergedGroups) }
            assignment.reconcile(devices: allDevices, mergedGroups: merged, system: systemKeys, gen1: gen1Devices)
            syncSecond()
            return
        }
        var merged: Set<Int> = []
        if kind == 4 && players == 1 { merged.insert(0) }
        for extra in extras where extra.kind == 4 && extra.players == 1 { merged.insert(extra.group) }
            if ControllerColorSimulator.allowed { merged.formUnion(ControllerColorSimulator.shared.ns2MergedGroups) }
        if assignment.reconcile(devices: allDevices, mergedGroups: merged, system: systemKeys, gen1: gen1Devices) { persist() }
        let split = players == 2
        if !devices.isEmpty && (phase == .ready || phase == .handedOff) && assignment.wantsSplit(devices: devices) != split {
            sendPlan()   // 例：上次分配成两位单只，这次重连时传输层缺省拼成一对 → 照分配拆开
        }
        if extras.contains(where: { !$0.devices.isEmpty && assignment.wantsSplit(devices: $0.devices) != ($0.players == 2) }) { sendPlan() }
        syncSecond()
    }
    private func persist() {
        sendLights()
        if let data = try? JSONEncoder().encode(assignment) { defaults.set(data, forKey: "S2AMacNS2PlayerAssignment") }
        Self.writeOrderFile(assignment.orderFile(playerOf: playerOf), to: orderFileURL)
    }
    /// 手柄上的玩家灯跟着分配（同原机）：整份发给每个连接程序，各自只认自己连着的那几台；没变的连接程序那边不重写
    private func sendLights() {
        guard let json = try? JSONSerialization.data(withJSONObject: assignment.lightMasks()), let text = String(data: json, encoding: .utf8) else { return }
        send("lights \(text)\n")
        for extra in extras where !extra.devices.isEmpty { extra.send("lights \(text)\n") }
    }
    private func sendPlan() {
        if let json = try? JSONSerialization.data(withJSONObject: assignment.helperPlan(devices: devices)), let text = String(data: json, encoding: .utf8) {
            send("assign done \(text)\n")
        }
        for extra in extras where !extra.devices.isEmpty {
            if let json = try? JSONSerialization.data(withJSONObject: assignment.helperPlan(devices: extra.devices)), let text = String(data: json, encoding: .utf8) {
                extra.send("assign done \(text)\n")
            }
        }
    }

    // —— 另起的连接程序（每组一只 Pro 或一套 Joy-Con，最多 8 组 = 同原机最多 8 只手柄，#520）——
    private(set) var extras: [NS2SecondHelper] = []
    static let maxGroups = 8
    private var sideSocketURL: URL { socketURL.deletingLastPathComponent().appendingPathComponent("ns2-relay-2.sock") }
    /// 第一个已有手柄起，总留一个空着在搜的（它只收别的连接程序没占、也不在等的那几台）；有手柄了再开下一个，直到 8 组；
    ///   多出来的空程序收掉；第一个停了全部跟着停
    private func syncSecond() {
        if process == nil || devices.isEmpty {
            if devices.isEmpty && process == nil { extras.forEach { $0.stop() }; extras = [] }
            return
        }
        let spare = extras.filter { $0.devices.isEmpty }
        if spare.count > 1 { for extra in spare.dropFirst() { extra.stop() }; extras.removeAll { e in spare.dropFirst().contains { $0 === e } } }
        if extras.allSatisfy({ !$0.devices.isEmpty }), extras.count + 1 < Self.maxGroups, allDevices.count < PlayerAssignment.maxPlayers, let helper = helperURL {
            let group = (1..<Self.maxGroups).first { g in !extras.contains { $0.group == g } } ?? extras.count + 1
            let extra = NS2SecondHelper(executable: helper, upstream: sideSocketURL, rememberDevice: rememberDevice, group: group, log: helperLog)
            extra.onChange = { [weak self] in self?.reconcile() }
            extra.onAssign = { [weak self] event in self?.receiveAssign(event) }
            extra.onPress = { [weak self] event in self?.receivePress(event) }
            extra.onColors = { [weak self] event in self?.receiveColors(event) }
            extras.append(extra)
            extra.start()
            if assigning { extra.send("assign start\n") }
            if pressWatching { extra.send("press start\n") }
        }
        // 别抢同一台：每个连接程序都排除别人已占的；有谁只连着单只 Joy-Con，另一侧留给组号最小的那个（别人不收那一侧）
        let groups: [(send: (String) -> Void, group: Int, devices: [PlayerAssignment.Device])] =
            [({ [weak self] in self?.send($0) }, 0, devices)] + extras.map { e in ({ e.send($0) }, e.group, e.devices) }
        let lone = groups.filter { $0.devices.count == 1 && ($0.devices[0].kind == 2 || $0.devices[0].kind == 3) }.min { $0.group < $1.group }
        for g in groups {
            let others = groups.filter { $0.group != g.group }.flatMap { $0.devices.map(\.id) }
            g.send("exclude " + others.joined(separator: " ") + "\n")
            let reserve = lone.flatMap { l in l.group == g.group ? nil : (l.devices[0].kind == 2 ? "R" : "L") } ?? "none"
            g.send("missing \(reserve)\n")
        }
        sendLights()
    }

    /// 游戏的手柄设置画面来请求：接下（state → open），面板弹出、进分配玩家；完成 / 取消时回给游戏（state → done / cancel）
    func checkGameRequest() {
        guard let data = try? Data(contentsOf: requestURL),
              let object = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
              let token = object["token"] as? String, object["state"] as? String == "request", token != gameAssignToken else { return }
        gameAssignToken = token
        // 先照游戏要的自动拆 / 拼（同原机：手柄够、样式对就直接过，不弹面板）；不够才弹面板让玩家接手柄 / 按键
        if !assigning, let styles = (object["styles"] as? NSNumber)?.intValue {
            var fitted = assignment
            let wants = PlayerAssignment.GameWants(styles: styles, min: (object["min"] as? NSNumber)?.intValue ?? 1, max: (object["max"] as? NSNumber)?.intValue ?? 0)
            if fitted.autoFit(wants, devices: allDevices, system: systemKeys, gen1: gen1Devices) {
                let changed = fitted.slots != assignment.slots
                assignment = fitted
                if changed {
                    assignment.finish(presentSystem: systemKeys, devices: allDevices, gen1: gen1Devices)
                    sendPlan()
                    persist()
                } else {
                    Self.writeOrderFile(assignment.orderFile(playerOf: playerOf), to: orderFileURL)   // 表可能被删 / 改过：回「好了」之前先写成现在的分配，否则游戏照旧表反复重开
                }
                gameAssignToken = nil
                writeRequest(token: token, state: "done", players: min(assignment.units.count, wants.max > 0 ? wants.max : PlayerAssignment.maxPlayers))
                return
            }
        }
        writeRequest(token: token, state: "open")
        if !assigning { startAssign() }
        panelRequested = true
        NSApp.activate(ignoringOtherApps: true)
    }
    private func answerGame(_ state: String) {
        guard let token = gameAssignToken else { return }
        gameAssignToken = nil
        writeRequest(token: token, state: state, players: assignment.units.count)
    }
    private func writeRequest(token: String, state: String, players: Int = 0) {
        let body: [String: Any] = ["token": token, "state": state, "players": players]
        if let data = try? JSONSerialization.data(withJSONObject: body) { try? data.write(to: requestURL, options: .atomic) }
    }

    /// 分配玩家：已分配的留着，新按的补进空位；取消回到按之前
    // 认手柄（玩家列表）：面板开着时，哪只手柄按了键，那位玩家那一行的名字亮一下
    /// 正在亮的玩家位（units 的 index）
    @Published private(set) var flashingPlayers: Set<Int> = []
    /// 亮着的那一位按的是哪个键（玩家列表右边的小框显示，宽度跟字走）
    @Published private(set) var flashingKeys: [Int: String] = [:]
    private var flashTokens: [Int: UUID] = [:]
    private(set) var pressWatching = false
    /// 面板打开 / 关上：叫连接程序开始 / 停止报按键（Switch 2 手柄的按键只有连接程序读得到）
    func setPressWatch(_ on: Bool) {
        guard on != pressWatching else { return }
        pressWatching = on
        if !on { flashingPlayers = []; flashingKeys = [:]; flashTokens = [:] }
        let line = on ? "press start\n" : "press stop\n"
        send(line)
        extras.forEach { $0.send(line) }
    }
    /// 这一位按了键：亮 0.6 秒（连按就从最后一下再算），key = 按的哪个键
    func flashPlayer(key: String? = nil, where match: (PlayerAssignment.Unit) -> Bool) {
        guard let index = assignment.slots.firstIndex(where: { $0.map(match) == true }) else { return }
        let token = UUID()
        flashTokens[index] = token
        flashingPlayers.insert(index)
        flashingKeys[index] = key
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.6) { [weak self] in
            guard let self, self.flashTokens[index] == token else { return }
            self.flashTokens[index] = nil
            self.flashingPlayers.remove(index)
        }
    }
    /// 按键小框里的方向：用长宽一致的 SF Symbol（「sf:」开头的会画成图示，见 Switch2ProConnectionPopover KeyChip）
    nonisolated static let keyUp = "sf:arrowtriangle.up.fill", keyDown = "sf:arrowtriangle.down.fill"
    nonisolated static let keyLeft = "sf:arrowtriangle.left.fill", keyRight = "sf:arrowtriangle.right.fill"
    /// Switch 2 手柄按键位 → 显示的字（ns2_state.buttons 位序，NS2Transport.h：A B X Y LS RS L R ZL ZR + − ← ↑ → ↓ Home Capture C GL GR）
    nonisolated static let ns2KeyNames = ["A", "B", "X", "Y", "LS", "RS", "L", "R", "ZL", "ZR", "+", "−", keyLeft, keyUp, keyRight, keyDown, "Home", "Capture", "C", "GL", "GR"]
    /// 连接程序另报的摇杆方向（第 32–35 位：上 / 下 / 左 / 右）
    nonisolated static let ns2StickNames = [keyUp, keyDown, keyLeft, keyRight]
    /// 一下新按下的键（按键位 + NS2_SIDE_* 位）里取第一个当显示的字；按键优先，其次 SL / SR，最后摇杆方向
    nonisolated static func ns2Key(buttons: UInt64, side: Int) -> String? {
        if let bit = ns2KeyNames.indices.first(where: { buttons & (1 << UInt64($0)) != 0 }) { return ns2KeyNames[bit] }
        if side & 0b0101 != 0 { return "SL" }   // NS2_SIDE_SL_L / SL_R
        if side & 0b1010 != 0 { return "SR" }   // NS2_SIDE_SR_L / SR_R
        if let i = ns2StickNames.indices.first(where: { buttons & (1 << UInt64(32 + $0)) != 0 }) { return ns2StickNames[i] }
        return nil
    }
    /// 单只 Joy-Con 2 的原始按键 → 横握视角的键位（纯函数）：右 / 下 / 上 / 左 = A / B / X / Y，摇杆同转；转法同 padAction。kind 2 左只、3 右只，其余原样
    nonisolated static func ns2Sideways(_ buttons: UInt64, kind: Int) -> UInt64 {
        // 原始位 → 横握位（A B X Y = 0–3，← ↑ → ↓ = 12–15，摇杆上 下 左 右 = 32–35）
        let moves: [(Int, Int)]
        switch kind {
        case 2: moves = [(15, 0), (12, 1), (14, 2), (13, 3), (32, 34), (33, 35), (34, 33), (35, 32)]
        case 3: moves = [(2, 0), (0, 1), (3, 2), (1, 3), (32, 35), (33, 34), (34, 32), (35, 33)]
        default: return buttons
        }
        var out = moves.reduce(buttons) { $0 & ~(1 << UInt64($1.0)) }
        for (from, to) in moves where buttons & (1 << UInt64(from)) != 0 { out |= 1 << UInt64(to) }
        return out
    }
    /// 分配玩家中，手柄按键转成界面导航（面板设）：分配中 Switch 2 不走中继（relayAllowed = !assigning），
    ///   要靠认手柄的按键回报让 Joy-Con 2 也能按「完成」(A) / 「取消」(B)、移焦点
    var onAssignNavigate: ((LauncherPadAction) -> Void)?
    /// Switch 2 原始按键（连接程序报的、未转横握）→ 导航动作（纯函数）。sideways = 单只横握：面键与摇杆照 NS2JoyCon.c 的横握转法
    nonisolated static func padAction(ns2Buttons b: UInt64, kind: Int, sideways: Bool) -> LauncherPadAction? {
        func has(_ bit: Int) -> Bool { b & (1 << UInt64(bit)) != 0 }
        let (a, bb, x, left, up, right, down) = (0, 1, 2, 12, 13, 14, 15)
        let (sUp, sDown, sLeft, sRight) = (32, 33, 34, 35)
        if sideways && kind == 2 {   // 左只横握：下 → A、左 → B；摇杆 (x, y) → (−y, x)
            if has(down) { return .confirm }
            if has(left) { return .back }
            if has(sUp) { return .left }; if has(sDown) { return .right }; if has(sLeft) { return .down }; if has(sRight) { return .up }
            return nil
        }
        if sideways && kind == 3 {   // 右只横握：X → A、A → B；摇杆 (x, y) → (y, −x)
            if has(x) { return .confirm }
            if has(a) { return .back }
            if has(sUp) { return .right }; if has(sDown) { return .left }; if has(sLeft) { return .up }; if has(sRight) { return .down }
            return nil
        }
        if has(a) { return .confirm }
        if has(bb) { return .back }
        if has(up) || has(sUp) { return .up }; if has(down) || has(sDown) { return .down }
        if has(left) || has(sLeft) { return .left }; if has(right) || has(sRight) { return .right }
        return nil
    }
    /// 一代 Joy-Con 按键字（Gen1HIDWatcher.keyName，原始、未转横握）→ 导航动作；单只横握同上面的转法，只取确认 / 返回
    nonisolated static func padAction(gen1Key key: String, side: Int, sideways: Bool) -> LauncherPadAction? {
        if sideways { return side == 0 ? (key == keyDown ? .confirm : key == keyLeft ? .back : nil) : (key == "X" ? .confirm : key == "A" ? .back : nil) }
        return key == "A" ? .confirm : key == "B" ? .back : nil
    }
    /// Joy-Con 2 自己报的颜色（设备 id → 边条色）：连接程序连上后读一次；断开不清，再连上马上有颜色
    @Published private(set) var deviceTints: [String: ControllerTint] = [:]
    /// {"colors": {"id", "kind", "body", "buttons", "highlight", "grip"}}：图示的边条 / 摇杆圈用重点色（机身都是深灰）。重点色没写（全 0 / 全 f）用缺省色
    func receiveColors(_ event: [String: Any]) {
        guard let id = event["id"] as? String, !id.isEmpty, let rgb = (event["highlight"] as? NSNumber)?.uint32Value, rgb != 0, rgb < 0xffffff else { return }
        deviceTints[id] = ControllerTint(body: rgb)
    }
    /// 连接程序报的一下按键（{"press": {"link", "id", "buttons", "side"}}）：按 id 找是哪一位
    func receivePress(_ event: [String: Any]) {
        guard let id = event["id"] as? String, !id.isEmpty else { return }
        let buttons = (event["buttons"] as? NSNumber)?.uint64Value ?? 0
        if assigning, let onAssignNavigate {
            // 已登记的照登记方式（单只 = 横握、一对 / Pro = 竖握）；还没登记的单只 Joy-Con 当横握
            var kind = allDevices.first { $0.id == id }?.kind ?? 1, sideways = kind == 2 || kind == 3
            for unit in assignment.units {
                switch unit {
                case let .single(unitID, k) where unitID == id: kind = k; sideways = true
                case let .whole(unitID, k) where unitID == id: kind = k; sideways = false
                case let .pair(l, r) where l == id || r == id: sideways = false
                default: break
                }
            }
            if let action = Self.padAction(ns2Buttons: buttons, kind: kind, sideways: sideways) { onAssignNavigate(action) }
        }
        // 单只当一位 = 横握（图示也横着画），键名照横握写；一对 / Pro 照竖着拿的写
        var shown = buttons
        for case let .single(unitID, kind) in assignment.units where unitID == id { shown = Self.ns2Sideways(buttons, kind: kind) }
        let key = Self.ns2Key(buttons: shown, side: (event["side"] as? NSNumber)?.intValue ?? 0)
        flashPlayer(key: key) { unit in
            switch unit {
            case let .pair(left, right): return left == id || right == id
            case let .single(unitID, _), let .whole(unitID, _): return unitID == id
            default: return false
            }
        }
    }

    /// 分配玩家时选中的目标空槽（nil = 默认放入最小空槽；点击空槽可指定分配到该槽）
    @Published private(set) var assignTargetSlot: Int?
    func toggleAssignTargetSlot(_ slot: Int) {
        guard assigning, slot >= 0, slot < PlayerAssignment.maxPlayers else { return }
        if slot < assignment.slots.count, assignment.slots[slot] != nil { return }
        assignTargetSlot = assignTargetSlot == slot ? nil : slot
    }
    private func consumeAssignTargetSlot() {
        if let target = assignTargetSlot, target < assignment.slots.count, assignment.slots[target] != nil {
            assignTargetSlot = nil
        }
    }

    func startAssign() {
        beforeAssign = assignment
        assignTargetSlot = nil
        assigning = true
        updateHoldSlots()   // 分配中不给断开的手柄留原位，照空位顺序放
        if process == nil { startProcess() }   // 没连着也能分配：先起连接程序搜手柄
        send("assign start\n")
        extras.forEach { $0.send("assign start\n") }
    }
    /// 玩家列表的 ×：分配中空出那一位；平时手柄保持连接、没有玩家位（游戏马上照新顺序表）
    func removePlayer(at index: Int) {
        assignment.remove(at: index, keepConnectedWithoutSlot: !assigning)
        guard !assigning else { return }
        persist()
        if !devices.isEmpty && assignment.wantsSplit(devices: devices) != (players == 2) { sendPlan() }
    }
    func cancelAssign() {
        guard assigning else { return }
        assigning = false
        assignTargetSlot = nil
        assignment = beforeAssign   // 分配前那一份（含游戏中替断开的手柄留的位）
        updateHoldSlots()
        send("assign cancel\n")
        extras.forEach { $0.send("assign cancel\n") }
        sendLights()   // 分配中灯已跟着拆 / 搬改过：取消时照原分配改回来（连接程序先退出分配模式再改灯）
        answerGame("cancel")
        reconcile()   // 分配中接上的手柄：取消后照常排进来
    }
    /// 完成：连接程序照计划拼 / 拆、断开没登记的；顺序表写给游戏（开着的游戏马上照排，没开的开局时读）
    func finishAssign() {
        guard assigning else { return }
        assigning = false
        assignTargetSlot = nil
        assignment.finish(presentSystem: systemKeys, devices: allDevices, gen1: gen1Devices)
        updateHoldSlots()
        sendPlan()
        persist()
        answerGame("done")   // 顺序表先写好，游戏再照它排
        reconcile()
    }
    func registerGen1(id: String, side: Int, gesture: Int, at time: TimeInterval = ProcessInfo.processInfo.systemUptime) {
        guard assigning else { return }
        assignment.gen1(id: id, side: side, gesture: gesture, at: time, present: gen1Devices, system: systemKeys, targetSlot: assignTargetSlot)
        consumeAssignTargetSlot()
    }
    func registerKeyboard() {
        guard assigning else { return }
        assignment.keyboard(targetSlot: assignTargetSlot)
        consumeAssignTargetSlot()
    }
    func registerSystem(name: String, index: Int, at time: TimeInterval = ProcessInfo.processInfo.systemUptime) {
        guard assigning else { return }
        assignment.system(name: name, index: index, at: time, targetSlot: assignTargetSlot)
        consumeAssignTargetSlot()
    }
    func receiveAssign(_ event: [String: Any], at time: TimeInterval = ProcessInfo.processInfo.systemUptime) {
        guard assigning, let id = event["id"] as? String else { return }
        assignment.ns2(id: id, kind: (event["kind"] as? NSNumber)?.intValue ?? 0, gesture: (event["gesture"] as? NSNumber)?.intValue ?? 0, at: time, targetSlot: assignTargetSlot)
        consumeAssignTargetSlot()
    }
    nonisolated static func writeOrderFile(_ object: [String: Any], to url: URL = PlayerAssignment.orderFileURL) {
        guard let data = try? JSONSerialization.data(withJSONObject: object, options: [.prettyPrinted, .sortedKeys]) else { return }
        try? FileManager.default.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        try? data.write(to: url, options: .atomic)
    }
    private func send(_ line: String) {
        if let data = line.data(using: .utf8) { try? input?.fileHandleForWriting.write(contentsOf: data) }
    }

    /// 扫到的 Joy-Con 2 在唤醒它记着的别的主机（状态行 syncHint，#2318）：它不接受这台 Mac 的连接，连接程序没去连。
    ///   这一轮扫描不会再报同一只，所以要玩家长按 SYNC 后再点一次连接
    static let syncHintDetail = "这只 Joy-Con 2 在找它配对过的主机（Switch 2 等），连不上这台 Mac。把它从主机上拆下，长按内侧滑轨 SL / SR 之间的小 SYNC 键直到玩家灯来回闪，再点「连接」。Switch 2 主机开着或休眠时会把手柄抢回去，先彻底关机或拿远。"
    func apply(status code: Int, _ object: [String: Any]) {   // 单测（@testable）直接喂连接程序的状态行
        if let seconds = (object["scanSeconds"] as? NSNumber)?.doubleValue, seconds > 0 { scanSeconds = seconds }
        if let name = object["name"] as? String, !name.isEmpty { deviceName = name }
        kind = Self.kind(from: object)
        players = Self.players(from: object)
        playerKinds = code == 4 ? Self.playerKinds(from: object) : []
        deviceCount = code == 4 ? Self.deviceCount(from: object) : 0
        devices = code == 4 ? Self.devices(from: object) : []
        reconcile()   // 每次状态都对一次：没连着的不留玩家位
        bluetoothUnavailable = code == 6
        if code != 9 { idleAfterScan = false }
        if code != 1 && code != 2 { connectingTimer?.invalidate(); connectingTimer = nil }
        helperReportedUnauthorized = code == 6 && Self.reportedUnauthorized(object["message"] as? String)
        switch code {
        case 0:
            phase = .starting
            helperDetail = "正在启动蓝牙连接。"
        case 1:
            phase = .scanning
            startScanWindow()
            helperDetail = object["syncHint"] as? Bool == true ? Self.syncHintDetail : "正在搜索手柄。请按一下手柄；未出现时长按顶部 SYNC。"
        case 2:
            phase = .connecting
            helperDetail = Self.connectingDetail(rememberDevice: rememberDevice)
            startScanWindow()
        case 3:
            phase = .initializing
            helperDetail = "已连接，正在读取校准资料。"
        case 4:
            phase = .ready
            if let battery = (object["battery"] as? NSNumber)?.intValue {
                helperDetail = "\(deviceName) 已连接，电量约 \(battery * 10)%。关闭游戏后仍会保持连接。"
            } else {
                helperDetail = "\(deviceName) 已连接。关闭游戏后仍会保持连接。"
            }
        case 9:   // 扫描时间（scanSeconds）结束、没找到：不是错误
            idleAfterScan = true
            helperDetail = object["syncHint"] as? Bool == true ? Self.syncHintDetail : "没找到手柄。按手柄任一键或长按 SYNC，再点「连接」搜一次。Switch 2 主机开着或休眠时会把手柄抢回去，先彻底关机或拿远。"
        case 5:
            phase = .failed
            helperDetail = "手柄未连接。请唤醒手柄后按 SYNC，再点「重新连接」。Switch 2 主机开着或休眠时会把手柄抢回去，先彻底关机或拿远。"
        case 6:
            phase = .failed
            helperDetail = "蓝牙不可用，请检查 macOS 蓝牙权限。"
        case 7:
            phase = .failed
            helperDetail = (object["message"] as? String).flatMap { $0.isEmpty ? nil : $0 } ?? "连接失败，请重试。"
        case 8:
            if phase != .handedOff {
                phase = .failed
                helperDetail = "连接已停止。"
            }
        default:
            break
        }
    }

    private var helperURL: URL? {
        let bundled = Bundle.main.executableURL?.deletingLastPathComponent().appendingPathComponent("S2ArmNS2Connection")
        if let bundled, FileManager.default.isExecutableFile(atPath: bundled.path) { return bundled }
#if DEBUG
        var root = URL(fileURLWithPath: #filePath)
        for _ in 0..<6 { root.deleteLastPathComponent() }
        let built = root.appendingPathComponent("build/S2ArmNS2Connection")
        if FileManager.default.isExecutableFile(atPath: built.path) { return built }
#endif
        return nil
    }
}

/// 连接程序（S2ArmNS2Connection）输出里不是 JSON 状态的行：[NS2Transport] 扫到广播、BLE 链路超时、握手各步等。原先读完就丢，
///   玩家报 Joy-Con 2 连不上（#2318、D-6338）时没有任何可查的。逐行加时间戳和组号追加到 <私有目录>/logs/ns2-connection.log，
///   诊断导出收 logs/ 下的 .log（pack/jobs/library.py diagnostics）；超过 maxBytes 从头重写（同 Xbox GIP 中继日志）
struct NS2HelperLog {
    static let maxBytes = 2 << 20
    let url: URL
    /// 中继 socket 在 <私有目录>/ns2-relay.sock：日志放同一私有目录的 logs/
    init(socketURL: URL) { url = socketURL.deletingLastPathComponent().appendingPathComponent("logs", isDirectory: true).appendingPathComponent("ns2-connection.log") }
    init(url: URL) { self.url = url }

    func append(_ lines: [Data], group: Int, now: Date = Date()) {
        let text = lines.compactMap { String(data: $0, encoding: .utf8) }.map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }.filter { !$0.isEmpty }
        guard !text.isEmpty else { return }
        let stamp = Self.stamp.string(from: now)
        let data = Data(text.map { "[\(stamp)] [组 \(group + 1)] \($0)\n" }.joined().utf8)
        let fm = FileManager.default
        try? fm.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        let size = (try? fm.attributesOfItem(atPath: url.path)[.size] as? NSNumber)?.intValue ?? 0
        if size > Self.maxBytes || !fm.fileExists(atPath: url.path) { try? data.write(to: url); return }
        guard let handle = try? FileHandle(forWritingTo: url) else { return }
        defer { try? handle.close() }
        _ = try? handle.seekToEnd()
        try? handle.write(contentsOf: data)
    }
    private static let stamp: DateFormatter = {
        let f = DateFormatter(); f.locale = Locale(identifier: "en_US_POSIX"); f.dateFormat = "yyyy-MM-dd HH:mm:ss.SSS"; return f
    }()
}

/// 第二个连接程序（最多 4 只时的第二组；macos/ns2_connection_helper.m 的 S2A_NS2_UPSTREAM 模式）：不收游戏、连到第一个的旁路 socket；
///   重连记忆用自己的偏好域（不抢第一个记住的手柄）。状态行只取设备 / 型号 / 玩家数；分配手势照样报
@MainActor
final class NS2SecondHelper {
    private(set) var devices: [PlayerAssignment.Device] = []
    private(set) var kind = 0
    private(set) var players = 1
    var onChange: (() -> Void)?
    var onAssign: (([String: Any]) -> Void)?
    var onPress: (([String: Any]) -> Void)?
    var onColors: (([String: Any]) -> Void)?
    private let executable: URL, upstream: URL, rememberDevice: Bool
    let group: Int   // 第几组（1–7）：玩家号 2·group、2·group+1
    private var task: Process?
    private var input: Pipe?
    private var buffer = Data()

    private let log: NS2HelperLog?
    init(executable: URL, upstream: URL, rememberDevice: Bool, group: Int = 1, log: NS2HelperLog? = nil) {
        self.executable = executable; self.upstream = upstream; self.rememberDevice = rememberDevice; self.group = group; self.log = log
    }

    nonisolated static func environment(base: [String: String], upstream: String, rememberDevice: Bool, group: Int = 1) -> [String: String] {
        var e = base
        e["S2A_NS2_DEFAULTS_SUITE"] = "org.s2arm.macos.game.\(group + 1)"   // 每组自己的重连记忆
        e["S2A_NS2_GROUP"] = String(group)
        e["S2A_NS2_UPSTREAM"] = upstream
        e.removeValue(forKey: "S2A_NS2_SOCKET"); e.removeValue(forKey: "S2A_NS2_SIDE_SOCKET")
        if rememberDevice { e["S2A_NS2_REMEMBER_DEVICE"] = "1" } else { e.removeValue(forKey: "S2A_NS2_REMEMBER_DEVICE") }
        return e
    }

    func start() {
        let t = Process(), out = Pipe(), cmd = Pipe()
        _ = fcntl(cmd.fileHandleForWriting.fileDescriptor, F_SETNOSIGPIPE, 1)
        t.executableURL = executable
        t.environment = Self.environment(base: ProcessInfo.processInfo.environment, upstream: upstream.path, rememberDevice: rememberDevice, group: group)
        t.standardInput = cmd; t.standardOutput = out; t.standardError = out
        out.fileHandleForReading.readabilityHandler = { [weak self] h in
            let data = h.availableData
            guard !data.isEmpty else { return }
            Task { @MainActor [weak self] in self?.consume(data) }
        }
        t.terminationHandler = { [weak self] _ in Task { @MainActor [weak self] in self?.devices = []; self?.onChange?() } }
        do { try t.run(); task = t; input = cmd } catch { task = nil }
    }
    func stop() {
        guard let t = task else { return }
        task = nil; input = nil
        t.terminationHandler = nil
        DispatchQueue.global(qos: .userInitiated).async { _ = NS2LauncherController.terminate(t, grace: NS2LauncherController.stopGrace) }
    }
    func send(_ line: String) { if let d = line.data(using: .utf8) { try? input?.fileHandleForWriting.write(contentsOf: d) } }

    /// 一行状态 / 分配手势（单测直接喂）
    func consume(_ data: Data) {
        buffer.append(data)
        var plain: [Data] = []
        defer { log?.append(plain, group: group) }
        while let nl = buffer.firstIndex(of: 10) {
            let line = buffer[..<nl]; buffer.removeSubrange(...nl)
            guard let object = try? JSONSerialization.jsonObject(with: Data(line)) as? [String: Any] else { plain.append(Data(line)); continue }
            if let event = object["assign"] as? [String: Any] { onAssign?(event); continue }
            if let event = object["press"] as? [String: Any] { onPress?(event); continue }
            if let event = object["colors"] as? [String: Any] { onColors?(event); continue }
            guard let code = (object["status"] as? NSNumber)?.intValue else { continue }
            kind = code == 4 ? NS2LauncherController.kind(from: object) : 0
            players = NS2LauncherController.players(from: object)
            devices = code == 4 ? NS2LauncherController.devices(from: object, group: group) : []
            onChange?()
        }
    }
}


/// 只为触发系统的蓝牙授权框：建一个 CBCentralManager，授权有结果（不再是 notDetermined）就回调并放掉。
///   授权记在 S2Arm 名下，连接程序（S2Arm 启动的子进程）用的是同一份
final class BluetoothPermissionRequest: NSObject, CBCentralManagerDelegate {
    private var manager: CBCentralManager?
    private let done: @MainActor () -> Void
    init(done: @escaping @MainActor () -> Void) {
        self.done = done
        super.init()
        manager = CBCentralManager(delegate: self, queue: .main)
    }
    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        guard CBManager.authorization != .notDetermined else { return }
        central.delegate = nil
        manager = nil
        MainActor.assumeIsolated { done() }
    }
}
