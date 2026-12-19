"""translator/shader_split.py 大文件「有没有这些标记」整份只读一遍（one_pass，#3323：一款 CRI 中间件游戏 13.6 GB 的 CPK，scan_plain 逐个 `x in d`
每个标记各从头扫一遍，手机内存装不下整份时每遍重新读盘，「直连抽取 0/4」57 分钟不动）。合成字节，不用游戏数据，期望手写：
① 标记跨块边界、在末尾、不在：Mapped 与 MappedSpan 的 `in` 都同 bytes；不是标记的内容照旧按内容判
② 只读一遍：第一次问标记时 find 只按块往前走（块起点不回头），之后再问别的标记 0 次 find
③ 进度：超过一块的文件按 MB 报「直连库·大文件扫描」，最后一行 已完成 = 总数"""
import mmap, os, sys, tempfile
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "translator"))
bad = 0
def ck(name, want, got):
    global bad
    ok = want == got; bad += not ok
    print(f"{'✓' if ok else '✗'} {name}：期望 {want}，实 {got}")
with tempfile.TemporaryDirectory(prefix="s2a-ss1p-") as d:
    prof = Path(d) / "profile"; prof.mkdir()
    import shutil; shutil.copyfile(ROOT / "tests/fixtures/shader_split_reuse/shader_split_reuse_profile.tsv", prof / "game.tsv")
    os.environ["DM_GAME"] = str(prof)
    prog = Path(d) / "progress.tsv"; os.environ["S2A_PROGRESS"] = str(prog)
    import shader_split as ss, romfs_list
    ss.CHUNK = 1 << 20
    N = 3 * ss.CHUNK + 777
    data = bytearray(N)
    data[ss.CHUNK - 3:ss.CHUNK + 5] = b"BNSH\0\0\0\0"      # 跨第一、二块边界
    data[N - 4:N] = b"MGFX"                               # 在末尾
    data[2 * ss.CHUNK + 10:2 * ss.CHUNK + 14] = b"BAHS"
    data[100:110] = b"PLAINWORDS"                         # 不是标记的内容
    pad = mmap.ALLOCATIONGRANULARITY + 5                  # MappedSpan：映射里起点不对齐
    f = Path(d) / "big.bin"; f.write_bytes(bytes(pad) + bytes(data))
    asks = ss._needles() + (b"PLAINWORDS", b"NOTHERE")
    with open(f, "rb") as h:
        m = ss.Mapped(h.fileno(), 0, access=mmap.ACCESS_READ)
        bare = mmap.mmap(h.fileno(), 0, access=mmap.ACCESS_READ)
    span = ss.MappedSpan(bare, pad, N)
    want = [x in bytes(data) for x in asks]
    ck("① Mapped 的 in 同 bytes（含 pad 前缀，故整份也看）", [x in (bytes(pad) + bytes(data)) for x in asks], [x in m for x in asks])
    ck("① MappedSpan 的 in 同 bytes", want, [x in span for x in asks])
    calls = []
    class Counting(ss.Mapped):
        def find(self, sub, *a):
            calls.append(a[0] if a else 0); return super().find(sub, *a)
    with open(f, "rb") as h: c = Counting(h.fileno(), 0, access=mmap.ACCESS_READ)
    first = b"BAHS" in c
    starts = list(calls)
    ck("② 第一次问：True", True, first)
    ck("② find 按块往前走、起点不回头", True, len(starts) > 0 and starts == sorted(starts))
    ck("② 块数 ≤ 文件 / 块 + 1（整份只走一遍）", True, len(set(starts)) <= (pad + N) // ss.CHUNK + 1)
    calls.clear()
    rest = [x in c for x in ss._needles()]
    ck("② 再问全部标记：0 次 find", 0, len(calls))
    ck("② 再问的结果同 bytes", [x in (bytes(pad) + bytes(data)) for x in ss._needles()], rest)
    lines = [l.split("\t") for l in prog.read_text().splitlines() if "\t直连库·大文件扫描\t" in l]
    ck("③ 有「直连库·大文件扫描」进度行", True, len(lines) > 0)
    ck("③ 最后一行 已完成 = 总数", True, bool(lines) and lines[-1][2] == lines[-1][3])
    m.close(); c.close(); bare.close()
print("shader_split_onepass：" + ("全过" if not bad else f"{bad} 项不通"))
sys.exit(1 if bad else 0)
