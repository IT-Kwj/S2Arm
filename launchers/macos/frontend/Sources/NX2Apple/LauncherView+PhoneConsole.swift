// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
import AppKit
import SwiftUI
import NXCore
import NXModel
import NXLauncher
import S2ArmAppleAdapter

/// 0.6.0 iPhone 总控台的界面（通用壳开关后面；《0.6.0 极简流程》界面一节）：游戏库首位固定「S2Arm」卡 + 选中它时下方整页。
///   开关关着（model.phoneOverview == nil）这里什么都不出，首页就是 0.5.x 的样子。
///   本段接了 ① 手机与 App、② 游戏同步、⑥ 帮助；③ 自签和证书、④ 空间、⑤ 存档与快照等对应作业进 main 后接。
extension LauncherView {
    private func sx(_ key: String) -> String { BackendText.launcherText(key, language: loc.lang.sharedCode) }
    private func sx(_ key: String, _ args: CustomStringConvertible...) -> String {
        args.enumerated().reduce(sx(key)) { $0.replacingOccurrences(of: "{\($1.offset)}", with: $1.element.description) }
    }

    var consoleEnabled: Bool { model.consoleShown }

    /// 首位卡状态行（随手机实时变；流程稿表格取第一条成立的）
    func consoleStatusText(_ s: S2ArmLauncherModel.ConsoleStatus) -> String {
        switch s {
        case .introduce:   // 没有 iPhone、只有安卓手机：写连着的那台安卓手机
            if model.consoleAndroidOnly, let a = model.consoleAndroidPhone { return sx("console.status.android", S2ArmLauncherModel.androidPhoneName(a)) }
            return sx("console.status.introduce")
        case .updating(let done, let total): return sx("console.status.updating", done + 1 > total ? total : done + 1, total)
        case .notConnected(let seen):   // 写这台的类型（#1962：iPad 不写 iPhone），读不到写「iPhone / iPad」
            let kind = BackendText.deviceKind(model.consolePhone?.kind)
            return seen.map { sx("console.status.notConnected", $0.formatted(.relative(presentation: .named)), kind) } ?? sx("console.status.notConnectedNever", kind)
        case .chooseApp: return sx("console.status.chooseApp")
        case .externalApp: return sx("console.status.externalApp")
        case .sameAccountApp: return sx("console.status.sameAccountApp")
        case .notInstalled: return sx("console.status.notInstalled")
        case .appOutdated: return sx("console.status.appOutdated")
        case .expired: return sx("console.status.expired")
        case .expiring(let d): return sx("console.status.expiring", d)
        case .suggested(let n): return sx("console.status.suggested", n)
        case .ok(let d): return d.map { sx("console.status.ok", $0) } ?? sx("console.status.okNoDays")
        }
    }

    /// 游戏库首位「S2Arm」卡：S2Arm 图标叠手机轮廓，下面两行（手机名 / 状态）
    func consoleCard(side: CGFloat) -> some View {
        let selected = model.consoleSelected
        let focused = navigation.visible && navigation.focusedID == "card." + S2ArmLauncherModel.consoleID
        let artworkSide = selected ? side * 1.36 : side
        let status = model.consoleStatus()
        return Button {
            // 鼠标点进总控台也现查一次连着的手机（同键盘 / 手柄把焦点移过来，LauncherView+Home 焦点变化那条；同 Windows library.select）：
            //   原先只改选中，随后的焦点变化因已选中不再查，鼠标玩家的总控台永远按设备记录显示，装着多个 S2Arm 时也出不来选择
            let was = model.selectedID
            model.selectedID = S2ArmLauncherModel.consoleID
            if was != S2ArmLauncherModel.consoleID { model.refreshPhoneOverview(probe: true) }
            navigation.focus("card." + S2ArmLauncherModel.consoleID)
        } label: {
            HomeCardSurface(selected: selected, focused: focused) {
                ZStack {
                    RoundedRectangle(cornerRadius: LauncherTheme.Radius.card).fill(LauncherPalette.glassArt)
                    // 图标在上、字在下（#1967：原先「S2Arm」叠在轮廓正中，比手机屏宽，两边压在边框上看不清）；只挪位置不改视图结构（套 VStack 离屏渲染崩在 HomeCardSurface）
                    // 手机图标固定在卡片上，选中前后不换、不飞：切游戏时眼睛不被它带走
                    Image(systemName: S2ArmLauncherModel.deviceSymbol(model.consolePhone?.kind)).font(.system(size: LauncherTheme.IconSize.large, weight: .light))
                        .foregroundStyle(LauncherTheme.Colors.text).offset(y: -artworkSide * 0.08)
                    Text("S2Arm").font(LauncherTheme.TypeStyle.glyph(artworkSide * 0.1)).lineLimit(1).fixedSize().foregroundStyle(.white).offset(y: artworkSide * 0.25)
                    if case .updating(let done, let total) = status {   // 更新所选 / 装 App 时：字下面一条直的进度条，图标和字不挪
                        LauncherProgressBar(value: Double(done) / Double(max(total, 1))).frame(width: artworkSide * LauncherTheme.Metrics.cardProgress).offset(y: artworkSide * 0.37)
                    }
                }
                .frame(width: artworkSide, height: artworkSide)
                .animation(reduceMotion ? nil : .spring(response: 0.30, dampingFraction: 0.84), value: selected)
            }
        }.controllerButtonStyle(.plain)
            .help((model.consolePhone?.name ?? "S2Arm") + " · " + consoleStatusText(status))
            .accessibilityLabel("S2Arm").accessibilityValue((model.consolePhone?.name ?? "") + " · " + consoleStatusText(status))
            .accessibilityAddTraits(selected ? .isSelected : []).controllerID("card." + S2ArmLauncherModel.consoleID)
    }

    /// 选中首位卡时下方整页
    @ViewBuilder func consolePanel(size: CGSize) -> some View {
        let status = model.consoleStatus()
        if status == .introduce {
            if model.consoleAndroidOnly { consoleAndroidPanel } else { consoleIntro }
        } else if let phone = model.consolePhone {
            ScrollView {
                VStack(alignment: .leading, spacing: LauncherTheme.Space.page) {
                    consoleHeader(phone, status: status)
                    consolePhoneSection(phone, status: status)
                    if !phone.apps.isEmpty { consoleAppsSection(phone) }
                    consoleSyncSection(phone, status: status)
                    if model.androidEnabled { consoleAndroidSection(games: false) }
                    consoleHelpSection
                }.frame(maxWidth: LauncherTheme.Metrics.pageWidth, alignment: .leading).padding(.top, LauncherTheme.Space.medium).padding(.bottom, LauncherTheme.Space.page).launcherScrollContent()
            }
            .launcherScrollFade().padding(.top, -LauncherTheme.Space.medium)   // 静止时标题位置不变
            .launcherScrollGutter()
            .transition(reduceMotion ? .opacity : .opacity.combined(with: .move(edge: .bottom)))
            .accessibilityIdentifier("console.panel")
        }
    }

    /// 只有安卓手机（没有 iPhone）：页顶这台安卓手机，安卓一区自带游戏勾选（上面没有 iPhone 的游戏同步可勾），iPhone 介绍放下面一区
    private var consoleAndroidPanel: some View {
        ScrollView {
            VStack(alignment: .leading, spacing: 24) {
                HStack(alignment: .center, spacing: 12) {
                    Image(systemName: "iphone").font(.system(size: LauncherTheme.Metrics.largeIcon, weight: .light)).foregroundStyle(.white)
                    VStack(alignment: .leading, spacing: 4) {
                        Text(model.consoleAndroidPhone.map(S2ArmLauncherModel.androidPhoneName) ?? "").font(LauncherTheme.TypeStyle.title)
                        Text(sx("console.section.android")).font(LauncherTheme.TypeStyle.detail).foregroundStyle(LauncherTheme.Colors.secondary)
                    }
                }
                consoleAndroidSection(games: true)
                consoleSection(sx("console.status.introduce")) {
                    Text(sx("console.intro.body")).font(LauncherTheme.TypeStyle.detail).foregroundStyle(LauncherTheme.Colors.secondary).fixedSize(horizontal: false, vertical: true)
                    Button { model.consoleIntroStart(language: loc.lang.sharedCode) } label: { Label(sx("console.intro.start"), systemImage: "iphone") }
                        .controllerButtonStyle(LauncherSecondaryButtonStyle()).controllerID("console.intro.start")
                }
                consoleHelpSection
            }.frame(maxWidth: LauncherTheme.Metrics.pageWidth, alignment: .leading).padding(.top, LauncherTheme.Space.medium).padding(.bottom, LauncherTheme.Space.page).launcherScrollContent()
        }
        .launcherScrollFade().padding(.top, -LauncherTheme.Space.medium)   // 静止时标题位置不变
        .launcherScrollGutter()
        .transition(reduceMotion ? .opacity : .opacity.combined(with: .move(edge: .bottom)))
        .accessibilityIdentifier("console.android.panel")
    }

    /// 只在 Mac 上玩的人：三句介绍 +「连上 iPhone 开始」，不出空表、不出灰按钮墙
    private var consoleIntro: some View {
        VStack(alignment: .leading, spacing: LauncherTheme.Space.section) {
            VStack(alignment: .leading, spacing: LauncherTheme.Space.small) {
                Text(sx("console.status.introduce")).font(LauncherTheme.TypeStyle.page)
                Text(LauncherCopy.note(sx("console.intro.body"))).font(LauncherTheme.TypeStyle.lead).foregroundStyle(LauncherTheme.Colors.secondary).fixedSize(horizontal: false, vertical: true).frame(maxWidth: 620, alignment: .leading)
            }
            Button { model.consoleIntroStart(language: loc.lang.sharedCode) } label: { Label(sx("console.intro.start"), systemImage: "iphone") }
                .controllerButtonStyle(ConsolePlayButtonStyle()).controllerID("console.intro.start")
        }.padding(.top, LauncherTheme.Space.section).frame(maxWidth: .infinity, maxHeight: .infinity, alignment: .topLeading)   // 没有背景图，紧跟在卡片下面，不压到窗口底
            .accessibilityIdentifier("console.intro")
    }

    /// 页顶：手机切换 + 手机轮廓 + 全部最新（动画 5）
    private func consoleHeader(_ phone: PhoneOverview.Phone, status: S2ArmLauncherModel.ConsoleStatus) -> some View {
        let phones = model.phoneOverview?.phones ?? []
        let allLatest = phone.installed && phone.shellCurrent && !phone.games.isEmpty && phone.games.allSatisfy { $0.state == .latest }
        return HStack(alignment: .center, spacing: 12) {
            Image(systemName: S2ArmLauncherModel.deviceSymbol(phone.kind)).font(.system(size: LauncherTheme.Metrics.largeIcon, weight: .light)).foregroundStyle(.white)
            VStack(alignment: .leading, spacing: 4) {
                if phones.count > 1 {
                    Menu {
                        Picker("", selection: Binding(get: { phone.device }, set: {   // 换了一台：现查它装了哪些 S2Arm
                            model.consoleDevice = $0; model.consoleRechoose = false; model.consoleChooseError = nil; model.seedConsoleSelection(); model.refreshPhoneOverview(probe: true) })) {
                            ForEach(phones, id: \.device) { Text($0.name.isEmpty ? $0.device : $0.name).tag($0.device) }
                        }.labelsHidden().pickerStyle(.inline)
                    } label: {   // 和只有一台时同一个标题字级，旁边一个切换箭头
                        HStack(spacing: LauncherTheme.Space.small) {
                            Text(phone.name.isEmpty ? phone.device : phone.name).font(LauncherTheme.TypeStyle.title).lineLimit(1)
                            Image(systemName: "chevron.up.chevron.down").font(.system(size: LauncherTheme.IconSize.button, weight: .semibold)).foregroundStyle(LauncherTheme.Colors.secondary)
                        }.contentShape(Rectangle())
                    }.menuStyle(.button).buttonStyle(.plain).menuIndicator(.hidden).fixedSize().accessibilityIdentifier("console.phonePicker")
                } else {
                    Text(phone.name.isEmpty ? phone.device : phone.name).font(LauncherTheme.TypeStyle.title)
                }
                HStack(spacing: 0) {
                    Text(consoleStatusText(status)).foregroundStyle(LauncherTheme.Colors.secondary)
                    if allLatest {
                        Text(" · ").foregroundStyle(LauncherTheme.Colors.secondary)
                        Text(sx("console.allLatest")).foregroundStyle(LauncherPalette.ready)
                    }
                }.font(LauncherTheme.TypeStyle.detail)
            }
        }
    }

    private func consoleSection<Content: View>(_ title: String, note: String? = nil, @ViewBuilder _ content: () -> Content) -> some View {
        consoleSection(title, note: note, actions: { EmptyView() }, content)
    }

    private func consoleSection<Actions: View, Content: View>(_ title: String, note: String? = nil, @ViewBuilder actions: () -> Actions,
                                                              @ViewBuilder _ content: () -> Content) -> some View {
        LauncherSection(title, note: note ?? "", actions: actions, content: content)
    }

    /// 列表里的一行：行与行之间一条细线。紧跟在标题那条线下面的第一行 `line: false`，不叠出两条线
    private func consoleRow<Content: View>(line: Bool = true, @ViewBuilder _ content: () -> Content) -> some View {
        VStack(spacing: 0) {
            if line { Rectangle().fill(LauncherTheme.Colors.divider).frame(height: 1) }
            HStack(spacing: 12) { content() }.padding(.top, line ? 12 : 0)
        }
    }

    /// 整页只有一颗主色按钮：App 要装 / 更新 / 快到期时是它，否则是推游戏那颗
    private func consoleAppFirst(_ phone: PhoneOverview.Phone, status: S2ArmLauncherModel.ConsoleStatus) -> Bool {
        let actions = model.consoleActions(phone)
        if actions.contains(.installShell) || actions.contains(.updateShell) { return true }
        switch status { case .expired, .expiring: return actions.contains(.renewShell); default: return false }
    }

    @ViewBuilder private func consoleButton<Label: View>(primary: Bool, id: String, action: @escaping () -> Void, @ViewBuilder label: () -> Label) -> some View {
        let button = Button(action: action, label: label).controllerID(id)
        if primary { button.controllerButtonStyle(LauncherPrimaryButtonStyle()) } else { button.controllerButtonStyle(LauncherSecondaryButtonStyle()) }
    }

    private var consoleOffline: Bool { if case .some(.none) = model.consolePhone?.online { return true }; return false }
    private func offlineReason(_ phone: PhoneOverview.Phone) -> some View {
        Text(sx("console.offline", phone.name.isEmpty ? BackendText.deviceKind(phone.kind) : phone.name, BackendText.deviceKind(phone.kind))).font(LauncherTheme.TypeStyle.caption).foregroundStyle(LauncherPalette.warning)
    }

    /// 按钮文案键（动作名 → 共享文案；动作集合与控制口 phoneConsole 同一个来源 model.consoleActions）
    private func consoleActionTitle(_ a: S2ArmLauncherModel.ConsoleAction) -> String {
        switch a {
        case .installShell: return sx("console.button.install")
        case .updateShell: return sx("console.button.update")
        case .renewShell: return sx("console.button.renew")
        case .exportShellIpa: return sx("console.button.exportShellIpa")
        case .handOverIdentity: return sx("console.button.identity")
        case .updateSelected: return sx("console.updateSelected", model.consoleSelection.count)
        case .pushS2arm: return sx("console.button.pushS2arm", model.consoleSelection.count)
        case .exportS2arm: return sx("console.button.exportS2arm", model.consoleSelection.count)
        case .chooseApp: return sx("console.choose.change")
        }
    }

    /// ① 手机与 App：App 状态 + 一个随状态变的按钮（启动器装的：安装 / 续签 / 更新 S2Arm；别的工具装的：导出 S2Arm.ipa）+ 签名方式
    private func consolePhoneSection(_ phone: PhoneOverview.Phone, status: S2ArmLauncherModel.ConsoleStatus) -> some View {
        let actions = model.consoleActions(phone)
        let app = actions.first { [.installShell, .updateShell, .renewShell, .exportShellIpa].contains($0) }
        // 签名方式只在装好后写；别的工具装的，下面有整段说明，这里不再重复
        let note = phone.installed && !phone.needsChoice && phone.installedBy != .external ? phone.signMode.map { sx("console.sign." + $0.rawValue) } : nil
        return consoleSection(sx("console.section.phone"), note: note, actions: {
            if let app {
                // 导出 S2Arm.ipa 不连手机，没连也能点
                consoleButton(primary: consoleAppFirst(phone, status: status), id: "console.app") {
                    model.runConsoleAction(app, device: phone.device, language: loc.lang.sharedCode)
                } label: { Label(consoleActionTitle(app), systemImage: app == .exportShellIpa ? "square.and.arrow.up" : "iphone.and.arrow.forward") }
                .disabled(consoleOffline && app != .exportShellIpa)
            }
        }) {
            if app != nil, app != .exportShellIpa, consoleOffline { offlineReason(phone) }
            if phone.needsChoice || (model.consoleRechoose && phone.candidates.count > 1) {
                consoleChooser(phone)
            } else if phone.candidates.count > 1 {   // 选过了、装着不止一个：写正在用哪个 + 「换一个」
                HStack(spacing: 8) {
                    Text(sx("console.choose.current", phone.bundleId)).font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary).lineLimit(1)
                    Button(sx("console.choose.change")) { model.consoleChooseError = nil; model.consoleRechoose = true }
                        .controllerButtonStyle(LauncherSecondaryButtonStyle()).controllerID("console.chooseApp.change")
                }
            }
            if phone.installedBy == .external {
                Text(LauncherCopy.note(sx(phone.sameAccount ? "console.sameAccount.note" : "console.external.note"))).font(LauncherTheme.TypeStyle.detail).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true).frame(maxWidth: 680, alignment: .leading)
            }
            if actions.contains(.handOverIdentity) { consoleIdentity(phone) }
        }.accessibilityIdentifier("console.section.phone")
    }

    /// 独立 App（一 App 一游戏，0.6.4）：每款一行——封面、游戏名、签名还剩几天 / 已到期、壳有新版时提示去「更新 iPhone 上的 S2Arm」（那一下逐个重签）
    private func consoleAppsSection(_ phone: PhoneOverview.Phone) -> some View {
        consoleSection(sx("console.section.apps")) {
            ForEach(phone.apps, id: \.gameId) { app in
                let game = model.games.first { $0.id.uppercased() == app.gameId }
                consoleRow(line: app.gameId != phone.apps.first?.gameId) {
                    GameArtwork(covers: covers, cover: game?.cover).frame(width: 36, height: 36).clipShape(RoundedRectangle(cornerRadius: LauncherTheme.Radius.small))
                        .overlay(RoundedRectangle(cornerRadius: LauncherTheme.Radius.small).strokeBorder(LauncherTheme.Colors.border))
                    VStack(alignment: .leading, spacing: 2) {
                        Text(game?.name ?? app.gameId).font(LauncherTheme.TypeStyle.detailStrong).lineLimit(1)
                        Text(app.bundleId).font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary).lineLimit(1)
                    }
                    Spacer(minLength: 12)
                    Text(consoleAppText(app)).font(LauncherTheme.TypeStyle.detail).foregroundStyle(app.shellCurrent && !consoleAppExpired(app) ? LauncherPalette.ready : LauncherPalette.warning)
                        .multilineTextAlignment(.trailing).lineLimit(2)
                    // 续签（0.6.4）= 这款再「推到 iPhone」一次：重签重装、资源只推变了的；打开这款的装机页看进度与结局（成功页 A / 失败页）
                    if let game {
                        Button(sx("console.app.renew")) { installFor = game.id; model.install(game, device: phone.device) }
                            .controllerButtonStyle(LauncherSecondaryButtonStyle()).controllerID("console.app.renew." + app.gameId)
                            .disabled(consoleOffline || model.phonePushing(game.id) || model.phoneQueued(game.id))
                            .accessibilityIdentifier("console.app.renew." + app.gameId)
                    }
                }
                .accessibilityElement(children: .combine).accessibilityIdentifier("console.app." + app.gameId)
            }
        }.accessibilityIdentifier("console.section.apps")
    }

    private func consoleAppExpired(_ app: PhoneOverview.App) -> Bool { app.expiresAtEstimate.map { $0 <= Date() } ?? false }
    private func consoleAppText(_ app: PhoneOverview.App) -> String {
        if consoleAppExpired(app) { return sx("console.status.expired") }
        if !app.shellCurrent { return sx("console.app.outdated") }
        guard let end = app.expiresAtEstimate else { return sx("console.status.okNoDays") }
        let days = Int((end.timeIntervalSinceNow / 86400).rounded(.up))
        return days <= 2 ? sx("console.status.expiring", days) : sx("console.status.ok", days)
    }

    /// 「选用哪个 S2Arm」：同一台手机上装着不止一个时，按作业给的顺序（包名排序）列出每一个，每个一颗按钮；只写事实（谁装的、证书导没导、团队号），不推荐。
    ///   点了跑作业 phoneChooseApp，记住后刷新总览；选过的再点「换一个」也到这里
    @ViewBuilder private func consoleChooser(_ phone: PhoneOverview.Phone) -> some View {
        VStack(alignment: .leading, spacing: 8) {
            Text(LauncherCopy.note(sx("console.choose.title", BackendText.deviceKind(phone.kind)))).font(LauncherTheme.TypeStyle.body).fixedSize(horizontal: false, vertical: true)
            ForEach(phone.candidates, id: \.bundleId) { c in
                let label = S2ArmLauncherModel.candidateLabelKeys(c).map { sx($0) }.joined(separator: " · ")
                Button { model.runConsoleAction(.chooseApp, device: phone.device, bundleId: c.bundleId, language: loc.lang.sharedCode) } label: {
                    HStack(spacing: 12) {
                        VStack(alignment: .leading, spacing: 4) {
                            Text(label).font(LauncherTheme.TypeStyle.detailStrong).fixedSize(horizontal: false, vertical: true)
                            Text((c.displayName ?? c.bundleId) + (c.team.isEmpty ? "" : " · " + sx("console.choose.team", c.team))).font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary)
                        }
                        Spacer(minLength: 0)
                        Group {   // 左边不放方块图标：看起来像没勾的勾选框
                            if model.consoleChoosing == c.bundleId { LauncherSpinner() }
                            else { Image(systemName: "chevron.right").font(.system(size: LauncherTheme.IconSize.small, weight: .semibold)).foregroundStyle(LauncherTheme.Colors.tertiary) }
                        }.frame(width: 20)
                    }
                    .multilineTextAlignment(.leading).padding(.vertical, 12).contentShape(Rectangle())
                    .overlay(alignment: .top) { Rectangle().fill(LauncherTheme.Colors.divider).frame(height: 1) }
                }
                .controllerButtonStyle(.plain).controllerRingRadius(LauncherTheme.Metrics.cardRadius).controllerID("console.chooseApp." + c.bundleId)
                .disabled(consoleOffline || model.consoleChoosing != nil || model.phoneBusy)
                .accessibilityIdentifier("console.chooseApp." + c.bundleId)
            }
            if consoleOffline { offlineReason(phone) }
            if let why = model.consoleChooseError {
                Text(BackendText.translate(why, language: loc.lang.sharedCode)).font(LauncherTheme.TypeStyle.caption).foregroundStyle(LauncherPalette.warning).fixedSize(horizontal: false, vertical: true)
            }
            if !phone.needsChoice {
                Button(sx("console.choose.cancel")) { model.consoleRechoose = false; model.consoleChooseError = nil }
                    .controllerButtonStyle(LauncherSecondaryButtonStyle()).controllerID("console.chooseApp.cancel")
            }
        }.padding(.top, 4).accessibilityIdentifier("console.chooseApp")
    }

    /// 「把签名身份交给手机」（次要按钮）：AltStore / SideStore / 证书 App 装的 S2Arm 交一次签名身份，以后放进「放这里导入」就能玩。
    ///   进行中一行状态；成功一句完成提示（交好了 / 已经有了）；失败用手机作业的失败页（原因 + 下一步 + 复制错误摘要）
    @ViewBuilder private func consoleIdentity(_ phone: PhoneOverview.Phone) -> some View {
        let running = model.phoneBusy && model.phoneSession?.kind == .phoneIdentity
        VStack(alignment: .leading, spacing: 6) {
            consoleRow(line: phone.candidates.count > 1) {
                Text(LauncherCopy.note(sx("console.identity.note"))).font(LauncherTheme.TypeStyle.detail).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                Spacer(minLength: 12)
                Button { model.phoneIdentity(device: phone.device) } label: { Label(sx("console.button.identity"), systemImage: "person.badge.key") }
                    .controllerButtonStyle(LauncherSecondaryButtonStyle()).controllerID("console.identity").disabled(consoleOffline || running)
                    .layoutPriority(1)
            }
            if running {
                HStack(spacing: 8) {
                    LauncherSpinner()
                    Text(sx("phone.status.running.phoneIdentity")).font(LauncherTheme.TypeStyle.detail).foregroundStyle(LauncherTheme.Colors.secondary)
                }
            } else if let last = model.lastPhoneSession, last.kind == .phoneIdentity {
                if last.phase == .finished(.completed), let delivered = model.identityDelivered {
                    Text(sx(delivered ? "console.identity.done" : "console.identity.already")).font(LauncherTheme.TypeStyle.detail).foregroundStyle(LauncherPalette.ready)
                        .fixedSize(horizontal: false, vertical: true).accessibilityIdentifier("console.identity.result")
                } else if last.phase != .finished(.completed) {
                    PhoneJobPanel(model: model, session: last, showsOperation: false).padding(.top, 6)
                }
            }
        }.accessibilityIdentifier("console.identity")
    }

    /// ② 游戏同步：每款一行写这台手机上的状态，可勾选；「更新所选」一款款推，有总进度、能停
    private func consoleSyncSection(_ phone: PhoneOverview.Phone, status: S2ArmLauncherModel.ConsoleStatus) -> some View {
        let actions = model.consoleActions(phone).filter { [.updateSelected, .pushS2arm, .exportS2arm].contains($0) }
        return consoleSection(sx("console.section.sync"), actions: {
            if model.consoleUpdating {
                Button(sx("console.stop")) { model.stopUpdateSelected() }.controllerButtonStyle(LauncherSecondaryButtonStyle()).accessibilityIdentifier("console.stop")
            } else {
                // 启动器装的：更新所选；别的工具装的：推所选到 iPhone + 导出所选 .s2arm（导出不连手机，没连也能点）
                LauncherFlowRow(spacing: 12, rowSpacing: 8) {
                    ForEach(actions, id: \.self) { a in
                        let push = a != .exportS2arm
                        consoleButton(primary: push && !consoleAppFirst(phone, status: status), id: "console." + a.rawValue) {
                            model.runConsoleAction(a, device: phone.device, language: loc.lang.sharedCode)
                        } label: { Label(consoleActionTitle(a), systemImage: push ? "arrow.down.to.line" : "square.and.arrow.up") }
                        .disabled(model.consoleSelection.isEmpty || (push && consoleOffline))
                    }
                }
            }
        }) {
            if model.consoleUpdating {
                let p = model.consoleProgress, total = max(p.total, 1)
                let current = model.consolePushing.flatMap { id in model.games.first { $0.id.uppercased() == id }?.name }
                VStack(alignment: .leading, spacing: LauncherTheme.Space.small) {
                    Text(sx("console.progress", min(p.done + 1, total), total) + (current.map { " · " + $0 } ?? ""))   // 字在上：条不和标题下的细线贴成两条
                        .font(LauncherTheme.TypeStyle.caption).foregroundStyle(LauncherTheme.Colors.secondary)
                    LauncherProgressBar(value: Double(p.done) / Double(total))
                }
            } else if consoleOffline { offlineReason(phone) }
            ForEach(consoleOrdered) { game in
                let g = model.consoleGame(game)
                let id = game.id.uppercased()
                let pushing = model.consoleUpdating && model.consolePushing == id
                consoleRow(line: model.consoleUpdating || consoleOffline || game.id != consoleOrdered.first?.id) {
                    if !actions.isEmpty || model.consoleUpdating {   // 还没有能对所选做的事（没装 / 没选好 App）：不出勾选框
                        Toggle("", isOn: Binding(get: { model.consoleSelection.contains(id) },
                                                 set: { if $0 { model.consoleSelection.insert(id) } else { model.consoleSelection.remove(id) } }))
                            .toggleStyle(PadToggleStyle(.checkbox)).labelsHidden().disabled(model.consoleUpdating)
                    }
                    GameArtwork(covers: covers, cover: game.cover).frame(width: 36, height: 36).clipShape(RoundedRectangle(cornerRadius: LauncherTheme.Radius.small))
                        .overlay(RoundedRectangle(cornerRadius: LauncherTheme.Radius.small).strokeBorder(LauncherTheme.Colors.border))
                    VStack(alignment: .leading, spacing: LauncherTheme.Space.xSmall) {   // 正在推的这款：名字下面一条进度条；比封面矮，行高不变
                        Text(game.name).font(LauncherTheme.TypeStyle.section).lineLimit(1)
                        if pushing { LauncherProgressBar(value: nil).frame(width: 120) }
                    }.layoutPriority(1)
                    Spacer(minLength: 12)
                    if phone.apps.contains(where: { $0.gameId == id }) && g.state == .notPushed {   // 装成了独立 App（见上一节），不说「还没推」
                        Text(sx("console.game.standalone")).font(LauncherTheme.TypeStyle.caption).foregroundStyle(LauncherTheme.Colors.secondary).multilineTextAlignment(.trailing).lineLimit(2)
                    } else {
                        Text(LauncherCopy.note(consoleGameText(g))).font(g.isLegacy ? LauncherTheme.TypeStyle.detailStrong : LauncherTheme.TypeStyle.detail).foregroundStyle(consoleGameColor(g)).multilineTextAlignment(.trailing).lineLimit(2)
                    }
                }
                .accessibilityElement(children: .combine).accessibilityIdentifier("console.game." + id)
            }
        }.accessibilityIdentifier("console.section.sync")
    }

    /// 0.5 → 0.6 升级后的老款（资源在、程序包不在）排最上面、醒目标出，直到更新完（更新完状态变了就回到游戏库顺序）
    private var consoleOrdered: [GameSummary] {
        let legacy = model.games.filter { model.consoleGame($0).isLegacy }
        return legacy + model.games.filter { !model.consoleGame($0).isLegacy }
    }

    private func consoleGameText(_ g: PhoneOverview.Game) -> String {
        if g.isLegacy { return sx("console.legacy.badge") }
        switch g.state {
        case .latest: return sx("console.game.latest")
        case .suggested: return sx("update.hint.badge") + " · " + g.reasons.compactMap(S2ArmLauncherModel.updateReasonKey).map(sx).joined(separator: " ")
        case .notPushed:
            if g.reasons.contains("removed") { return sx("console.game.removed") }
            return sx(g.dataOnComputer == false ? "console.game.notPushedNoData" : "console.game.notPushed")
        case .needsData: return sx(g.dataOnComputer == false ? "console.game.needsDataOriginal" : "console.game.needsData")
        case .present: return sx("console.game.present")
        case .unknown: return sx("console.game.unknown")
        case .pending: return sx("console.game.pending")
        }
    }
    private func consoleGameColor(_ g: PhoneOverview.Game) -> Color {
        if g.isLegacy { return LauncherPalette.warning }
        switch g.state {
        case .latest, .present: return LauncherPalette.ready
        case .suggested, .pending: return LauncherPalette.warning
        case .notPushed, .unknown: return LauncherTheme.Colors.secondary
        case .needsData: return LauncherPalette.warning
        }
    }

    /// 安卓（Beta）手机：勾的游戏逐款出安卓包、出好推到选的这台（exportAndroidOnly，一款一单排队；没变的只推不重出），和 iPhone 互不影响。
    ///   games：只有安卓手机时这一区自带游戏勾选（上面没有 iPhone 的游戏同步）。这台手机上装了哪些游戏：作业层回了（androidDevices 带 games: true，
    ///   每台 games）就列名字、出包版本、和游戏库一不一致；没回（旧作业层）写一句「暂时看不到」
    private func consoleAndroidSection(games: Bool) -> some View {
        let phone = model.consoleAndroidPhone
        let installed = S2ArmLauncherModel.androidInstalled(phone)
        let ids = model.games.filter { model.consoleSelection.contains($0.id.uppercased()) }.map(\.id)
        return consoleSection(sx("console.section.android"), note: sx(games ? "console.android.onlyNote" : "console.android.note"), actions: {
            consoleButton(primary: games, id: "console.android.push") { model.exportAndroidOnly(ids, serial: model.androidPhone) } label: {
                Text(sx("console.android.push").replacingOccurrences(of: "{0}", with: "\(ids.count)")) }
                .disabled(ids.isEmpty || model.androidPhone == nil).accessibilityIdentifier("console.android.push")
        }) {
            AndroidPhoneRow(model: model, language: loc.lang.sharedCode, id: "console.android.phone", games: true, required: true)
            if phone != nil {
                if let installed {
                    if installed.isEmpty {
                        Text(LauncherCopy.note(sx("console.android.installedNone"))).font(LauncherTheme.TypeStyle.detail).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                    } else {
                        Text(sx("console.android.installedTitle")).font(LauncherTheme.TypeStyle.detailStrong).foregroundStyle(LauncherTheme.Colors.secondary)
                        ForEach(installed, id: \.gameId) { g in
                            let name = g.name.isEmpty ? (model.games.first { $0.id.uppercased() == g.gameId }?.name ?? g.gameId) : g.name
                            consoleRow(line: g.gameId != installed.first?.gameId) {
                                Text(name).font(LauncherTheme.TypeStyle.section).lineLimit(1)
                                Spacer(minLength: 12)
                                if !g.packedBy.isEmpty { Text(sx("console.android.packedBy", g.packedBy)).font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary).lineLimit(1) }
                                if let same = g.matchesLibrary {
                                    Text(sx(same ? "console.android.matches" : "console.android.differs")).font(LauncherTheme.TypeStyle.detail).foregroundStyle(same ? LauncherPalette.ready : LauncherPalette.warning).multilineTextAlignment(.trailing).lineLimit(2)
                                }
                            }
                            .accessibilityElement(children: .combine).accessibilityIdentifier("console.android.installed." + g.gameId)
                        }
                    }
                } else {
                    Text(LauncherCopy.note(sx("console.android.installedUnknown"))).font(LauncherTheme.TypeStyle.detail).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
                        .accessibilityIdentifier("console.android.installedUnknown")
                }
            }
            if games {
                ForEach(model.games) { game in
                    let id = game.id.uppercased()
                    consoleRow {
                        Toggle("", isOn: Binding(get: { model.consoleSelection.contains(id) },
                                                 set: { if $0 { model.consoleSelection.insert(id) } else { model.consoleSelection.remove(id) } }))
                            .toggleStyle(PadToggleStyle(.checkbox)).labelsHidden()
                        GameArtwork(covers: covers, cover: game.cover).frame(width: 36, height: 36).clipShape(RoundedRectangle(cornerRadius: LauncherTheme.Radius.small))
                        .overlay(RoundedRectangle(cornerRadius: LauncherTheme.Radius.small).strokeBorder(LauncherTheme.Colors.border))
                        Text(game.name).font(LauncherTheme.TypeStyle.section).lineLimit(1)
                        Spacer(minLength: 0)
                    }
                    .accessibilityElement(children: .combine).accessibilityIdentifier("console.android.game." + id)
                }
            }
        }
        .onAppear { model.loadAndroidPhones(games: true) }
    }

    /// ⑥ 帮助：重看第一次的引导（欢迎页）、故障报修（同顶栏那颗：全局「上传给开发者」）
    private var consoleHelpSection: some View {
        consoleSection(sx("console.section.help"), actions: {
            LauncherFlowRow(spacing: 12, rowSpacing: 8) {
                Button(sx("console.help.guide")) { model.welcomeHome = true }.controllerButtonStyle(LauncherSecondaryButtonStyle()).accessibilityIdentifier("console.help.guide")
                Button(sx("console.help.report")) { model.diagUploadFor = "" }.controllerButtonStyle(LauncherSecondaryButtonStyle()).accessibilityIdentifier("console.help.report")
            }
        }) { EmptyView() }
    }
}

extension PhoneOverview.Game {
    /// 0.5.x 整包装的老款：资源推过、程序包不在（作业层 host_update.phone_overview suggested + missing）
    var isLegacy: Bool { state == .suggested && reasons.contains("missing") }
}
