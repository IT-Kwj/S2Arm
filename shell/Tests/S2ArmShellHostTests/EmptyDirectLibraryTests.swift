// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
// 直连着色器库空库提示（D-P744）：资源包 shaders/direct/b-<链>/lib.idx 头里记录数 0 才提示。
//   期望值按头格式手写（graphics/nvn/lib_pack_core.inc：偏移 0 "S2ALIB\0\0"、8 u32 版本 1、12 u32 记录数、16 u32 分片数、24 起 12 字节链号，小端），
//   不照实现推。英文措辞只核英文（SwiftPM 命令行构建不把 xcstrings 编成各语言 .lproj）
import Foundation
import Testing
import ShellUI
@testable import S2ArmShellHost

/// 48 字节头 + 分片表 + 记录（记录内容这里不读，按长度补 0）
private func libIdx(records: UInt32, shards: UInt32 = 1, magic: String = "S2ALIB") -> Data {
    var d = Data(magic.utf8); d.append(contentsOf: [UInt8](repeating: 0, count: 8 - d.count))
    for v in [UInt32(1), records, shards, 0] { withUnsafeBytes(of: v.littleEndian) { d.append(contentsOf: $0) } }
    d.append(contentsOf: Array("0123456789ab".utf8)); d.append(contentsOf: [UInt8](repeating: 0, count: 12))
    d.append(contentsOf: [UInt8](repeating: 0, count: 16 * Int(shards) + 24 * Int(records)))
    return d
}

private func pack(_ files: [String: Data], dirs: [String] = []) throws -> URL {
    let fm = FileManager.default
    let root = fm.temporaryDirectory.appendingPathComponent("s2a-emptylib-\(UUID().uuidString)")
    for dir in dirs { try fm.createDirectory(at: root.appendingPathComponent(dir), withIntermediateDirectories: true) }
    for (rel, data) in files {
        let url = root.appendingPathComponent(rel)
        try fm.createDirectory(at: url.deletingLastPathComponent(), withIntermediateDirectories: true)
        try data.write(to: url)
    }
    return root
}

@Test func emptyDirectLibraryJudgesOnlyZeroRecordIndex() throws {
    let cases: [(String, [String: Data], [String], Bool)] = [
        ("记录数 0 → 提示", ["shaders/direct/b-0123456789ab/lib.idx": libIdx(records: 0, shards: 0)], [], true),
        ("记录数 3 → 不提示", ["shaders/direct/b-0123456789ab/lib.idx": libIdx(records: 3)], [], false),
        ("没有 b-*（Vulkan 款只有 vk/）→ 不提示", ["shaders/direct/vk/lib.json": Data("{}".utf8)], [], false),
        ("没有 shaders/ → 不提示", [:], ["ctl"], false),
        ("b-* 在、没有 lib.idx → 不提示", [:], ["shaders/direct/b-0123456789ab"], false),
        ("魔数不对 → 不提示", ["shaders/direct/b-0123456789ab/lib.idx": libIdx(records: 0, shards: 0, magic: "S2AXXX")], [], false),
        ("短于 48 字节 → 不提示", ["shaders/direct/b-0123456789ab/lib.idx": libIdx(records: 0, shards: 0).prefix(47)], [], false),
    ]
    for (name, files, dirs, want) in cases {
        let root = try pack(files, dirs: dirs)
        defer { try? FileManager.default.removeItem(at: root) }
        #expect(S2ArmShellHostModel.emptyDirectLibrary(root) == want, "\(name)")
    }
}

/// 宿主模型把判定接到卡片上：可玩的款有空库 → libraryNotice 是那句英文；库补好（记录数 > 0）后下一次重判清掉
@MainActor @Test func emptyDirectLibraryNoticeOnTile() throws {
    let fm = FileManager.default
    let root = fm.temporaryDirectory.appendingPathComponent("s2a-emptylib-model-\(UUID().uuidString)")
    defer { try? fm.removeItem(at: root) }
    let (a, b) = ("0100000000010000", "0100000000020000")
    let idxA = root.appendingPathComponent("\(a)/资源包/shaders/direct/b-0123456789ab/lib.idx")
    try fm.createDirectory(at: idxA.deletingLastPathComponent(), withIntermediateDirectories: true)
    try libIdx(records: 0, shards: 0).write(to: idxA)
    let idxB = root.appendingPathComponent("\(b)/资源包/shaders/direct/b-0123456789ab/lib.idx")
    try fm.createDirectory(at: idxB.deletingLastPathComponent(), withIntermediateDirectories: true)
    try libIdx(records: 3).write(to: idxB)
    let suite = "s2a.test.emptylib.\(UUID().uuidString)"
    let defaults = try #require(UserDefaults(suiteName: suite))
    defer { defaults.removePersistentDomain(forName: suite) }
    let data = Data(#"{"schema":1,"games":[{"title_id":"0100000000010000","name":"A"},{"title_id":"0100000000020000","name":"B"}]}"#.utf8)
    let model = S2ArmShellHostModel(catalogue: Catalogue.parse(data, baseDirectory: URL(fileURLWithPath: "/")), play: { _ in },
                                    stores: .init(game: { _ in nil }, app: defaults), installState: { _ in 1 }, gamesRoot: root,
                                    needsHostUpdate: { _ in false }, signState: { _ in 0 })
    let want = "No prebuilt shaders—new scenes stutter the first time. Packed on a computer: when it offers “Update this game”, update, then “Export…” here. Packed on this iPhone: use “Report a problem” so we can see why."
    #expect(model.games.first { $0.id == a }?.game.libraryNotice == want)
    #expect(model.games.first { $0.id == b }?.game.libraryNotice == nil)
    #expect(model.games.first { $0.id == a }?.game.state == .playable, "只是一句说明，不改状态、不挡开始")
    try libIdx(records: 3).write(to: idxA)
    model.refreshGameData()
    #expect(model.games.first { $0.id == a }?.game.libraryNotice == nil)
}

// 直连库只有别的翻译链版本（宿主 s2a_shell_game_direct_stale = 1）：库全的那款也挂同一句、照样「可玩」——
//   12-08 真机：并进「需要在电脑上更新」时卡片写「打不开」、只给「如何更新」，同一份程序件原链号的包却能开始；所以单走说明，不改状态
@MainActor @Test func staleDirectChainNoticeKeepsPlayable() throws {
    let fm = FileManager.default
    let root = fm.temporaryDirectory.appendingPathComponent("s2a-stalechain-model-\(UUID().uuidString)")
    defer { try? fm.removeItem(at: root) }
    let (a, b) = ("0100000000010000", "0100000000020000")
    for id in [a, b] {
        let idx = root.appendingPathComponent("\(id)/资源包/shaders/direct/b-0123456789ab/lib.idx")
        try fm.createDirectory(at: idx.deletingLastPathComponent(), withIntermediateDirectories: true)
        try libIdx(records: 3).write(to: idx)
    }
    let suite = "s2a.test.stalechain.\(UUID().uuidString)"
    let defaults = try #require(UserDefaults(suiteName: suite))
    defer { defaults.removePersistentDomain(forName: suite) }
    var stale: Set<String> = [a]
    let data = Data(#"{"schema":1,"games":[{"title_id":"0100000000010000","name":"A"},{"title_id":"0100000000020000","name":"B"}]}"#.utf8)
    let model = S2ArmShellHostModel(catalogue: Catalogue.parse(data, baseDirectory: URL(fileURLWithPath: "/")), play: { _ in },
                                    stores: .init(game: { _ in nil }, app: defaults), installState: { _ in 1 }, gamesRoot: root,
                                    needsHostUpdate: { _ in false }, directStale: { stale.contains($0) }, signState: { _ in 0 })
    let want = "No prebuilt shaders—new scenes stutter the first time. Packed on a computer: when it offers “Update this game”, update, then “Export…” here. Packed on this iPhone: use “Report a problem” so we can see why."
    #expect(model.games.first { $0.id == a }?.game.libraryNotice == want)
    #expect(model.games.first { $0.id == a }?.game.state == .playable, "别链库照样能开始")
    #expect(model.games.first { $0.id == b }?.game.libraryNotice == nil)
    stale = []
    model.refreshGameData()
    #expect(model.games.first { $0.id == a }?.game.libraryNotice == nil, "电脑上更新成本链后说明消失")
}
