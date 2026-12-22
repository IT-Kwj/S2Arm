// S2Arm（不是上游文件）：按设备看一代 Joy-Con（#520 D2）。macOS 把两只一代 Joy-Con 合成一个手柄，GameController 分不出是哪一只、
//   也分不出是第几套，所以这里另开 IOHID（共享打开，不抢 GameController）：
//   · 一直看哪几只连着（设备 id = 序列号即蓝牙地址；宿主 joycon_imu.m s2a_joycon_device_id 同一套），给分配玩家对「谁还在」；
//   · 分配中读每只的输入报告认手势：标准全报告 0x30（左只按键在第 3 字节 SL 0x20 / SR 0x10 / L 0x40，右只在第 1 字节同位）、
//     简单报告 0x3F（第 1 字节 SL 0x10 / SR 0x20，第 2 字节肩键 0x40）。
//   位照公开协议（dekuNukem Nintendo_Switch_Reverse_Engineering；宿主同一份 runtime/src/pad.c s2a_joycon1_decode）。同按那一刻报一次
import Foundation
import IOKit.hid

final class Gen1HIDWatcher {
    private var manager: IOHIDManager?
    private var onGesture: ((String, Int, Int) -> Void)?
    private var onDevices: (([PlayerAssignment.Gen1Device]) -> Void)?
    private var held: [String: Int] = [:]   // 设备 id → 上一笔的手势（只在变成新手势时报）
    private var onPress: ((String, String?, String?) -> Void)?   // 认手柄：有新按下的键（设备 id、按的哪个键）
    private var heldButtons: [String: UInt64] = [:]
    private var present: [IOHIDDevice] = []
    private var reading = false
    // 玩家灯（子命令 0x30）与出厂颜色（子命令 0x10 读 SPI 0x6050：机身 RGB、按键 RGB）
    private var lights: [String: Int] = [:]         // 设备 id → 该亮的灯型（PlayerAssignment.lightMasks）
    private var sentLights: [String: Int] = [:]     // 已经写过的（连上 / 改了才再写）
    private var colors: [String: ControllerTint] = [:]
    private var colorWait: [String: Int] = [:]      // 还在等颜色应答的设备 id → 已发几次
    private var colorAnswered: Set<String> = []     // 颜色应答到过的（没写颜色的第三方也算）：不再问
    private var colorRetryAt: [String: Date] = [:]  // 连上那三次都没应答的：之后读报告时隔一阵再问
    private var onColors: (([String: ControllerTint]) -> Void)?
    private var packet: UInt8 = 0
    // #2697：报 Pro 产品号 0x2009 的分体手柄半只——设备信息（子命令 0x02）认机身：设备 id → 0 左只 / 1 右只 / 2 Pro（真 Pro 不在一代里）
    private var body: [String: Int] = [:]
    private var infoWait: [String: Int] = [:]       // 还在等设备信息应答的设备 id → 已发几次

    /// 解析一笔报告的手势（纯函数，单测）：2 = SL + SR 同按、3 = 肩键（左只 L / 右只 R）、0 = 没有
    static func gesture(pid: Int, report: [UInt8]) -> Int {
        guard let first = report.first else { return 0 }
        let off = first == 0x30 || first == 0x3f ? 1 : 0
        let full = off == 1 ? first == 0x30 : report.count >= 48
        var sl = false, sr = false, shoulder = false
        if full {
            guard report.count >= off + 5 else { return 0 }
            let b = report[off + 2 + (pid == 0x2006 ? 2 : 0)]
            sl = b & 0x20 != 0; sr = b & 0x10 != 0; shoulder = b & 0x40 != 0
        } else {
            guard report.count >= off + 2 else { return 0 }
            sl = report[off] & 0x10 != 0; sr = report[off] & 0x20 != 0; shoulder = report[off + 1] & 0x40 != 0
        }
        return sl && sr ? 2 : shoulder ? 3 : 0
    }

    /// 一笔报告里按着的键（纯函数）。位：全报告 0x30 第 3–5 字节放 0–23 位（右只键 / 共用键 / 左只键）；
    ///   简单报告 0x3F 第 1–2 字节放 24–39 位——两种报告分开放，keyName 才分得出。
    ///   摇杆方向（上 / 下 / 左 / 右）：全报告放 40–43 位，读第 6–11 字节的 12 位摇杆值（偏中心 700 以上算推），照 Joy-Con 自己竖着拿的朝向；
    ///   简单报告放 44–47 位，读第 3 字节的 8 方向（8 = 没推），手柄给的就是横握朝向
    static func buttons(report: [UInt8]) -> UInt64 {
        guard let first = report.first else { return 0 }
        let off = first == 0x30 || first == 0x3f ? 1 : 0
        let up: UInt64 = 1 << 40, down: UInt64 = 1 << 41, left: UInt64 = 1 << 42, right: UInt64 = 1 << 43
        if off == 1 ? first == 0x30 : report.count >= 48 {
            guard report.count >= off + 5 else { return 0 }
            var bits = UInt64(report[off + 2]) | UInt64(report[off + 3]) << 8 | UInt64(report[off + 4]) << 16
            for base in [off + 5, off + 8] where report.count >= base + 3 {
                let x = Int(report[base]) | Int(report[base + 1] & 0x0f) << 8, y = Int(report[base + 1] >> 4) | Int(report[base + 2]) << 4
                guard x != 0 || y != 0 else { continue }   // 这只没有这根摇杆
                if y - 2048 > 700 { bits |= up }; if 2048 - y > 700 { bits |= down }
                if 2048 - x > 700 { bits |= left }; if x - 2048 > 700 { bits |= right }
            }
            return bits
        }
        guard report.count >= off + 2 else { return 0 }
        var bits = UInt64(report[off]) << 24 | UInt64(report[off + 1]) << 32
        if report.count > off + 2 {
            let up = up << 4, down = down << 4, left = left << 4, right = right << 4
            // 8 方向：0 上、1 右上、2 右、3 右下、4 下、5 左下、6 左、7 左上；8 = 没推
            switch report[off + 2] {
            case 0: bits |= up
            case 1: bits |= up | right
            case 2: bits |= right
            case 3: bits |= down | right
            case 4: bits |= down
            case 5: bits |= down | left
            case 6: bits |= left
            case 7: bits |= up | left
            default: break
            }
        }
        return bits
    }
    /// 一下新按下的键里第一个 → 显示的字（纯函数）；side 0 左只、1 右只（简单报告同一位左右只意思不同）。
    ///   sideways = 单只横握当一位玩家：四颗面键与摇杆照横着拿的位置写（右边那颗 = A），转法同 NS2LauncherController.padAction
    static func keyName(_ pressed: UInt64, side: Int, sideways: Bool = false) -> String? {
        let (u, d, l, r) = (NS2LauncherController.keyUp, NS2LauncherController.keyDown, NS2LauncherController.keyLeft, NS2LauncherController.keyRight)
        let rightFace = sideways ? ["X", "A", "Y", "B"] : ["Y", "X", "B", "A"]   // 右只印着 Y X B A 的四颗
        let leftFace = sideways ? ["A", "Y", "X", "B"] : [d, u, r, l]            // 左只的下 上 右 左
        let full = rightFace + ["SR", "SL", "R", "ZR", "−", "+", "RS", "LS", "Home", "Capture", "", ""] + leftFace + ["SR", "SL", "L", "ZL"]
        let simple1 = (sideways ? ["B", "A", "Y", "X"] : side == 0 ? [l, d, u, r] : ["A", "X", "B", "Y"]) + ["SL", "SR", "", ""]   // 第 1 字节只用到 6 位
        let simple2 = ["−", "+", "LS", "RS", "Home", "Capture", side == 0 ? "L" : "R", side == 0 ? "ZL" : "ZR"]
        // 全报告的摇杆转成横握：左只 (x, y) → (−y, x)，右只 (x, y) → (y, −x)
        let stick = (!sideways ? [u, d, l, r] : side == 0 ? [l, r, d, u] : [r, l, u, d]) + [u, d, l, r]
        for bit in 0..<48 where pressed & (1 << UInt64(bit)) != 0 {
            let name: String? = bit < 24 ? full[bit] : bit < 32 ? simple1[bit - 24] : bit < 40 ? simple2[bit - 32] : stick[bit - 40]
            if let name, !name.isEmpty { return name }
        }
        return nil
    }

    /// 设备 id（纯函数，单测）：序列号优先，没有用 LocationID（loc-十六进制）——宿主 s2a_joycon_device_id 同一套，两边认同一只
    static func deviceID(serial: String?, location: UInt32?) -> String? {
        if let serial, !serial.isEmpty { return serial }
        if let location { return "loc-" + String(location, radix: 16) }
        return nil
    }
    private static func deviceID(_ device: IOHIDDevice) -> String? {
        let serial = IOHIDDeviceGetProperty(device, kIOHIDSerialNumberKey as CFString) as? String
        let location = (IOHIDDeviceGetProperty(device, kIOHIDLocationIDKey as CFString) as? NSNumber)?.uint32Value
        return deviceID(serial: serial, location: location)
    }
    private static func productID(_ device: IOHIDDevice) -> Int {
        (IOHIDDeviceGetProperty(device, kIOHIDProductIDKey as CFString) as? NSNumber)?.intValue ?? 0
    }
    /// 0 左只、1 右只、-1 不算一代 Joy-Con：报 0x2009 的按设备信息认出的机身算（同宿主 joycon_imu.m s2a_hidg_devinfo_pid）
    private func side(_ device: IOHIDDevice) -> Int {
        let pid = Self.productID(device)
        if pid == 0x2006 { return 0 }
        if pid == 0x2007 { return 1 }
        if pid == 0x2009, let id = Self.deviceID(device), let b = body[id], b < 2 { return b }
        return -1
    }
    /// 子命令应答 0x21 里的设备信息（纯函数，单测；同宿主 hid_generic.h s2a_hidg_devinfo_side）：第 13 字节应答最高位 1、第 14 字节 = 0x02 →
    ///   第 17 字节机身类型 1 左 / 2 右 / 3 Pro → 0 / 1 / 2；不是这条应答回 nil
    static func bodySide(report: [UInt8]) -> Int? {
        guard report.count >= 18, report[0] == 0x21, report[13] & 0x80 != 0, report[14] == 0x02 else { return nil }
        return report[17] == 1 ? 0 : report[17] == 2 ? 1 : 2
    }

    /// 一直看哪几只连着（启动器开着就开）；连上 / 断开就报一次现在的全部
    func observe(_ handler: @escaping ([PlayerAssignment.Gen1Device]) -> Void) {
        onDevices = handler
        ensureManager()
        publish()
    }
    /// 分配中认手势：(设备 id, 0 左只 / 1 右只, 手势)；nil 停
    func watchGestures(_ handler: ((String, Int, Int) -> Void)?) {
        onGesture = handler; held = [:]
        updateReading()
    }
    /// 认手柄：有新按下的键就报（设备 id、竖着拿的键名、横握的键名）；nil 停。打开那一刻已按着的键不算（第一笔只记下来）
    func watchPresses(_ handler: ((String, String?, String?) -> Void)?) {
        onPress = handler; heldButtons = [:]
        updateReading()
    }
    /// 每只该亮的玩家灯（设备 id → 灯型）；连着的马上写，之后连上的接上时写
    func setLights(_ masks: [String: Int]) {
        lights = masks
        for device in present { writeLights(device) }
    }
    /// 读到的出厂颜色（设备 id → 颜色）；读不到的不在里面（照缺省颜色画）
    func observeColors(_ handler: @escaping ([String: ControllerTint]) -> Void) {
        onColors = handler
        ensureManager()
        handler(colors)
    }

    /// 子命令输出报告 0x01（同宿主 joycon_imu.m prepare_sub_locked：序号 + 中性震动 + 子命令 + 参数）
    private func subcommand(_ device: IOHIDDevice, _ command: UInt8, _ args: [UInt8]) {
        var report = [UInt8](repeating: 0, count: 0x40)
        report[0] = 0x01; report[1] = packet & 0x0f; packet &+= 1
        report.replaceSubrange(2..<10, with: [0x00, 0x01, 0x40, 0x40, 0x00, 0x01, 0x40, 0x40])
        report[10] = command
        report.replaceSubrange(11..<11 + args.count, with: args)
        let r = IOHIDDeviceSetReport(device, kIOHIDReportTypeOutput, 0x01, report, report.count)
        if r != kIOReturnSuccess { NSLog("[手柄] 一代 Joy-Con 子命令 %02x 没写出去（%x），照常继续", command, r) }
    }
    private func writeLights(_ device: IOHIDDevice) {
        guard let id = Self.deviceID(device), let mask = lights[id], sentLights[id] != mask else { return }
        sentLights[id] = mask
        subcommand(device, 0x30, [UInt8(mask & 0x0f)])
    }
    private func askInfo(_ device: IOHIDDevice) {
        guard let id = Self.deviceID(device), body[id] == nil else { return }
        let tries = infoWait[id, default: 0]
        guard tries < 3 else { infoWait[id] = nil; updateReading(); return }   // 三次都没应答：照 Pro，不算一代
        infoWait[id] = tries + 1
        updateReading()
        subcommand(device, 0x02, [])
        DispatchQueue.main.asyncAfter(deadline: .now() + 1) { [weak self] in
            guard let self, self.infoWait[id] != nil, self.present.contains(where: { $0 === device }) else { return }
            self.askInfo(device)
        }
    }
    private func askColor(_ device: IOHIDDevice) {
        guard let id = Self.deviceID(device), colors[id] == nil else { return }
        let tries = colorWait[id, default: 0]
        guard tries < 3 else { colorWait[id] = nil; updateReading(); return }   // 三次都没应答（第三方手柄多半不支持）：照缺省颜色
        colorWait[id] = tries + 1
        updateReading()
        subcommand(device, 0x10, [0x50, 0x60, 0x00, 0x00, 0x06])
        DispatchQueue.main.asyncAfter(deadline: .now() + 1) { [weak self] in
            guard let self, self.colorWait[id] != nil, self.present.contains(where: { $0 === device }) else { return }
            self.askColor(device)
        }
    }
    /// 子命令应答 0x21 里的 SPI 读（纯函数，单测）：第 14 字节 = 0x10、地址 0x6050、长度 ≥ 6 → 机身 / 按键颜色；
    ///   全 0 / 全 FF（没写过颜色的第三方手柄）不算
    static func color(report: [UInt8]) -> ControllerTint? {
        guard report.count >= 26, report[0] == 0x21, report[14] == 0x10, report[15] == 0x50, report[16] == 0x60, report[19] >= 6 else { return nil }
        let rgb = Array(report[20..<26])
        if rgb.allSatisfy({ $0 == 0 }) || rgb.allSatisfy({ $0 == 0xff }) { return nil }
        return ControllerTint(body: UInt32(rgb[0]) << 16 | UInt32(rgb[1]) << 8 | UInt32(rgb[2]),
                              buttons: UInt32(rgb[3]) << 16 | UInt32(rgb[4]) << 8 | UInt32(rgb[5]))
    }

    /// 手势或按键有人要看、或还在等颜色应答，就读输入报告；都不要就停
    private func updateReading() {
        ensureManager()
        let wanted = onGesture != nil || onPress != nil || !colorWait.isEmpty || !infoWait.isEmpty
        guard let m = manager, wanted != reading else { return }
        reading = wanted
        if reading {
            IOHIDManagerRegisterInputReportCallback(m, { context, _, sender, _, _, report, length in
                guard let context, let sender else { return }
                let watcher = Unmanaged<Gen1HIDWatcher>.fromOpaque(context).takeUnretainedValue()
                let device = Unmanaged<IOHIDDevice>.fromOpaque(sender).takeUnretainedValue()
                watcher.handle(device: device, report: Array(UnsafeBufferPointer(start: report, count: length)))
            }, Unmanaged.passUnretained(self).toOpaque())
        } else {
            IOHIDManagerRegisterInputReportCallback(m, nil, nil)
        }
    }

    private func ensureManager() {
        guard manager == nil else { return }
        let m = IOHIDManagerCreate(kCFAllocatorDefault, IOOptionBits(kIOHIDOptionsTypeNone))
        let match = [0x2006, 0x2007, 0x2009].map { [kIOHIDVendorIDKey: 0x057e, kIOHIDProductIDKey: $0] as [String: Any] }
        IOHIDManagerSetDeviceMatchingMultiple(m, match as CFArray)
        let me = Unmanaged.passUnretained(self).toOpaque()
        IOHIDManagerRegisterDeviceMatchingCallback(m, { context, _, _, device in
            guard let context else { return }
            let watcher = Unmanaged<Gen1HIDWatcher>.fromOpaque(context).takeUnretainedValue()
            if !watcher.present.contains(where: { $0 === device }) {
                watcher.present.append(device); watcher.publish()
                // 刚连上：稍等系统那边接好再写玩家灯、读颜色（连上那一刻连写容易丢）
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.8) { [weak watcher] in
                    guard let watcher, watcher.present.contains(where: { $0 === device }) else { return }
                    if Gen1HIDWatcher.productID(device) == 0x2009 { watcher.askInfo(device); return }   // 先认机身，认出是半只再点灯、读颜色
                    watcher.writeLights(device); watcher.askColor(device)
                }
            }
        }, me)
        IOHIDManagerRegisterDeviceRemovalCallback(m, { context, _, _, device in
            guard let context else { return }
            let watcher = Unmanaged<Gen1HIDWatcher>.fromOpaque(context).takeUnretainedValue()
            watcher.present.removeAll { $0 === device }
            if let id = Gen1HIDWatcher.deviceID(device) { watcher.sentLights[id] = nil; watcher.colorWait[id] = nil; watcher.infoWait[id] = nil }   // 再连上时重写灯；颜色留着
            watcher.publish(); watcher.updateReading()
        }, me)
        IOHIDManagerScheduleWithRunLoop(m, CFRunLoopGetMain(), CFRunLoopMode.defaultMode.rawValue)
        IOHIDManagerOpen(m, IOOptionBits(kIOHIDOptionsTypeNone))
        manager = m
    }
    private func publish() {
        onDevices?(present.compactMap { d in
            let side = self.side(d)
            guard side >= 0, let id = Self.deviceID(d) else { return nil }
            return PlayerAssignment.Gen1Device(id: id, side: side)
        })
    }
    private func handle(device: IOHIDDevice, report: [UInt8]) {
        if report.first == 0x21, let id = Self.deviceID(device), infoWait[id] != nil, let b = Self.bodySide(report: report) {
            body[id] = b; infoWait[id] = nil; updateReading()
            if b < 2 { NSLog("[手柄] %@ 报 Pro 产品号 0x2009，设备信息说是 Joy-Con (%@)：按一代 Joy-Con 认（#2697）", id, b == 0 ? "L" : "R"); publish(); writeLights(device); askColor(device) }
            return
        }
        let side = self.side(device)
        guard side >= 0, let id = Self.deviceID(device) else { return }
        if colorWait[id] != nil, report.first == 0x21 {
            if let tint = Self.color(report: report) { colors[id] = tint; onColors?(colors) }
            if report.count > 14, report[14] == 0x10 { colorWait[id] = nil; colorAnswered.insert(id); updateReading() }   // 应答到了（没颜色也算），不再问
        }
        // 连上那三次都没等到应答（12-21 实机：S2Arm 开着时手柄早已连上，三次都落空，之后一直是缺省色；手柄本身照常应答）：
        //   面板开着读报告时隔 5 秒再问，问到为止；应答过的不再问
        if colors[id] == nil, colorWait[id] == nil, !colorAnswered.contains(id), Date() >= colorRetryAt[id, default: .distantPast] {
            colorRetryAt[id] = Date().addingTimeInterval(5)
            askColor(device)
        }
        let g = Self.gesture(pid: side == 0 ? 0x2006 : 0x2007, report: report)
        if g != held[id] { held[id] = g; if g != 0 { onGesture?(id, side, g) } }
        if let onPress {
            let now = Self.buttons(report: report)
            if let before = heldButtons[id], now & ~before != 0 {
                onPress(id, Self.keyName(now & ~before, side: side), Self.keyName(now & ~before, side: side, sideways: true))
            }
            heldButtons[id] = now
        }
    }
    deinit {
        guard let m = manager else { return }
        IOHIDManagerRegisterInputReportCallback(m, nil, nil)
        IOHIDManagerUnscheduleFromRunLoop(m, CFRunLoopGetMain(), CFRunLoopMode.defaultMode.rawValue)
        IOHIDManagerClose(m, IOOptionBits(kIOHIDOptionsTypeNone))
    }
}
