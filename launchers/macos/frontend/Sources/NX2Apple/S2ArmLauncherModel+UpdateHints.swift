// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
import Foundation
import S2ArmAppleAdapter

/// 「更新这款」的进度与结果（一款一份）：running 时详情区按钮画进度；做完 incomplete = 作业层 update_incomplete 的玩家句（黄字列在按钮下）、failure = 没做成的原因
struct GameUpdateRun: Equatable {
    var running = true
    var progress = JobProgress()
    var incomplete: [String] = []
    var failure: String?
    /// 黄字带「重新添加原件…」（#1961，作业 facts.action = relinkSource）；relinking = 正在核对选的原件；relinked = 已找回（按钮下给「重新出包」，玩家点了才排整款重出）
    var relinkSource = false
    /// 上一次做完时作业要这款整款重出、原件在（facts.action = repack）：按钮下写建议重新出包 +「重新出包」按钮，不自动排（整款重出要几小时，玩家点了才排）
    var repack = false
    var relinking = false
    var relinked = false
    /// 为什么要整款重出（作业 facts.why：hostAbi / shaderSource）与带 action 的那条黄字原句：建议句按原因出，画了建议句就不再重复列这条黄字
    var why: String?
    var actionLine: String?
}

/// 详情区「更新」按钮的三种样子：没做过 iPhone 版不显示；做过、没有原因 → 灰色「无需更新」；有原因 → 主色「更新这款」+ 橙色原因行。
///   要整款重新出包（repackNoteNeeded）算「有事要做」：就算原因已清空也是主色「更新这款」，不出灰色「无需更新」和下方「要重新出包」并存
enum UpdateButtonState: Equatable { case hidden, upToDate, update([String]) }

/// 0.6.0「建议更新」：启动器打开、出包 / 手机作业做完时快速比对（作业 updateHints，只读指纹），对不上的款封面出角标、详情区写原因。
/// 0.6.4「更新这款」只在电脑上做（作业 updateGame）：按原因做齐这一款，不找设备、不推、不二次确认；推到设备只走「导出」（S2ArmLauncherModel+ExportSheet）
extension S2ArmLauncherModel {
    func refreshUpdateHints() {
        backgroundReads += 1
        Task {
            defer { backgroundReads -= 1 }
            // 读不到不弹框（附带的提示，不是玩家点的操作），但不吞：原因记日志，提示清空、界面照旧
            do { updateHints = try await provider.updateHints() ?? [:] }
            catch { updateHints = [:]; NSLog("S2Arm updateHints: %@", String(describing: error)) }
        }
    }

    /// 这款对不上的原因（空 = 不用提示）
    func updateReasons(_ game: GameSummary) -> [String] { updateHints[game.id.uppercased()] ?? [] }

    /// 详情区更新按钮：判据看做没做过 iPhone 版（iphoneReady）、updateHints 的原因（只判做过 iPhone 版的款）和要不要整款重新出包
    func updateButton(_ game: GameSummary) -> UpdateButtonState {
        guard game.iphoneReady else { return .hidden }
        let reasons = updateReasons(game)
        return reasons.isEmpty && !repackNoteNeeded(game) ? .upToDate : .update(reasons)
    }

    func gameUpdate(_ game: GameSummary) -> GameUpdateRun? { gameUpdates[game.id.uppercased()] }

    /// 黄字旁「重新添加原件…」（#1961）：选这款的原件 → import 作业只认这一款（expectGameId）→ 记下新位置；选错了说清楚、不改记录。
    ///   找回后不自动重出：黄字换成「原件已找回」，按钮下给建议重新出包 +「重新出包」（玩家点了才走 repackWholeGame）
    func relinkSource(_ game: GameSummary, source: URL) {
        let id = game.id.uppercased()
        guard var run = gameUpdates[id], !run.running, !run.relinking else { return }
        run.relinking = true; run.failure = nil
        gameUpdates[id] = run
        Task { [weak self] in
            guard let self else { return }
            var run = self.gameUpdates[id] ?? GameUpdateRun(running: false)
            do {
                try await self.provider.relinkSource(gameId: game.id, source: source)
                run.relinked = true; run.relinkSource = false
                self.refresh()
            } catch {
                run.failure = (error as? JobFailure)?.errorDescription ?? error.localizedDescription
            }
            run.relinking = false
            self.gameUpdates[id] = run
        }
    }

    /// 点「更新这款」：起 updateGame 作业（不占作业槽：只在电脑上做这一款，同款的出包 / 推送在跑时按钮置灰）。
    ///   做完按结果的 reasons 当场改这款的提示（空 = 变「无需更新」），再重读一次 updateHints；做不齐的项（update_incomplete）列黄字、不当失败
    func updateGame(_ game: GameSummary) {
        let id = game.id.uppercased()
        guard game.iphoneReady, gameUpdates[id]?.running != true else { return }
        gameUpdates[id] = GameUpdateRun()
        let sink = EventSink { [weak self] event in
            guard let self, var run = self.gameUpdates[id], run.running else { return }
            run.progress.ingest(event)
            self.gameUpdates[id] = run
        }
        Task { [weak self] in
            guard let self else { return }
            var run = self.gameUpdates[id] ?? GameUpdateRun()
            do {
                let r = try await self.provider.updateGame(gameId: game.id, events: sink)
                run.incomplete = r.incomplete
                run.relinkSource = r.relinkSource
                run.repack = r.repack
                run.why = r.why
                run.actionLine = r.actionLine
                if r.reasons.isEmpty { self.updateHints[id] = nil } else { self.updateHints[id] = r.reasons }
            } catch {
                run.failure = (error as? JobFailure)?.errorDescription ?? error.localizedDescription
            }
            run.running = false
            run.progress.finish()
            self.gameUpdates[id] = run
            self.refreshUpdateHints()
        }
    }

    /// 按钮下的建议重新出包 +「重新出包」按钮：这款的原因里有 hostAbi（宿主约定号变了、只换库不够），或上一次「更新这款」回了要整款重出，
    ///   或刚「重新添加原件…」找回了原件。原件还没找回（黄字带「重新添加原件…」）时不给：下一步是先找回原件，那条黄字已说清。
    ///   只建议、不自动排（整款重出要几小时，玩家没点就开始会很崩溃）
    func repackNoteNeeded(_ game: GameSummary) -> Bool {
        let run = gameUpdate(game)
        if run?.relinkSource == true { return false }
        return updateReasons(game).contains("hostAbi") || run?.repack == true || run?.relinked == true
    }

    /// 详情区那颗按钮给「重新出包」还是「更新」：同一时间只给真有用的那一颗，不让玩家在两颗里挑。
    ///   只有整款重出才更新得完、原件也在 → 「重新出包」。原件不全时仍给「更新」：点了由作业说缺什么，接着给「重新添加原件…」，找回后换成「重新出包」
    func rebuildInsteadOfUpdate(_ game: GameSummary) -> Bool {
        guard repackNoteNeeded(game) else { return false }
        let run = gameUpdate(game)
        return run?.repack == true || run?.relinked == true || game.buildable
    }

    /// 按钮下的黄字（作业层 update_incomplete 原句，更新中不列）：画了按原因的建议句时，作业层那条带 action 的黄字不再重复列——
    ///   建议句已说清为什么要重出、「重新出包」按钮就在下面，只一处叫玩家点「重新出包」
    func updateIncompleteLines(_ game: GameSummary) -> [String] {
        guard let run = gameUpdate(game), !run.running else { return [] }
        let note = repackNoteNeeded(game)
        return run.incomplete.filter { !note || $0 != run.actionLine }
    }

    /// 建议句按真实原因出（共享文案键，六种语言）：作业说的 why 优先（hostAbi 运行环境约定变了 / shaderSource 重编着色器库的原料不在），
    ///   没有就看原因里有没有 hostAbi；都不知道给不带原因的通用句（不编原因）
    func repackNoteKey(_ game: GameSummary) -> String {
        switch gameUpdate(game)?.why ?? (updateReasons(game).contains("hostAbi") ? "hostAbi" : nil) {
        case "hostAbi": return "update.repackNote.hostAbi"
        case "shaderSource": return "update.repackNote.shaderSource"
        default: return "update.repackNote"
        }
    }

    /// 把这款排进从原件整款重出（#1961，只由玩家点「重新出包」触发）：复用「更新并重新出这几款」那条（update.confirm.repack → updatePhone(repack:) → phoneUpdateEnded 的 openBatch → createBatch），
    ///   不新造出包流程、不连手机：只出 iPhone 一份，不设 installAfterDevice / batchInstallAfter（出完不装到设备）。
    ///   弄不成（正在出别的批 / 正在玩）就把原因留在清单页上，不静默
    func repackWholeGame(_ game: GameSummary) {
        Task {
            openBatch([game.id])
            for i in batchDraft.indices { batchDraft[i].iphone = batchDraft[i].problem == nil; batchDraft[i].mac = false }
            if let reason = await createBatch() { batchError = reason }
        }
    }

    /// 原因 → 共享文案键（libGen = 库缺新代数内容，用着色器那条文案）（launchers/shared/experience.v1.json launcher.items，六种语言）；不认识的原因不显示
    static func updateReasonKey(_ reason: String) -> String? { BackendText.updateReasonKeys[reason] }   // 共享体验表 update_reasons（11-19 结构 9）
}
