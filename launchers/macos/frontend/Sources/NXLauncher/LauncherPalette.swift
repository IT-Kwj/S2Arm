import SwiftUI

package enum LauncherPalette {
    package static let background = Color(red: 0.055, green: 0.055, blue: 0.06)
    /// 没有封面时的底：和窗口的默认柔光同色系，左上亮、右下暗。首页的 S2Arm 卡和各处的封面格子共用
    package static let emptyArt = LinearGradient(colors: [Color(red: 0.17, green: 0.24, blue: 0.40), Color(red: 0.07, green: 0.10, blue: 0.18)], startPoint: .topLeading, endPoint: .bottomTrailing)
    /// 首页上不是游戏的卡片（S2Arm）：半透明，后面的游戏画面透得出来，不会像一块色板压在封面上
    package static let glassArt = LinearGradient(colors: [Color.white.opacity(0.14), Color.white.opacity(0.05)], startPoint: .top, endPoint: .bottom)
    /// 不透明的小气泡底色（悬停提示、按键闪亮的标签）：放不下柔光，取默认柔光同色系的深蓝；大一点的浮层用 launcherFloatingSurface()
    package static let raised = Color(red: 0.14, green: 0.16, blue: 0.22)
    package static let cream = Color(red: 1, green: 0.94, blue: 0.84)
    package static let ready = Color(red: 0.25, green: 0.84, blue: 0.47)
    /// 提醒：能继续，但要用户看一眼或动手；正在做的用 LauncherTheme.Colors.progress，出错用 danger，做好了用 ready，不用系统的橙黄绿红
    package static let warning = Color(red: 1, green: 0.78, blue: 0.24)
    package static let unbuilt = Color(red: 0.57, green: 0.58, blue: 0.61)
    package static let danger = Color(red: 1, green: 0.42, blue: 0.40)
    /// S 级优化专用的金色：标题和边框都从这三个颜色取，别处不用
    package static let goldLight = Color(red: 1, green: 0.92, blue: 0.70)
    package static let gold = Color(red: 0.93, green: 0.77, blue: 0.42)
    package static let goldDeep = Color(red: 0.86, green: 0.66, blue: 0.35)
    package static var goldSheen: LinearGradient { LinearGradient(colors: [goldLight, gold, goldDeep], startPoint: .leading, endPoint: .trailing) }
    package static let favorite = Color(red: 1, green: 0.43, blue: 0.51)
}

/// 卡片行打头的图标（出包页「存放位置」、设备行、安装方式、证书……）：固定宽度的一列，图标在列里居中。
/// SF Symbols 各图标的固有宽度不同（externaldrive / iphone / signature），原先各行手写 HStack，同样的间距下文字起点各差几个点（v0.3.0 出包页维护者指出）
package struct LauncherRowIcon: View {
    package static let width: CGFloat = 22
    let symbol: String
    let color: Color
    package init(_ symbol: String, color: Color = LauncherTheme.Colors.secondary) { self.symbol = symbol; self.color = color }
    package var body: some View {
        Image(systemName: symbol).font(.system(size: 16, weight: .light)).foregroundStyle(color)
            .frame(width: Self.width, alignment: .center)
    }
}
