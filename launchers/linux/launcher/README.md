# Linux 启动器（x86_64，Avalonia）

这是 Windows 启动器 `launchers/windows/launcher` 的 Linux 副本（方案 B）：页面、布局、颜色、字体、共享文案全部复用，**不重画 UI**；只替换宿主层。

## 目录

```
App/       Avalonia 页面（从 windows/launcher/App 复制）
Protocol/  作业协议与进程启动（从 windows/launcher/Protocol 复制）
Runtime/s2arm_env.sh  Linux 作业环境（PATH / S2A_ENGINE / Darling / Metal）
S2Arm.Linux.csproj
```

## 明确不做的事

- 不改 `launchers/windows` 或 `launchers/macos`。
- 不在 Linux 上编译 iOS 程序：iOS 壳仍来自发布包 `Shell/`，游戏镜像由 `ios/embed.py` 纯 Python 写。
- 不把 Apple Metal 工具链打进安装包：在设置里一键下载。编译着色器用的是苹果的工具。

## 宿主差异

| 能力 | Windows | Linux |
|---|---|---|
| 作业启动 | `cmd.exe` + `s2arm_env.cmd` | `/bin/sh` + `s2arm_env.sh` |
| 私有目录 | `%LOCALAPPDATA%` | `$XDG_DATA_HOME/S2Arm` |
| 默认库 | `%USERPROFILE%\\S2Arm` | `$HOME/S2Arm` |
| 打开文件夹 | `explorer.exe` | `xdg-open` |
| 更新 | NetSparkle | 暂不启用；后续接 AppImage / updater |
| 装机 | Impactor Windows | Impactor Linux AppImage / `plumesign-linux` |
| 离线着色器 | Metal Developer Tools | Darling + Apple Metal Toolchain（一键下载） |

## 同步规则

改 `App/` 或 `Protocol/` 里的 UI / 协议时，必须同时改 Windows 同文件；这份副本只允许存在宿主层差异（`EnvironmentProbe`、`LibraryPaths`、`PrivateJobRequest`、`LibraryDrivePicker`、`LauncherReveal`、`UpdateClient`、`ControlCommands`、`*Impactor*`）。稳定后再合并回共享 UI 库。

## 构建

```sh
dotnet publish launchers/linux/launcher/App/S2Arm.Linux.csproj -c Release -r linux-x64 --self-contained true -p:PublishAot=true -o build/linux/S2Arm
```

发布目录需要 `Engine/`、`Runtime/`（含 `s2arm_env.sh`）、`Shell/`、`Fonts/`、`darling/`（见 `launchers/linux/bundle_ios.py`）。

## Darling standalone（离线着色器运行环境）

S2Arm 用的是 [`mozilla/darling` 的 `standalone` 分支](https://github.com/mozilla/darling/tree/standalone)：它多一个 `darling-run`，无 setuid、无 namespace、无 launchd、无 prefix，直接服务单个 Mach-O 进程。Apple 的 `metal` / `metallib` 在这个模式下可以直接跑：

```bash
D="$HOME/.local/share/S2Arm/darling"
M="$HOME/.local/share/S2Arm/metal/toolchain"

"$D/bin/darling-run" --root "$D/libexec/darling" "$M/bin/metal" --version
"$D/bin/darling-run" --root "$D/libexec/darling" "$M/bin/metal" \
  -target air64-apple-ios18.0 -c test.metal -o test.air
"$D/bin/darling-run" --root "$D/libexec/darling" "$M/bin/metallib" test.air -o test.metallib
```

构建由 `launchers/linux/build_darling_standalone.sh` 一条命令完成（装到 home，不需要 sudo）：

```bash
bash launchers/linux/build_darling_standalone.sh
# 可选：--source <源码目录> --prefix <安装目录> --jobs N
```

打 AppImage 时安装前缀是编死的，要用固定 `/opt/s2arm-darling` + `DESTDIR` 暂存（否则挂载点变化后 `darling-run` 找不到 `darlingserver`）：

```bash
bash launchers/linux/build_darling_standalone.sh   --prefix /opt/s2arm-darling --destdir "$PWD/build/linux/darling-stage"
# bundle_ios.py --darling build/linux/darling-stage/opt/s2arm-darling
```

脚本会处理 fork 的 submodule 地址：`.gitmodules` 里的相对地址 `../darling-*` 在 mozilla 下大多不存在，要改成 `darlinghq/*`（只有 `libcxx`、`darlingserver` 是真 fork，保留 mozilla）。配置用 `-DTARGET_i386=OFF -DCOMPONENTS=system`，`system` 已经够：`metal` 只链 CoreFoundation + libSystem + libbz2 + libc++。

装好后 `s2arm_env.sh` 会自动认 `~/.local/share/S2Arm/darling`、`/usr` 或随包目录；也可以显式设 `S2A_DARLING_INSTALL` / `S2A_DARLING_ROOT`。

## 打包（linux-x64）

```sh
# 1. 可移植宿主 + 预编件（Docker，almalinux:9；含 dsh_vklib / nx_unpack / 改写器等；产物在 build/linux/portable）
bash launchers/linux/build_portable.sh build/linux/portable

# 2. 可搬 Python 运行时（python-build-standalone 一类解压后的根目录，要 bin/python3）
python3 launchers/linux/bundle_runtime_ios.py build/linux/runtime \
  --python /path/to/python --zstd build/linux/portable/zstd

# 3. 装目录（AppDir 形态）或直接出 AppImage（要 appimagetool）
python3 launchers/linux/bundle_ios.py build/linux/S2ArmAppDir \
  --launcher build/linux/portable/launcher \
  --runtime build/linux/runtime/Runtime \
  --shell build/linux/Shell \
  --fonts build/linux/Fonts \
  --prepare build/linux/portable/Prepare/Binaries/Prepare \
  --darling build/linux/darling \
  --usbmuxd build/linux/portable/usbmuxd \
  --ca build/linux/portable/ca/cacert.pem \
  --tools build/linux/portable/tools \
  --appimage build/linux/S2Arm-<版本>-linux-x64.AppImage
```

`--darling` 指向 Darling **standalone** 安装前缀（含 `bin/darling-run`、`bin/darlingserver`、`libexec/darling`，可选 `proot`；来自 [`mozilla/darling` 的 `standalone` 分支](https://github.com/mozilla/darling/tree/standalone)）。AppImage 里用 proot 把整个前缀绑到固定 `/opt/s2arm-darling`，因为 `darling-run` / `darlingserver` 的安装前缀编死在二进制里；系统安装（`/usr`）不需要 proot。

`--usbmuxd` 是随包的 `usbmuxd` 1.1.1 + libplist / libusb（系统没有 `/var/run/usbmuxd` 时由启动器起在 `$XDG_RUNTIME_DIR/s2arm/usbmuxd.sock`；首次遇到手机插着但没 USB 权限时用 pkexec 装一次 `99-s2arm-usbmuxd.rules`）。`--ca` 是 Mozilla CA 证书包，系统没装 `ca-certificates` 时兜底。`--tools` 是 `ipsw` + 静态 `7z`：设置页「下载并安装离线着色器」用它们解开 Apple 的 MetalToolchain 资产；Apple 的工具链本身不随包分发，在设置里一键下载；编译着色器用的是苹果的工具。

`--appimage-runtime` 可选：指向 [AppImage/type2-runtime](https://github.com/AppImage/type2-runtime) 的静态 `runtime-x86_64`，打出的 AppImage 自带 FUSE，Ubuntu 24.04 / Fedora 44 起不用另装 `libfuse2`。

## 测试

```sh
bash tests/linux_launcher_test.sh
```
