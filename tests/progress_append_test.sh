#!/usr/bin/env bash
# 门禁覆盖：graphics/tools/direct/dsh/batch/ProgressAppend.cs graphics/tools/direct/dsh/batch/Build.cs graphics/tools/direct/vklib/VkProgress.cs pack/nx_unpack/RomfsExtraction.cs pack/nx_unpack/nx_unpack.csproj graphics/tools/direct/vklib/S2A.DshVkLib.csproj pack/onphone/nx_unpack_lib/nx_unpack_lib.csproj tests/progress_append/*
# 出包进度文件（S2A_PROGRESS）跨进程追加（12-16 门禁 dmsh_reuse 时红时绿的根因：.NET FileMode.Append 在 Unix 不带 O_APPEND，几个进程同时追加互相覆盖出半行）：
#   ① 编生产的 ProgressAppend.cs，3 个进程同时往一个还不存在的文件各追加 2 万行：60000 行、每行恰好一次、坏行 0、新建权限 = 0666 & ~umask
#   ③ 负对照：同一程序换成 main 上的旧写法 FileStream(FileMode.Append)（-p:AppendSrc），必须判 FAIL（丢行 / 半行），否则 ① 的通过不作数
#   ② 三处写端（dsh_batch Ticker、Vulkan 库出包 VkProgress、解包 ProgressLine）都经 ProgressAppend.Line，不再自己 FileMode.Append
set -u; H=$(cd "$(dirname "$0")/.." && pwd); . "$H/tests/lib/verdict.sh"
fail=0
for f in graphics/tools/direct/dsh/batch/Build.cs graphics/tools/direct/vklib/VkProgress.cs pack/nx_unpack/RomfsExtraction.cs; do
  if grep -q 'ProgressAppend\.Line(' "$H/$f" && ! grep -q 'FileMode\.Append' "$H/$f"; then echo "通 ② ${f} 经 ProgressAppend.Line 追加、没有自己的 FileMode.Append"
  else echo "不通 ② ${f}：没走 ProgressAppend.Line 或还有 FileMode.Append"; fail=1; fi
done
# 编 nx_unpack / vklib 源码的工程都要带上它（直接编 pack/nx_unpack/*.cs 的测试工程与手机出包库也算；漏一个就编不过）
for p in graphics/tools/direct/vklib/S2A.DshVkLib.csproj pack/nx_unpack/nx_unpack.csproj pack/onphone/nx_unpack_lib/nx_unpack_lib.csproj tests/nx_unpack_romfs/RomfsTest.csproj tests/crosshost_stage/Producer.csproj; do
  grep -q 'dsh/batch/ProgressAppend.cs' "$H/$p" && echo "通 ② ${p} 链接 ProgressAppend.cs" || { echo "不通 ② ${p} 没链接 ProgressAppend.cs"; fail=1; }
done
DN=${DOTNET:-$HOME/.dotnet/dotnet}; [ -x "$DN" ] || DN=$(command -v dotnet || true)
[ -n "$DN" ] && "$DN" --list-sdks 2> /dev/null | grep -q '^10\.' || { echo "缺 .NET 10 SDK，没跑（环境未就绪）"; exit 75; }
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
mkdir -p "$T/run"
need_verdict '^PASS progress append: 60000 lines' env MSBUILDDISABLENODEREUSE=1 S2A_DOTNET_TIMEOUT_S=600 \
  "$DN" run -c Release --project "$H/tests/progress_append/Probe.csproj" --artifacts-path "$T/art" -p:UseSharedCompilation=false -- "$T/run" "$(umask)" || fail=1
# ④ O_APPEND 按内核家族取（12-16：iPhone 上 IsMacOS() 为假落到 Linux 的 0x400 = Darwin 的 O_TRUNC，每写一行先清空文件）：
#   标志表按 <fcntl.h> 手写期望；调用处只以「是不是 Linux / Android」选，不再用 IsMacOS
need_verdict '^PASS append flags' env MSBUILDDISABLENODEREUSE=1 S2A_DOTNET_TIMEOUT_S=600 \
  "$DN" run -c Release --project "$H/tests/progress_append/Probe.csproj" --artifacts-path "$T/art" -p:UseSharedCompilation=false -- flags || fail=1
if grep -q 'AppendFlags(OperatingSystem.IsLinux() || OperatingSystem.IsAndroid())' "$H/graphics/tools/direct/dsh/batch/ProgressAppend.cs" && ! grep -q 'IsMacOS()' "$H/graphics/tools/direct/dsh/batch/ProgressAppend.cs"; then
  echo "通 ④ 调用处按 Linux / Android 选 O_APPEND，iOS / tvOS 走 Darwin 值"; else echo "不通 ④ 调用处还按 IsMacOS() 选 O_APPEND（iPhone 上会落成 O_TRUNC）"; fail=1; fi
cat > "$T/OldAppend.cs" <<'CS'
using System.IO;
static class ProgressAppend {
    internal static int AppendFlags(bool linuxKernel) => 0;   // 只为编过（④ 的 flags 用例不跑这份）
    internal static void Line(string path, byte[] bytes) {   // main 12-16 前的写法：FileMode.Append 只在打开时定位文件尾一次
        using var f = new FileStream(path, FileMode.Append, FileAccess.Write, FileShare.ReadWrite | FileShare.Delete);
        f.Write(bytes, 0, bytes.Length);
    }
}
CS
mkdir -p "$T/old"
echo "【负对照开始】"
neg=$(env MSBUILDDISABLENODEREUSE=1 "$DN" run -c Release --project "$H/tests/progress_append/Probe.csproj" --artifacts-path "$T/art_old" -p:UseSharedCompilation=false \
  -p:AppendSrc="$T/OldAppend.cs" -- "$T/old" "$(umask)" 2>&1 | grep -E '^(PASS|FAIL) progress append')
echo "${neg}"
echo "【负对照结束】"
case "$neg" in
  "FAIL progress append"*) echo "通 ③ 负对照：旧写法 FileMode.Append 判 FAIL（本测能区分对错）";;
  *) echo "不通 ③ 负对照：旧写法没判 FAIL（${neg:-没有判定行}），① 的通过不作数"; fail=1;;
esac
exit $fail
