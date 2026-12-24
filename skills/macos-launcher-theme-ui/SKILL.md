---
name: macos-launcher-theme-ui
description: >-
  Guide for building and updating macOS Launcher SwiftUI interfaces (NXLauncher / NX2AppleUI)
  using the centralized Theme Style System (LauncherTheme.ButtonShape, ButtonSize, buttonSpec,
  LauncherFlowRow, LauncherBadge) and Gamepad Focus Ring / B-key rules.
  Use whenever adding, modifying, or reviewing macOS launcher views, buttons, sheets, toolbars,
  badges, toggles, checkboxes, radios, UI copy, animation, or gamepad navigation in
  launchers/macos/frontend, and when judging whether a screen looks good enough to ship.
---

# macOS Launcher Theme UI & Gamepad Focus Skill

Use this skill whenever editing SwiftUI views in `launchers/macos/frontend/Sources/NXLauncher` or `launchers/macos/frontend/Sources/NX2Apple`. All button geometry, icon spacing, typography, badges, and gamepad focus ring parameters are centralized in `LauncherTheme` (`LauncherTheme.swift` / `LauncherStyles.swift`) — never hardcode ad-hoc button frames or shapes inside feature views.

## 0. 审美与产品标准（先读这节）

**UI 不好看就是 Bug，动画不优美、体验不自然就是 Bug。** 改完界面先按这几条自查，不等别人指出来；后面各节是具体做法。

**视觉**
- 不放无意义的装饰性小字和解释性文案，不在功能界面加 Slogan。
- 不把页面塞得太满，不过度卡片化，不容器套容器。一组内容就是标题、一条细线、平铺的行；框只给浮层、输入框和并排可选的选项。
- 调性是主机界面：背景透出当前内容的柔光，字和留白撑起层次，亮白框只表示「现在指着这里」。
- 颜色、阴影、渐变都要有存在的理由。
- 图标是配角，不能比旁边的字抢眼：和字同一行时，跟字差不多高；单独放的图（页顶、空状态、引导页）也要克制，不靠放大图标来填空白。尺寸用 `LauncherTheme.IconSize` 的几档，不在页面里各写各的；改一处，就把全站同类图标一起看一遍。
- 标签的轻重跟着信息走：同一排只有主角用实心，附注类（BETA、版本号、状态）用细框或淡底；别让附注比主角亮。
- 胶囊和圆角的边缘要干净，不能有毛边、直线缺口；胶囊的写法见第 3 节第 2 条。
- 先分层再排版：每页先定哪句是标题、哪句是要用户做的、哪句只是补充，再给大小和深浅。标题下面的说明要明显比标题小、比标题淡；要用户照做的一句用正文亮色；「解决不了怎么办」这类放到按钮下面，最小最淡。
- 字级只用 `LauncherTheme.TypeStyle` 的几档（标题 → 小节 → 正文 → 说明 → 附注），不写中间值：差半级看不出主次，只会显得乱。同一档里分轻重用字重和深浅。
- 标签（一组行的名字、输入框的名字）都用 `launcherLabel()`：12 半粗、淡一点；行名 14 亮色，行名下的说明 12 淡色。标签只说「下面这组是什么」，不和内容抢；和行名差不多大、一样亮，就分不出哪句是标签、哪句是内容。
- 标题下的副标题用说明最小的一档（弹窗 12、大标题的页面 13），离标题 4 pt；下一块内容（分页、按钮）离它 20 pt 以上。相关的贴近、不相关的拉开，间距自己就说明了分组。
- 步骤和说明先写「做什么」（短标题），再写「怎么做」（下一行，更小更淡）；要点开的链接跟着那一步。只有一件事失败时，页标题直接写这件事，不写笼统的「失败」。
- 小字对齐它的标题文字：标题前有图标、标志或状态点时，图标单独挂在左边，说明从标题的第一个字开始，不从图标开始。
- 没有内容的一组照样画出来，写淡色「-」；还在读时写「正在统计…」，不留一片空白。
- 名字很短的设置不要拉满整行：名字和它的控件紧挨着，两三个并排一行；先看旁边那一栏有没有空位能放。
- 同一项的第二种填法跟在它的输入框同一行，不另起一个一样大的框，免得看成另一项设置。
- 一行右边的按钮一律和标题同一行、靠右上，不掉到说明下面另起一行；标题带说明时，左边的图标对着整块文字上下居中。
- 指到时亮的是真正能点的东西：整行就是一个按钮（展开、勾选）才整行亮；右边有下拉、按钮或开关的行，只亮那个控件。
- 弹窗、面板、下拉、悬停提示、浮动提示的底都是同一片柔光（`LauncherWindowMaterial(raised: true)` / `launcherFloatingSurface()`），透出当前游戏的画面；不用一整块实色。压在封面上的非游戏卡片用半透明底。
- 悬停提示只有一行时居中；折成两行以上就靠左、行距放开，各行差不多长，不剩一个孤字。
- 置灰的按钮：游标换成「禁止」（共用控件已带），不要自己画底、不走 `controllerButtonStyle`。
- 悬停提示只写按钮的名字，最多再加一句短的；说明长到要换两行，就该写在它打开的那一页里。
- 滚动区的边缘旁边没有分隔线时，用 `launcherScrollFade()` 淡出，不把一行从中间切断；内容自己的上下留白要比淡出宽。
- 一组里不是标准行的内容（输入框、说明）也套 `launcherRow()`，不然会和标题、分隔线错开。
- 下拉选单是「套用一组设置」这种动作时，按钮上写固定的名称（`LauncherDropdown(title:)`），补充说明放悬停提示；不要把名称塞成选单的第一项，还打着勾。
- 会执行动作的按钮都有外框（行里用 `LauncherSecondaryButtonStyle(size: .compact)`），不只放文字；打开网页的链接才用带下划线的文字。
- 滚动条不压在字上：内容贴满滚动区时，用 `launcherScrollContent()` + `launcherScrollGutter()` 给它留一条空白。
- 一块内容只有一条左缘：标题、说明、数字、按钮全部对齐；状态图标单独挂在左边，不让说明去对齐图标。
- 一个选项里也分层：名字在上，说明在它正下方、和名字的字对齐，按钮在行尾。说明不塞在名字右边。同一个选项内的行距小，选项之间的间距大，一眼分得出是几个选项。
- 有先后顺序的表单写成步骤：左边一个中性的编号圆圈，标题比选项大一级，内容缩进到标题下面。顺序之外的内容不编号，用一条线隔开。
- 不用用户动手的情况不和要动手的并排放，收进标题旁的 ⓘ，剩下的才宽松。
- 强调色只留给一件事：奶油色是「现在该点这里」，开着的开关、勾和进度也用它。选中的选项块用中性的浅底，分页用一条下划线，状态用绿 / 琥珀 / 红，金色只给 S 级优化。到处都亮，等于没有重点。
- 组标题已经带了图标或颜色，里面每一行就不再重复同一个标记。
- 「指着」和「选中」是两件事，要能同时看出来：鼠标指到和手柄焦点是亮白框，选中是勾（并排的选项块再加浅底）。
- 浮层和它下面那页是同一个色调，只亮一阶。页面偏蓝、浮层却是中性灰，看起来就像两套界面。
- 标题、细线、文字、行尾按钮共用同一条左右缘。一直看得见的底色或框不要伸出这条缘：线从里面开始、底色从外面开始，就是没对齐；只有指到时才出现的框可以往外伸。
- 琥珀色只说「要你处理」。正在进行是正常状态，用进度色。
- 进度是一条直的细条，放在它说明的字下面；不绕着图标画圆环：圆环抢图标，也难看出走了多少。
- 同一种东西在每页长得一样、宽度规则也一样：进度条都用 `LauncherProgressBar`，和同一栏的内容同宽。整页内容用 `Metrics.pageWidth` 限宽，大窗口里不拉成横跨全窗的一条。
- 信息密度可以高，但视觉层级必须清晰。

**交互**
- 复杂度留在底层，用户看到的尽可能简单；二级功能按需展开，不一次全摆出来。
- 动画从哪里进、从哪里出，要有空间连续性。
- 用户操作后立即有反馈。
- 日常操作保持克制，关键时刻可以有仪式感。
- 一页只有一颗主按钮，给用户最该做的下一步：失败页是「登录 / 重试」，返回、停止、取消都是次要按钮。手柄的确认键图标也只画在它上面。
- 一个状态只给一颗真有用的操作。两颗按钮里有一颗按了也解决不了，就不要并排让用户挑：同一个位置换成有用的那颗，下面用一句话写原因；条件不明时先给能查清楚的那颗。
- 同一个功能在不同页面用同一种排法和同一个组件（标题、说明、分隔线、行的顺序都一样），不各写一份。
- 截图和测试资料要带真的值，也要有一条特别长的：只看空值「—」看不出有值时会不会挤出去。长路径占满剩下的宽度、从中间省略。
- 不能点的主按钮退成中性灰，不留一块变暗的强调色；为什么不能点，在旁边写一句。
- 状态说一次就够：做完的页面不再保留步骤条、进度条；还没开始或没有内容的部分不放空卡片、空标题。
- 结果页只说一遍：做成了什么、为什么没成写在标题下面一行，下面的数字和说明不再重复它。

**文案**
- 标题写的条件要和实际一致：必须选的不标「可选」，已经做完的不和「还没做」摆在一起而不解释。
- 说人话，一句话只表达一个意思；不要 PRD 腔、工程师腔、咨询报告腔。
- 不向普通用户解释内部架构和技术实现；用户要的是结果，后台处理尽量无感。
- 能删掉 30% 的文案，就继续删。标题、行名、按钮不重复说同一件事；按钮只写动作。
- 按钮文字只留「动作 + 必要的对象」，不带括号附注、原因、当前状态。补充信息要看它有多重要：可有可无的放 tooltip，不看就会选错的写在按钮旁边的正文，按钮已经说清楚的就不加 tooltip。
- 改短按钮后，把引用这个按钮名的说明、报错、文档和各语言翻译一起改，用户按说明要找得到它。
- 会造成数据丢失、影响隐私或要用户做决定的话不能删，只能写得更短更清楚。

**产品**
- 功能可用只是基本要求；整个产品只有一套设计语言，同一个概念只用同一种控件。
- Demo 尽可能用真实的产品交互。
- 用户一辈子只看一次的 Onboarding，也值得打磨四五个版本。

## 1. Pick the Right Theme Component & Token

| UI Surface | Shape (`ButtonShape`) | Size (`ButtonSize`) | Style / Component |
| --- | --- | --- | --- |
| Main window toolbar status / task pills | `.capsule` | `.compact` (`30 pt`) | `LauncherSecondaryButtonStyle(size: .compact, shape: .capsule)` |
| Home Hero primary / secondary actions | `.capsule` | `.hero` (`52 pt`) | `ConsolePlayButtonStyle()` / `ConsolePillButtonStyle()` |
| Sheets (update popup included), settings, forms, cards, console panels | `.rounded` (`r = 10`) | `.regular` (`36 pt`) | `LauncherPrimaryButtonStyle()` / `LauncherSecondaryButtonStyle()` |
| Inline action on an option / list row (inside a sheet or form) | `.rounded` | `.compact` | `LauncherSecondaryButtonStyle(size: .compact)` |
| Full pages: welcome, job, result and failure | `.capsule` | `.regular` (`36 pt`) beside the text; footer bar `.prominent` (`48 pt`) | `LauncherPrimaryButtonStyle(capsule: true)` / `LauncherSecondaryButtonStyle(capsule: true)`; `prominent: true` is a capsule already |
| Switching pages inside a sheet | Underline | `36 pt` | `LauncherTabs(options:selection:idPrefix:symbols:choose:)` in the header, icon + text |
| Choosing one value in a setting row | `.rounded` | `36 pt` | `LauncherSegmented` |
| Group of rows | No box | — | `LauncherSection` / `CardGroup`, rows with `.launcherRow()` inside `.launcherList()` |
| Options side by side | `r = 14` | — | `.launcherTile(selected:)` |
| Something the user must read or act on | 3 pt bar on the left | — | `.launcherNotice(_:)` |
| Progress | Straight bar | `4 pt` | `LauncherProgressBar(value:tint:)`, under the text it describes |
| Busy, amount unknown | Ring | `16 pt` | `LauncherSpinner(size:color:)`; the system spinner is dark grey on this background |
| Anything done in order | Number circle, thin line, indented content | `24 pt` mark | Form: `LauncherFormStep`; instructions: `LauncherGuideSteps`; otherwise `LauncherStep(_:state:last:gap:content:)` |
| Extra detail nobody has to read | ⓘ beside the title | — | `LauncherInfoTip(text:id:)` |
| Page and sheet background | — | — | `LauncherWindowMaterial()`, once per window |
| Square icon button (forms / popovers / list rows) | `.rounded` | `36×36, r=10` or `28×28, r=10` | `LauncherIconButtonStyle(size:cornerRadius:)` |
| Circular icon button (toolbar / Hero / sheet `×`) | Circle | `32` / `40` / `52` | `ConsoleIconButtonStyle(size:backgroundless:accent:)` |
| Status / version / `BETA` pill tags | `.circular` capsule | `18–24 pt` | `LauncherBadge(_:...)` |
| Switch / Checkbox / Standalone Radio | — | — | `LauncherSwitchStyle()` / `PadToggleStyle(.checkbox)` / `LauncherRadioRow` |

### Theme tokens: names, never numbers

Views use the names below; the values live only in `LauncherTheme.swift` / `LauncherPalette.swift` and are listed in `launchers/macos/frontend/DESIGN.md`. `LauncherStyleTests` scans the sources and names the line that writes a raw font size, colour, radius, icon size, or off-scale spacing.

| Need | Token | How to choose |
| --- | --- | --- |
| Text | `TypeStyle` | By role (page title, sheet title, section, body, detail, caption), never "one point bigger". Same size, different weight of information: change the tone, not the size |
| Text tone | `Colors.text / secondary / tertiary / disabled`, `onAccent` | What must be read / what explains it / what can be skipped |
| Fill and line | `Colors.card / control / hover / active`, `divider / border / borderStrong` | Between rows use `divider`; under a section title use `border` |
| Pointed at | `Colors.focus` | Hover, gamepad focus and the field being typed in; never for "selected" |
| Running | `Colors.progress` | Never amber |
| Status | `LauncherPalette.ready / warning / danger` | Never the system orange, yellow, green or red |
| Space, corner, icon | `Space`, `Radius`, `IconSize` | Snap to the nearest step. If nothing fits, question the layout before adding a step |
| Depth | `launcherFloatingShadow()`, `launcherArtShadow()` | Only things that float, and artwork. Cards in the page have no shadow |

> All button heights, horizontal paddings, fonts, icon sizes, icon spacings, and min widths come from `LauncherTheme.buttonSpec(_:primary:)`. To restyle the entire app, edit `LauncherTheme.swift` instead of individual views.

## 2. Standard Layout Patterns

### Side-by-Side Buttons (Footers & Confirm Pairs)
Place side-by-side actions in a standard `HStack` using uniform horizontal padding (`LauncherTheme.buttonSpec`) and natural label width — do not force equal widths, so long localized labels (French / Spanish / Japanese) never overflow or clip:

```swift
HStack(spacing: LauncherTheme.Space.medium) {
    Button(loc.t("s2arm.env.recheck")) { model.checkEnvironment() }
        .controllerButtonStyle(LauncherSecondaryButtonStyle())
    Button(loc.t("launch.done")) { dismiss() }
        .controllerButtonStyle(LauncherPrimaryButtonStyle())
}
```

### Wrapping Multi-Button Action Rows (Long Labels)
When a row can contain 2–4 buttons with long localized text (e.g. failure recovery actions), use `LauncherFlowRow` instead of `HStack` so buttons wrap cleanly instead of clipping icons or truncating text:

```swift
LauncherFlowRow(spacing: 12, rowSpacing: 12) {
    Button { retry() } label: { Label(t("phone.retry"), systemImage: "arrow.clockwise") }
        .controllerButtonStyle(LauncherPrimaryButtonStyle(size: .prominent))
    CopyReportButton(model: model, gameID: id, operations: ops, fallback: msg, size: .prominent)
}
```

### Capsule Badges (`有新版`, `BETA`)
Always use `LauncherBadge` (which uses `Capsule(style: .circular)` and integer height) rather than a hand-drawn `Text(...).overlay(...)`:

```swift
LauncherBadge("BETA", foreground: Self.gold, background: .clear,
              border: Self.gold.opacity(0.55), font: LauncherTheme.TypeStyle.badge,
              tracking: 1.4, horizontalPadding: 8, height: 20)
```

## 3. Hard Rules (Never Violate)

1. **Never mix shapes or heights in the same row**: Every button in one `HStack` / `LauncherFlowRow` must use the same `ButtonShape` (all `.rounded` or all `.capsule`) and the same `ButtonSize`.
2. **Never use the default `Capsule()`, not even for a fill** (it is `.continuous`): at small heights (18–36 pt) macOS draws vertical straight-line artifacts at its left/right ends. Use `LauncherBadge` for tags, `LauncherControlShape` for buttons, otherwise `Capsule(style: .circular)`; draw borders with `.strokeBorder`, not `.stroke` (which is centred on the edge and gets clipped). `LauncherStyleTests` scans the launcher sources and fails on either mistake.
3. **Never force `.fixedSize()` on buttons and never truncate button text**: Every square or capsule button uses its natural content width plus uniform horizontal padding from `LauncherTheme.buttonSpec(_:primary:)` (no `.fixedSize()`). Wrap multi-button long-label rows with `LauncherFlowRow`. Verify all 6 UI languages (`zh`, `zh-Hant`, `en`, `ja`, `es`, `fr`) at minimum window width.
4. **Never hand-roll button chrome or `LauncherHeroActionLabel`**: Always pass `Label(title, systemImage:)` into `LauncherPrimaryButtonStyle` / `LauncherSecondaryButtonStyle` so `LauncherLabelStyle` governs icon slot and spacing uniformly.
5. **Never apply a capsule `.clipShape` outside a button style**: Pass `shape: .capsule` so `PadRingShaped` reports `.infinity` to the gamepad focus ring.
6. **Always register interactive controls for gamepad navigation**:
   - Use `.controllerButtonStyle(...)`, `PadToggleStyle(.checkbox)`, `LauncherRadioRow`, or `LauncherSwitchStyle()` — never raw `.buttonStyle(...)` (mouse-only exceptions must use `.controllerExcluded(...)`). Note: checkboxes where left/right D-pad must stay reserved for navigation (such as `SGradeCard` `export.sgrade.toggle`) use `.toggleStyle(LauncherCheckboxStyle())` + `.controllerControl(id:activate:)` instead of `PadToggleStyle(.checkbox)`.
   - Custom `.plain` cards/rows/chips must declare `.controllerRingRadius(r)` matching their container corner radius.
   - The focus ring follows the control's own outline: round controls (icon buttons, ⓘ, ?, pad keys) use `.infinity`, fields and rows their own corner radius. A `.plain` control that reports no radius gets a padded box meant for bare text only; around anything with a visible shape it reads as a double frame and overlaps neighbours.
   - Every enabled control must be reachable and leavable with the D-pad alone. Check by walking, not by reading code: start from the default focus, try all four directions from every control you reach, and compare with the full list. Usual causes: a tooltip or decorative window taken for the active window, unregistered native controls (text fields, links, menus) skipped inside a scroll view, and moving into a selectable row that changes the page.
   - Text fields use `LauncherTextFieldStyle()`; it registers the field and A opens the on-screen keyboard. Give it an id with `.controllerID(...)`.
   - Never produce double focus borders (solid cream controls use `outset: LauncherTheme.Focus.creamOutset`; dark/bordered controls use `outset: 0`; `LauncherRadioRow` uses `outset: 0`).
   - Every sheet uses the shared parts instead of its own paddings: a fixed title, content that scrolls or adapts, a fixed action bar; content fades at the edges rather than being cut through text.
   - Do not label a control whose own options already say what it is, and do not repeat a section title in its only row.
   - Every sheet / popover / inner sub-layer must handle `B` via `.controllerShortcut(.back)` or `.controllerBackAction(...)` without falling through to `Esc` beep.

## 4. General UI Principles

Apply these to any screen, not only the ones they were learned on:

1. **Transient UI never moves content.** Notices, progress and errors float over the page. Nothing already on screen may shift, resize or change colour when they appear or go away.
2. **One primary action per group.** If two buttons look equally important, neither is. Show state such as "needs attention" with a small mark in one consistent place, not with a second primary colour.
3. **Say things once.** A tooltip adds what the control does not already show: the name of an icon-only control, or a short explanation. If it would only repeat the visible label, leave it out. Separate a tooltip's title from its body visually.
4. **Short label, detail on demand.** Keep the label to the action itself; put the rest in one plain sentence elsewhere.
5. **Actions look like actions and sit with what they act on.** Give them a visible button shape, keep them on the row of the option they belong to, and line up the edges of repeated controls.
6. **When space runs out, simplify in order of importance.** Collapse the least important label to its icon first. Never clip, overlap or push a control onto a stray extra line, and keep the full name reachable by hover and accessibility.
7. **Late content arrives gently.** Keep the waiting state close to the resting look, then fade the real content in. Every animation respects Reduce Motion.
8. **Leave room for what floats.** Keep enough free space where notices appear, so at the smallest window size they do not sit on a button.
9. **Decoration never takes input.** An overlay on a working control must let clicks, focus and hover through.
10. **Let the theme decide sizes.** Use the shared style's defaults; do not write heights, widths or fonts into a feature view.
11. **Group by distance.** Things that belong together sit closer than things that do not; a control sits next to what it changes, and a destructive action stands apart from the everyday ones.
12. **Measure text with the control that draws it.** A size computed another way can be a point short and wrap a two-word label.
13. **Fix the whole class.** When one screen breaks a principle, look for the same pattern elsewhere and fix it together.

## 5. Visual Verification Workflow

When changing UI styles, spacing, or button layouts:
1. Render the affected SwiftUI view(s) across all 6 languages (`zh`, `zh-Hant`, `en`, `ja`, `es`, `fr`) at minimum window width via `NSHostingView` + `NSWindow` + `TestPixels.render` (fixed 2× scale, independent of the attached display; same pattern as `SettingsLayoutTests.swift`) and inspect **BEFORE vs AFTER** side-by-side comparison images.
2. Verify visually:
   - No square + capsule or height mismatch in any row
   - No vertical straight-line artifacts on capsules/badges
   - No icon overflow, clipping, or truncated button text in any language
3. For anything that appears, disappears or animates, compare the frames before, during and after: the rest of the page must stay put.
4. Make the pictures honest before judging them. An off-screen render is transparent: put it on the app's real background (`LauncherWindowMaterial()`), not on a grey stand-in, or viewers that drop the alpha channel turn faint fills into solid blocks and soft shadows into thick rings. A missing icon in a picture means the test could not find the resource: load images through one shared loader that also works outside the app bundle, and do not explain the gap away. Freeze entrance animations in renders (`LauncherMotion.still`), or a picture may catch a half-drawn state. Before calling something broken, look at the same picture from before the change: scroll views and system materials often come out blank off-screen.
5. For a second opinion from a person or a model, review one screen at a time, give both the picture and its source files, state what is already decided, and ask for location, problem, exact fix and severity. Weigh every answer against the design system; do not apply them blindly.
6. Images do not prove behaviour. Click, hover and resize the real app before calling it done.

## 6. Keeping This Skill Synchronized (Mandatory)

Whenever you add, change, or deprecate any Theme Style token, reusable UI component, button/badge rule, or gamepad focus convention:
- **Update `skills/macos-launcher-theme-ui/SKILL.md` in the same PR** so every AI agent and contributor follows the exact same specification without drift.
- Keep Traditional Chinese (`zh-Hant`) UI strings aligned with Simplified Chinese (`zh`) and verify all 6 languages (`zh`, `zh-Hant`, `en`, `ja`, `es`, `fr`) have no truncated button text or hardcoded single-language labels.

## 7. Key Source Files

- [LauncherTheme.swift](../../launchers/macos/frontend/Sources/NXLauncher/LauncherTheme.swift): `TypeStyle`, `Colors`, `Space`, `Radius`, `IconSize`, `ButtonShape`, `ButtonSize`, `buttonSpec`, `Focus`, `LauncherPrimaryButtonStyle`, `LauncherIconButtonStyle`, `LauncherLabelStyle`, `LauncherFlowRow`, `LauncherBadge`
- [LauncherSurface.swift](../../launchers/macos/frontend/Sources/NXLauncher/LauncherSurface.swift): `LauncherWindowMaterial`, `LauncherGlow`, `LauncherSection`, `LauncherTabs`, `launcherRow`, `launcherList`, `launcherTile`, `launcherNotice`
- [LauncherStyles.swift](../../launchers/macos/frontend/Sources/NXLauncher/LauncherStyles.swift): `LauncherSecondaryButtonStyle`, `LauncherSwitchStyle`, `LauncherRadioRow`, `LauncherSegmented`, `LauncherSlider`
- [ConsoleButtonStyles.swift](../../launchers/macos/frontend/Sources/NX2Apple/ConsoleButtonStyles.swift): `ConsolePlayButtonStyle`, `ConsolePillButtonStyle`, `ConsoleIconButtonStyle`
- [LauncherPadNavigation.swift](../../launchers/macos/frontend/Sources/NX2Apple/LauncherPadNavigation.swift): `LauncherPadRing`, `PadRingShaped`, `B`-key layering
