# SPIRV-Cross（收录子集，供 GAL Metal 渲染器 SPIR-V → MSL）

来源：KhronosGroup/SPIRV-Cross 标签 vulkan-sdk-1.4.363.0（Apache-2.0，见 LICENSE），与 Homebrew spirv-cross 1.4.363.0 同版。
下载：https://github.com/KhronosGroup/SPIRV-Cross/archive/refs/tags/vulkan-sdk-1.4.363.0.tar.gz，sha256 f708982e88b763ef5b0394ed468fc2c3628f68cdab89f2e7a946cd628c04e721（10-18 渲染线）。
收了：核心（spirv_cross / parsed_ir / parser / cfg）+ GLSL（MSL 的基类）+ MSL + C 接口，全部头文件；源码只有一处改动（见下「本仓改动」）。

本仓改动（两处，spirv_msl.cpp 搜 `S2A:` / `S2A-FADD`；第二处见下文「整数字上的浮点原子加」）：NoContraction 的浮点辅助函数（spvFAdd / spvFSub / spvFMul / spvFMulVectorMatrix / spvFMulMatrixVector /
  spvFMulMatrixMatrix）去掉 `[[clang::optnone]]`、改 `inline`，fma 的 0 / 1 运算元取自函数内一次 `thread volatile float` 读。
  - 为什么：optnone 隐含 noinline，GPU 上每处使用都是一次真函数调用；降精度翻译下位置链整条标 NoContraction，一支顶点着色器可有几十处。
  - 舍入不变：每步仍是一次 fma，运算元顺序与原版相同；0 / 1 不是编译期常数，前端与后端都不能把 fma(l, r, 0) 化简成 fmul（nsz 下本来合法）再去融合。
  - 后果：带这类辅助函数的 MSL 与 Homebrew spirv-cross 1.4.363.0 命令行不再逐字节相同（数值逐位相同，见 tests/msl_nocontraction_test.sh）；
    不带的照旧逐字节相同（tests/spvc_inproc_test.sh）。直连出库（进程内库）与 GAL 运行时现编用本仓源码，走 Homebrew 命令行的 Vulkan / OpenGL 款离线库照旧。
  - 命令行版只能是上游原样（链锁 spirv-cross 一行两端同记上游版本号）：Windows 没有 Homebrew，translator/spvc_inproc.py cli_path 用这份源码编命令行时，
    在临时副本里把改动段换回上游原文（translator/spvc_cli/msl_upstream_helpers.txt），输出与 Homebrew 1.4.363.0 逐字节相同（11-16：此前 Windows 命令行带着改动却写上游号）。
    升级上游时这份原文一并换成新版对应段落。
  - 链锁的 spirv-cross 一行只记版本号；直连出库的着色器缓存键含本仓源码身份（spvc_inproc.identity），改动后照常重翻。
  - 升级上游时：换新版 SPIRV-Cross 后，在 spirv_msl.cpp 里找到上面六个辅助函数，重新把 `[[clang::optnone]]` 改成 `inline`、fma 的 0 / 1 改为取自函数内一次 `thread volatile float` 读，并标 `S2A:`；
    改完跑 tests/msl_nocontraction_test.sh，核对「GPU 输出与原版逐字相同、负对照（不受保护写法）有差异」。若上游已自行去掉 optnone 或改了写法，按该测试结果决定这处改动是否还要保留。
11-01 出包线补：命令行 main.cpp 与它链接要的 HLSL / C++ / 反射后端（spirv_hlsl / spirv_cpp / spirv_reflect / spirv_cross_util 的 .cpp），同一标签、同一源码包（sha256 同上），零改动（命令行入口这几个文件没动）；
  供 translator/spvc_inproc.py 把命令行编成动态库在进程内调用（直连出库翻译段，输出与 Homebrew spirv-cross 1.4.363.0 命令行逐字节相同）。
编译开关：SPIRV_CROSS_C_API_MSL=1 SPIRV_CROSS_C_API_GLSL=1（其余语言不收）。
用途：sw/gfx/gal/gal_prog.m 的 Mac 运行时现编、iOS 首遇现编、tools/gal_xc 离线出库——三处同一份源码，生成的 MSL 一致。

本仓第二处改动（12-02，spirv_msl.cpp 三段 `/* S2A-FADD{ */ … /* }S2A-FADD */`，spirv_msl.hpp 加 `SPVFuncImplS2AFAddBits`）：整数字上的浮点原子加。
  - 翻译器（Ryujinx.Graphics.Shader InstEmitMemory，`IGpuAccessor.QueryHostSupportsFloatAtomicAdd`）在计算着色器里把 RED / ATOM .F32.ADD 发成 `OpAtomicFAddEXT`，指针是 uint 元素
    （存储缓冲、共享内存都是 uint 数组；按 SPIR-V 规范不合法，只给带本仓 spirv_msl.cpp 的 MSL 后端：Dsh JobFor 按 `ISpvCross.FAddBits` 给 job `fadd_native`——设备 libdsx（NxgalSpvCross）、出包 dsh_batch 的 libspvc_cli（InprocSpvCross，spvc_inproc.py 从仓库源码编）是；命令行版、Vulkan 段不给）。
  - MSL 发 `spvS2AFAddBits((device|threadgroup uint*)&word, v)`：Mac 的设备内存走原生 `atomic_float`（`#if defined(__METAL_MACOS__) || defined(__ENVIRONMENT_MAC_OS_X_VERSION_MIN_REQUIRED__)`：现在的 Metal 编译器按 metal3.x / 4.0 编时不定义前者），iOS 与共享内存照旧 CAS 循环
    （iOS 18 仍支持没有设备浮点原子的 GPU）。原先翻译器自己的 CAS 循环在一款动作冒险游戏里约 768 个线程组抢同一个字：该段计算 3.45 → 2.27 ms（M1 Pro）。
  - 只在指针是 32 位整数时生效；浮点指针上的 OpAtomicFAddEXT（合法 SPIR-V）照上游原样。命令行版：translator/spvc_inproc.py upstream_msl 把三段标记整段去掉。
  - 单测 tests/msl_fadd_test.sh（MSL 形状、macOS / iOS 都编得过、GPU 求和逐个对、命令行版不带）。升级上游时把三段标记连同 hpp 一项照搬，跑这支单测。
