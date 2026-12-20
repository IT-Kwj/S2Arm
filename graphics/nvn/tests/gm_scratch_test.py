#!/usr/bin/env python3
"""池表同步的临时内存跨调用复用（rp_gmem.h gm_scratch / gm_ranges）：不再每次同步 malloc / free 大块。

期望全部手算：
① gm_scratch 依次要 100、50、100、200、150 字节 → realloc 只在超过已有容量时调：2 次（100、200）；
   50 / 100 / 150 返回同一块；最终容量 200。
② realloc 失败（要 300 时返回 NULL）→ gm_scratch 返回 NULL，原块和容量 200 保持不变。
③ 结构：gm_copy_run、gm_prepare 里没有 malloc / free 调用（ranges 只在 gm_ranges 为空时分配一次）；
   gm_reset 释放 gm_ranges 与 gm_tmp 并把容量清零。
④ 负对照：容量判据改成恒真 → ① 的 realloc 次数变 6（含第 6 次要 150），红。
"""
import re, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
src = (ROOT / "graphics/nvn/replay/rp_gmem.h").read_text()
bad = 0
def ck(what, ok):
    global bad
    print(("✓ " if ok else "✗ ") + what); bad += not ok

def fn(name):
    m = re.search(r"static [^\n]*\b" + name + r"\(.*?\n}\n", src, re.S)
    return m.group(0) if m else ""

DRIVER = r"""
#include <stdio.h>
#include <stdlib.h>
static int nre, fail_at;
static void *my_realloc(void *p, size_t n) { nre++; if (fail_at && n == (size_t)fail_at) return NULL; return realloc(p, n); }
#define realloc my_realloc
static void *gm_tmp; static size_t gm_tmp_cap;
@BODY@
int main(void) {
    int want[] = {100, 50, 100, 200, 150}; void *first = NULL; int same = 1;
    for (int i = 0; i < 5; i++) { void *p = gm_scratch(want[i]); if (i == 0) first = p; if ((i == 1 || i == 2) && p != first) same = 0; }
    void *big = gm_scratch(150);
    printf("re %d\ncap %zu\nsame %d\n", nre, gm_tmp_cap, same);
    fail_at = 300; void *q = gm_scratch(300);
    printf("fail %d %d %zu\n", q == NULL, gm_tmp == big, gm_tmp_cap);
    return 0;
}
"""
WANT = {"re": "2", "cap": "200", "same": "1", "fail": "1 1 200"}

def run(body):
    with tempfile.TemporaryDirectory() as td:
        t = Path(td); (t / "d.c").write_text(DRIVER.replace("@BODY@", body))
        cc = subprocess.run(["cc", "-O1", "-o", str(t / "d"), str(t / "d.c")], capture_output=True, text=True)
        if cc.returncode: print(cc.stderr[-1500:]); return None
        out = subprocess.run([str(t / "d")], capture_output=True, text=True, timeout=30).stdout
        return {l.split(" ", 1)[0]: l.split(" ", 1)[1] for l in out.splitlines() if " " in l}

body = fn("gm_scratch")
ck("抽出 gm_scratch", bool(body))
r = run(body) if body else None
ck("编译并跑起", r is not None)
if r:
    for k, w in WANT.items(): ck(f"{k}：期望「{w}」读到「{r.get(k)}」", r.get(k) == w)
for name in ("gm_copy_run", "gm_prepare"):
    b = fn(name)
    ck(f"③ {name} 里没有 free 调用", bool(b) and not re.search(r"\bfree\(", b))
    ck(f"③ {name} 里 malloc 只有 gm_ranges 一次性分配", bool(b) and all("gm_ranges = malloc" in l for l in b.splitlines() if re.search(r"\bmalloc\(", l)))
rs = fn("gm_reset")
ck("③ gm_reset 释放 gm_ranges / gm_tmp 并清容量", all(x in rs for x in ("free(gm_ranges)", "free(gm_tmp)", "gm_tmp_cap = 0")))
print("【负对照开始】", flush=True)
m, n = re.subn(r"if \(n > gm_tmp_cap\)", "if (1)", body)
r2 = run(m) if n == 1 else None
ck(f"④ 负对照：恒 realloc → re 红（变异体读到「{r2 and r2.get('re')}」）", r2 is not None and r2.get("re") != WANT["re"])
print("【负对照结束】", flush=True)
print("全部通过" if not bad else f"有 {bad} 项红")
sys.exit(1 if bad else 0)
