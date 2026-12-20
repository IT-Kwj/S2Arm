#!/usr/bin/env python3
"""rp_cpu_peek 只在读不全时清零（安卓提交线程剖面：读游戏内存前整段 memset 占 11%，读全时这一遍全被覆盖）。

契约（期望不跑被测实现就能定）：
① 源整段可读：返回 1，dst 逐字节等于源（dst 事先填 0xAA，不能残留）
② 源整段落在不可访问页（PROT_NONE）：返回 0，dst 整段为 0
③ 源前半可读、后半不可访问：返回 0，dst 整段为 0（不留半截）
④ 负对照：把失败分支的清零去掉，② 必红（dst 留着 0xAA）
"""
import re, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
HDR = ROOT / "graphics/nvn/replay/rp_cpu_peek.h"

PROBE = r"""
#define _GNU_SOURCE 1
#include "rp_cpu_peek.h"
#include <stdio.h>
#include <sys/mman.h>
static int all(const unsigned char *p, size_t n, unsigned char v) { for (size_t i = 0; i < n; i++) if (p[i] != v) return 0; return 1; }
int main(void) {
    const size_t ps = (size_t)sysconf(_SC_PAGESIZE);
    unsigned char *m = mmap(NULL, 2 * ps, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (m == MAP_FAILED) return 2;
    for (size_t i = 0; i < 2 * ps; i++) m[i] = (unsigned char)(i * 7 + 1);
    static unsigned char d[1 << 17];
    memset(d, 0xAA, 2 * ps); int ok = rp_cpu_peek(m, d, 2 * ps);
    printf("1 %d %d\n", ok, memcmp(d, m, 2 * ps) == 0);
    mprotect(m + ps, ps, PROT_NONE);
    memset(d, 0xAA, ps); ok = rp_cpu_peek(m + ps, d, ps);
    printf("2 %d %d\n", ok, all(d, ps, 0));
    memset(d, 0xAA, 2 * ps); ok = rp_cpu_peek(m, d, 2 * ps);
    printf("3 %d %d\n", ok, all(d, 2 * ps, 0));
    return 0;
}
"""

bad = 0
def ck(what, ok):
    global bad
    print(("✓ " if ok else "✗ ") + what)
    bad += not ok

def run(header_text):
    with tempfile.TemporaryDirectory() as td:
        t = Path(td)
        (t / "rp_cpu_peek.h").write_text(header_text)
        (t / "p.c").write_text(PROBE)
        cc = subprocess.run(["cc", "-O1", "-o", str(t / "p"), str(t / "p.c"), "-I", str(t)], capture_output=True, text=True)
        if cc.returncode:
            print(cc.stderr); return None
        out = subprocess.run([str(t / "p")], capture_output=True, text=True, timeout=30).stdout
        return {l.split()[0]: tuple(map(int, l.split()[1:])) for l in out.splitlines()}

src = HDR.read_text()
r = run(src)
ck("编译并跑起探针", r is not None)
if r:
    ck(f"① 整段可读：返回 1、dst = 源（读到 {r.get('1')}）", r.get("1") == (1, 1))
    ck(f"② 整段不可访问：返回 0、dst 全 0（读到 {r.get('2')}）", r.get("2") == (0, 1))
    ck(f"③ 后半不可访问：返回 0、dst 全 0（读到 {r.get('3')}）", r.get("3") == (0, 1))
print("【负对照开始】", flush=True)
mut, n = re.subn(r"if \(!ok\) memset\(dst, 0, bytes\);", "", src)
ck("负对照变异体生成（去掉失败清零）", n == 1)
if n == 1:
    m = run(mut)
    ck(f"④ 负对照：去掉失败清零后 ② 判红（变异体读到 {m and m.get('2')}）", m is not None and m.get("2") != (0, 1))
print("【负对照结束】", flush=True)
print("全部通过" if not bad else f"有 {bad} 项红")
sys.exit(1 if bad else 0)
