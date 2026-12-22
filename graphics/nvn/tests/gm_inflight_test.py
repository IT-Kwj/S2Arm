#!/usr/bin/env python3
"""裸池表槽全在飞时等谁 / 加槽（rp_gmem.h gm_wait_fence、gm_grow），不再整笔跳过。

期望全部手算（本次提交栅栏 cur = 1000；槽里栅栏等于 cur 的被本次占着：本次建的表，或本次从它继承、拷贝要读它）：
① 槽栅栏 {300, 200, 250, 260} → 等 200（都已交出，取最小）。
② 槽栅栏 {1000, 350, 1000, 1000} → 等 350（本次占着的等不得）。
③ 四个槽栅栏都是 1000 → 0（vivo 12-21 实测：本次三槽 + 被继承的上一槽，上一槽提交号是旧的、栅栏已是本次的）。
④ 栅栏为 0 的槽（没在飞）不算：{0, 90, 1000, 1000} → 等 90。
⑤ gm_grow：起步 4 槽，连加 4 次得到槽 4、5、6、7，第 5 次返回空（上限 8）；gm_reset 后回到 4 槽。
⑥ 结构：gm_prepare 里 gm_take 取不到 → gm_wait_fence(rp_sub_fence()) → nvn_gpu_fence_wait → 再取 → gm_grow → 才回 pool_map_in_flight。
⑦ 负对照：把「栅栏小于本次」换回「提交号不是本次」（旧判法）→ ③ 读到 1000（去等本次自己的栅栏），红。
"""
import re, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
src = (ROOT / "graphics/nvn/replay/rp_gmem.h").read_text()
bad = 0
def ck(what, ok):
    global bad
    print(("✓ " if ok else "✗ ") + what); bad += not ok

def grab(pat):
    m = re.search(pat, src, re.S)
    return m.group(0) if m else None

fn = grab(r"static uint64_t gm_wait_fence\(.*?\n}\n")
grow = grab(r"static struct gm_slot \*gm_grow\(void\)[^\n]*\n")
prep = grab(r"static const char \*gm_prepare\(.*?\n}\n") or ""

DRIVER = r"""
#include <stdint.h>
#include <stdio.h>
#include <string.h>
enum { GM_SLOTS = 4, GM_SLOTS_MAX = 8 };
struct gm_slot { uint64_t fence, sub; };
static struct gm_slot gm_slots[GM_SLOTS_MAX];
static int gm_nslots = GM_SLOTS;
@BODY@
static void set(const uint64_t v[4]) { for (int i = 0; i < 4; i++) { gm_slots[i].sub = 47615 + (i > 0); gm_slots[i].fence = v[i]; } }
int main(void) {
    const uint64_t a[4] = {300, 200, 250, 260}, b[4] = {1000, 350, 1000, 1000}, c[4] = {1000, 1000, 1000, 1000}, d[4] = {0, 90, 1000, 1000};
    set(a); printf("a %llu\n", (unsigned long long)gm_wait_fence(1000));
    set(b); printf("b %llu\n", (unsigned long long)gm_wait_fence(1000));
    set(c); printf("c %llu\n", (unsigned long long)gm_wait_fence(1000));
    set(d); printf("d %llu\n", (unsigned long long)gm_wait_fence(1000));
    char g[64] = ""; for (int i = 0; i < 5; i++) { struct gm_slot *s = gm_grow(); char t[8]; snprintf(t, sizeof t, "%d,", s ? (int)(s - gm_slots) : -1); strcat(g, t); }
    printf("grow %s%d\n", g, gm_nslots);
    return 0;
}
"""
WANT = {"a": "200", "b": "350", "c": "0", "d": "90", "grow": "4,5,6,7,-1,8"}

def run(body):
    with tempfile.TemporaryDirectory() as td:
        t = Path(td); (t / "d.c").write_text(DRIVER.replace("@BODY@", body))
        cc = subprocess.run(["cc", "-O1", "-o", str(t / "d"), str(t / "d.c")], capture_output=True, text=True)
        if cc.returncode: print(cc.stderr[-2000:]); return None
        out = subprocess.run([str(t / "d")], capture_output=True, text=True, timeout=30).stdout
        return {l.split(" ", 1)[0]: (l.split(" ", 1)[1] if " " in l else "") for l in out.splitlines()}

ck("从 rp_gmem.h 抽出 gm_wait_fence 与 gm_grow", fn is not None and grow is not None)
r = run(fn + grow) if fn and grow else None
ck("编译并跑起", r is not None)
if r:
    for k, w in WANT.items(): ck(f"{k}：期望「{w}」读到「{r.get(k)}」", r.get(k) == w)
ck("⑤ gm_reset 把槽数拨回 4、释放全部 8 个槽", "gm_nslots = GM_SLOTS;" in src and "for (int i = 0; i < GM_SLOTS_MAX; i++) {\n        if (gm_slots[i].buf)" in src)
idx = [prep.find(x) for x in ("gm_take(prev)", "gm_wait_fence(rp_sub_fence())", "nvn_gpu_fence_wait(", "gm_grow()", '"pool_map_in_flight"')]
ck("⑥ gm_prepare：取不到 → 选栅栏 → 等 → 再取 → 加槽 → 才具名跳过", -1 < idx[0] < idx[1] < idx[2] < idx[3] < idx[4] and prep.count("gm_take(prev)") == 2)
print("【负对照开始】", flush=True)
m1, n1 = re.subn(r"s->fence < cur", "s->sub != 47616", fn or "")
r1 = run(m1 + grow) if n1 == 1 else None
ck(f"⑦ 负对照：换回按提交号判 → c 红（变异体读到「{r1 and r1.get('c')}」）", r1 is not None and r1.get("c") != WANT["c"])
print("【负对照结束】", flush=True)
print("全部通过" if not bad else f"有 {bad} 项红")
sys.exit(1 if bad else 0)
