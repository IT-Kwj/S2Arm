#!/bin/bash
# 宽屏表不设行数上限（runtime/rewriter/rewriter.c widen / wide_count；12-09 去 1008 上限：原先超 1008 行整表不打，11-05 普查一款大型 3D 游戏的自动宽屏表 2892 行）：
#   bash tests/rewrite_widen_cap_test.sh（约 3 秒）
# 门禁覆盖：runtime/rewriter/rewriter.c
# 合成 NSO：一个函数 = 1121 条 MOVZ W1,#1280 + RET（eh_frame 一条 FDE 盖住），宽屏表每条一行 movz。期望（按规则手写，不跑被测实现）：
#   ① 1121 行 → 改写退出 0、main.widen.tsv 1121 行、表头 KEY_PAGE_SIZE 0x8000（键页 + 1 个续块：块 0 放 1008 个、续块放 1024 个）、没有「上限」红行；
#      抽查序号 0 / 1007 / 1008 / 1120 的跳板：原位是 B 到跳板，跳板 = ADRP X1 → 键区第 b 块（KEY_PAGE_OFF + b × 0x4000）、STR X1,[X1,#命中槽×8]、LDR W1,[X1,#值槽×8]、B 回下一条；
#      块 / 值槽 / 命中槽：0 → 0 / 16 / 1024；1007 → 0 / 1023 / 2031；1008 → 1 / 0 / 1024；1120 → 1 / 112 / 1136
#   ② 1008 行（块 0 恰好放满）→ KEY_PAGE_SIZE 0x4000（与原布局相同）、main.widen.tsv 1008 行
#   ③ 1 行 → KEY_PAGE_SIZE 0x4000、main.widen.tsv 1 行
# 负对照：REW=<旧改写器> 跑 ① 红（旧代码超 1008 行整表不打、没有 main.widen.tsv）
set -u; H=$(cd "$(dirname "$0")/.." && pwd); T=$(mktemp -d); trap 'rm -rf "$T"' EXIT; bad=0
ck() { if eval "$2"; then echo "通 $1"; else echo "不通 $1"; bad=1; fi; }
PY=${S2A_PY:-$HOME/.s2arm/venv/bin/python3}; [ -x "$PY" ] || PY=python3
NEG=${REW:+1}; [ -n "$NEG" ] && echo "【负对照开始】REW=${REW}（旧改写器：① 应红）"   # 门禁红步摘要靠段标记剔除按设计红出的行
REW=${REW:-$(python3 "$H/pack/rewriter.py" c-path 2>/dev/null | tail -1)}; [ -x "$REW" ] || { echo "不通 取不到 C 改写器（python3 pack/rewriter.py c-path）"; exit 1; }
N=1121; mkdir -p "$T/exefs"
$PY - "$T/exefs/main" "$N" <<'EOF'
import struct, sys
n = int(sys.argv[2]); code = [0x52800000 | (1280 << 5) | 1] * n + [0xd65f03c0]
TX = 0x2000; RO, DA = TX, TX + 0x1000
text = bytearray(TX); struct.pack_into('<II', text, 0, 0x14000040, RO); struct.pack_into('<%dI' % len(code), text, 0x100, *code)
ro = bytearray(0x1000); EH, EF = 0x100, 0x200
struct.pack_into('<4sIIIii', ro, 0, b'MOD0', 0, 0, 0, EH, EH + 0x20)
struct.pack_into('<BBBBiIii', ro, EH, 1, 0x1B, 0x03, 0x3B, (RO + EF) - (RO + EH + 4), 1, 0x100 - (RO + EH), (RO + EF + 0x18) - (RO + EH))
cie = struct.pack('<II', 0x14, 0) + bytes([1]) + b'zR\0' + bytes([4, 0x78, 30, 1, 0x1B]) + bytes(7)
ro[EF:EF + 0x18] = cie; f = RO + EF + 0x18
struct.pack_into('<IIii', ro, EF + 0x18, 0x10, (f + 4) - (RO + EF), 0x100 - (f + 8), 4 * len(code))
text, ro, data = bytes(text), bytes(ro), bytes(0x1000)
h = bytearray(0x100); h[:4] = b'NSO0'; fo = 0x100
for k, (mo, seg) in enumerate(((0, text), (RO, ro), (DA, data))):
    struct.pack_into('<III', h, 0x10 + 0x10 * k, fo, mo, len(seg)); struct.pack_into('<I', h, 0x60 + 4 * k, len(seg)); fo += len(seg)
h[0x40:0x50] = bytes(range(16))
open(sys.argv[1], 'wb').write(bytes(h) + text + ro + data)
EOF
row() { for i in $(seq 0 $(($1 - 1))); do printf 'main\t0x%x\tmovz\n' $((0x100 + 4 * i)); done; }
run() { rm -rf "$T/c$1"; mkdir -p "$T/c$1"; row "$1" > "$T/w$1.tsv"; "$REW" "$T/exefs/main" "$T/c$1" main "$T/w$1.tsv" > "$T/c$1.log" 2>&1; echo $?; }
ksz() { awk -F'\t' '$1 == "# KEY_PAGE_SIZE" { print $2 }' "$T/c$1/main.fixups.tsv" 2>/dev/null; }
rows() { [ -f "$T/c$1/main.widen.tsv" ] && grep -c . "$T/c$1/main.widen.tsv" || echo 0; }
# 跳板解码：按 patched.bin 里原位的 B 找跳板，逐条核对；打出「序号 块 值槽 命中槽」或「坏 原因」
tramp() { $PY - "$T/c$1" "$2" <<'EOF'
import struct, sys
d, idx = sys.argv[1], int(sys.argv[2])
hdr = {l[2:].split('\t')[0]: l.split('\t')[1].strip() for l in open(d + '/main.fixups.tsv') if l.startswith('# ') and '\t' in l}
key = int(hdr['KEY_PAGE_OFF'], 16); img = open(d + '/main.patched.bin', 'rb').read()
w = lambda a: struct.unpack_from('<I', img, a)[0]
sx = lambda v, b: v - (1 << b) if v >> (b - 1) else v
site = 0x100 + 4 * idx; b = w(site)
if b >> 26 != 0x05: sys.exit(print('坏 原位不是 B：%#x' % b))
t = site + 4 * sx(b & 0x3ffffff, 26)
a, s, l, br = w(t), w(t + 4), w(t + 8), w(t + 12)
if a & 0x9f00001f != 0x90000001: sys.exit(print('坏 第一条不是 ADRP X1：%#x' % a))
page = (t & ~0xfff) + (sx(((a >> 5) & 0x7ffff) << 2 | (a >> 29) & 3, 21) << 12)
if (page - key) % 0x4000 or page < key: sys.exit(print('坏 ADRP 目标 %#x 不在键区块边界（键页 %#x）' % (page, key)))
if s & 0xffc003ff != 0xf9000021: sys.exit(print('坏 第二条不是 STR X1,[X1,#imm]：%#x' % s))
if l & 0xffc003ff != 0xb9400021: sys.exit(print('坏 第三条不是 LDR W1,[X1,#imm]：%#x' % l))
back = t + 12 + 4 * sx(br & 0x3ffffff, 26)
if br >> 26 != 0x05 or back != site + 4: sys.exit(print('坏 第四条不是 B 回下一条：%#x → %#x' % (br, back)))
print(idx, (page - key) // 0x4000, ((l >> 10) & 0xfff) // 2, (s >> 10) & 0xfff)
EOF
}
r=$(run $N); ck "① ${N} 行：退出 0（${r}）、main.widen.tsv $(rows $N) 行、KEY_PAGE_SIZE $(ksz $N)、无上限红行" \
  '[ "$r" = 0 ] && [ "$(rows $N)" = $N ] && [ "$(ksz $N)" = 0x8000 ] && ! grep -q "上限" "$T/c$N.log"'
for e in "0 0 16 1024" "1007 0 1023 2031" "1008 1 0 1024" "1120 1 112 1136"; do
  set -- $e; got=$(tramp $N "$1")
  ck "①-$1 跳板（期望 块 $2 / 值槽 $3 / 命中槽 $4）→ ${got}" '[ "$got" = "$e" ]'
done
r=$(run 1008); ck "② 1008 行：退出 0（${r}）、KEY_PAGE_SIZE $(ksz 1008)（期望 0x4000）、main.widen.tsv $(rows 1008) 行" '[ "$r" = 0 ] && [ "$(ksz 1008)" = 0x4000 ] && [ "$(rows 1008)" = 1008 ]'
r=$(run 1); ck "③ 1 行：退出 0（${r}）、KEY_PAGE_SIZE $(ksz 1)（期望 0x4000）、main.widen.tsv $(rows 1) 行" '[ "$r" = 0 ] && [ "$(ksz 1)" = 0x4000 ] && [ "$(rows 1)" = 1 ]'
[ -n "$NEG" ] && echo "【负对照结束】"
[ $bad = 0 ] && echo "rewrite_widen_cap 单测全过（${N} / 1008 / 1 行三例 + 4 个跳板解码）" || { echo "rewrite_widen_cap 单测有不通"; exit 1; }
