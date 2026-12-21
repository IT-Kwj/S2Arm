#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""随包 Python 不许用 Windows 上没有的 os 接口 / 模块（12-21 门禁；同一个坑第三次：11-06 nro_to_nso、12-10 merge_extract、12-21 pack/img.py 的 os.pread，
Windows 玩家出包整单 AttributeError）。

扫哪些：发版引擎快照收的全部 .py——launchers/macos/bundle_engine.py 的 INPUTS + android/（发版给了安卓预编引擎时收，Windows 发版 zip 带它，
  安卓出包走 android/tools）、按同一个 include_source 去掉测试树。Windows 发版 zip 的 Engine/ 就是这一份。
报什么（按语法树，不按文本）：
  · os.<名>：BANNED 里的名字（Windows 的 CPython 没有：pread / pwrite / statvfs / fork / getuid / uname / O_NOFOLLOW …）
  · from os import <名>：同上
  · import <模块>：BANNED_MODULES（fcntl / resource / pwd / grp / termios / pty / tty / posix …，Windows 上 import 就 ImportError）
不报（已经按平台分开了）：
  · 在 if / 条件表达式里，条件提到 os.name / sys.platform / platform.system / hasattr(os, …) / WIN / IS_WIN / POSIX / darwin / linux 之类平台判断
  · 在 try 里、except 有意接住缺接口（AttributeError / ImportError / ModuleNotFoundError / NameError）；except Exception / 裸 except 不算（只是报错收尾）
  · 只在上面这些位置被调的本文件顶层函数（平台分派：clonedir 的 linux_snapshot / mac_snapshot），函数体整个算已分开
  · 同一段代码前面已经有「if <平台判断>: return / raise / continue / break」把 Windows 挡在外面
  · getattr(os, '<名>', 缺省)（本来就不是属性访问）
豁免：
  · 行尾「# win-ok：<理由>」只豁免这一行（理由必填）
  · tools/win_py_ok.tsv：<仓库相对路径><TAB><理由>，整个文件不在 Windows 上跑（只在安卓设备 / Linux 容器 / Mac 上跑）；理由必填，条目对应的文件没有命中 = 过期条目，同样报
用法：tools/win_py_lint.py [<仓库根>]   命中 / 过期条目逐行打到标准输出，退 1；干净退 0，不打字
"""
import ast
import os
import re
import sys
from pathlib import Path

# Windows 的 CPython（3.12）没有的 os 属性（官方文档 Availability 不含 Windows，且在 Windows 上 hasattr 为假；只收会被我们用到的那一类）
BANNED = frozenset("""
pread pwrite preadv pwritev posix_fallocate posix_fadvise statvfs fstatvfs sync fdatasync
fork forkpty register_at_fork killpg getuid geteuid getgid getegid getgroups setuid setgid seteuid setegid setreuid setregid
setsid getsid setpgid getpgid getpgrp setpgrp getresuid getresgid initgroups getpriority setpriority nice
sched_getaffinity sched_setaffinity sched_yield sched_param getloadavg uname sysconf pathconf fpathconf confstr sysconf_names
mkfifo mknod major minor makedev chown lchown fchown fchdir chroot lchmod lchflags chflags lockf
wait3 wait4 waitid WNOHANG WUNTRACED WCONTINUED WIFEXITED WEXITSTATUS WIFSIGNALED WTERMSIG
sendfile copy_file_range splice memfd_create eventfd pidfd_open posix_spawn posix_spawnp
openpty ttyname ctermid tcgetpgrp tcsetpgrp
O_CLOEXEC O_NOFOLLOW O_NONBLOCK O_DIRECTORY O_SYNC O_DSYNC O_NOCTTY O_ASYNC O_NDELAY O_PATH O_TMPFILE O_NOATIME O_DIRECT
""".split())
BANNED_MODULES = frozenset("fcntl resource pwd grp termios pty tty posix crypt syslog spwd nis grp curses readline".split())
PLATFORM = re.compile(r"os\.name|sys\.platform|platform\.system|hasattr\(\s*os\b|\bWIN\b|\bIS_WIN|\bWINDOWS\b|_WIN\b|\bON_WIN|\bPOSIX\b|\bposix\b|darwin|linux|\bnt\b", re.I)
CATCHES = {"AttributeError", "ImportError", "ModuleNotFoundError", "NameError"}   # 只认有意的退路；except Exception / 裸 except 只是报错收尾，作业照样失败（12-21 img.py 的 os.pread 就在 main 的 except Exception 里），不算分开
EXEMPT_LINE = re.compile(r"#\s*win-ok：\s*\S")
TABLE = "tools/win_py_ok.tsv"


def platform_test(node):
    try:
        return bool(PLATFORM.search(ast.unparse(node)))
    except Exception:
        return False


def catches(handler):
    t = handler.type
    if t is None:
        return False
    names = [e for e in (t.elts if isinstance(t, ast.Tuple) else [t])]
    return any((isinstance(n, ast.Name) and n.id in CATCHES) or (isinstance(n, ast.Attribute) and n.attr in CATCHES) for n in names)


def exits(body):
    """这段语句一定离开（return / raise / continue / break；if 两支都离开；try 正常路径与每个 except 都离开）"""
    if not body:
        return False
    s = body[-1]
    if isinstance(s, (ast.Return, ast.Raise, ast.Continue, ast.Break)):
        return True
    if isinstance(s, ast.Expr) and isinstance(s.value, ast.Call) and ast.unparse(s.value.func) in ("sys.exit", "os._exit", "exit", "quit"):
        return True
    if isinstance(s, ast.If):
        return exits(s.body) and exits(s.orelse)
    if isinstance(s, ast.Try):
        return (exits(s.body) or exits(s.orelse)) and all(exits(h.body) for h in s.handlers) or exits(s.finalbody)
    if isinstance(s, ast.With):
        return exits(s.body)
    if isinstance(s, ast.While) and isinstance(s.test, ast.Constant) and s.test.value is True:   # while True 不 break：出不来，只能经 return / raise 离开
        return not any(isinstance(b, ast.Break) for b in _own_loop_nodes(s.body))
    return False


def _own_loop_nodes(body):
    """body 里属于这一层循环的语句（不进嵌套的 for / while / 函数：它们里的 break 不跳出这层）"""
    for s in body:
        yield s
        if not isinstance(s, (ast.For, ast.AsyncFor, ast.While, ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)):
            for f in ("body", "orelse", "finalbody", "handlers"):
                v = getattr(s, f, None)
                if isinstance(v, list):
                    yield from _own_loop_nodes([x for x in v if isinstance(x, ast.stmt)] + [y for h in v if isinstance(h, ast.ExceptHandler) for y in h.body])


class Finder(ast.NodeVisitor):
    """hits：(行, 写法, 已按平台分开, 所在顶层函数)；refs：(顶层函数名, 这处引用已按平台分开, 引用所在顶层函数)"""
    def __init__(self, functions):
        self.stack, self.hits, self.refs, self.functions = [], [], [], functions

    def owner(self):
        return self.stack[1].name if len(self.stack) > 1 and isinstance(self.stack[1], (ast.FunctionDef, ast.AsyncFunctionDef)) else None

    def visit_Name(self, node):
        if node.id in self.functions and isinstance(node.ctx, ast.Load):
            self.refs.append((node.id, self.guarded(node), self.owner()))
        self.generic_visit(node)

    def generic_visit(self, node):
        self.stack.append(node)
        super().generic_visit(node)
        self.stack.pop()

    def guarded(self, node):
        chain = self.stack + [node]
        for i, a in enumerate(self.stack):
            child = chain[i + 1]
            if isinstance(a, (ast.If, ast.IfExp, ast.While)) and platform_test(a.test):
                return True
            if isinstance(a, ast.BoolOp) and any(platform_test(v) for v in a.values if v is not child):
                return True   # hasattr(os, 'x') and os.x(...)
            if isinstance(a, ast.Try) and child in a.body and any(catches(h) for h in a.handlers):
                return True
            for field in ("body", "orelse", "finalbody"):   # 前面已有 if <平台判断>: return / raise … 挡掉
                seq = getattr(a, field, None)
                if isinstance(seq, list) and child in seq:
                    for s in seq[:seq.index(child)]:
                        if isinstance(s, ast.If) and platform_test(s.test) and (exits(s.body) or exits(s.orelse)):
                            return True
        return False

    def hit(self, node, what):
        self.hits.append((node.lineno, what, self.guarded(node), self.owner()))

    def visit_Attribute(self, node):
        if isinstance(node.value, ast.Name) and node.value.id == "os" and node.attr in BANNED:
            self.hit(node, f"os.{node.attr}")
        self.generic_visit(node)

    def visit_ImportFrom(self, node):
        if node.module == "os":
            for a in node.names:
                if a.name in BANNED:
                    self.hit(node, f"from os import {a.name}")
        elif node.module and node.module.split(".")[0] in BANNED_MODULES and node.level == 0:
            self.hit(node, f"from {node.module} import …")
        self.generic_visit(node)

    def visit_Import(self, node):
        for a in node.names:
            if a.name.split(".")[0] in BANNED_MODULES:
                self.hit(node, f"import {a.name}")
        self.generic_visit(node)


def scan(path, text):
    try:
        tree = ast.parse(text, filename=str(path))
    except SyntaxError:
        return []   # 语法错由别的门禁报（py_compile），这里不重复
    functions = {d.name for d in tree.body if isinstance(d, (ast.FunctionDef, ast.AsyncFunctionDef))}
    f = Finder(functions)
    f.visit(tree)
    # 只在平台分支里被调的顶层函数（clonedir 的 linux_snapshot / mac_snapshot、pak_crypto 的 _scan_forked）：本文件里每处引用都已按平台分开，
    # 或在这样的函数里 → 函数体整个算已分开。从「全都分开」往下删到不动点；一处引用都没有的不算（可能被别的文件 import 调）
    only = {n for n in functions if any(r[0] == n for r in f.refs)}
    while True:
        drop = {n for n in only if any(r[0] == n and not r[1] and r[2] not in only for r in f.refs)}
        if not drop:
            break
        only -= drop
    lines = text.splitlines()
    return sorted({(n, w) for n, w, g, owner in f.hits if not g and owner not in only
                   and not EXEMPT_LINE.search(lines[n - 1] if n <= len(lines) else "")})


def scope(root):
    """发版引擎快照（带安卓引擎的发版配置）里的 .py：同 bundle_engine.snapshot_files，inputs 固定按发版带 android/ 算，不看本机环境变量"""
    import subprocess
    sys.path.insert(0, str(root / "launchers/macos"))
    import bundle_engine
    names = subprocess.check_output(["git", "-C", str(root), "ls-files", "-co", "--exclude-standard", "-z", "--", *bundle_engine.INPUTS, "android"]).split(b"\0")
    return [Path(os.fsdecode(n)) for n in sorted(set(names) - {b""}) if os.fsdecode(n).endswith(".py") and bundle_engine.include_source(Path(os.fsdecode(n)))]


def table(root):
    out, bad = {}, []
    p = root / TABLE
    if p.is_file():
        for i, line in enumerate(p.read_text(encoding="utf-8").splitlines(), 1):
            if not line.strip() or line.startswith("#"):
                continue
            path, _, why = line.partition("\t")
            if not why.strip():
                bad.append(f"{TABLE}:{i}: 豁免没写理由：{path}")
            out[path.strip()] = why.strip()
    return out, bad


def problems(root, files=None):
    """命中 + 豁免表问题，逐行（空 = 干净）。files 缺省按发版快照算（scope）"""
    ok, out = table(root)
    used = set()
    for rel in (scope(root) if files is None else files):
        f = root / rel
        if not f.is_file():
            continue
        hits = scan(rel, f.read_text(encoding="utf-8", errors="replace"))
        key = Path(rel).as_posix()
        if key in ok:
            if hits:
                used.add(key)
            continue
        out += [f"{key}:{n}: {w}（Windows 的 Python 没有；按平台分开、换成跨平台写法，或行尾 # win-ok：<理由> / {TABLE} 整文件豁免）" for n, w in hits]
    out += [f"{TABLE}: 过期条目（文件不在发版快照里或已没有命中）：{k}" for k in sorted(set(ok) - used)]
    return out


def main(argv):
    root = Path(argv[1] if len(argv) > 1 else Path(__file__).resolve().parent.parent).resolve()
    out = problems(root)
    for p in out:
        print(p)
    return 1 if out else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
