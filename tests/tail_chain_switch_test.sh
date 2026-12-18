#!/bin/bash
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
# Direct assertions on the production tail-chain flattening + switch formation passes (both programs interpreted on every chain key, between keys and outside the chain); no GPU or game data.
# 负对照段的输出由 Program.cs 包在「【负对照开始】」「【负对照结束】」之间。
# 门禁只看：tests/tail_chain_switch/* tests/tail_chain_switch_test.sh compat/tree/src/Ryujinx.Graphics.Shader/StructuredIr/TailChainFlattening.cs compat/tree/src/Ryujinx.Graphics.Shader/StructuredIr/SwitchFormation.cs compat/tree/src/Ryujinx.Graphics.Shader/StructuredIr/AstBlock.cs compat/tree/src/Ryujinx.Graphics.Shader/StructuredIr/AstBlockType.cs
set -euo pipefail
. "$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)/lib/verdict.sh"   # need_verdict：退出 0 还要见到收尾行
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$(mktemp -d)
trap 'rm -rf "$OUT"' EXIT
# Resolve the repository's pinned SDK, not whichever SDK the caller's cwd selects.
cd "$ROOT/compat/tree"
dotnet build "$ROOT/tests/tail_chain_switch/TailChainSwitch.csproj" -c Release \
  --artifacts-path "$OUT/dotnet" -o "$OUT/tool" \
  -p:UseSharedCompilation=false -m:1 -v minimal
need_verdict '^tail chain switch: [1-9][0-9]* passed, 0 failed$' dotnet "$OUT/tool/dsh_cmp.dll"
