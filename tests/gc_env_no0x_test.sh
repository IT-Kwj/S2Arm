#!/usr/bin/env bash
# 静态扫描：DOTNET_GC* 等 DOTNET_ 数值配置赋值不得带 0x/0X 前缀。
# .NET GC 按十六进制解析这些变量，但带 0x 前缀会被静默忽略（等于没设）。
# 负对照输出包在「【负对照开始】」「【负对照结束】」之间。
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)

python3 -I - "$ROOT" <<'PY'
import os, re, sys, tempfile, textwrap

root = sys.argv[1]

SKIP_DIRS = {'.git', 'build', 'compat', 'node_modules', '.s2arm-local',
             'third_party', 'vendor', 'Pods', 'DerivedData', 'fixtures',
             'results', 'out', 'logs', 'obj', 'bin'}
EXTS = {'.py', '.sh', '.c', '.h', '.m', '.cs', '.kt', '.ets', '.json', '.tsv',
        '.swift', '.cpp', '.mm', '.java', '.gradle', '.yml', '.yaml', '.env'}

# 同一行里 DOTNET_<字母数字下划线> 名字之后 ≤80 字符内出现 0x/0X 前缀的十六进制字面量
ASSIGN = re.compile(r'(DOTNET_[A-Za-z_]\w*)(?:[^A-Za-z_]{0,80})?(["\' \t=:,\(])(["\']?)0[xX][0-9A-Fa-f]+')

def scan_file(path):
    hits = []
    try:
        with open(path, encoding='utf-8', errors='replace') as fh:
            neg = False   # 单测自己的负对照段（【负对照开始】…【负对照结束】）故意写 0x，不算
            for lineno, line in enumerate(fh, 1):
                if '【负对照开始】' in line: neg = True
                if '【负对照结束】' in line: neg = False; continue
                if neg: continue
                for m in ASSIGN.finditer(line):
                    hits.append((lineno, line.rstrip()))
    except (OSError, IsADirectoryError):
        pass
    return hits

SELF = {'tests/gc_env_no0x_test.sh'}  # 本文件含负对照示例，排除自身

def scan_tree(root):
    findings = []
    for dirpath, dirnames, filenames in os.walk(root):
        dirnames[:] = [d for d in dirnames if d not in SKIP_DIRS]
        for fname in filenames:
            _, ext = os.path.splitext(fname)
            if ext.lower() not in EXTS:
                continue
            full = os.path.join(dirpath, fname)
            rel = os.path.relpath(full, root)
            if rel in SELF:
                continue
            for lineno, line in scan_file(full):
                findings.append((rel, lineno, line))
    return findings

# ── 负对照：一个带 0x 赋值的临时文件必须被扫出 ──────────────────────────────
print('【负对照开始】')
bad = textwrap.dedent("""
    env = dict(os.environ, DOTNET_GCHeapHardLimitPOH='0x8000000')
""").strip()
with tempfile.NamedTemporaryFile(suffix='.py', mode='w', delete=False) as tf:
    tf.write(bad + '\n')
    tmpname = tf.name
try:
    neg_hits = scan_file(tmpname)
    if neg_hits:
        print(f'负对照命中（期望红）：{os.path.basename(tmpname)}:{neg_hits[0][0]}  {neg_hits[0][1]}')
    else:
        print('负对照失败：带 0x 的赋值未被扫出', file=sys.stderr)
        sys.exit(1)
finally:
    os.unlink(tmpname)
print('【负对照结束】')

# ── 正式扫描仓库 ───────────────────────────────────────────────────────────────
findings = scan_tree(root)
if findings:
    print(f'\n【红】{len(findings)} 处 DOTNET_ 数值配置带 0x/0X 前缀（.NET 会静默忽略，等于没设）：')
    for rel, lineno, line in sorted(findings):
        print(f'  {rel}:{lineno}  {line}')
    sys.exit(1)
else:
    print(f'绿：全仓未发现 DOTNET_ 数值带 0x 前缀')
PY
