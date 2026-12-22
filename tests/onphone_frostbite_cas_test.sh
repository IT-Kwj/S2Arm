#!/bin/bash
# 门禁覆盖：pack/onphone/native_extract/nxsh/NxshFormats.cs pack/onphone/native_extract/nxsh/NxshExtract.cs tests/onphone_frostbite_cas/* tests/onphone_frostbite_cas_test.sh
# 手机端 Frostbite 数据卷（NxshFormats.cs FrostbiteCas，12-21 #3315，graphics/tools/shbake/frostbite_cas.py 的原生移植）：
#   夹具按真卷布局造（开头裸数据 + 两份资源按块轮换 Oodle 替身 / 不压缩 / zlib + 资源之间夹裸数据与零），期望流按构造拼（不跑被测实现）；
#   认卷、各种类块数、解开首尾相接 = 期望流、分窗去重叠拼回 = 期望流、没有 Oodle 解码器抛 PyRuntimeError。
# 负对照：nxsh 源码拷一份，把块头对不上后的续走（找下一处两块连得上的块头）去掉，同一用例必须不通（开头那段裸数据之后一块都走不到）。
set -u
H=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$H/.." && pwd)
DN=${DOTNET:-$HOME/.dotnet/dotnet}
OUT=$ROOT/build/onphone_frostbite_cas_test; mkdir -p "$OUT"
T=$(mktemp -d); trap 'rm -rf "$T"' EXIT
bad=0
build() {  # <名> [NxshDir]
  local extra=(); [ -n "${2:-}" ] && extra=(-p:NxshDir="$2")
  "$DN" build "$H/onphone_frostbite_cas/FrostbiteCasTest.csproj" -c Release -nodeReuse:false -p:UseSharedCompilation=false \
    --artifacts-path "$OUT/art-$1" ${extra[@]+"${extra[@]}"} -v quiet -nologo > "$OUT/build-$1.log" 2>&1 \
    || { tail -30 "$OUT/build-$1.log"; echo "不通 编译 $1（期望编过）"; exit 1; }
  find "$OUT/art-$1/bin" -name FrostbiteCasTest.dll | head -1
}
ARGS=$(python3 - "$T" <<'PY'
import os, random, struct, sys, zlib
t = sys.argv[1]; rnd = random.Random(1221); BS = 0x1000
def squash(b): return b'\x8c\x0c' + bytes(x ^ 0x5A for x in reversed(b))
def block(raw, how):
    c = squash(raw) if how == 'oodle' else zlib.compress(raw) if how == 'zlib' else raw
    return struct.pack('>IBBH', len(raw), 0x19 if how == 'oodle' else 0x02 if how == 'zlib' else 0, 0x70 | len(c) >> 16, len(c) & 0xFFFF) + c
gap0 = b'RIFF' + rnd.randbytes(0x333); vol, want = bytearray(gap0), bytearray(gap0); n = {'oodle': 0, 'raw': 0, 'zlib': 0}; k = 0
for size in (0x5123, 0x3077):
    body = rnd.randbytes(size)
    for i in range(0, size, BS):
        how = ('oodle', 'raw', 'oodle', 'zlib')[k % 4]; k += 1; n[how] += 1; vol += block(body[i:i + BS], how)
    gap = b'RIFF' + rnd.randbytes(0x155) + bytes(0x2b); vol += gap; want += body + gap
open(f'{t}/cas_01.cas', 'wb').write(vol); open(f'{t}/want.bin', 'wb').write(want)
open(f'{t}/junk.bin', 'wb').write(bytes(rnd.randrange(0x80, 0x100) for _ in range(0x8000)))
print(f'{t}/cas_01.cas {t}/want.bin {n["oodle"]} {n["raw"]} {n["zlib"]} {t}/junk.bin')
PY
) || { echo "不通 造夹具"; exit 1; }
GOOD=$(build good)
"$DN" "$GOOD" $ARGS || bad=1
echo "【负对照开始】"
NEG=$T/nxsh-neg; cp -R "$ROOT/pack/onphone/native_extract/nxsh" "$NEG"; rm -rf "$NEG/nxsh_cli"
python3 - "$NEG/NxshFormats.cs" <<'PY' || { echo "不通 负对照改写（期望命中 1 处）"; exit 1; }
import sys
p = sys.argv[1]; s = open(p, encoding='utf-8').read()
o = '            while (r >= 0 && !Pair(m, r, n)) r = NextHdr(m, r + 1, n);\n'
assert s.count(o) == 1, o
s = s.replace(o, '            r = -1;\n')
open(p, 'w', encoding='utf-8').write(s)
PY
BAD=$(build neg "$NEG")
if "$DN" "$BAD" $ARGS > "$T/neg.out" 2>&1; then echo "不通 负对照：去掉续走后单测照过（期望不通）"; bad=1; else echo "通 负对照：去掉续走 → 不通（$(grep -c '^不通' "$T/neg.out") 项）"; fi
echo "【负对照结束】"
[ $bad = 0 ] && echo "手机端 Frostbite cas 单测全通" || { echo "手机端 Frostbite cas 单测有不通"; exit 1; }
