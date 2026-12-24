# Mac 启动器界面规范

首页的深色画布、Manrope 字体和暖白色操作是整套界面的基准。工具窗口使用系统毛玻璃，卡片只增加轻微的明暗分层，保留首页背景的颜色与层次。

## 唯一入口

`Sources/NXLauncher/LauncherTheme.swift` 管理间距、字号、颜色、圆角、窗口尺寸与通用组件。`LauncherStyles.swift`、`LauncherCard.swift` 和 `LauncherDropdown.swift` 消费同一套 token。页面不再自行选择胶囊或矩形下拉框，也不在共享控件外叠加另一套宽度。

| 用途 | 规范 |
|---|---|
| 设置窗口 | 首选 820 × 700 pt，按当前屏幕可用空间收缩 |
| 表单 / 简短确认 | 首选 680 / 560 pt 宽，高度按内容或页面用途确定 |
| 页面左右边距 | 32 pt |
| 分组间距 | 24 pt |
| 普通控件高度 | 36 pt |
| 设置行的操作 | 下拉框 220 pt；按钮跟着文字宽，右边缘对齐 |
| 摇杆组合操作列 | 40 pt 说明、40 pt 开关、124 pt 下拉框，间距共 16 pt |
| 出包页底栏操作 | 主次按钮均为 48 pt 高，使用各自按钮样式的突出尺寸 |

### 主题系统

界面代码只写名字，不写数字；`LauncherStyleTests` 会扫源码，直接写字号、颜色、圆角、图标大小或档位外的间距都会报出是哪一行。需要新的值时，先看能不能归到已有的一档，真归不进再改主题。

| 类别 | 名字与值 |
|---|---|
| 大字 `TypeStyle` | `display` 44、`hero` 36，bold；`heroField` 36 是系统字体，只给就地改名的输入框 |
| 标题 | `page` 28、`title` 22、`panelTitle` 18、`card` 16，bold；`section` 14 semibold |
| 正文 | `lead` 16、`body` 14、`detail` 13、`caption` 12；13 和 12 另有 `…Strong`（semibold），小字只有这两种粗细 |
| 控件与标记 | `buttonLarge` 16、`button` 13、`buttonSmall` 12、`badge` 11，semibold；`micro` 11 |
| 等宽 | `code` 22（要抄写的代码）、`log` 12 |
| 文字深浅 `Colors` | `text` 94%、`secondary` 72%、`tertiary` 50%、`disabled` 32%；亮色底上用 `onAccent` |
| 填充 | `card` 4.5%（并排的选项）、`control` 6.5%、`hover` 11%、`active` 16%（按下和选中） |
| 线 | `divider` 6%（行与行之间）、`border` 10%（标题下、控件外框）、`borderStrong` 20%（叠在图上） |
| 指到和焦点 | `focus` 92% 白：鼠标指到、手柄焦点、正在输入的框都用它；亮的是能点的控件，整行就是按钮（展开、勾选）时才整行亮；置灰的控件换「禁止」游标；选中靠勾选框 / 圆点，并排的选项块再加 `active` 底色，不靠框 |
| 强调 `LauncherPalette` | `cream` 只给主按钮、打开的开关、选中的勾和进度（`Colors.progress`）；主按钮不能点时退成中性灰；行首图标用 `secondary`；列表行选中只看勾选框，不垫底色（底色会比分隔线宽，看起来没对齐） |
| 状态 | `ready` 做好了、`warning` 要用户处理的事、`danger` 出错；正在进行用进度色，不用琥珀；不用系统的橙黄绿红 |
| 金色 | `gold`、`goldLight`、`goldDeep`、`goldSheen`，只给 S 级优化 |
| 间距 `Space` | 4、8、12、16、20、24、32、48；6 只用在图标和它的文字之间 |
| 圆角 `Radius` | `small` 6、`control` 10、`card` 14、`large` 20；胶囊用 `Capsule(style: .circular)` |
| 图标 `IconSize` | `tiny` 10、`small` 12、`button` 14、`row` 18、`status` 22、`large` 32（空状态，全站最大） |
| 阴影 | `launcherFloatingShadow()` 给浮层，`launcherArtShadow()` 给封面和压在背景图上的内容；页面里的内容不加阴影 |

游戏封面、手柄示意图、品牌徽标和首页的主操作保留各自的内容比例，不套用普通设置控件的尺寸。

## 布局与交互

- 页头、滚动内容、底部操作栏分层；标题和操作栏固定，只有中间内容滚动。页头用 `launcherSheetHeader()`、滚动内容用 `LauncherSheetScroll`、不滚的内容用 `launcherSheetBody()`、底栏用 `LauncherSheetFooter`，不各写各的边距：上下各一条细线、和弹窗同底色；滚动内容在边缘淡出，不把字和按钮从中间切断；主按钮在底栏最右；标题下最多一句说明，其余放底栏左侧（`LauncherSheetNote`）或内容里；弹窗内切换页面一律用 `LauncherTabs`（图标 + 文字，下面一条线，和首页分类同一个样子），放在页头里；`LauncherSegmented` 只用在设置行里选一个值
- 弹窗和页面的说明、版本、路径都在标题下面自成一行，放不下就折行，不截断（页面用 `LauncherHeadingLine`）；会不停换字的阶段名固定一行，下面不跟着跳
- 一组内容 = `LauncherSection` / `CardGroup`：组标签（`launcherLabel()`，12 半粗、淡灰，比行名小且淡）、一条细线、平铺的行，不画外框。行用 `launcherRow()`，外面套 `launcherList()`，文字和标题左边对齐，指到时的亮框往两侧伸出去；标题线下的第一行不再画线，不叠出两条；无状态图标时不保留空列
- 并排的选项（安装方式、出包平台）用 `launcherTile()`；要用户处理的话用 `launcherNotice()`，左边一道色条，不画框
- 进度一律是直条 `LauncherProgressBar`，放在它说明的那行字下面，和同一栏内容同宽，整页时最宽 `Metrics.pageWidth`；不画圆环。只有「在忙、没有进度」的小图标可以转圈
- 浮动提示在右上，和搜索那排右缘对齐，浮在内容上面；出现和消失时下面什么都不动
- 说明区允许换行，路径单行从中间省略，完整路径与选项可通过悬停或辅助功能读取
- 普通按钮和主要按钮共用高度、圆角、字号及图标间距，通过颜色表达主次
- 下拉列表由当前窗口持有，选择后关闭，不能出现在后面的主窗口
- 开关保留标准辅助功能语义；滑块支持鼠标、键盘、手柄和系统辅助功能调整
- 键位录入与清除是两个独立按钮，清除后只移除当前按键的绑定
- 首页搜索在控制栏内以 0.24 秒动画展开和收起，遵循减少动态效果设置；收起保留查询，清除后继续输入，Escape 或手柄 B 收起
- 首页窄于 1000 pt 时分组使用 40 pt 图标按钮并保留悬停与辅助功能名称，避免展开搜索后文字换行
- 首页按全部、已就绪、最近和收藏顺序切换游戏列表，已就绪只展示可在 Mac 直接启动的游戏
- 搜索框提供清除入口与可读的占位文字，输入框显示焦点边框
- 首次签名引导按步骤排版，Team ID 单独成区；填过 Team ID 后仍可收起引导
- 签名子区只缩进左侧，身份选择框和引导卡片的右边缘与父选项对齐
- 打开引导项目失败时在该操作旁显示原因，避免把错误写进其他窗口
- 确认页和升级列表使用有最小可见高度的滚动阅读区，短内容按实际高度排版，长内容不挤走操作按钮
- 手柄焦点按窗口和下拉菜单隔离；方向导航先将下一项完整滚入视口，再绘制焦点框，滚动或缩放后按实际裁剪边界更新
- 方向键要走得到页面上每一个能用的控件，也走得开：ⓘ 弹出的说明浮窗不接管手柄；输入框用 `LauncherTextFieldStyle`（自己登记，按 A 打开屏幕键盘）；从别处回到首页卡片那一排，落在选着的那张
- 焦点框贴着控件自己的外形：圆的配圆框，整行和方块配同一圆角；ⓘ 和标题的间距用 `Space.info`，图标和小标题的字一样高
- 逻辑 A 操作当前焦点；弹窗底栏显示主玩家映射后的实体 A / B / X / Y 图标，Menu / Options 保留直接提交的别名，禁用按钮不响应快捷键
- 按键图标跟随玩家分配中的主手柄；未设置时 PS / Xbox 下方确认、右侧返回，四键修改收在手柄弹窗的浮层（玩家行最右边的四键方钮打开，键盘不显示，同齿轮选单画在面板里、不改面板高度；开着时手柄方向键只在浮层里移动，改了立刻生效，B、Esc 或点外面关闭并回到方钮）：上方「四键布局」选单列默认 / Switch 布局（任天堂手柄为 Xbox 布局）/ 自定义，四键不等于前两种时自动显示自定义；所有非 Switch Pro / Joy-Con 手柄共用一份设置，Switch Pro / Joy-Con / Switch 2 手柄共用另一份独立设置；点击玩家行只改变实体键帽外观，两侧键帽和下拉选项按实物颜色、轮廓与反光绘制；屏幕键盘逻辑 B 放弃输入，右扳机键（RT / R2 / ZR）提交，返回后恢复原控件焦点
- 统一四键配置原子写入 `pad-order.face.json`，schema 2 的 `mapping` 保存一份排列，schema 1 按 PS、Xbox、其他顺序迁入首份已保存配置；启动器操作、提示和 Mac 游戏所有玩家共用此排列，游戏在输入边界只映射一次，其他按键与键鼠配置保留
- 游戏内长按 L3 + R3 一秒切换四键半透明对照，显示实际主手柄的 PS / Xbox / Switch 键帽及当前映射；失焦或断开时收起，浮窗不接管鼠标
- 手柄提示仅在系统手柄或 Switch 专用通道已连接时显示，断开后隐藏且不保留图标占位；一个按钮只显示一个主快捷键图标，返回别名仍可使用
- 确认键操作当前焦点组件，右扳机（PS R2 / Xbox RT / Switch ZR）执行确认、完成、保存、准备和启动；可登记的原生确认框遵循同一规则，Menu 不再提交。多任务页面的行内启动动作需先聚焦，再按右扳机；下拉层、子窗口及禁用动作不穿透父页。系统文件选择器沿用 macOS 的操作方式
- 手柄设置选中 X / Y / A / B 时隐藏手柄绑定下拉框；四键由顶栏手柄弹窗统一管理，所有玩家共用。其他按键的绑定列表对所有玩家排除实体四键，键盘与鼠标仍按玩家分别设置
- 出包页不放左上角返回按钮，右下角并列取消与开始出包；取消对应逻辑 B，开始出包聚焦后按逻辑 A，也可按 Menu / Options 直接提交
- 出包页上方内容最多 1120 pt 宽并靠左，与底栏共用 48 pt 左边距；窄窗口按可用宽度收缩，弹窗底栏共用 32 pt 横向、16 pt 纵向内边距

### 选项和步骤

- 步骤全站只有一种样子（`LauncherStep`）：编号圆圈加细线。引导页直接用它，照着做的说明用 `LauncherGuideSteps`，有先后的表单用 `LauncherFormStep`（标题比选项大一级，内容缩进）；不属于这个顺序的一组不编号，用细线隔开。
- 一个选项：名字在上，说明在下并和名字的字对齐，按钮在行尾；选项之间用 `Space.large`，选项里面用 `Space.xSmall`。
- 转圈用 `LauncherSpinner`。窗口模式下左上角是系统的红绿灯，字标排在它后面；全屏时没有红绿灯，字标回到和内容同一条左缘。

## 材质

主窗口和 `launcherSheet()` 都用 `LauncherWindowMaterial`：选中游戏的封面取色模糊成一层柔光，没有封面时是默认的深蓝柔光。底是不透明的，柔光最亮处有上限（`LauncherGlow`），封面再亮，上面的字也看得清。页面不另铺底色，也不在每行叠加模糊层；只有浮在内容上的提示和下拉列表用系统材质。没有封面的格子和首页的 S2Arm 卡用 `LauncherPalette.emptyArt`，跟这层柔光同色系，不用中性灰黑。

清晰的封面只给首页当背景；别的整页（出包、手机作业、结果）都用柔光，字不和画面打架。

浮在上面的一层（下拉、选单、浮动提示、四键布局）用 `launcherFloatingSurface()`：同一套柔光再亮一阶。独立窗口里的面板和悬停提示拿不到页面的环境值，改读 `LauncherGlow.current`，画的还是当前这款游戏的柔光；`LauncherPalette.raised` 只做它们的底色。不用中性灰和系统材质；系统材质只给压在封面上的首页按钮和搜索框。

背景是柔光的整页（引导、总控台、出包、手机作业、结果）一直有淡淡的流动光（`DriftingGlow.quiet`）；首页有清晰封面时静止，只在抓封面时动。窗口不在前面时暂停。几团柔光慢慢流动，加细小光点，亮度低于静止画面的标题；开了「减少动态效果」就静止、不出光点。

这与 Apple 对[窗口内容材质](https://developer.apple.com/design/human-interface-guidelines/materials)及[自定义玻璃控件](https://developer.apple.com/documentation/swiftui/applying-liquid-glass-to-custom-views)的分层建议一致。

## 文案

说明用一句简洁的话表达，末尾不加中文或英文句号。必要的步骤使用编号，不把长段说明、输入框与多个操作挤在同一行。共享说明修改 `../../shared/experience.v1.json` 或 `../../shared/game_settings.v1.json` 的实际来源；Mac 私有文案修改 `l10n/zh.json` 和 `l10n/en.json`。

作业层返回的说明在展示时去掉末尾句号，原始数据与日志保留原文。文件路径、版本和技术标识按原样显示。

## 验证

在仓库根目录运行：

```sh
swift test --disable-sandbox --package-path launchers/macos/frontend --filter SettingsLayoutTests
bash launchers/macos/test_controller.sh
bash launchers/macos/test.sh
python3 launchers/macos/prepare_build.py
build/venv/bin/python3 launchers/macos/build_app.py
bash tools/contrib_check.sh --base origin/main
```

`SettingsLayoutTests` 使用原创、无游戏资源的夹具，检查中英文页面尺寸、操作边界、下拉选择、键位清除与保存、滑块调整、签名引导和文案规则。首页搜索还检查输入框属于原窗口、展开不新增窗口、查询保留、清除后保持展开，以及四种宽度下控制栏不越界或换行；签名布局在两种宽度下核对父子右边缘。前端测试已接入 `launchers/macos/test.sh`，独立核对发现数与完成数。设置 `S2A_SETTINGS_SHOTS` 可输出真实 SwiftUI 窗口截图；截图不代替交互测试。新增页面或变体时一并检查禁用、加载、失败、长名称与滚动状态。
