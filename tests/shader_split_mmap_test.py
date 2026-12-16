"""translator/shader_split.py 大文件走 mmap（一款 CRI 中间件游戏的玩家：12.7 GB 的 CPK 整读进一个进程 13 GB）：合成字节，不用游戏数据。期望手写：
① Mapped 的「多字节包含」按内容判（裸 mmap 判 False——这次抓到的坑，作对照），逐字节遍历是整数（同 bytes）
② 超过 BIG 的普通文件交给 scan_plain 的是 Mapped、不超过的是 bytes；同一份内容两种读法 scan_file 结果相同
③ RomFS 只有镜像（不落散文件，#1560 大乱斗特别版 16 GB 单文件在 15 GB 机器上卡死）：map_big 映射镜像里那一段、不拷贝——拷贝那条路调 romfs_list.open_file，
   这里计数必须为 0；起点对齐（映射粒度）给 Mapped、不对齐给 MappedSpan，两种的内容、多字节 in、逐字节遍历、切片、find 都同 bytes
   （假镜像：romfs_list._in_image 指到一个普通文件里的一段，期望手写）"""
import mmap, os, shutil, struct, sys, tempfile, zlib
from pathlib import Path
ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "translator"))
bad = 0
def ck(name, want, got):
    global bad
    ok = want == got; bad += not ok
    print(f"{'✓' if ok else '✗'} {name}：期望 {want}，实 {got}")
with tempfile.TemporaryDirectory(prefix="s2a-ssmm-") as d:
    prof = Path(d) / "profile"; prof.mkdir()
    shutil.copyfile(ROOT / "tests/fixtures/shader_split_reuse/shader_split_reuse_profile.tsv", prof / "game.tsv")
    os.environ["DM_GAME"] = str(prof)
    import shader_split as ss
    f = Path(d) / "blob.bin"; data = b"\x01\x02junk" + b"BNSH\0\0\0\0" + b"MGFX" + bytes(64); f.write_bytes(data)
    with open(f, "rb") as h:
        bare = mmap.mmap(h.fileno(), 0, access=mmap.ACCESS_READ); m = ss.Mapped(h.fileno(), 0, access=mmap.ACCESS_READ)
    ck("① 裸 mmap 的 b'BNSH…' in：False（坑）", False, b"BNSH\0\0\0\0" in bare)
    ck("① Mapped 的 b'BNSH…' in：True", True, b"BNSH\0\0\0\0" in m)
    ck("① Mapped 没有的内容 in：False", False, b"NOPE" in m)
    ck("① Mapped 遍历同 bytes（整数）", list(data[:6]), list(m)[:6])
    ck("① 切片 / 下标 / find 同 bytes", (data[4:8], data[3], data.find(b"MGFX")), (m[4:8], m[3], m.find(b"MGFX")))
    bare.close(); m.close()
    seen = []; real = ss.scan_plain
    def spy(path, rel, dd, found, trees):
        seen.append(type(dd).__name__); return real(path, rel, dd, found, trees)
    ss.scan_plain = spy
    ss.BIG = 1 << 62; a = ss.scan_file((str(f), "blob.bin"))
    ss.BIG = 0; b = ss.scan_file((str(f), "blob.bin"))
    ss.scan_plain = real
    ck("② 不超 BIG 给 bytes、超过给 Mapped", ["bytes", "Mapped"], seen)
    ck("② 两种读法结果相同", repr(a), repr(b))
    import romfs_list
    G = mmap.ALLOCATIONGRANULARITY
    class FakeImage:   # 镜像：一个普通文件，文件 rel 的数据在 start 起
        def __init__(self, path, rel, start, n): self.path, self.rel, self.start, self.n = path, rel, start, n
        def __contains__(self, r): return r == self.rel
        def span(self, r): return self.start, self.n
        def size(self, r): return self.n
        def open(self, r):   # 旧代码的拷贝路径读它（反证用）
            import io; f = open(self.path, 'rb'); f.seek(self.start); return io.BytesIO(f.read(self.n))
    blob = Path(d) / "romfs.std"
    for name, start in (("对齐", 2 * G), ("不对齐", G + 0x10)):
        blob.write_bytes(bytes(start) + data + bytes(100))
        ghost = str(Path(d) / "romfs" / "big.bin")   # 盘上没有这个散文件
        im = FakeImage(str(blob), "big.bin", start, len(data))
        real_in, real_open = romfs_list._in_image, romfs_list.open_file; opens = []
        romfs_list._in_image = lambda p, im=im, g=ghost: (im, "big.bin") if p == g else real_in(p)
        romfs_list.open_file = lambda p, ro=real_open: (opens.append(p), ro(p))[1]
        try:
            mm = ss.map_big(ghost)
            ck(f"③ {name}：不走拷贝（open_file 调用 0 次）、类型 {'Mapped' if start % G == 0 else 'MappedSpan'}",
               (0, "Mapped" if start % G == 0 else "MappedSpan"), (len(opens), type(mm).__name__))
            ck(f"③ {name}：内容 / 多字节 in / 逐字节遍历 / 切片 / find 同 bytes", (data, True, False, list(data[:6]), data[4:8], data.find(b"MGFX")),
               (mm[:], b"BNSH\0\0\0\0" in mm, b"NOPE" in mm, list(mm)[:6], mm[4:8], mm.find(b"MGFX")))
            mm.close()
        finally:
            romfs_list._in_image, romfs_list.open_file = real_in, real_open

    class TrackedBytes(bytes):
        slices = []
        def __getitem__(self, key):
            part = super().__getitem__(key)
            if isinstance(key, slice): self.slices.append(len(part))
            return part

    payload = b"DATA" + bytes((1 << 20) - 4)
    tracked = TrackedBytes(b"prefix" + payload + b"suffix")
    ck("④ KPKA 非 SDF 魔数", b"DATA", ss.kpka_data(tracked, (1, 6, len(payload), len(payload), 0x10), 4))
    ck("④ KPKA 未压缩探测只切 4 字节", [4], tracked.slices)

    data = b"prefixDATAtrail"
    for label, off, size, want in (
        ("正常", 6, 4, b"DATA"),
        ("短条目", 6, 2, b"DA"),
        ("空条目", len(data), 0, b""),
        ("负偏移", -5, 4, b"trai"),
        ("负长度", 6, -9, b"DATAtr"),
        ("跨文件末尾", 6, 99, b"DATAtrail"),
        ("在文件末尾之后", 99, 4, b""),
    ):
        entry = (1, off, size, len(want), 0)
        for head in (None, 0, -1, 4):
            ck(f"④ KPKA {label} head={head}", want[:head] if head else want, ss.kpka_data(data, entry, head))

    code = b"\x01\x02\x03\x04"
    ctl = bytearray(0x760)
    ctl[:4] = bytes.fromhex("34127698")
    struct.pack_into("<I", ctl, 0x20, len(ctl))
    struct.pack_into("<I", ctl, 0x704, len(code))
    stage_off = 0x10 + 0x108
    sdf = bytearray(stage_off)
    struct.pack_into("<4sHH", sdf, 0, b"SDF\0", 1, 1)
    struct.pack_into("<Q", sdf, 0x20 + 5 * 8, stage_off)
    sdf += struct.pack("<II", len(ctl), len(code)) + ctl + code
    stored = (2, len(payload), len(sdf), len(sdf), 0)
    archive = payload + sdf
    ck("④ KPKA SDF 全读逐字节相同", bytes(sdf), ss.kpka_data(archive, stored))
    pak = Path(d) / "synth.pak"; pak.write_bytes(archive)
    found = []
    ss.kpka_shaders(str(pak), pak.name, [(1, 0, len(payload), len(payload), 0), stored], found)
    ck("④ KPKA 只提取 SDF 的控制段和代码", True, found == [("/synth.pak#0000000000000002#SDF#var0", "cs", bytes(ctl), code)])

    decoded = b"SDF\0parity payload"
    compressor = zlib.compressobj(wbits=-15)
    for attr, encoded in (
        (1, compressor.compress(decoded) + compressor.flush()),
        (2, bytes.fromhex("28b52ffd201291000053444600706172697479207061796c6f6164")),
    ):
        entry = (1, 6, len(encoded), len(decoded), attr)
        for head in (None, 0, 4):
            ck(f"④ KPKA 压缩方式 {attr} head={head}", decoded[:head] if head else decoded,
               ss.kpka_data(b"prefix" + encoded + b"suffix", entry, head))
print(f"shader_split_mmap：{'全过' if not bad else f'{bad} 红'}"); sys.exit(1 if bad else 0)
