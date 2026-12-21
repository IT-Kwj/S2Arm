import Testing
@testable import ShellUI

/// #2858：传输中断 / 解包失败 / 缺签名证书等没有单列说明的状态，点开后弹窗不能只有标题：
/// StateHelpView.message 不再落空，取 GameState.explanation 的同一句。
@MainActor @Test func stateHelpShowsExplanationForUnlistedStates() {
    let interrupted = GameTile(id: "A", title: "A", state: .installing(InstallStage(.interrupted)))
    let failed = GameTile(id: "B", title: "B", state: .installing(InstallStage(.failed, reason: "unpack failed")))
    let noCert = GameTile(id: "C", title: "C", state: .needsCertificate(.missing))
    for tile in [interrupted, failed, noCert] {
        let message = StateHelpView(game: tile).message
        #expect(!message.isEmpty)
        #expect(message == tile.state.explanation)
    }
    #expect(StateHelpView(game: failed).message.hasPrefix("unpack failed\n"))
}
