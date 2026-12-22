# 一代 Joy-Con 信号录制

产物、格式与怎么用来测试，见 `runtime/tests/fixtures/joycon1/README.md`。这里只讲怎么录（需要 macOS 与实物）。先退出 S2Arm 和游戏；程序会一步步提示，不限时，没反应的键按 Enter 跳过。

| 命令 | 手柄状态 | 产物 |
|---|---|---|
| `bash tools/joycon1_capture/capture.sh hid` | 左右都连着 | `left.hid`、`right.hid` |
| `bash tools/joycon1_capture/capture.sh gc` | 左右都连着 / 只连左 / 只连右，各一次 | `pair.gc` / `left.gc` / `right.gc` |
| `bash tools/joycon1_capture/capture.sh list` | 任意 | 只列出看到的手柄 |

- 会覆盖同名录制档。要存到别处：先编译，再直接跑 `build/tests/joycon1_capture hid <文件夹>`。
- 补录：`JC1_ONLY=home,l capture.sh gc` 只问这几步，写成 `<状态>.redo.gc`，再手工替换原档里同名的 `step` 段。中断后接着录：`JC1_RESUME=left`（从第一轮摇杆开始）、`left-simple`（从第二轮开始），右只同理。
- 只读手柄的存储，不写。不读序列号，设备信息里的蓝牙地址写成 0。
