"""translator/shader_split.py 大文件「有没有这些标记」整份只读一遍（one_pass，#3323：一款 CRI 中间件游戏 13.6 GB 的 CPK，scan_plain 逐个 `x in d`
每个标记各从头扫一遍，手机内存装不下整份时每遍重新读盘，「直连抽取 0/4」57 分钟不动）。合成字节，不用游戏数据，期望手写：
① 标记跨块边界、在末尾、不在：Mapped 与 MappedSpan 的 `in` 都同 bytes；不是标记的内容照旧按内容判
② 只读一遍：第一次问标记时 find 只按块往前走（块起点不回头），之后再问别的标记 0 次 find
③ 进度：超过一块的文件按 MB 报「直连库·大文件扫描」，最后一行 已完成 = 总数
④ 常驻有上限（按块 read）；④b 取命中位置后常驻仍有上限（不对整份映射再扫一遍）
⑤ 命中位置 at()：映射取 one_pass 记下的，与 bytes 上 re.finditer 逐个相同；再取 0 次 find"""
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
    ss.CHUNK = ss.onepass.CHUNK = 1 << 20   # one_pass 读的是共用模块 tools/onepass.py 的 CHUNK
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
    mb = ss.map_big(str(f))
    ck("① map_big（带 source、按块 read）的 in 同 bytes（标记跨块边界、在末尾）", [x in (bytes(pad) + bytes(data)) for x in asks], [x in mb for x in asks])
    mb.close()
    calls = []
    class Counting(ss.Mapped):
        def find(self, sub, *a):
            calls.append(a[0] if a else 0); return super().find(sub, *a)
    with open(f, "rb") as h: c = Counting(h.fileno(), 0, access=mmap.ACCESS_READ)
    first = b"BAHS" in c
    starts = list(calls)
    ck("② 第一次问：True", True, first)
    blocks = [x // ss.CHUNK for x in starts]   # 同一块里各标记都从块起点找（还要记命中位置），只看块号：块不回头
    ck("② find 按块往前走、块起点不回头", True, len(blocks) > 0 and blocks == sorted(blocks))
    ck("② 块数 ≤ 文件 / 块 + 1（整份只走一遍）", True, len(set(blocks)) <= (pad + N) // ss.CHUNK + 1)
    calls.clear()
    rest = [x in c for x in ss._needles()]
    ck("② 再问全部标记：0 次 find", 0, len(calls))
    ck("② 再问的结果同 bytes", [x in (bytes(pad) + bytes(data)) for x in ss._needles()], rest)
    lines = [l.split("\t") for l in prog.read_text().splitlines() if "\t直连库·大文件扫描\t" in l]
    ck("③ 有「直连库·大文件扫描」进度行", True, len(lines) > 0)
    ck("③ 最后一行 已完成 = 总数", True, bool(lines) and lines[-1][2] == lines[-1][3])
    m.close(); c.close(); bare.close()

    # ⑤ 命中位置（at()，#3323：扫完「有没有」后 scan_blob 对整份映射 re.finditer 找 BNSH 再读一遍，手机上换页 20 分钟没输出）：
    #   大文件映射取 one_pass 那一遍记下的位置，与 bytes 上 re.finditer 逐个相同（跨块边界、落在块间重叠段、紧挨着重复的不重叠、在末尾）
    import re, ns2_shaders as ns2
    q = bytearray(N)
    q[ss.CHUNK - 3:ss.CHUNK + 5] = b"BNSH\0\0\0\0"            # 跨第一、二块边界
    q[2 * ss.CHUNK - 2:2 * ss.CHUNK + 6] = b"NDSRNDSR"           # 紧挨着两处，第一处跨第二、三块边界
    q[4096:4104] = ns2.CTL_MAGIC + ns2.CTL_VERSION
    q[2 * ss.CHUNK + 4:2 * ss.CHUNK + 12] = ns2.CTL_MAGIC + ns2.CTL_VERSION   # 落在第二块的重叠段里，归第三块
    q[ss.CHUNK + 50:ss.CHUNK + 54] = ns2.GLSLC_MAGIC
    q[N - 4:N] = b"MGFX"                                         # 在末尾
    q[300:304] = b"MGFX"
    g = Path(d) / "where.bin"; g.write_bytes(bytes(q))
    wm = ss.map_big(str(g))
    want5 = {x: [mm.start() for mm in re.finditer(re.escape(x), bytes(q))] for x in ss._where_needles()}
    ck("⑤ 各标记都有命中（构造对）", True, all(want5.values()))
    ck("⑤ map_big 映射的 at() 同 bytes 的 re.finditer", want5, {x: ss.at(wm, x) for x in ss._where_needles()})
    with open(g, "rb") as h: wc = Counting(h.fileno(), 0, access=mmap.ACCESS_READ)
    calls.clear(); got5 = {x: ss.at(wc, x) for x in ss._where_needles()}; n_first = len(calls)
    ck("⑤ 不带源文件的映射 at() 同 bytes", want5, got5)
    calls.clear(); again = {x: ss.at(wc, x) for x in ss._where_needles()}
    ck("⑤ 再取位置：0 次 find（不再扫）", 0, len(calls))
    ck("⑤ bytes 的 at() 同 re.finditer", want5, {x: ss.at(bytes(q), x) for x in ss._where_needles()})
    wm.close(); wc.close()
    # ⑥ 整条 scan_file 走一遍大文件（#3323 12-21：GLSLC 头只是 4 字节标记，十几 GB 的文件里碰巧出现几乎必然；scan_blob 没找到着色器时
    #   scan_plain 转去 glslc_shaders，第 1 代按 at() 取 one_pass 记下的位置，第 2 代 ns2.glslc_shaders 却直接 re.finditer，对整份映射再扫一遍、不报进度，
    #   Mac 上同版本大游戏 16.8 GB 扫完后 180 秒没进展，取栈停在 ns2_shaders glslc_shaders）：对映射做 re.finditer 一次都不许有
    real_finditer, whole = re.finditer, []
    def spy(pat, string, *a, **k):
        if isinstance(string, ss.onepass.OnePass): whole.append(pat)
        return real_finditer(pat, string, *a, **k)
    big_old = ss.BIG; ss.BIG = ss.CHUNK
    re.finditer = spy
    try: r6 = ss.scan_file((str(g), "where.bin"))
    finally: re.finditer = real_finditer; ss.BIG = big_old
    ck("⑥ scan_file 读大文件：对整份映射 re.finditer 0 次", [], whole)
    ck("⑥ 构造里没有成形的着色器：0 支", 0, len(r6[1]))

    # ④ 常驻有上限、与文件大小无关（#3323：13.6 GB CPK 两个工作进程各 12 GB 常驻、换页 19.6 GB）：
    #   256 MB 文件、块 8 MB，map_big 映射还开着时扫完一遍，本进程常驻涨幅 < 4 块（经映射扫时涨 ≈ 整份 256 MB）
    def rss():
        try: return int(Path('/proc/self/statm').read_text().split()[1]) * os.sysconf('SC_PAGE_SIZE')
        except OSError: return int(__import__('subprocess').run(['ps', '-o', 'rss=', '-p', str(os.getpid())], capture_output=True, text=True).stdout) * 1024
    if True:
        ss.CHUNK = ss.onepass.CHUNK = 8 << 20; big = Path(d) / "huge.bin"; blk = b"\x5a" * (1 << 20)
        with big.open("wb") as w:
            for _ in range(256): w.write(blk)
        hm = ss.map_big(str(big))
        ck("④ map_big 记下源文件", (str(big), 0), getattr(hm, 'source', None))
        r0 = rss(); got = ss.one_pass(hm, ss._needles()); grow = rss() - r0
        ck("④ 扫完 256 MB 常驻涨幅 < 4 块（32 MB）", True, grow < 4 * ss.CHUNK)
        print(f"   常驻涨幅 {grow >> 20} MB")
        hm.close()
        # ④b 扫完再按位置读（scan_blob 找 BNSH 那一步走 at()）：常驻仍 < 4 块；原先对整份映射 re.finditer，涨 ≈ 整份
        hm = ss.map_big(str(big)); r0 = rss()
        hits = ss.at(hm, b"BNSH\0\0\0\0"); grow = rss() - r0
        ck("④b 取命中位置后常驻涨幅 < 4 块（32 MB）", True, grow < 4 * ss.CHUNK)
        ck("④b 全是 0x5a 的文件没有 BNSH", [], hits)
        print(f"   取位置后常驻涨幅 {grow >> 20} MB")
        hm.close()
print("shader_split_onepass：" + ("全过" if not bad else f"{bad} 项不通"))
sys.exit(1 if bad else 0)
