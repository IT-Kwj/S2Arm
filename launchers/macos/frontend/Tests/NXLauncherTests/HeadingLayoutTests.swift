// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
import AppKit
import SwiftUI
import XCTest
import TestPixels
import NXModel
@testable import NXLauncher
@testable import NX2AppleUI

@MainActor final class HeadingLayoutTests: XCTestCase {
    func testEditableExportTitleKeepsTheVisibleTextAlignedWithTheSubtitle() async throws {
        _ = NSApplication.shared
        for width: CGFloat in [300, 680] {
            let navigation = LauncherPadNavigation()
            let host = NSHostingView(rootView: LauncherHeadingLine {
                ExportNameControl(name: "HHHH", custom: false, save: { _ in })
            } subtitle: {
                Text("HHHH").font(.manrope(14)).foregroundStyle(.white)
                    .controllerControl(id: "heading.subtitle", activate: {})
            }
            .padding(32).frame(width: width, height: 140).foregroundStyle(.white).background(Color.black)
            .environmentObject(Localizer(.en)).environment(\.padControls, navigation).preferredColorScheme(.dark))
            let window = NSWindow(contentRect: CGRect(x: 80, y: 80, width: width, height: 140), styleMask: [.titled], backing: .buffered, defer: false)
            window.isReleasedWhenClosed = false; window.contentView = host; UIStage.show(window)
            defer { window.close() }
            host.layoutSubtreeIfNeeded()
            try await settledUI(window, navigation)
            let bitmap = try XCTUnwrap(TestPixels.render(host))
            if let output = ProcessInfo.processInfo.environment["S2A_SETTINGS_SHOTS"] {
                try bitmap.representation(using: .png, properties: [:])?.write(to: URL(fileURLWithPath: output).appendingPathComponent("heading-editable-\(Int(width)).png"))
            }
            let scale = CGFloat(bitmap.pixelsWide) / width
            let px = try XCTUnwrap(TestPixels(bitmap, space: .deviceRGB))
            func glyphLeft(_ id: String) throws -> CGFloat {
                let target = try XCTUnwrap(navigation.controlTargets(in: window).first { $0.id == id })
                let rect = host.convert(window.convertFromScreen(target.frame), from: nil)
                let left = max(0, Int(rect.minX * scale)), right = min(bitmap.pixelsWide, Int(rect.maxX * scale))
                let top = max(0, Int(rect.minY * scale)), bottom = min(px.height, Int(rect.maxY * scale))
                for x in left..<right {
                    for y in top..<bottom {
                        guard let color = px[x, y] else { continue }
                        if min(color.red, color.green, color.blue) > 0.9 { return CGFloat(x) / scale }
                    }
                }
                XCTFail("H 的白色笔画应真实可见"); return 0
            }
            let title = try glyphLeft("export.name"), subtitle = try glyphLeft("heading.subtitle")
            print("editable-heading \(width): titleGlyphLeft=\(title), subtitleGlyphLeft=\(subtitle)")
            XCTAssertEqual(title, subtitle, accuracy: 3, "输入标题与下面那行说明的实际字形左边应对齐")
        }
    }

    func testSubtitleSitsBelowTheTitleAndWrapsInsteadOfTruncating() async throws {
        for zh in [false, true] {
            for width: CGFloat in [300, 680] {
                for selectable in [false, true] {
                    for long in [false, true] {
                        let title = zh ? "标题" : "Heading"
                        let subtitle = long ? String(repeating: zh ? "原创较长的副标题说明" : "Original subtitle text ", count: 30) : "HHHH"
                        try await check(title: title, subtitle: subtitle, width: width, selectable: selectable, button: false,
                                        name: "heading-\(zh)-\(Int(width))-\(selectable)-\(long)")
                    }
                }
            }
        }
    }

    func testInteractiveTitlesKeepLongSubtitlesInsideTheWindow() async throws {
        for width: CGFloat in [300, 680] {
            try await check(title: String(repeating: "Original title ", count: 20),
                            subtitle: "v123.456.789-dev+original-long-version", width: width,
                            selectable: true, button: true, name: "heading-interactive-\(Int(width))")
            try await check(title: "Exported", subtitle: String(repeating: "/Original/Long Output Folder", count: 12),
                            width: width, selectable: false, button: false, subtitleButton: true,
                            name: "heading-path-\(Int(width))")
        }
    }

    static let height: CGFloat = 640

    private func check(title: String, subtitle: String, width: CGFloat, selectable: Bool, button: Bool, subtitleButton: Bool = false, name: String) async throws {
        _ = NSApplication.shared
        let navigation = LauncherPadNavigation()
        let host = NSHostingView(rootView: HeadingPreview(title: title, subtitle: subtitle, width: width,
            selectable: selectable, button: button, subtitleButton: subtitleButton).environment(\.padControls, navigation))
        let window = NSWindow(contentRect: CGRect(x: 80, y: 80, width: width, height: Self.height),
                              styleMask: [.titled], backing: .buffered, defer: false)
        window.isReleasedWhenClosed = false; window.contentView = host; UIStage.show(window)
        defer { window.close() }
        host.layoutSubtreeIfNeeded()
        try await settledUI(window, navigation)
        let targets = navigation.controlTargets(in: window)
        let titleFrame = try XCTUnwrap(targets.first { $0.id == "heading.title" }).frame
        let subtitleFrame = try XCTUnwrap(targets.first { $0.id == "heading.subtitle" }).frame
        let bounds = window.convertToScreen(host.bounds).insetBy(dx: 32, dy: 0)
        print("heading \(name): title=\(titleFrame), subtitle=\(subtitleFrame)")
        XCTAssertEqual(titleFrame.minX, subtitleFrame.minX, accuracy: 1, "标题和说明左对齐")
        XCTAssertGreaterThanOrEqual(titleFrame.minY - subtitleFrame.maxY, 4, "说明自成一行，在标题下面")
        XCTAssertTrue(bounds.insetBy(dx: -1, dy: -1).contains(titleFrame.union(subtitleFrame)))
        XCTAssertLessThan(titleFrame.height, 40)
        if subtitle.count > 100 { XCTAssertGreaterThan(subtitleFrame.height, 30, "长说明折行，不截断") }
        if let output = ProcessInfo.processInfo.environment["S2A_SETTINGS_SHOTS"] {
            let bitmap = try XCTUnwrap(TestPixels.render(host))
            try XCTUnwrap(bitmap.representation(using: .png, properties: [:]))
                .write(to: URL(fileURLWithPath: output).appendingPathComponent(name + ".png"))
        }
    }
}

private struct HeadingPreview: View {
    let title: String
    let subtitle: String
    let width: CGFloat
    let selectable: Bool
    let button: Bool
    let subtitleButton: Bool
    private var titleText: some View {
        Text(title).font(.manrope(26, .heavy))
    }
    private var subtitleText: some View {
        Text(subtitle).font(.manrope(14)).help(subtitle)
    }
    var body: some View {
        LauncherHeadingLine {
            if button {
                Button {} label: { titleText }.controllerButtonStyle(.plain).controllerID("heading.title")
            } else { titleText.controllerControl(id: "heading.title", activate: {}) }
        } subtitle: {
            if subtitleButton {
                Button {} label: { subtitleText }.buttonStyle(.plain)
                    .controllerControl(id: "heading.subtitle", activate: {})
            } else if selectable {
                subtitleText.textSelection(.enabled).controllerControl(id: "heading.subtitle", activate: {})
            } else { subtitleText.controllerControl(id: "heading.subtitle", activate: {}) }
        }
        .padding(.horizontal, 32).frame(width: width, height: HeadingLayoutTests.height)
        .foregroundStyle(.white).background(Color.black)
    }
}
