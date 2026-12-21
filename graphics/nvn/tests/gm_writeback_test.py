#!/usr/bin/env python3
"""池表写回（rp_gmem.h gm_writeback）：GPU 经池表写过的片，完成后按页落回游戏内存的宿主地址。

期望全部手算。页 0x1000。宿主内存 mem 4 页；片的 GPU 地址 0x80000000（≠ 宿主地址，真机常态）。
槽缓冲里片 1 = mem 4 页的镜像（写日志位 1），GPU 改了第 0 页 +5（0x5a）与第 2 页 +9（0x6b）；
同步之后 CPU 写过第 2 页（脏页戳之后），并把第 2 页 +100 改成 0x33。片 2 = 另一块 mem2 1 页，没置写日志位，镜像里改了 +1。
① 第 0 页 GPU 的写落到宿主 mem[5] = 0x5a，写的地址全在 mem 内（没写 GPU 地址）
② 第 2 页 CPU 同步后写过：跳过，mem[2*PG+100] 仍 0x33，mem[2*PG+9] 仍 0（GPU 的写不落），跳过计数 1
③ 第 1、3 页镜像与游戏内存相同：不拷；总共落 1 段
④ 片 2 没置写日志位：mem2[1] 仍 0
⑤ 片 1 未布防：不看脏页戳，整片比对后落（第 2 页也落）：mem[2*PG+9] = 0x6b，盲拷计数 1
⑥ ok = 0（提交失败）：什么都不落
⑦ 负对照：写回地址换成 r.guest → ① 红；去掉脏页判断 → ② 红
"""
import re, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
HDR = ROOT / "graphics/nvn/replay/rp_gmem.h"
bad = 0
def ck(what, ok):
    global bad
    print(("✓ " if ok else "✗ ") + what); bad += not ok

def parts(src):
    out = []
    for pat in (r"enum \{\n    GM_ENTRIES.*?static uint64_t gm_serial;\n",
                r"enum \{ GMW_PIECE.*?static _Atomic uint64_t gmw\[GMW_N\];[^\n]*\n",
                r"int nvn_gpu_buf_invalidate_cpu\(.*?\nstatic void gm_writeback\(.*?\n}\n"):
        m = re.search(pat, src, re.S)
        if not m: return None
        out.append(m.group(0))
    return "\n".join(out)

DRIVER = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdatomic.h>
struct rp_pool_range { uint64_t guest, cpu, bytes; };
typedef struct buf_s *nvn_gpu_buf;
enum { NVN_PLAT_LOG_INFO = 1 };
enum { PG = 0x1000 };
static _Alignas(4096) uint8_t mem[4 * PG], mem2[PG];
static uint8_t *slotbuf;
static uint64_t dirty_lo, dirty_hi;   // 同步之后 CPU 写过的宿主范围
static int stray, copies, unrel;
static void nvn_plat_log(int l, const char *c, const char *m) { (void)l; (void)c; (void)m; }
static uint8_t *nvn_gpu_buf_cpu(nvn_gpu_buf b) { (void)b; return slotbuf; }
static size_t nvn_dirty_page_size(void) { return PG; }
static int nvn_dirty_tracking_unreliable(void) { return unrel; }
static int nvn_dirty_since(const void *p, size_t n, uint64_t st) { uint64_t a = (uintptr_t)p; (void)st; return a < dirty_hi && a + n > dirty_lo; }
static int inside(uint64_t a, uint64_t n) {
    return (a >= (uintptr_t)mem && a + n <= (uintptr_t)mem + sizeof mem) || (a >= (uintptr_t)mem2 && a + n <= (uintptr_t)mem2 + sizeof mem2);
}
static int rp_pool_find(uint64_t a, uint64_t n, const uint8_t **m, uint64_t *s) { (void)m; (void)s; return inside(a, n); }
static void *rp_rw_ptr(void *p, size_t n) { if (!inside((uintptr_t)p, n)) { stray++; return slotbuf; } return p; }
static void rp_rw_copy(void *d, const void *s, size_t n) { if (!inside((uintptr_t)d, n)) { stray++; return; } memcpy(d, s, n); copies++; }
@BODY@
int nvn_gpu_buf_invalidate_cpu(nvn_gpu_buf b, uint64_t o, uint64_t n) { (void)b; (void)o; (void)n; return 1; }
static struct gm_piece pieces[4];
static void setup(void) {
    memset(mem, 0, sizeof mem); memset(mem2, 0, sizeof mem2);
    memset(slotbuf, 0, GM_HEADER + 5 * PG);
    pieces[1] = (struct gm_piece){ .r = {0x80000000ull, (uintptr_t)mem, sizeof mem}, .offset = GM_HEADER };
    pieces[2] = (struct gm_piece){ .r = {0x90000000ull, (uintptr_t)mem2, sizeof mem2}, .offset = GM_HEADER + 4 * PG };
    slotbuf[GM_LOG] = 1u << 1;                          // 片 1 置写日志位
    slotbuf[GM_HEADER + 5] = 0x5a;                      // GPU 写第 0 页
    slotbuf[GM_HEADER + 2 * PG + 9] = 0x6b;             // GPU 写第 2 页
    slotbuf[GM_HEADER + 4 * PG + 1] = 0x77;             // 片 2 镜像变了但没置位
    mem[2 * PG + 100] = 0x33;                           // CPU 同步之后写第 2 页
    dirty_lo = (uintptr_t)mem + 2 * PG; dirty_hi = dirty_lo + PG;
    stray = copies = 0; for (int k = 0; k < GMW_N; k++) gmw[k] = 0;
}
int main(void) {
    slotbuf = calloc(1, GM_HEADER + 5 * PG);
    struct gm_slot s = {0}; s.buf = (nvn_gpu_buf)1; s.pieces = pieces; s.count = 2; s.used = GM_HEADER + 5 * PG;
    setup(); gm_writeback(&s, 1);
    printf("a %d %d %d\n", mem[5], stray, copies);
    printf("b %d %d %llu\n", mem[2 * PG + 100], mem[2 * PG + 9], (unsigned long long)gmw[GMW_SKIP]);
    printf("c %llu\n", (unsigned long long)gmw[GMW_PAGE]);
    printf("d %d\n", mem2[1]);
    setup(); pieces[1].unarmed = 1; gm_writeback(&s, 1); pieces[1].unarmed = 0;
    printf("e %d %llu %d\n", mem[2 * PG + 9], (unsigned long long)gmw[GMW_BLIND], mem[5]);
    setup(); gm_writeback(&s, 0);
    printf("f %d %d %d\n", mem[5], mem[2 * PG + 9], copies);
    return 0;
}
"""
WANT = {"a": "90 0 1", "b": "51 0 1", "c": "1", "d": "0", "e": "107 1 90", "f": "0 0 0"}

def run(body):
    with tempfile.TemporaryDirectory() as td:
        t = Path(td); (t / "d.c").write_text(DRIVER.replace("@BODY@", body))
        cc = subprocess.run(["cc", "-O1", "-Wall", "-o", str(t / "d"), str(t / "d.c")], capture_output=True, text=True)
        if cc.returncode: print(cc.stderr[-2000:]); return None
        out = subprocess.run([str(t / "d")], capture_output=True, text=True, timeout=30).stdout
        return {l.split(" ", 1)[0]: (l.split(" ", 1)[1] if " " in l else "") for l in out.splitlines()}

src = HDR.read_text(); body = parts(src)
ck("从 rp_gmem.h 抽出结构、写回计数与 gm_writeback", body is not None)
r = run(body) if body else None
ck("编译并跑起", r is not None)
names = {"a": "① GPU 写落到宿主地址、没写 GPU 地址", "b": "② 同步后 CPU 写过的页跳过、计数 1", "c": "③ 相同页不拷、共落 1 段",
         "d": "④ 没置写日志位的片不落", "e": "⑤ 未布防片整片比对后落、盲拷计数 1", "f": "⑥ 提交失败什么都不落"}
for k, what in names.items():
    got = r.get(k) if r else None
    ck(f"{what}：期望 {WANT[k]} → 真结果 {got}", got == WANT[k])

# ⑦ 负对照：每个变异必须红在对应断言上
def mutant(pat, rep, key):
    global bad
    m, n = re.subn(pat, rep, body or "")
    if n != 1: ck(f"负对照锚点命中 1 处（{key}）：真结果 {n}", False); return
    rr = run(m)
    ck(f"负对照（{key}）红在对应断言：期望 ≠ {WANT[key]} → 真结果 {rr.get(key) if rr else None}", rr is not None and rr.get(key) != WANT[key])
print("【负对照开始】")
mutant(r"const uint64_t a = v->r\.cpu,", "const uint64_t a = v->r.guest,", "a")
mutant(r"if \(!blind && nvn_dirty_since\(", "if (0 && nvn_dirty_since(", "b")
print("【负对照结束】")

print(f"gm_writeback_test：{'通过' if not bad else f'{bad} 项红'}")
sys.exit(1 if bad else 0)
