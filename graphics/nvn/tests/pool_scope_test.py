#!/usr/bin/env python3
"""回放单测框架的用例级池登记作用域（t_nvn_replay.c tp_case_end / g_tp_exempt）：
① 豁免表只许删、不许加：表里每个名字都得在下面的冻结名单里，不许重复；
② 变异体（同一条编译命令，只换 t_nvn_replay.c）跑 --pool-scope，框架必须报红点名：
   - 新加一个漏删的用例（探针用例去掉注销）→ 红在「t_pool_scope_probe 收尾时还有」
   - 把探针用例加进豁免表（加表、它又不遗留）→ 冻结名单判不通过，且跑出「已不再遗留」的红
   原样编出来跑 --pool-scope 必须绿。
用法：pool_scope_test.py -- <回放宿主单测编译命令（不含 -o）>；不带参数只做 ①。"""
import pathlib
import re
import subprocess
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[3] / "tools"))
import cc_cache  # noqa: E402

TEST = "graphics/nvn/tests/t_nvn_replay.c"
# 12-18 框架上线时有遗留登记的用例。只许删（修好一个删一个），不许加
FROZEN = frozenset("""
t_buf_mirror_fail_once t_mirror_on_demand t_mirror_no_switch t_cbuf_device_range t_draw t_gs_dirty_and_topology
t_gs_bind t_tessellation t_ub_fill_async t_ub_fill_steal_all t_ub_fill_hot_predictor t_storage_sync_before_pass
t_vtx_store_war t_stage_dropped_clears_binds t_sbuf_window t_sbuf_past_pool_end t_ubo_texture t_ubo_const_sampler
t_cs_ubo_const_sampler t_const_sampler_default_sites t_ubo_texture_unregistered t_bind_reuse t_misc_fast
t_graphics_cbuf_prep_before_pass
""".split())


def exempt_names(src):
    m = re.search(r"static const char \*const g_tp_exempt\[\] = \{(.*?)\};", src, re.S)
    if not m:
        raise ValueError("找不到 g_tp_exempt 豁免表")
    return re.findall(r'"([^"]+)"', m.group(1))


def frozen_check(src):
    """返回问题列表；空 = 通过"""
    names = exempt_names(src)
    bad = [f"豁免表新加了 {n}（只许删不许加：用例自己注销）" for n in names if n not in FROZEN]
    bad += [f"豁免表重复 {n}" for n in sorted({n for n in names if names.count(n) > 1})]
    return bad


def replace_once(source, old, new):
    if source.count(old) != 1:
        raise ValueError(f"变异锚点应恰有一处：{old[:60]}")
    return source.replace(old, new)


PROBE_DEL = "    nvn_be_pool_del(m);\n}\n"
EXEMPT_OPEN = "static const char *const g_tp_exempt[] = {\n"
# (名字, 锚点, 替换, 必须出现的红行片段, 冻结名单必须判不通过)
MUTANTS = (
    ("新用例漏删", PROBE_DEL, "    (void)m;\n}\n", "用例 t_pool_scope_probe 收尾时还有 1 条池登记没注销", False),
    ("豁免表新加一个（且它不遗留）", EXEMPT_OPEN, EXEMPT_OPEN + '    "t_pool_scope_probe",\n',
     "豁免表里的用例 t_pool_scope_probe 已不再遗留池登记", True),
)


def run(compiler, src_text, work, tag):
    src = work / f"{tag}_t_nvn_replay.c"
    exe = work / f"pool_scope_{tag}"
    src.write_text(src_text, encoding="utf-8")
    command = [str(src) if arg == TEST else arg for arg in compiler]
    cc_cache.run([*command, "-I", str(pathlib.Path(TEST).parent), "-o", str(exe)], check=True, timeout=300)
    return subprocess.run([str(exe), "--pool-scope"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                          text=True, timeout=60)


def main(argv):
    source = pathlib.Path(TEST).read_text(encoding="utf-8")
    fails = 0
    bad = frozen_check(source)
    print(f"① 豁免表只许删：{len(exempt_names(source))} 个名字（冻结名单 {len(FROZEN)}）→ {'通过' if not bad else '；'.join(bad)}")
    fails += bool(bad)
    if "--" not in argv:
        return 1 if fails else 0
    compiler = argv[argv.index("--") + 1:]
    if compiler.count(TEST) != 1:
        raise ValueError(f"编译参数应恰含一处 {TEST}")
    with tempfile.TemporaryDirectory(prefix="pool-scope-") as directory:
        work = pathlib.Path(directory)
        r = run(compiler, source, work, "base")
        ok = r.returncode == 0 and "【红】" not in r.stdout
        print(f"② 原样 --pool-scope：期望 rc=0 无红 → rc={r.returncode} {'✓' if ok else '✗'}")
        if not ok:
            print(r.stdout, end="")
        fails += not ok
        print("【负对照开始】", flush=True)
        for i, (name, old, new, red, frozen_bad) in enumerate(MUTANTS):
            text = replace_once(source, old, new)
            fb = bool(frozen_check(text))
            r = run(compiler, text, work, f"m{i}")
            hit = r.returncode == 1 and any(line.startswith("【红】") and red in line for line in r.stdout.splitlines())
            ok = hit and fb == frozen_bad
            print(f"② 变异「{name}」：期望 rc=1 红在「{red}」、冻结名单{'判不通过' if frozen_bad else '通过'}"
                  f" → rc={r.returncode}、{'红在点名行' if hit else '没红在点名行'}、冻结名单{'判不通过' if fb else '通过'} {'✓' if ok else '✗'}")
            if not ok:
                print(r.stdout, end="")
            fails += not ok
    if "--" in argv:
        print("【负对照结束】")
    print("PASS: 池登记作用域框架" if not fails else f"FAIL: {fails} 项")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
