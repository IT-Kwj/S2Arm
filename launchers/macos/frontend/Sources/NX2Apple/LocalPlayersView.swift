// S2Arm addition (not in upstream NX2Apple): local players (#623), the same rules as the iPhone / iPad library
// (launchers/shared/SaveSync LocalPlayers). The top bar shows who the next game starts as; its popover picks, adds, renames
// and removes players. The launch job gets the current player (S2ArmLauncherModel.startPlay → pack/jobs/build.py runtime_env).
import SwiftUI
import NXCore
import NXModel
import NXLauncher
import SaveSync

/// 本地玩家（#623）：Mac 启动器顶栏的玩家按钮 + 弹出面板。玩家表存在本机 App 偏好（UserDefaults.standard，同 iOS 的键），不在游戏库文件夹里
struct PlayerToolbarButton: View {
    /// 显式传入：按钮放在标题栏里（UnifiedTitlebar 另起的视图树），环境对象传不进去，用 @EnvironmentObject 起 App 当场崩（11-11 实机发现）
    @ObservedObject var loc: Localizer
    @State private var show = false
    @State private var players: [LocalPlayer] = []
    @State private var current = ""
    private var store: LocalPlayers { S2ArmLauncherModel.playerStore(firstDefault: loc.t("s2arm.players.first")) }
    private func name(_ p: LocalPlayer) -> String { p.displayName(firstDefault: loc.t("s2arm.players.first")) }
    private var currentPlayer: LocalPlayer? { players.first { $0.uid == current } }

    var body: some View {
        Button { reload(); show.toggle() } label: {
            Label(currentPlayer.map(name) ?? loc.t("s2arm.players.first"), systemImage: "person.crop.circle")
                .lineLimit(1).frame(maxWidth: 140)
        }
        .controllerButtonStyle(ConsoleIconButtonStyle(backgroundless: true))
        .launcherTooltip((currentPlayer.map(name) ?? loc.t("s2arm.players.first")) + " · " + loc.t("s2arm.players.help"), placement: .below)
        .accessibilityLabel(loc.t("s2arm.players.player") + "：" + (currentPlayer.map(name) ?? ""))
        .controllerID("top.player")
        .onAppear(perform: reload)
        .popover(isPresented: $show, arrowEdge: .bottom) {
            LocalPlayersPanel(loc: loc, close: { show = false }, changed: reload)
        }
    }
    private func reload() { players = store.all; current = store.current.uid }
}

/// 弹出面板：标题和一句说明、玩家列表、添加。改名和添加时输入框占整行，按钮在它下面靠右
struct LocalPlayersPanel: View {
    @ObservedObject var loc: Localizer
    let close: () -> Void
    let changed: () -> Void
    @State private var players: [LocalPlayer] = []
    @State private var current = ""
    @State var editing: Editing = .none
    @State private var text = ""
    @State private var error: String?
    enum Editing: Equatable { case none, adding, renaming(String), removing(String) }

    private var store: LocalPlayers { S2ArmLauncherModel.playerStore(firstDefault: loc.t("s2arm.players.first")) }
    private func name(_ p: LocalPlayer) -> String { p.displayName(firstDefault: loc.t("s2arm.players.first")) }

    var body: some View {
        VStack(alignment: .leading, spacing: LauncherTheme.Space.large) {
            VStack(alignment: .leading, spacing: LauncherTheme.Space.xSmall) {
                Text(loc.t("s2arm.players.title")).font(LauncherTheme.TypeStyle.panelTitle)
                HStack(spacing: LauncherTheme.Space.xSmall) {
                    Text(loc.t("s2arm.players.intro")).font(LauncherTheme.TypeStyle.caption).foregroundStyle(.secondary)
                        .fixedSize(horizontal: false, vertical: true)
                    LauncherInfoTip(text: loc.t("s2arm.players.intro.tip"), id: "players.info")
                }
            }
            VStack(alignment: .leading, spacing: 0) {
                ForEach(players) { p in divider; row(p).padding(.vertical, LauncherTheme.Space.small) }
                divider
                Group {
                    if editing == .adding { field(loc.t("s2arm.players.add.confirm"), prompt: loc.t("s2arm.players.name")) { commit { try store.add(text) } } }
                    else {
                        Button { start(.adding, "") } label: { line("plus", LauncherTheme.Colors.secondary, loc.t("s2arm.players.add")) }
                            .controllerButtonStyle(.plain).accessibilityIdentifier("players.add")
                    }
                }
                .padding(.top, LauncherTheme.Space.small)
            }
        }
        .frame(width: 320).padding(LauncherTheme.Space.xLarge).launcherText().background(LauncherWindowMaterial(raised: true))
        .preferredColorScheme(.dark)   // 弹出面板是独立窗口，不跟主窗口的深色；不写时输入框的提示字按浅色画，看不清
        .controllerButtonStyle(LauncherSecondaryButtonStyle())
        .controllerBackAction("players.back") { if editing != .none { finish() } else { close() } }
        .onAppear(perform: reload)
    }

    /// 这个面板没有行内缩，线和标题一样宽
    private var divider: some View { CardDivider().launcherList() }

    /// 一行：图标那一栏一样宽，玩家名和「添加」的字对齐
    private func line(_ symbol: String, _ color: Color, _ title: String, note: String = "") -> some View {
        HStack(spacing: LauncherTheme.Space.small) {
            Image(systemName: symbol).font(.system(size: LauncherTheme.IconSize.button, weight: .medium)).foregroundStyle(color).frame(width: 20, alignment: .leading)
            HStack(alignment: .firstTextBaseline, spacing: LauncherTheme.Space.small) {
                Text(title).font(LauncherTheme.TypeStyle.body).lineLimit(1)
                if !note.isEmpty { Text(note).font(LauncherTheme.TypeStyle.caption).foregroundStyle(LauncherPalette.ready).fixedSize() }
            }
            Spacer(minLength: 0)
        }
        .frame(minHeight: 32).contentShape(Rectangle())
    }

    @ViewBuilder private func row(_ p: LocalPlayer) -> some View {
        switch editing {
        case .renaming(let uid) where uid == p.uid:
            field(loc.t("s2arm.players.rename.confirm"), prompt: name(p)) { commit { try store.rename(p.uid, to: text) } }
        case .removing(let uid) where uid == p.uid:
            VStack(alignment: .leading, spacing: LauncherTheme.Space.medium) {
                Text(loc.t("s2arm.players.remove.body").replacingOccurrences(of: "{0}", with: name(p))).font(LauncherTheme.TypeStyle.caption).fixedSize(horizontal: false, vertical: true)
                actions(loc.t("s2arm.players.remove"), byReturn: false) { store.remove(p.uid); finish(); reload(); changed() }
            }
            .padding(.vertical, LauncherTheme.Space.xSmall)
        default:
            HStack(spacing: 0) {   // 图标按钮的点击区比图标大，往右让出来，图标才和标题那条右缘对齐
                Button { store.select(p.uid); changed(); close() } label: {
                    line(p.uid == current ? "checkmark.circle.fill" : "circle", p.uid == current ? LauncherPalette.cream : LauncherTheme.Colors.secondary,
                         name(p), note: p.uid == current ? loc.t("s2arm.players.now") : "")
                }.controllerButtonStyle(.plain).accessibilityIdentifier("players.row." + (p.isFirst ? "first" : p.uid))
                Button { start(.renaming(p.uid), p.name) } label: { Image(systemName: "pencil") }
                    .controllerButtonStyle(ConsoleIconButtonStyle(size: 32, backgroundless: true)).help(loc.t("s2arm.players.rename")).accessibilityLabel(loc.t("s2arm.players.rename"))
                if !p.isFirst {
                    Button { start(.removing(p.uid), "") } label: { Image(systemName: "trash") }
                        .controllerButtonStyle(ConsoleIconButtonStyle(size: 32, backgroundless: true)).help(loc.t("s2arm.players.remove")).accessibilityLabel(loc.t("s2arm.players.remove"))
                }
            }
            .padding(.trailing, -LauncherTheme.Space.small)
        }
    }

    private func field(_ confirm: String, prompt: String, _ action: @escaping () -> Void) -> some View {
        VStack(alignment: .leading, spacing: LauncherTheme.Space.medium) {
            TextField(loc.t("s2arm.players.name"), text: $text, prompt: Text(prompt).foregroundColor(LauncherTheme.Colors.secondary))
                .textFieldStyle(LauncherTextFieldStyle()).onSubmit(action).accessibilityLabel(loc.t("s2arm.players.name"))
            if let error { Text(error).font(LauncherTheme.TypeStyle.caption).foregroundStyle(LauncherPalette.warning).fixedSize(horizontal: false, vertical: true) }
            actions(confirm, action)
        }
        .padding(.vertical, LauncherTheme.Space.xSmall)
    }
    private func actions(_ confirm: String, byReturn: Bool = true, _ action: @escaping () -> Void) -> some View {
        HStack(spacing: LauncherTheme.Space.small) {
            Spacer(minLength: 0)
            Button(loc.t("s2arm.players.cancel")) { finish() }.controllerShortcut(.back)
            Button(confirm, action: action).keyboardShortcut(byReturn ? .defaultAction : nil).controllerShortcut(.rightTrigger)
        }
    }
    private func commit(_ body: () throws -> Void) {
        do { try body(); finish(); reload(); changed() }
        catch {
            switch error as? LocalPlayers.NameError ?? .empty {
            case .empty: self.error = loc.t("s2arm.players.error.empty")
            case .taken: self.error = loc.t("s2arm.players.error.taken")
            }
        }
    }
    private func start(_ mode: Editing, _ initial: String) { editing = mode; text = initial; error = nil }
    private func finish() { editing = .none; text = ""; error = nil }
    private func reload() { players = store.all; current = store.current.uid }
}
