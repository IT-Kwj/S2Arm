#!/bin/bash
# shader_split 大文件标记整份只读一遍（one_pass，#3323）合成字节单测 + 负对照（不走 one_pass、逐个 find 时 ② 必红；经映射扫时 ④ 常驻必红）
# 门禁覆盖：translator/shader_split.py
set -u; H=$(cd "$(dirname "$0")/.." && pwd)
PY=${S2A_PYTHON:-${S2A_PY:-}}; [ -n "$PY" ] || { [ -x "$HOME/.s2arm/venv/bin/python3" ] && PY=$HOME/.s2arm/venv/bin/python3 || PY=$(command -v python3); }
"$PY" "$H/tests/shader_split_onepass_test.py" || exit 1
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
mkdir -p "$tmp/translator" "$tmp/tests/fixtures/shader_split_reuse"
cp -R "$H/translator/." "$tmp/translator/"; cp "$H/tests/shader_split_onepass_test.py" "$tmp/tests/"
cp "$H/tests/fixtures/shader_split_reuse/shader_split_reuse_profile.tsv" "$tmp/tests/fixtures/shader_split_reuse/"
ln -s "$H/tools" "$tmp/tools"; [ -d "$H/graphics" ] && ln -s "$H/graphics" "$tmp/graphics"
echo "【负对照开始】不走 one_pass、逐个 find，② 必红"
grep -q "        if x in _needles():" "$tmp/translator/shader_split.py" || { echo "【红】负对照锚点没找到"; exit 1; }
sed -i.bak 's/        if x in _needles():/        if False:/' "$tmp/translator/shader_split.py"
if "$PY" "$tmp/tests/shader_split_onepass_test.py" > "$tmp/out" 2>&1; then echo "【红】负对照（逐个 find）没变红"; exit 1; fi
grep -q "✗ ② 再问全部标记：0 次 find" "$tmp/out" || { echo "【红】负对照没红在 ②：$(grep ✗ "$tmp/out" | head -2)"; exit 1; }
echo "负对照（逐个 find）：红在 ②（预期）"
echo "【负对照结束】"
echo "【负对照开始】不按块 read、经映射扫，④ 常驻必红"
cp "$H/translator/shader_split.py" "$tmp/translator/shader_split.py"
grep -q "    src = getattr(d, 'source', None)" "$tmp/translator/shader_split.py" || { echo "【红】负对照二锚点没找到"; exit 1; }
sed -i.bak "s/    src = getattr(d, 'source', None)/    src = None/" "$tmp/translator/shader_split.py"
if "$PY" "$tmp/tests/shader_split_onepass_test.py" > "$tmp/out2" 2>&1; then echo "【红】负对照（经映射扫）没变红"; exit 1; fi
grep -q "✗ ④ 扫完 256 MB 常驻涨幅" "$tmp/out2" || { echo "【红】负对照二没红在 ④：$(grep ✗ "$tmp/out2" | head -2)"; exit 1; }
echo "负对照（经映射扫）：红在 ④（预期）"
echo "【负对照结束】"
echo "PASS: shader_split_onepass 全过，负对照红在预期处"
