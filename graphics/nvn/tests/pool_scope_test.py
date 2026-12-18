#!/usr/bin/env python3
"""回放单测框架的用例级池登记作用域（t_nvn_replay.c tp_case_end）：用例收尾还有没注销的池登记就报红点名，没有豁免。
变异体（同一条编译命令，只换 t_nvn_replay.c）跑 --pool-scope：新加一个漏删的用例（探针用例去掉注销）→ 必须红在
「t_pool_scope_probe 收尾时还有」；原样编出来必须绿（12-18 上线时 24 个遗留用例已全部改成自己注销，没有豁免名单）。
用法：pool_scope_test.py -- <回放宿主单测编译命令（不含 -o）>"""
import pathlib
import subprocess
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parents[3] / "tools"))
import cc_cache  # noqa: E402

TEST = "graphics/nvn/tests/t_nvn_replay.c"


def replace_once(source, old, new):
    if source.count(old) != 1:
        raise ValueError(f"变异锚点应恰有一处：{old[:60]}")
    return source.replace(old, new)


PROBE_DEL = "    nvn_be_pool_del(m);\n}\n"
# (名字, 锚点, 替换, 必须出现的红行片段)
MUTANTS = (
    ("新用例漏删", PROBE_DEL, "    (void)m;\n}\n", "用例 t_pool_scope_probe 收尾时还有 1 条池登记没注销"),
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
    if "--" not in argv:
        print("用法：pool_scope_test.py -- <回放宿主单测编译命令（不含 -o）>")
        return 2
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
        for i, (name, old, new, red) in enumerate(MUTANTS):
            r = run(compiler, replace_once(source, old, new), work, f"m{i}")
            ok = r.returncode == 1 and any(line.startswith("【红】") and red in line for line in r.stdout.splitlines())
            print(f"② 变异「{name}」：期望 rc=1 红在「{red}」 → rc={r.returncode}、{'红在点名行' if ok else '没红在点名行'} {'✓' if ok else '✗'}")
            if not ok:
                print(r.stdout, end="")
            fails += not ok
    if "--" in argv:
        print("【负对照结束】")
    print("PASS: 池登记作用域框架" if not fails else f"FAIL: {fails} 项")
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
