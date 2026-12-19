#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""在真实共享映射上撤掉单个保护条件，只接受命中指定断言的正常失败。"""
from pathlib import Path
import subprocess
import sys
import tempfile

DIRTY = "graphics/nvn/gfx/nvn/nvn_dirty.c"
CASES = (
    ("同页较晚提交丢失", "if (fence > s->fence) s->fence = fence;", "(void)fence;",
     "N1 完成后仍受 N2 保护"),
    ("漏记别名写", "if (lg) log_append(lg, lo, hi);", "(void)lg;",
     "别名写更新原地址"),
    ("销毁抢在回写之前", "if (r && !rw_drain_pool(r))", "if (r && 0 && !rw_drain_pool(r))",
     "池在回写落地前已销毁"),
    ("借用期间释放", "if (atomic_load(&g_alias_users)) return NULL;", "",
     "别名借用期间不可释放"),
    ("同址换池未复查代际", "r->alias_generation != generation || r->aliases",
     "(!generation) || r->aliases", "不能装回旧别名"),
    ("共享页仍武装", "if (!g_alias_map || !g_alias_unmap || r->aliases)",
     "if (!g_alias_map || !g_alias_unmap)", "重叠池必须退回真等"),
    ("持锁误读解除保护", "atomic_fetch_add(&g_rw_st[NVN_DIRTY_RW_HOST], 1); return -1;",
     "atomic_fetch_add(&g_rw_st[NVN_DIRTY_RW_HOST], 1); rwp_disarm(q, tag); return -1;",
     "持锁误读不能解除保护"),
    ("落地只扫低号槽", "if (tag >= 2 && q->fence <= fence) rwp_disarm(q, tag);",
     "if (i < 4 && tag >= 2 && q->fence <= fence) rwp_disarm(q, tag);", "高号槽里的旧武装照样被 land 扫到"),
)


def main(command):
    if command.count(DIRTY) != 1:
        raise ValueError("需要一份 nvn_dirty.c")
    text = Path(DIRTY).read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory(prefix="dirty-rw-") as root:
        src = Path(root) / "dirty.c"
        exe = Path(root) / "dirty"
        for name, old, new, expected in CASES:
            if text.count(old) != 1:
                raise ValueError(f"变异位置不唯一 {old}")
            src.write_text(text.replace(old, new), encoding="utf-8")
            cmd = [str(src) if a == DIRTY else a for a in command]
            subprocess.run([*cmd, "-I" + str(Path(DIRTY).parent), "-o", str(exe)], check=True, timeout=90)
            run = subprocess.run([str(exe)], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                 text=True, timeout=10)
            hits = [line for line in run.stdout.splitlines() if line.startswith("✗ ") and expected in line]
            if run.returncode != 1 or not hits:
                raise RuntimeError(f"{name} 未命中指定断言，退出码 {run.returncode}\n{run.stdout}")
            print(f"【负对照开始】{name}\n{hits[0]}\n【负对照结束】", flush=True)
    print(f"回写读保护 {len(CASES)} 个变异全部命中指定断言")


if __name__ == "__main__":
    main(sys.argv[1:])
