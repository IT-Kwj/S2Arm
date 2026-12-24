import XCTest
import CoreGraphics
@testable import NXLauncher

/// 界面写法的底线：扫启动器源码，写错当场报出是哪一行
final class LauncherStyleTests: XCTestCase {
    /// 默认的 Capsule() 是连续曲线，小尺寸时两端会露出直线；stroke 画在边线正中，外半边会被裁掉
    func testCapsulesUseCircularEndsAndInsideBorders() throws {
        let bad = try lines(in: ["Sources", "frontend/Sources"]) {
            $0.contains("Capsule()") || $0.contains("Capsule(style: .continuous") || $0.contains("Capsule(style: .circular).stroke(")
        }
        XCTAssertEqual(bad, [], "改用 LauncherBadge 或 Capsule(style: .circular)，边框用 strokeBorder")
    }

    /// 字号只在主题里定：界面代码按用途选 TypeStyle 的名字
    func testTextUsesTheTypeStyles() throws {
        let bad = try lines(in: ["frontend/Sources"], except: ["LauncherTheme.swift", "Typography.swift"]) { $0.contains(".manrope(") }
        XCTAssertEqual(bad, [], "改用 LauncherTheme.TypeStyle 里的名字，不直接写字号")
    }

    /// 颜色、圆角、图标大小也只在主题里定。画手柄、背景流光这类图形的文件不算界面
    func testViewsUseThemeColorsRadiiAndIconSizes() throws {
        let drawings: Set<String> = ["LauncherTheme.swift", "LauncherPalette.swift", "Typography.swift", "HomeBackdrop.swift", "InputSettingsSheet.swift",
                                     "ControllerIcon.swift", "ControllerColorSimulator.swift", "ControllerFaceButton.swift"]
        let raw = try NSRegularExpression(pattern: #"\.foregroundStyle\(\.(orange|yellow|green|red)\)|Color\.(orange|yellow|green|red)\b|cornerRadius: ([5-9]|[1-9][0-9])\b|\.system\(size: [0-9]+[,)]|(foregroundStyle|background|fill|strokeBorder)\((Color)?\.white\.opacity"#)
        let bad = try lines(in: ["frontend/Sources"], except: drawings) {
            raw.firstMatch(in: $0, range: NSRange($0.startIndex..., in: $0)) != nil
        }
        XCTAssertEqual(bad, [], "改用 LauncherTheme 的 Colors / Radius / IconSize，状态色用 LauncherPalette 的 ready / warning / danger")
    }

    /// 间距只用主题里的几档，差一两点的数字会让同一页的边对不齐
    func testSpacingStaysOnTheScale() throws {
        let raw = try NSRegularExpression(pattern: #"([sS]pacing: |\.padding\((\.\w+, |\[[^\]]*\], )?)(\d+)(?=[,)])"#)
        let scale: Set<Int> = [0, 1, 2, 3, 4, 6, 8, 12, 16, 20, 24, 32, 48]
        let bad = try lines(in: ["frontend/Sources"], except: ["Typography.swift", "HomeBackdrop.swift", "ControllerIcon.swift", "ControllerColorSimulator.swift", "ControllerFaceButton.swift"]) { line in
            raw.matches(in: line, range: NSRange(line.startIndex..., in: line)).contains {
                Range($0.range(at: 3), in: line).flatMap { Int(line[$0]) }.map { !scale.contains($0) } ?? false
            }
        }
        XCTAssertEqual(bad, [], "间距归到 LauncherTheme.Space 的档位")
    }

    /// 主机调性：内容平铺在柔光背景上，不自己画卡片框；进度是一条直的细条，不画圆环；弹窗里换页用底线分页
    func testPagesUseTheSharedSurfaces() throws {
        let rules: [(String, Set<String>, String)] = [
            (#"ProgressView\(value:"#, [], "进度用 LauncherProgressBar"),
            (#"ProgressView\(\)"#, [], "转圈用 LauncherSpinner：系统的在深色底上看不清"),
            (#"\.trim\(from: 0, to: [^)]*(raction|rogress|ercent|done)"#, [], "进度用直条 LauncherProgressBar，不画圆环"),
            (#"\.(regular|thin|ultraThin|thick)Material"#, ["ConsoleButtonStyles.swift", "HomeSearchControl.swift"],
             "页面和弹窗的底用 LauncherWindowMaterial，浮层用 launcherFloatingSurface；系统材质只给压在封面上的首页按钮和搜索框"),
            (#"fill\(LauncherTheme\.Colors\.card\)|background\(LauncherTheme\.Colors\.card\b"#, ["LauncherSurface.swift", "ImportSheet.swift", "SGradeCard.swift"],
             "一组内容用 LauncherSection / launcherRow，并排的选项用 launcherTile，不自己画卡片底"),
            (#"textFieldStyle\(\.(roundedBorder|squareBorder)"#, [], "输入框用 LauncherTextFieldStyle：和别的控件同一种底，手柄也走得到"),
            (#"LauncherSegmented\("#, ["InputSettingsSheet.swift"], "弹窗里换页用 LauncherTabs；LauncherSegmented 只给设置行里选一个值"),
        ]
        for (pattern, except, advice) in rules {
            let raw = try NSRegularExpression(pattern: pattern)
            let bad = try lines(in: ["frontend/Sources"], except: except) { raw.firstMatch(in: $0, range: NSRange($0.startIndex..., in: $0)) != nil }
            XCTAssertEqual(bad, [], advice)
        }
    }

    /// 背景柔光有亮度上限：全白的封面也不能把背景照亮到看不清字
    func testGlowStaysDarkBehindText() throws {
        let context = try XCTUnwrap(CGContext(data: nil, width: 64, height: 36, bitsPerComponent: 8, bytesPerRow: 0, space: CGColorSpaceCreateDeviceRGB(),
                                              bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue))
        context.setFillColor(CGColor(red: 1, green: 1, blue: 1, alpha: 1)); context.fill(CGRect(x: 0, y: 0, width: 64, height: 36))
        let glow = try XCTUnwrap(LauncherGlow.blurred(try XCTUnwrap(context.makeImage())))
        let data = try XCTUnwrap(glow.dataProvider?.data as Data?)
        let brightest = stride(from: 0, to: data.count, by: 4).map { max(data[$0], data[$0 + 1], data[$0 + 2]) }.max() ?? 0
        XCTAssertGreaterThan(brightest, 40, "柔光要看得见")
        XCTAssertLessThanOrEqual(Float(brightest) / 255, LauncherGlow.peak + 0.01)
    }

    private func lines(in folders: [String], except: Set<String> = [], where wrong: (String) -> Bool) throws -> [String] {
        let macos = URL(fileURLWithPath: #filePath).deletingLastPathComponent().appendingPathComponent("../../..").standardizedFileURL
        var scanned = 0, bad: [String] = []
        for folder in folders {
            let files = try XCTUnwrap(FileManager.default.enumerator(at: macos.appendingPathComponent(folder), includingPropertiesForKeys: nil))
            for case let file as URL in files where file.pathExtension == "swift" && !except.contains(file.lastPathComponent) {
                scanned += 1
                for (n, line) in try String(contentsOf: file, encoding: .utf8).components(separatedBy: "\n").enumerated() where wrong(line) {
                    bad.append("\(file.lastPathComponent):\(n + 1)")
                }
            }
        }
        XCTAssertGreaterThan(scanned, 50, "没扫到启动器源码，路径变了")
        return bad
    }
}
