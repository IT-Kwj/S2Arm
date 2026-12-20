#!/usr/bin/env python3
"""池表快照数组的同尺寸块回收（backend_vulkan_pool.inc pool_blk_get / pool_blk_put / pool_blk_drain_locked）。

期望全部手算（POOL_BLK_N 取源码值 24）：
① put(A,100) put(B,200) 后 get(200) → B、get(100) → A，malloc 0 次；再 get(100) → 新分配，malloc 1 次。
② 同尺寸放两块再取两次 → 两次都命中（各取一块、不重复返回同一块）。
③ 放满 24 块后第 25 块 → 直接 free（free 计 1），缓存里仍是 24 块。
④ drain → 24 块全部 free（free 再计 24），之后 get(100) 走 malloc。
⑤ put(NULL, 8) 不占槽。
⑥ 结构：pool_destroy_locked 不再直接 free 七个数组（只 free changed 与表本身）；增量更新的 objects / images / tbufs、
   pool_build_index 的五个数组都走 pool_blk_get；去重表与按图键表取回后清零；会话关闭在销毁全部快照之后 drain。
⑦ 负对照：get 不比尺寸（任意块都命中）→ ① 红。
"""
import re, subprocess, sys, tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
inc = (ROOT / "android/native/nvn/backend_vulkan_pool.inc").read_text()
be = (ROOT / "android/native/nvn/backend_vulkan.c").read_text()
bad = 0
def ck(what, ok):
    global bad
    print(("✓ " if ok else "✗ ") + what); bad += not ok

m = re.search(r"enum \{ POOL_BLK_N = \d+ \};.*?static void pool_blk_drain_locked\(void\) \{.*?\n}\n", inc, re.S)
body = m.group(0) if m else ""
ck("抽出 pool_blk_*", bool(body))
DRIVER = r"""
#include <stdio.h>
#include <stdlib.h>
static int nm, nf;
static void *my_malloc(size_t n) { nm++; return malloc(n); }
static void my_free(void *p) { if (p) nf++; free(p); }
#define malloc my_malloc
#define free my_free
@BODY@
int main(void) {
    void *A = my_malloc(100), *B = my_malloc(200); nm = 0;
    pool_blk_put(A, 100); pool_blk_put(B, 200);
    void *g1 = pool_blk_get(200), *g2 = pool_blk_get(100);
    printf("hit %d %d %d\n", g1 == B, g2 == A, nm);
    void *g3 = pool_blk_get(100); printf("miss %d\n", nm);
    pool_blk_put(g2, 64); pool_blk_put(g3, 64); void *h1 = pool_blk_get(64), *h2 = pool_blk_get(64);
    printf("two %d\n", h1 && h2 && h1 != h2);
    pool_blk_put(g1, 1); pool_blk_put(h1, 2); pool_blk_put(h2, 3); pool_blk_put(NULL, 8);
    int used = 0; for (int i = 0; i < POOL_BLK_N; i++) used += g_pool_blk[i].p != NULL;
    printf("null %d\n", used);
    for (int i = 0; i < POOL_BLK_N - 3; i++) pool_blk_put(my_malloc(32), 32);
    nf = 0; pool_blk_put(my_malloc(32), 32);
    used = 0; for (int i = 0; i < POOL_BLK_N; i++) used += g_pool_blk[i].p != NULL;
    printf("full %d %d\n", nf, used);
    nf = 0; pool_blk_drain_locked(); nm = 0; void *z = pool_blk_get(100);
    printf("drain %d %d\n", nf, nm); my_free(z);
    return 0;
}
"""
N = int(re.search(r"POOL_BLK_N = (\d+)", body).group(1)) if body else 0
WANT = {"hit": "1 1 0", "miss": "1", "two": "1", "null": "3", "full": f"1 {N}", "drain": f"{N} 1"}
def run(b):
    with tempfile.TemporaryDirectory() as td:
        t = Path(td); (t / "d.c").write_text(DRIVER.replace("@BODY@", b))
        cc = subprocess.run(["cc", "-O1", "-o", str(t / "d"), str(t / "d.c")], capture_output=True, text=True)
        if cc.returncode: print(cc.stderr[-1500:]); return None
        out = subprocess.run([str(t / "d")], capture_output=True, text=True, timeout=30).stdout
        return {l.split(" ", 1)[0]: l.split(" ", 1)[1] for l in out.splitlines() if " " in l}
r = run(body) if body else None
ck("编译并跑起", r is not None)
if r:
    for k, w in WANT.items(): ck(f"{k}：期望「{w}」读到「{r.get(k)}」", r.get(k) == w)

def fn(pat):
    mm = re.search(pat + r".*?\n}\n", inc, re.S); return mm.group(0) if mm else ""
d = fn(r"static void pool_destroy_locked\(struct nvn_gpu_pool_table_s \*t\) \{")
ck("⑥ 销毁只直接 free changed 与表本身", bool(d) and sorted(re.findall(r"\bfree\(([^)]*)\)", d)) == ["t", "t->changed"])
bi = fn(r"static void pool_build_index\(struct nvn_gpu_pool_table_s \*t\) \{")
ck("⑥ 按图索引五个数组走 pool_blk_get、两张表清零", bi.count("pool_blk_get(") == 5 and "memset(seen, 0" in bi and "memset(ik, 0" in bi and not re.search(r"\b(malloc|calloc)\(", bi))
up = fn(r"nvn_gpu_rc nvn_gpu_pool_update\(")
ck("⑥ 增量更新 objects / images / tbufs 走 pool_blk_get", all(f"t->{x} = pool_blk_get(" in up for x in ("objects", "images", "tbufs")))
ck("⑥ 会话关闭在销毁全部快照后 drain", re.search(r"while \(g\.pools\) pool_destroy_locked\(g\.pools\);\n\s*pool_blk_drain_locked\(\);", be) is not None)
print("【负对照开始】", flush=True)
mut, n = re.subn(r"g_pool_blk\[i\]\.p && g_pool_blk\[i\]\.bytes == bytes", "g_pool_blk[i].p", body)
r2 = run(mut) if n == 1 else None
ck(f"⑦ 负对照：不比尺寸 → hit 红（变异体读到「{r2 and r2.get('hit')}」）", r2 is not None and r2.get("hit") != WANT["hit"])
print("【负对照结束】", flush=True)
print("全部通过" if not bad else f"有 {bad} 项红")
sys.exit(1 if bad else 0)
