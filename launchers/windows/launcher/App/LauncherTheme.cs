// SPDX-License-Identifier: Apache-2.0
// Copyright 2026 S2Arm contributors
using Avalonia.Media;
using Avalonia.Styling;
using Avalonia.Themes.Fluent;

namespace S2Arm.Launcher;

/// <summary>全局配色：勾选框、单选、开关、进度条、输入框焦点都跟主按钮用同一个奶油色（原先是 Fluent 默认的亮蓝）。
/// 奶油色很亮，压在它上面的勾、圆点、滑块一律用深色</summary>
public static class LauncherTheme
{
    public static FluentTheme Create()
    {
        var theme = new FluentTheme();
        theme.Palettes[ThemeVariant.Dark] = new ColorPaletteResources { Accent = Color.Parse("#FFF0D6") };
        var dark = Brush.Parse("#0E0E10");
        foreach (var state in new[] { "", "PointerOver", "Pressed" })
        {
            theme.Resources["CheckBoxCheckGlyphForegroundChecked" + state] = dark;
            theme.Resources["CheckBoxCheckGlyphForegroundIndeterminate" + state] = dark;
            theme.Resources["RadioButtonCheckGlyphFill" + state] = dark;
            theme.Resources["ToggleSwitchKnobFillOn" + state] = dark;
        }
        theme.Resources["TextControlSelectionHighlightColor"] = Brush.Parse("#59FFF0D6");
        return theme;
    }
}
