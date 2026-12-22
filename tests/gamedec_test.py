#!/usr/bin/env python3
"""pack/gamedec（游戏自带解码器的跨平台工具模式，ARMeilleure 执行游戏 main 里的解码函数）单测，不用游戏文件：python3 tests/gamedec_test.py
夹具：手写一个最小 NSO（段不压缩；MOD0 → 动态段 → 符号表 / JUMP_SLOT 重定位），按名导出三个函数，指令按 ARM64 编码手写：
  LZ5_decompress_safe(src, dst, csz, max)：先 malloc(0x80000)，回空就返回 -1；再 free、经导入 memcpy(dst, src, csz) 拷过去、返回 csz（= 恒等「解码器」）
  malloc：mov x0, #0; ret——同游戏静态链进 main 的 malloc 在 SDK 初始化前回空（11-05 勇者斗恶龙 XI S：LZ5 头一件事 malloc 512 KB，回空即 -1）
  free：ret；memcpy：未定义的导入（GOT 一项，JUMP_SLOT）
期望（手算，不跑被测实现推）：恒等解码 → 每块解出 = 输入原样
  ① --verify：3 块（1 / 4096 / 100000 字节）逐字节相同、退 0（证明 main 自带的 malloc 被接管、导入 memcpy 接到工具实现）
  ② DM_OODLE_SERVE=1 服务模式：2 个请求各回 u64 原长 + 原样字节；stdin 关掉后进程 10 秒内自己退出、退 0（11-05 Windows 出包机：解完进程不退）
  ③ RELR 夹具（11-05 普查 c1105_r4 轩辕剑柒 main 用 DT_RELR，gamedec 原先抛「还没实现」）：malloc / free 不再直接 bl，改经数据段两个函数指针槽 ldr + blr，
     槽里原值 = 函数在模块里的偏移，只由 DT_RELR 重定位（一个地址项改 FREE 槽、一个位图项第 1 位改紧跟的 MALLOC 槽）：装载基址 0x0800_0000 加上去才跳得对，
     没展开或没加基址就跳到未映射的低地址 → 执行失败；期望同 ①（3 块逐字节相同、退 0）
  ④ 指针认证夹具（#854）：pacibsp / paciza / autiza / blraaz / retab，按不开密钥的 CPU 执行，期望同 ①
  ⑤ 未定义指令夹具（#854）：服务模式第一个请求 10 秒内回 0 或退出、stdin 关掉后 15 秒内退出（不许挂着不回）
  ⑥ GLSLC 模式（Windows / Linux 出包期离线编游戏自带 GLSLC，协议同 runtime/src/glslc_tool.c）：手写三个模块——main（空）、subsdk0（假编译器：glslcSetAllocator /
     glslcInitialize / glslcCompile + DT_INIT）、sdk（vfprintf 往 FILE 首字节写 0x5A、fputs 执行 svc #0x99、fake_copy 逐字节拷、stdout 指向自己的 FILE 对象）。
     假编译器：阶段不是片元(1) 或源码以 'B' 起头 → 编不过；编过 → 用 glslcSetAllocator 给的回调分配 0x90 字节输出，填魔数 0x19866891、+0x44 长度 0x90、+0x48 阶段、
     对自己的 FILE 调 vfprintf 后把 FILE 首字节抄到 +0x4c、对 stdout 调 fputs、把 DT_INIT 置的标志 0x11 抄到 +0x4d、经 sdk 的 fake_copy 把源码前 16 字节拷到 +0x50，
     结果对象经导入 malloc 分配。经 translator/glslc_offline.build() 起 gamedec（DM_GLSLC_HOST 同一协议）编三支源码（顶点候选在前 / 片元 / 'B' 起头）
     → 期望（手算）：glslc_0.glslc = 前两支各 0x90 字节（上述字段，其余 0），编成 2、编不过 1、阶段都是片元。
     证明：跨模块按装载顺序解析（fake_copy / vfprintf 跑 sdk 真代码）、模块初始化跑了、分配回调可调、往 stdout 写被吞（不吞就执行到 svc 报红）、
     往自己的 FILE 写交还真实现（吞了 +0x4c 就不是 0x5A：12-07 以撒 忏悔 一支都编不过的根因）、候选阶段按顺序取第一个编过的。
     负对照：删掉 Program.cs 的 GLSLC 分派，gamedec 回用法退 2，build() 报 [RED] 退 1 → 本项不通（12-07 实做过一遍）
  ⑦ 日志夹具：压缩长 1 字节时 LZ5 经导入 fputs 打日志并返回 -1（同游戏 Oodle 判输入损坏）；服务模式先发它再发正常请求 → 第一个回 0、第二个原样、
     stderr 带出日志原文、退 1（12-21：fputs 原先是未实现导入，整个服务退出、后面的请求全失败）
GAMEDEC_EXE=<预编 gamedec(.exe)>：不现编、直接测这一份（#2135：发版的 NativeAOT 件要在 Windows 上照这套夹具测，JIT 编出的测不到 AOT 缺代码）"""
import os, struct, subprocess, sys, tempfile
from pathlib import Path

R = Path(__file__).resolve().parents[1]
bad = 0
def chk(name, want, got):
    global bad
    ok = want == got; bad += not ok
    print(f'{"通" if ok else "不通"} {name}：期望 {want!r} → 真结果 {got!r}')

LZ5, MALLOC, FREE, GOT = 0x100, 0x200, 0x210, 0x1800
FREE_P, MALLOC_P, RELR = 0x1808, 0x1810, 0x1320   # RELR 夹具：两个函数指针槽（数据段）、RELR 表（只读段，JMPREL 之后）
def bl(pc, to): return 0x94000000 | ((to - pc) // 4 & 0x3ffffff)
GOT2, MSG = 0x1808, 0x1400   # ⑦ 日志夹具：第二个导入 fputs 的 GOT 槽、日志字符串（只读段）
def code(relr=False, pac=False, udf=False, log=False):
    w = {}; pc = LZ5
    def emit(x):
        nonlocal pc; w[pc] = x; pc += 4
    def call(fn, slot):   # 直接 bl，或（RELR 夹具）ldr x16, <槽>；blr x16
        if not relr: emit(bl(pc, fn)); return
        emit(0x58000000 | ((slot - pc) // 4 & 0x7ffff) << 5 | 16); emit(0xD63F0200)
    RET = 0xD65F0FFF if pac else 0xD65F03C0   # ④ 指针认证夹具：retab，否则 ret
    if udf: emit(0x00000000)          # ⑤ 未定义指令夹具：udf #0，入口第一条就执行不下去
    if pac: emit(0xD503237F)          # pacibsp（提示空间，原本就当空操作）
    emit(0xF81F0FFE)                  # str x30, [sp, #-16]!
    if log:   # ⑦ 压缩长 1 字节 = 「损坏」：经导入 fputs(MSG, 0) 打日志、返回 -1（同游戏 Oodle 判输入损坏时的走法）
        emit(0x7100045F); skip = pc; emit(0)                # cmp w2, #1；b.ne skip（下面回填）
        d = MSG - pc; emit(0x10000000 | (d & 3) << 29 | ((d >> 2) & 0x7ffff) << 5)   # adr x0, MSG
        emit(0xD2800001)                                    # mov x1, #0（流指针，工具不解引用）
        emit(0x58000000 | ((GOT2 - pc) // 4 & 0x7ffff) << 5 | 16); emit(0xD63F0200)   # ldr x16, GOT2；blr x16
        emit(0x12800000); emit(0xF84107FE); emit(RET)      # movn w0, #0（-1）；ldr x30, [sp], #16；ret
        w[skip] = 0x54000001 | ((pc - skip) // 4 & 0x7ffff) << 5
    emit(0xAA0003E9); emit(0xAA0103EA); emit(0x2A0203EB)   # mov x9, x0；mov x10, x1；mov w11, w2
    if pac: emit(0xDAC123E9); emit(0xDAC133E9)   # paciza x9；autiza x9（不开密钥时指针原样：x9 = src 不变）
    emit(0xD2A00100)                  # movz x0, #0x8, lsl #16（0x80000）
    call(MALLOC, MALLOC_P)
    fail_at = pc; emit(0)             # cbz x0, fail（下面回填）
    call(FREE, FREE_P)
    emit(0xAA0A03E0); emit(0xAA0903E1); emit(0x2A0B03E2)   # mov x0, x10；mov x1, x9；mov w2, w11
    emit(0x58000000 | ((GOT - pc) // 4 & 0x7ffff) << 5 | 16)   # ldr x16, GOT（memcpy）
    emit(0xD63F0A1F if pac else 0xD63F0200)   # blraaz x16 / blr x16
    emit(0x2A0B03E0)                  # mov w0, w11
    emit(0xF84107FE); emit(RET)                            # ldr x30, [sp], #16；ret / retab
    w[fail_at] = 0xB4000000 | ((pc - fail_at) // 4 & 0x7ffff) << 5   # cbz x0 → fail
    emit(0x12800000)                  # fail: movn w0, #0（-1）
    emit(0xF84107FE); emit(RET)
    w[MALLOC], w[MALLOC + 4] = 0xD2800000, 0xD65F03C0      # malloc：mov x0, #0；ret
    w[FREE] = 0xD65F03C0                                   # free：ret
    return w

def nso(relr=False, pac=False, udf=False, log=False):
    img = bytearray(0x1820)
    for a, x in code(relr, pac, udf, log).items(): struct.pack_into('<I', img, a, x)
    struct.pack_into('<I', img, 4, 0x1000)                 # 映像 +4：MOD0 偏移
    img[0x1000:0x1004] = b'MOD0'; struct.pack_into('<6i', img, 0x1004, 0x40, 0x810, 0x810, 0, 0, 0)   # 动态段在 MOD0+0x40；bss / eh_frame_hdr 不用
    names = [b'', b'LZ5_decompress_safe', b'malloc', b'free', b'memcpy'] + ([b'fputs'] if log else [])
    strtab, offs = b'\0', []
    for n in names[1:]: offs.append(len(strtab)); strtab += n + b'\0'
    SYM = 0x1100; STR = SYM + 24 * len(names)
    syms = [(0, 0, 0, 0)] + [(offs[0], 1, LZ5, 0x60), (offs[1], 1, MALLOC, 8), (offs[2], 1, FREE, 4), (offs[3], 0, 0, 0)] + ([(offs[4], 0, 0, 0)] if log else [])
    for i, (no, shndx, val, size) in enumerate(syms): struct.pack_into('<IBBHQQ', img, SYM + 24 * i, no, 0x12 if shndx else 0, 0, shndx, val, size)
    img[STR:STR + len(strtab)] = strtab
    struct.pack_into('<QQQ', img, 0x1300, GOT, 4 << 32 | 1026, 0)   # R_AARCH64_JUMP_SLOT memcpy
    if log: struct.pack_into('<QQQ', img, 0x1318, GOT2, 5 << 32 | 1026, 0); img[MSG:MSG + 29] = b'OODLE ERROR : LZ corruption\n\0'   # JUMP_SLOT fputs
    dyn = [(6, SYM), (5, STR), (10, len(strtab)), (11, 24), (23, 0x1300), (2, 48 if log else 24)]   # SYMTAB STRTAB STRSZ SYMENT JMPREL PLTRELSZ
    if relr:   # 槽里放模块内偏移（RELR 的加数就是槽里原值）；表：地址项 FREE_P（游标随后到 FREE_P + 8 = MALLOC_P）、位图项第 1 位 → 游标后第 0 字 = MALLOC_P
        struct.pack_into('<QQ', img, FREE_P, FREE, MALLOC); struct.pack_into('<QQ', img, RELR, FREE_P, 1 | 1 << 1)
        dyn += [(36, RELR), (35, 16), (37, 8)]   # DT_RELR DT_RELRSZ DT_RELRENT
    dyn.append((0, 0))
    for i, (t, v) in enumerate(dyn): struct.pack_into('<qQ', img, 0x1040 + 16 * i, t, v)
    segs = [(0x100, 0, 0x1000), (0x1100, 0x1000, 0x800), (0x1900, 0x1800, 0x20)]
    h = bytearray(0x100); h[:4] = b'NSO0'
    for i, (fo, mo, sz) in enumerate(segs): struct.pack_into('<III', h, 0x10 + 0x10 * i, fo, mo, sz); struct.pack_into('<I', h, 0x60 + 4 * i, sz)
    out = bytearray(h) + bytearray(0x1920 - 0x100)
    for fo, mo, sz in segs: out[fo:fo + sz] = img[mo:mo + sz]
    return bytes(out)

def mod_nso(code_w, syms, rels, data, init=0):
    """通用最小 NSO：代码段 [0, 0x1000)（code_w：{偏移: 指令字}）、只读段 [0x1000, 0x1800)（MOD0 / 动态段 / 符号表 / 字符串表 / 重定位）、数据段 [0x1800, 0x1900)（data：{偏移: 字节}）。
    syms：[(名, 定义处偏移 | None = 导入, 是不是函数)]；rels：[(槽偏移, 类型, 符号名 | None, 加数)]（类型 1025 GLOB_DAT / 1026 JUMP_SLOT / 1027 RELATIVE）；init：DT_INIT"""
    img = bytearray(0x1900)
    for a, x in code_w.items(): struct.pack_into('<I', img, a, x)
    for a, b in data.items(): img[a:a + len(b)] = b
    struct.pack_into('<I', img, 4, 0x1000)
    img[0x1000:0x1004] = b'MOD0'; struct.pack_into('<6i', img, 0x1004, 0x40, 0x810, 0x810, 0, 0, 0)
    strtab, idx = b'\0', {}
    SYM = 0x1100
    for i, (n, at, fn) in enumerate(syms, 1):
        no = len(strtab); strtab += n.encode() + b'\0'; idx[n] = i
        struct.pack_into('<IBBHQQ', img, SYM + 24 * i, no, (0x10 | (2 if fn else 1)) if at is not None else 0x10, 0, 1 if at is not None else 0, at or 0, 8)
    STR = SYM + 24 * (len(syms) + 1); img[STR:STR + len(strtab)] = strtab
    REL = (STR + len(strtab) + 15) & ~15
    for i, (off, ty, n, add) in enumerate(rels): struct.pack_into('<QQq', img, REL + 24 * i, off, (idx[n] if n else 0) << 32 | ty, add)
    assert REL + 24 * len(rels) <= 0x1800
    dyn = [(6, SYM), (5, STR), (10, len(strtab)), (11, 24), (7, REL), (8, 24 * len(rels))] + ([(12, init)] if init else []) + [(0, 0)]
    for i, (tg, v) in enumerate(dyn): struct.pack_into('<qQ', img, 0x1040 + 16 * i, tg, v)
    segs = [(0x100, 0, 0x1000), (0x1100, 0x1000, 0x800), (0x1900, 0x1800, 0x100)]
    h = bytearray(0x100); h[:4] = b'NSO0'
    for i, (fo, mo, sz) in enumerate(segs): struct.pack_into('<III', h, 0x10 + 0x10 * i, fo, mo, sz); struct.pack_into('<I', h, 0x60 + 4 * i, sz)
    out = bytearray(h) + bytearray(0x1a00 - 0x100)
    for fo, mo, sz in segs: out[fo:fo + sz] = img[mo:mo + sz]
    return bytes(out)

class Asm:
    """够用的 AArch64 手写汇编（只编本夹具用到的几种指令；标签回填）"""
    def __init__(s, at): s.pc = at; s.w = {}; s.fix = []; s.lab = {}
    def e(s, x): s.w[s.pc] = x; s.pc += 4
    def L(s, n): s.lab[n] = s.pc
    def adr(s, rd, to): d = to - s.pc; s.e(0x10000000 | (d & 3) << 29 | ((d >> 2) & 0x7ffff) << 5 | rd)
    def ldr_lit(s, rt, to): s.e(0x58000000 | (((to - s.pc) // 4) & 0x7ffff) << 5 | rt)
    def movz(s, rd, v, sh=0, w=False): s.e((0x52800000 if w else 0xD2800000) | (sh // 16) << 21 | (v & 0xffff) << 5 | rd)
    def movk(s, rd, v, sh, w=False): s.e((0x72800000 if w else 0xF2800000) | (sh // 16) << 21 | (v & 0xffff) << 5 | rd)
    def mov(s, rd, rn): s.e(0xAA0003E0 | rn << 16 | rd)
    def ldr(s, rt, rn, off=0): s.e(0xF9400000 | (off // 8) << 10 | rn << 5 | rt)
    def str_(s, rt, rn, off=0): s.e(0xF9000000 | (off // 8) << 10 | rn << 5 | rt)
    def ldrw(s, rt, rn, off=0): s.e(0xB9400000 | (off // 4) << 10 | rn << 5 | rt)
    def strw(s, rt, rn, off=0): s.e(0xB9000000 | (off // 4) << 10 | rn << 5 | rt)
    def ldrb(s, rt, rn, off=0): s.e(0x39400000 | off << 10 | rn << 5 | rt)
    def strb(s, rt, rn, off=0): s.e(0x39000000 | off << 10 | rn << 5 | rt)
    def addi(s, rd, rn, v): s.e(0x91000000 | v << 10 | rn << 5 | rd)
    def subi(s, rd, rn, v): s.e(0xD1000000 | v << 10 | rn << 5 | rd)
    def cmpw(s, rn, v): s.e(0x7100001F | v << 10 | rn << 5)
    def bcond(s, cond, n): s.fix.append((s.pc, 'b.', cond, n)); s.e(0)
    def b(s, n): s.fix.append((s.pc, 'b', 0, n)); s.e(0)
    def cbz(s, rt, n): s.fix.append((s.pc, 'cbz', rt, n)); s.e(0)
    def blr(s, rn): s.e(0xD63F0000 | rn << 5)
    def ret(s): s.e(0xD65F03C0)
    def done(s):
        for at, k, a, n in s.fix:
            d = (s.lab[n] - at) // 4
            s.w[at] = (0x54000000 | (d & 0x7ffff) << 5 | a) if k == 'b.' else (0x14000000 | (d & 0x3ffffff)) if k == 'b' else (0xB4000000 | (d & 0x7ffff) << 5 | a)
        return s.w

def glslc_modules():
    """⑥ 的三个模块：{名: (指令字, 符号, 重定位, 数据, DT_INIT)}"""
    EQ, NE = 0, 1
    # sdk：vfprintf / fputs / fake_copy + stdout（指向自己的 FILE 对象，RELATIVE 重定位）
    a = Asm(0x100); a.movz(9, 0x5A, w=True); a.strb(9, 0); a.movz(0, 1, w=True); a.ret()         # vfprintf(FILE *f, …)：f 首字节 = 0x5A，返回 1
    a.pc = 0x110; a.e(0xD4000001 | 0x99 << 5); a.ret()                                              # fputs：svc #0x99（真往控制台写要系统服务）
    a.pc = 0x120; a.L('lp'); a.cbz(2, 'end'); a.ldrb(9, 1); a.strb(9, 0); a.addi(0, 0, 1); a.addi(1, 1, 1); a.subi(2, 2, 1); a.b('lp'); a.L('end'); a.ret()   # fake_copy(dst, src, n)
    sdk = (a.done(), [('vfprintf', 0x100, True), ('fputs', 0x110, True), ('fake_copy', 0x120, True), ('stdout', 0x1800, False)], [(0x1800, 1027, None, 0x1810)], {}, 0)
    # subsdk0：假编译器。数据段：GOT 0x1800 vfprintf / 0x1808 fputs / 0x1810 fake_copy / 0x1818 malloc / 0x1820 stdout（GLOB_DAT）；0x1830 分配回调、0x1838 初始化标志、0x1840 自有 FILE
    GV, GF, GC, GM, GS, ALLOC, INIT, OWN = 0x1800, 0x1808, 0x1810, 0x1818, 0x1820, 0x1830, 0x1838, 0x1840
    a = Asm(0x100); a.adr(8, ALLOC); a.str_(0, 8); a.movz(0, 1, w=True); a.ret()                    # glslcSetAllocator(alloc, free, realloc, user)
    a.pc = 0x120; a.movz(0, 1, w=True); a.ret()                                                     # glslcInitialize
    a.pc = 0x130; a.adr(8, INIT); a.movz(9, 0x11, w=True); a.strb(9, 8); a.ret()                    # DT_INIT：置初始化标志
    a.pc = 0x200
    a.e(0xA9BD7BFD); a.e(0x910003FD); a.e(0xA90153F3); a.e(0xF90013F5)                              # stp x29, x30, [sp, #-48]!；mov x29, sp；stp x19, x20, [sp, #16]；str x21, [sp, #32]
    a.mov(19, 0); a.ldr(8, 19, 0xb0); a.ldrw(20, 8); a.ldr(8, 19, 0xa8); a.ldr(21, 8)               # x19 = 编译对象、w20 = 阶段、x21 = 源码
    a.ldrb(9, 21); a.cmpw(9, ord('B')); a.bcond(EQ, 'fail'); a.cmpw(20, 1); a.bcond(NE, 'fail')
    a.movz(0, 0x90); a.movz(1, 16); a.movz(2, 0); a.adr(8, ALLOC); a.ldr(8, 8); a.blr(8); a.mov(20, 0)   # 输出 = 分配回调(0x90, 16, 0)
    a.movz(9, 0x6891, w=True); a.movk(9, 0x1986, 16, w=True); a.strw(9, 20); a.movz(9, 0x90, w=True); a.strw(9, 20, 0x44); a.movz(9, 1, w=True); a.strw(9, 20, 0x48)
    a.adr(0, OWN); a.movz(1, 0); a.movz(2, 0); a.ldr_lit(16, GV); a.blr(16)                          # vfprintf(自有 FILE, …)
    a.mov(0, 21); a.ldr_lit(8, GS); a.ldr(1, 8); a.ldr_lit(16, GF); a.blr(16)                         # fputs(源码, stdout)
    a.adr(8, OWN); a.ldrb(9, 8); a.strb(9, 20, 0x4c); a.adr(8, INIT); a.ldrb(9, 8); a.strb(9, 20, 0x4d)
    a.addi(0, 20, 0x50); a.mov(1, 21); a.movz(2, 16); a.ldr_lit(16, GC); a.blr(16)                    # fake_copy(输出 + 0x50, 源码, 16)
    a.movz(0, 16); a.ldr_lit(16, GM); a.blr(16); a.e(0xF900001F); a.str_(20, 0, 8); a.str_(0, 19)      # 结果 = malloc(16)：{0, 输出}；编译对象 +0 = 结果
    a.movz(0, 1, w=True); a.b('out')
    a.L('fail'); a.e(0xF900027F); a.movz(0, 0, w=True)                                               # str xzr, [x19]；返回 0
    a.L('out'); a.e(0xF94013F5); a.e(0xA94153F3); a.e(0xA8C37BFD); a.ret()
    comp = (a.done(), [('glslcSetAllocator', 0x100, True), ('glslcInitialize', 0x120, True), ('glslcCompile', 0x200, True),
                       ('vfprintf', None, True), ('fputs', None, True), ('fake_copy', None, True), ('malloc', None, True), ('stdout', None, False)],
            [(GV, 1026, 'vfprintf', 0), (GF, 1026, 'fputs', 0), (GC, 1026, 'fake_copy', 0), (GM, 1026, 'malloc', 0), (GS, 1025, 'stdout', 0)], {}, 0x130)
    main = ({0x100: 0xD65F03C0}, [], [], {}, 0)
    return {'main': main, 'subsdk0': comp, 'sdk': sdk}

with tempfile.TemporaryDirectory() as t:
    t = Path(t); (t / 'root/exefs').mkdir(parents=True); (t / 'root/exefs/main').write_bytes(nso())
    exe = os.environ.get('GAMEDEC_EXE')
    b = subprocess.CompletedProcess([], 0) if exe else subprocess.run(['bash', str(R / 'tools/mem_admit.sh'), 'dotnet', 'gamedec_test', '--', 'dotnet', 'build', str(R / 'pack/gamedec/gamedec.csproj'), '-c', 'Release',
                        '-nologo', '-v', 'q', '-o', str(t / 'bin')] if os.name != 'nt' else
                       ['dotnet', 'build', str(R / 'pack/gamedec/gamedec.csproj'), '-c', 'Release', '-nologo', '-v', 'q', '-o', str(t / 'bin')], capture_output=True, text=True,
                       env=dict(os.environ, S2A_MEM_DIR=str(t / 'mem'), S2A_MEM_LOCK=str(t / 'mem.flock')))   # 内存准入记私有账本：门禁步里不许写共享账本（mem_admit ⑯）
    chk('编出 gamedec', 0, b.returncode)
    if b.returncode: print((b.stdout + b.stderr)[-1500:]); sys.exit(1)
    tool = [exe] if exe else ['dotnet', str(t / 'bin/gamedec.dll')]
    ref = t / 'ref'; ref.mkdir(); rows = []
    for i, n in enumerate((1, 4096, 100000)):
        c = bytes((k * 7 + i) & 255 for k in range(n)); (ref / f'{i}.c').write_bytes(c); (ref / f'{i}.r').write_bytes(c); rows.append(f'{i}\t{n}\t{n}\t夹具')
    (ref / 'index.tsv').write_text('\n'.join(rows) + '\n', encoding='utf-8')
    v = subprocess.run([*tool, '--verify', str(t / 'root'), str(ref)], capture_output=True, text=True, timeout=120)
    chk('① --verify：3 块逐字节相同、退 0', (0, True), (v.returncode, '3 块逐字节相同、0 块不同' in v.stdout))
    if v.returncode: print((v.stdout + v.stderr)[-1500:])
    reqs = [b'hello gamedec', bytes(range(256)) * 300]
    p = subprocess.Popen([*tool, str(t / 'root')], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=dict(os.environ, DM_OODLE_SERVE='1'))
    got = []
    for c in reqs:
        p.stdin.write(struct.pack('<QQ', len(c), len(c)) + c); p.stdin.flush()
        n, = struct.unpack('<Q', p.stdout.read(8)); got.append(p.stdout.read(n))
    p.stdin.close()
    try: rc = p.wait(timeout=10)
    except subprocess.TimeoutExpired: p.kill(); p.wait(); rc = '10 秒没退出'
    chk('② 服务模式：两个请求原样解回（长度）', [len(c) for c in reqs], [len(g) for g in got]); chk('② 服务模式：字节与请求相同', True, got == reqs)
    chk('② stdin 关掉后自己退出、退 0', 0, rc)
    (t / 'relr/exefs').mkdir(parents=True); (t / 'relr/exefs/main').write_bytes(nso(relr=True))
    try: v = subprocess.run([*tool, '--verify', str(t / 'relr'), str(ref)], capture_output=True, text=True, timeout=60); got = (v.returncode, '3 块逐字节相同、0 块不同' in v.stdout)
    except subprocess.TimeoutExpired: v, got = None, ('60 秒没退出（槽没按基址改，跳进了别处）', False)
    chk('③ RELR 夹具 --verify：3 块逐字节相同、退 0', (0, True), got)
    if v is not None and v.returncode: print((v.stdout + v.stderr)[-1500:])

    # ④ 指针认证夹具（#854 Windows 出包：游戏 main 用 ARMv8.3 指针认证编，gamedec 执行到 retab d65f0fff 报未定义指令）：
    #   入口 pacibsp、paciza / autiza x9、经导入 blraaz x16 调 memcpy、retab 返回。本工具按「不开密钥」的 CPU 执行：
    #   签名 / 认证不改指针、带认证的跳转 / 返回同普通跳转 / 返回 → 期望同 ①（3 块逐字节相同、退 0）
    (t / 'pac/exefs').mkdir(parents=True); (t / 'pac/exefs/main').write_bytes(nso(pac=True))
    try: v = subprocess.run([*tool, '--verify', str(t / 'pac'), str(ref)], capture_output=True, text=True, timeout=60); got = (v.returncode, '3 块逐字节相同、0 块不同' in v.stdout)
    except subprocess.TimeoutExpired: v, got = None, ('60 秒没退出', False)
    chk('④ 指针认证夹具 --verify：3 块逐字节相同、退 0', (0, True), got)
    if v is not None and v.returncode: print((v.stdout + v.stderr)[-1500:])
    # ⑤ 解码器执行到未定义指令（udf #0）的服务模式：第一个请求就失败。期望 10 秒内回话——回 0（这块解不了）或进程退出（读到文件尾）都算，
    #   进程不能挂着不回（#854：调用方 ue_pak 一直等这 8 个字节，出包界面停在「抽取 0/4」三个多小时）
    (t / 'udf/exefs').mkdir(parents=True); (t / 'udf/exefs/main').write_bytes(nso(udf=True))
    p = subprocess.Popen([*tool, str(t / 'udf')], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=dict(os.environ, DM_OODLE_SERVE='1'))
    import threading
    box = []; th = threading.Thread(target=lambda: box.append(p.stdout.read(8)), daemon=True)
    p.stdin.write(struct.pack('<QQ', 5, 5) + b'hello'); p.stdin.flush(); th.start(); th.join(10)
    ans = '10 秒没回话' if th.is_alive() else ('回 0' if box[0] == bytes(8) else '读到文件尾' if box[0] == b'' else f'回 {box[0].hex()}')
    chk('⑤ 未定义指令：10 秒内回 0 或退出', True, ans in ('回 0', '读到文件尾'))
    if ans not in ('回 0', '读到文件尾'): print(f'   实际：{ans}')
    try: p.stdin.close()
    except OSError: pass
    try: rc = p.wait(timeout=15)
    except subprocess.TimeoutExpired: p.kill(); p.wait(); rc = '15 秒没退出'
    err = p.stderr.read().decode(errors='replace')
    chk('⑤ 未定义指令：stdin 关掉后 15 秒内退出、报错带出未定义指令', (True, True), (rc != '15 秒没退出', '未定义指令' in err))

    # ⑦ 解码器判输入损坏时经导入 fputs 打日志（12-21 一款大型体育游戏的数据卷：卷里旧数据带像样的块头，游戏 Oodle 判损坏、经 fputs 报错；
    #   原先 fputs 当未实现导入、整个服务退出，同一工作进程后面的请求全失败）：服务模式先发一个「损坏」请求（1 字节）、再发一个正常请求。
    #   期望（手算）：第一个回 0、第二个原样解回、stderr 带出客体日志原文、stdin 关掉后退出且退出码 1（服务模式有失败请求退 1）
    (t / 'log/exefs').mkdir(parents=True); (t / 'log/exefs/main').write_bytes(nso(log=True))
    p = subprocess.Popen([*tool, str(t / 'log')], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=dict(os.environ, DM_OODLE_SERVE='1'))
    ans = []
    try:
        for c in (b'x', b'hello gamedec'):
            p.stdin.write(struct.pack('<QQ', len(c), len(c)) + c); p.stdin.flush()
            n, = struct.unpack('<Q', p.stdout.read(8)); ans.append(p.stdout.read(n))
    except (OSError, struct.error): ans.append('服务已退出')
    try: p.stdin.close()
    except OSError: pass
    try: rc = p.wait(timeout=15)
    except subprocess.TimeoutExpired: p.kill(); p.wait(); rc = '15 秒没退出'
    err = p.stderr.read().decode(errors='replace')
    chk('⑦ fputs 日志：损坏请求回 0、下一个请求照常解回', [b'', b'hello gamedec'], ans)
    chk('⑦ fputs 日志：stderr 带出客体日志、退 1', (True, 1), ('客体日志：OODLE ERROR : LZ corruption' in err, rc))
    if ans != [b'', b'hello gamedec']: print(err[-1500:])

    # ⑥ GLSLC 模式
    (t / 'gl/exefs').mkdir(parents=True)
    for name, (code_w, syms, rels, data, init) in glslc_modules().items(): (t / 'gl/exefs' / name).write_bytes(mod_nso(code_w, syms, rels, data, init))
    sys.path.insert(0, str(R / 'translator')); import glslc_offline as G
    host = exe or str(t / 'bin' / ('gamedec.exe' if os.name == 'nt' else 'gamedec'))
    srcA = b'#version 450\nvoid main(){ gl_Position = vec4(0.0); }\n'
    srcB = b'#version 450\nout vec4 c; void main(){ c = vec4(1.0); }\n'
    srcC = b'BAD shader source that never compiles\n'
    def want(src):
        o = bytearray(0x90); struct.pack_into('<I', o, 0, 0x19866891); struct.pack_into('<II', o, 0x44, 0x90, 1); o[0x4c], o[0x4d] = 0x5A, 0x11; o[0x50:0x60] = src[:16]; return bytes(o)
    out = t / 'gl_out'
    print('【负对照开始】', flush=True)   # 第三支按设计编不过：它的【黄】行不算红
    try: ok, fail, by, J = G.build([('a', srcA), ('b', srcB), ('c', srcC)], host, str(t / 'gl'), str(out), J=1); got = (ok, fail, by)
    except SystemExit as e: got = f'build() 退 {e.code}'
    print('【负对照结束】', flush=True)
    chk('⑥ GLSLC 模式：编成 2、编不过 1、阶段都是片元', (2, 1, {1: 2}), got)
    import hashlib
    def tag(b): return (len(b), hashlib.sha256(b).hexdigest()[:16], b[0x4c:0x4e].hex() if len(b) >= 0x4e else '')   # 长度、摘要、+0x4c 两字节（自有 FILE 写回 / 初始化标志）
    chk('⑥ GLSLC 模式：输出逐字节 = 手算（魔数 / 长度 / 阶段 / 自有 FILE 写回 0x5A / 初始化标志 0x11 / 源码前 16 字节）', tag(want(srcA) + want(srcB)),
        tag((out / 'glslc_0.glslc').read_bytes() if (out / 'glslc_0.glslc').is_file() else b''))

print(f'{"✓" if not bad else "✗"} gamedec：{bad} 不通')
sys.exit(1 if bad else 0)
