# 给 AI 代理的说明（S2Arm）

你在为 S2Arm 开发：把 Switch 游戏零配置移植到 iPhone / Mac / 安卓 / 鸿蒙。动手前按顺序读：

1. [CONTRIBUTING.md](CONTRIBUTING.md)：如何贡献、分支、提交、安全规矩。
2. [docs/贡献指南.md](docs/贡献指南.md)：开发流程、代码风格、测试要求。
3. [docs/贡献者开发测试套件.md](docs/贡献者开发测试套件.md)：**四步闭环**——自查（一条命令出标准化报告）→ 自纠（按症状查 `docs/排查/` 手册）→ 自修 → 提 PR 与回报。
4. [skills/s2arm-rootfix/SKILL.md](skills/s2arm-rootfix/SKILL.md)：**修任何问题前先加载**——先量再猜、修机制不修症状、对齐 Ryujinx 真值、先红后绿、负对照、报射程；按症状再加载 `skills/gfx-triage/` 或 `skills/native-triage/`。
5. 改手柄（一代 Joy-Con 的按键 / 摇杆 / 体感 / 颜色）：没有实物也能测，用真机录制重播，读 [runtime/tests/fixtures/joycon1/README.md](runtime/tests/fixtures/joycon1/README.md)，跑 `make native-test-joycon1_replay`。
6. 改 `android/` 下的文件：再读 [android/AGENTS.md](android/AGENTS.md)（安卓只做直连、尽量不与 iOS 分叉）。
7. 改任何面向玩家的界面、动画或文案：先读 [skills/macos-launcher-theme-ui/SKILL.md](skills/macos-launcher-theme-ui/SKILL.md) 第 0 节「审美与产品标准」（各平台通用）；改 Mac 启动器再照其余各节做。

玩家操作原则（不做防御性拦截；适用于启动器、App、安装程序、更新器里所有面向玩家的流程）：
- 玩家主动发起的操作，只有**物理上做不下去**才停；停下时说人话，并给出下一步怎么办。
- 认得出的风险：在页面上讲清后果，让玩家确认后**继续做**，不替玩家拒绝。
- 认不出、拿不准的情况：直接做，日志里记一笔，不拦。
- 新加预检、门槛之前先问一句：「这是玩家能理解、能自己选的风险吗？」是，就改成讲清后果加确认；物理上做不下去，才允许挡。
- 外部 PR 评审照这条挑拦截：新加的「不让做」要么能证明物理上做不下去，要么改成讲清后果加确认。
- 合入门禁等维护方内部流程不在这条原则范围内。

必须遵守：
- 不直接推 `main`，只提 PR；只改 issue 写明的目录。
- **分支要短**：一个 PR 只做一件事，目标几小时内合入；做不完就拆成几个能各自验收的 PR。
- **main 红了先修 main**：你的合入弄红了 main，当轮修；修好前不往同一块堆新改动。
- **贡献者**提 PR 前跑 `bash tools/contrib_check.sh`，把摘要贴进 PR 描述（详见 [CONTRIBUTING.md](CONTRIBUTING.md) 验证改动章节）。
- 游戏文件、密钥、存档、资源包不进仓库、不进 PR / 评论。
- 通用层零专用配置：不写死游戏地址、不按函数名拦截游戏 SDK（例外只有两项：直连前端接管三类图形 API 取函数入口；直连档包装 gralloc 句柄导入 nvgr_import_nvrmsurface 这一个名字——调用方不查返回值、失败时把没写的输出当句柄用，宿主只能在这个导入上把输出置空，见 android/native/nvn/nvgr_import_guard.c）、未实现的服务一律报红，不返回成功兜底。
- 评论与 PR 用中文写清：问题、改动、实际验证、限制。
- 性能类改动给读数：先有全账再动手，能耗至少 3 局取中位并标热状态 / 充电，A/B 一次只差一个变量，读回 / 同步类以真机为准。读数格式用「期望 → 真结果」对位表。
- 踩到新坑或得到新的经验结论，写进 **PR 正文**（现象 → 根因 → 实验数据（期望 → 真结果，注明设备 / 包号或提交号 / 局数）→ 做法）或改动处的**代码注释**；只写客观事实，不写主观判断、感想和过程叙述，没有读数支撑的不写。不另建经验 / 复盘类文档：仓库不收这类内部过程文档。
