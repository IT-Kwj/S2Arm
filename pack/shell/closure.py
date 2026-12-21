#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright 2026 S2Arm contributors
"""预编壳的实际输入闭包（维护者 11-04：壳编号 = 壳构建输入的指纹，取 make ios 出壳实际读到的文件，不手挑）。
make ios 由 clang / dotnet / Python / cp 等多种进程组成，阶段键的 Python 读入钩子（tools/stage_deps_hook）只看得到 Python；这里改用文件访问时间：
出壳前把仓库里算输入的文件（git 跟踪 + 未忽略，同 tools/stage_deps.py）的访问时间设成固定旧值，出壳后访问时间变新的就是这次被读过的——
任何进程读都算（APFS / ReFS 读文件会更新访问时间：访问时间早于 24 小时前时必更新）。

  closure.py mark    [<仓库根>] [--list-from <带 .git 的树>]   出壳前：访问时间设旧（只改访问时间，不改内容与修改时间）；
                                         --list-from：文件清单从那棵树取（门禁 iOS 编译在没有 .git 的私有镜像里编，tools/gate_ios.sh）
  closure.py observed [<仓库根>]          出壳后：打印被读过的文件（仓库相对路径，一行一个，已排序）
  closure.py check   [<仓库根>]           出壳后：被读过、但输入表 pack/stage_inputs/shell.tsv 没覆盖（不是「入」/「外」的文件，也不在其列的目录下）→ 逐个点名、退出 1
  closure.py pyimports [<仓库根>]          不出壳的静态核对（11-06 维护者：列车没有出壳这一步，#1586 让 pack/ship_ext.py import 新增的 tools/module_order.py、
                                         没登记就合进 main，全线出壳红）：表里「入」的 .py 逐个解析 import，顺着解析到的仓库模块递归，没被表覆盖的报红；几秒内跑完。
                                         另核 MSBuild 隐式文件（12-06 仓根新加 Directory.Build.props 同因出壳红）：「入」的 .csproj / .cs 往上逐级的 Directory.Build.* / Directory.Packages.props 必须在表里
  closure.py csiblings [<仓库根>]          不出壳的静态核对（11-10 v0.2.3 出壳红：单只 Joy-Con 2 新增 runtime/ns2pro/NS2JoyCon.c 没登记，列车没有出壳这一步）：
                                         表里逐文件登记过的目录下，git 跟踪的 C 系文件（.c .m .mm .cpp .h .hpp .inc）必须是「入」「外」或「不」（不编进壳）之一；
                                         没登记的点名、退 1。「不」行只给本核对用，出壳闭包与壳编号都不认它
  closure.py cincludes [<仓库根>]          不出壳的静态核对（12-17：fix/android-rewrite-gen 让「入」的 runtime/src/pack_apply.c 新 #include "../rewriter/rewrite_gen.h"、没登记，
                                         入车两层都不出壳，到门禁「iOS 全量编译」才被出壳闭包拦红退回）：从「入」的 C 系文件起，顺着 #include / #import "…"（引号式，
                                         先按本文件目录、再按仓库根解析到 git 跟踪文件）递归，被引用到、表里没覆盖的点名、退 1。只看出壳（iOS）这一侧会编到的分支：
                                         #if 里只认表 SHELL_MACROS 的宏（平台宏 + 出壳不定义的单测 / 三方开关），其余宏一律当「可能」两边都算（宁宽不漏）
  closure.py mkwild [<仓库根>]            不出壳的静态核对（12-21：graphics/gles-entry 新建 graphics/nvn/gfx/gles/gles_entry.c，「入」的 runtime/build.mk 里
                                         S2A_DECL_SRCS := $(wildcard … graphics/nvn/gfx/*/*.c …) 把它收进来、pack/pkg_srcs.py 逐个读它的声明行，没登记；
                                         上面三道核对都看不到 make 通配，到合入后的「iOS 全量编译」才红）：表里「入」的 Makefile / *.mk 里的 $(wildcard …)，
                                         已经匹配到「入」文件的通配就是出壳输入通配，它匹配到的每个 git 跟踪文件都要登记（「入」「外」或「不」）；
                                         一个「入」文件都没匹配到的通配（单测目标 runtime/tests/t_*.c 这类）不是出壳输入，不管。带变量的通配解析不了，跳过
  closure.py suggest [<仓库根>]           冷出壳后：把被读过的文件收成表行（目录里跟踪文件被读 ≥ 80% 的整目录收成一行，多收只会多重出壳、不会漏）

新依赖只能经由已登记文件的改动引入（加 #include、加源文件都要改已登记的源码 / 构建脚本），而改动必然让那部分重编、新文件被读到，
所以热出壳（有缓存）时 check 也能抓到漏登记；本机制只管仓库内文件，仓库外的工具链版本另记（壳编号含 iOS 最低版本；编译器版本见壳清单 details）。
"""
import hashlib
import os
import re
import subprocess
import sys
import tempfile

MARK = 978307200   # 2001-01-01 00:00:00 UTC：访问时间设成它（早于 24 小时前，任何读都会把它更新到现在）
H = os.path.dirname(os.path.abspath(__file__)); R0 = os.path.dirname(os.path.dirname(H))
TABLE = 'pack/stage_inputs/shell.tsv'


def tracked(repo):   # 仓库里算输入的文件：git 跟踪 + 未跟踪但没被忽略（构建产物 / 缓存被 .gitignore 挡掉）
    out = subprocess.run(['git', '-C', repo, 'ls-files', '-co', '--exclude-standard', '-z'], capture_output=True, check=True).stdout
    return sorted(f for f in out.decode('utf-8', 'surrogateescape').split('\0') if f)


def listing(repo):   # mark 时存下的文件清单：observed 不再调 git（git ls-files 会读 .gitignore，自己把它们记成「被读过」）
    return os.path.join(tempfile.gettempdir(), 's2a-shell-closure-' + hashlib.sha1(os.path.realpath(repo).encode()).hexdigest()[:12] + '.txt')


def settle_index(repo):
    """mark 前把 git 索引里「刚写过」的条目刷成干净（11-07 定因：新检出 / 刚合并的树，最后一秒写出的文件与索引同一秒 = 「racily clean」，
    之后任何全树 git status / diff 都要重读它们的内容——即使 core.trustctime=false；冷出壳（换工具链清了中间产物后）路径里有这样的 git 调用，
    闭包把这些重读当成「出壳读到表外文件」：全新工作树 1168–1295 个、刚合并的增量树 23 个，壳随即被删）。
    等过一秒再全树刷新索引：索引写入时刻晚于所有文件修改时刻，条目不再 racy，之后的 git 命令只比 stat、不读内容"""
    import time
    time.sleep(1)
    subprocess.run(['git', '-C', repo, 'update-index', '-q', '--refresh'], capture_output=True)   # 有改动的文件退出非 0，不影响（改动由 shell_build.sh 前面那步拦）


def mark(repo, list_from=None):
    """list_from：文件清单取自另一棵带 .git 的树（门禁 iOS 编译在没有 .git 的私有镜像里编，tools/gate_ios.sh），镜像里不刷 git 索引"""
    if list_from is None:
        settle_index(repo)
    n = 0; files = tracked(list_from or repo)
    with open(listing(repo), 'w', encoding='utf-8', newline='\n') as f: f.write(''.join(x + '\n' for x in files))
    for f in files:
        p = os.path.join(repo, f)
        try:
            st = os.lstat(p)
            if os.path.islink(p): continue
            os.utime(p, ns=(MARK * 10**9, st.st_mtime_ns)); n += 1
        except OSError: pass
    return n


def countable(f):   # 本工具自己、输入表本身（核对时自己读；表里的「入」集合已决定壳编号）、.gitignore / .gitattributes（git 命令自己读的忽略 / 属性规则，不影响壳内容）不计
    #   11-07：出壳期间的 git 调用会读 .gitattributes（属性规则：换行 / 过滤器，只管检出），被当成「表外读入」把壳删掉
    return f not in ('pack/shell/closure.py', TABLE) and os.path.basename(f) not in ('.gitignore', '.gitattributes')


def observed(repo):
    try:
        with open(listing(repo), encoding='utf-8') as f: files = f.read().splitlines()
    except OSError: raise SystemExit('【红】没有出壳前的文件清单（先 closure.py mark）')
    out = []
    for f in files:
        if not countable(f): continue

        p = os.path.join(repo, f)
        try:
            if not os.path.islink(p) and os.lstat(p).st_atime > MARK + 86400: out.append(f)
        except OSError: pass
    return out


def table(repo):   # → (入 / 外 的文件与目录集合)
    rows = []
    with open(os.path.join(repo, TABLE), encoding='utf-8') as t:
        for line in t:
            parts = line.rstrip('\n').split('\t')
            if len(parts) >= 2 and parts[0] in ('入', '外'): rows.append((parts[0], parts[1].rstrip('/')))
    return rows


def covered(f, rows):
    return any(f == p or f.startswith(p + '/') for _, p in rows)


C_FAMILY = ('.c', '.m', '.mm', '.cpp', '.h', '.hpp', '.inc')


def c_siblings(repo):
    """→ 表里逐文件登记过的目录下、没登记的 git 跟踪 C 系文件（排序）。「不」行（不编进壳）算已登记；整目录登记的目录下本来就全覆盖，不用看"""
    rows = table(repo)
    no = set()
    with open(os.path.join(repo, TABLE), encoding='utf-8') as t:
        for line in t:
            parts = line.rstrip('\n').split('\t')
            if len(parts) >= 2 and parts[0] == '不': no.add(parts[1].rstrip('/'))
    files = tracked(repo); fs = set(files)
    dirs = {os.path.dirname(p) for _, p in rows if p in fs}
    return sorted(f for f in files if f.endswith(C_FAMILY) and os.path.dirname(f) in dirs and f not in no and not covered(f, rows))


def py_imports(repo, rows):
    """静态 Python import 闭包：起点 = 表里「入」的 .py（含「入」目录下的 .py）；模块搜索根 = 本文件目录、仓库根、
    本文件里以字符串字面量出现的仓库一级目录（覆盖 sys.path.insert(0, str(REPO / 'tools')) 这类写法）。只认解析得到仓库文件的模块，标准库 / 三方包自然跳过。
    只看模块顶层的 import（导入即执行）；搜索顺序 仓库根 → 字面量一级目录 → 本文件目录（同 sys.path.insert(0, …) 后的实际顺序）。
    → 被 import 到、但表里没覆盖的仓库 .py（排序）"""
    import ast
    def toplevel(tree):   # 模块顶层（含顶层 if / try 里）的 import：导入模块时必然执行；函数 / 类里的延迟 import 出壳不一定走到，不算（避免误报）
        st = list(tree.body)
        while st:
            n = st.pop()
            if isinstance(n, (ast.Import, ast.ImportFrom)): yield n
            elif isinstance(n, (ast.If, ast.Try)): st += n.body + n.orelse + getattr(n, 'finalbody', []) + [x for h in getattr(n, 'handlers', []) for x in h.body]
    files = set(tracked(repo)); tops = {f.split('/', 1)[0] for f in files if '/' in f}
    todo = sorted(f for f in files if f.endswith('.py') and any(k == '入' and (f == p or f.startswith(p + '/')) for k, p in rows))
    seen, miss = set(todo), set()
    dirs = {os.path.dirname(f) for f in files}; dirs |= {d2 for d in list(dirs) for d2 in [d.rsplit('/', i)[0] for i in range(d.count('/') + 1)]}
    def resolve(base, mod):   # → 仓库文件；'' = 命中目录包（无 __init__ 的命名空间包，到此为止、不再往后面的搜索根找）；None = 这一根下没有
        rel = mod.replace('.', '/')
        for c in (rel + '.py', rel + '/__init__.py'):
            c = os.path.normpath(os.path.join(base, c)) if base else c
            if c in files: return c
        d = os.path.normpath(os.path.join(base, rel)) if base else rel
        return '' if d in dirs else None
    while todo:
        f = todo.pop()
        try: tree = ast.parse(open(os.path.join(repo, f), encoding='utf-8').read())
        except (OSError, SyntaxError, ValueError): continue
        here = os.path.dirname(f)
        roots = [''] + sorted({n.value for n in ast.walk(tree) if isinstance(n, ast.Constant) and isinstance(n.value, str) and n.value in tops}) + [here]
        mods = []
        for n in toplevel(tree):
            if isinstance(n, ast.Import): mods += [a.name for a in n.names]
            elif isinstance(n, ast.ImportFrom):
                if n.level:   # 相对导入：从本文件所在包往上 level-1 层
                    b = here
                    for _ in range(n.level - 1): b = os.path.dirname(b)
                    for name in ([n.module] if n.module else []) + [(n.module + '.' if n.module else '') + a.name for a in n.names]:
                        r = resolve(b, name)
                        if r and r not in seen: seen.add(r); todo.append(r)
                    continue
                mods += [n.module + '.' + a.name for a in n.names] + [n.module]   # 先认 from 包 import 子模块；包本身（__init__）其次
        for m in mods:
            for b in roots:
                r = resolve(b, m)
                if r is None: continue
                if r and r not in seen: seen.add(r); todo.append(r)
                break
    for f in seen:
        if not covered(f, rows): miss.add(f)
    return sorted(miss)


MSBUILD_IMPLICIT = ('Directory.Build.props', 'Directory.Build.targets', 'Directory.Build.rsp', 'Directory.Packages.props')


def msbuild_implicit(repo, rows):
    """MSBuild 不写引用也会读的文件：从每个 .NET 工程目录往上逐级找 Directory.Build.props / .targets / .rsp、Directory.Packages.props（找到为止那一级以上 MSBuild 不再找，
    但 .rsp 与各级 props 里显式 import 上一级的写法都常见，这里一律算上，宁宽不漏）。起点 = 表里「入」的 .csproj / .cs（含「入」目录下的）所在目录。
    → 这些隐式文件里表里没覆盖的（排序）。起因 12-06：仓根新加 Directory.Build.props，列车不出壳，合入后全线出壳被闭包核对拦红"""
    files = set(tracked(repo))
    starts = {os.path.dirname(f) for f in files if f.endswith(('.csproj', '.cs')) and any(k == '入' and (f == p or f.startswith(p + '/')) for k, p in rows)}
    hit = set()
    for d in starts:
        while True:
            hit |= {c for c in (os.path.join(d, n) if d else n for n in MSBUILD_IMPLICIT) if c in files}
            if not d: break
            d = os.path.dirname(d)
    return sorted(f for f in hit if not covered(f, rows))


# 出壳（iOS，clang）这一侧的宏：值 0 = 没定义，非 0 = 定义成该值。不在表里的宏 → 条件判不了、两边都算（宁宽不漏）
#   平台宏；S2A_CV_NO_VT 只在单测 runtime/tests/mk/nvn2_codec_avc.mk 里 -D；SPIRV_CROSS_C_API_* 只有 graphics/dsx/Makefile 给 MSL / GLSL 两档
#   表若与真出壳不符，门禁「iOS 全量编译」的出壳闭包（check）照样兜住，只是晚一步
SHELL_MACROS = {'__APPLE__': 1, '__ANDROID__': 0, '__OHOS__': 0, '_WIN32': 0, '_MSC_VER': 0, '__linux__': 0, 'S2A_CV_NO_VT': 0,
                'SPIRV_CROSS_C_API_MSL': 1, 'SPIRV_CROSS_C_API_GLSL': 1, 'SPIRV_CROSS_C_API_HLSL': 0, 'SPIRV_CROSS_C_API_CPP': 0, 'SPIRV_CROSS_C_API_REFLECT': 0}


def pp_value(expr):
    """#if / #elif 条件 → True / False / None（判不了）。认 defined(宏) / defined 宏、表里的宏、数字、&& || ! == != 与括号；别的宏或写法一律判不了"""
    import re
    e = re.sub(r'/\*.*?\*/|//.*$', '', expr).strip()
    if not e: return None
    bad = []
    def known(name):
        if name not in SHELL_MACROS: bad.append(name); return '0'
        return name
    e = re.sub(r'\bdefined\s*(?:\(\s*(\w+)\s*\)|\s(\w+))', lambda m: str(int(SHELL_MACROS.get(known(m.group(1) or m.group(2)), 0) != 0)), e)
    e = re.sub(r'\b[A-Za-z_]\w*\b', lambda m: str(SHELL_MACROS[m.group(0)]) if known(m.group(0)) != '0' else '0', e)
    if bad or re.search(r'[^0-9\s()!&|=]', e): return None
    e = re.sub(r'!(?!=)', ' not ', e.replace('&&', ' and ').replace('||', ' or '))
    try: return bool(eval(e, {'__builtins__': {}}, {}))
    except Exception: return None


def active_includes(text):
    """引号式 #include / #import 里、出壳（iOS）这一侧可能编到的（条件判不了的两边都算）"""
    import re
    out, st = [], []   # st 每层：[父层是否可能活, 本层已有分支确定为真, 本层已有分支判不了, 当前分支可能活]
    live = True
    for line in text.splitlines():
        m = re.match(r'\s*#\s*(\w+)\s*(.*)', line)
        if not m: continue
        k, rest = m.group(1), m.group(2)
        if k in ('if', 'ifdef', 'ifndef'):
            w = rest.split()[:1]
            v = pp_value(rest) if k == 'if' else (None if not w or w[0] not in SHELL_MACROS else (SHELL_MACROS[w[0]] != 0) ^ (k == 'ifndef'))
            st.append([live, v is True, v is None, v is not False]); live = live and v is not False
        elif k == 'elif' and st:
            f = st[-1]; v = False if f[1] else pp_value(rest)
            f[1] |= v is True; f[2] |= v is None; f[3] = v is not False; live = f[0] and f[3]
        elif k == 'else' and st:
            f = st[-1]; v = False if f[1] else (None if f[2] else True)
            f[3] = v is not False; live = f[0] and f[3]
        elif k == 'endif' and st:
            live = st.pop()[0]
        elif k in ('include', 'import') and live:
            q = re.match(r'"([^"]+)"', rest)
            if q: out.append(q.group(1))
    return out


def c_includes(repo, rows):
    """→ {被引用到、表里没覆盖的仓库文件: 引用它的文件}。起点 = 表里「入」的 C 系文件（含「入」目录下的），顺着引号式 include 递归（被引用到的已覆盖文件也接着往下看）"""
    files = set(tracked(repo))
    todo = sorted(f for f in files if f.endswith(C_FAMILY) and any(k == '入' and (f == p or f.startswith(p + '/')) for k, p in rows))
    seen, miss = set(todo), {}
    while todo:
        f = todo.pop()
        try:
            with open(os.path.join(repo, f), encoding='utf-8', errors='replace') as h: text = h.read()
        except OSError: continue
        for inc in active_includes(text):
            for c in (os.path.normpath(os.path.join(os.path.dirname(f), inc)), os.path.normpath(inc)):
                if c not in files: continue
                if c not in seen: seen.add(c); todo.append(c)
                if not covered(c, rows): miss.setdefault(c, f)
                break
    return miss


MK_WILD = re.compile(r'\$\(wildcard\s+([^()$]*)\)')


def mk_wild(repo, rows):
    """→ {没登记的文件: (构建文件, 通配)}。只看「入」的 Makefile / *.mk；顶层 include 的 *.mk 相对仓根，子目录 Makefile（make -C 进去跑）相对自己的目录。
    make 的 * 不跨目录：按层数相同再 fnmatch。「不」行算已登记（同 csiblings）"""
    import fnmatch
    files = tracked(repo)
    no = set()
    with open(os.path.join(repo, TABLE), encoding='utf-8') as t:
        for line in t:
            parts = line.rstrip('\n').split('\t')
            if len(parts) >= 2 and parts[0] == '不': no.add(parts[1].rstrip('/'))
    inn = [(k, p) for k, p in rows if k == '入']
    mks = sorted(f for f in files if (f == 'Makefile' or f.endswith(('.mk', '/Makefile'))) and covered(f, inn))
    miss = {}
    for mk in mks:
        try:
            with open(os.path.join(repo, mk), encoding='utf-8', errors='replace') as h: text = h.read().replace('\\\n', ' ')
        except OSError: continue
        base = os.path.dirname(mk) + '/' if mk.endswith('/Makefile') else ''
        for m in MK_WILD.finditer(text):
            for pat in m.group(1).split():
                full = base + pat; n = full.count('/')
                hits = [f for f in files if f.count('/') == n and fnmatch.fnmatchcase(f, full)]
                if not any(covered(f, inn) for f in hits): continue   # 一个「入」都不匹配：不是出壳输入通配
                for f in hits:
                    if not covered(f, rows) and f not in no: miss.setdefault(f, (mk, pat))
    return miss


MSBUILD_LINK = re.compile(r'<(?:Compile|None|Content|EmbeddedResource|AdditionalFiles|ProjectReference)\b[^>]*?\bInclude="([^"]+)"|<Import\b[^>]*?\bProject="([^"]+)"')
CS_ENTRY = re.compile(r'publish\s+"\$ROOT/([^"]+\.csproj)"')   # 出壳编进 C# 的入口工程：照 services/nxaot.sh 的 dotnet publish 行读，不另抄


def msbuild_links(repo, rows):
    """出壳编的 .NET 工程闭包里按路径点名的仓库文件：从 services/nxaot.sh 发布的入口工程起，顺 ProjectReference 走到底，
    每份工程（及它 Import 的 .props / .targets）里 Compile / None / Content / EmbeddedResource / AdditionalFiles 的 Include、Import 的 Project，
    相对该文件目录解析（$(RepoRoot) 按仓库根、$(MSBuildThisFileDirectory) 按该文件目录展开），是仓库里的文件就要在表里。其余带通配或 MSBuild 属性（* ? $( @( %(）的不解析（出壳闭包核对兜底）。
    只走真编进壳的工程：表里整目录登记的 compat 下还有壳不编的工程（如 Ryujinx.Graphics.Vulkan），按目录扫会误报。
    → 表里没覆盖的（排序）。起因 12-20：graphics/tools/direct/dsh/S2A.Dsh.csproj 11-29 起 Compile Include="../compiler/DeviceQuirks.cs"，
    表只登记了 dsh 目录和 compiler/Sha256.cs，列车不出壳，夜间发版构建出壳才被闭包核对拦红"""
    files = set(tracked(repo))
    try:
        with open(os.path.join(repo, 'services/nxaot.sh'), encoding='utf-8') as fh: todo = [e for e in CS_ENTRY.findall(fh.read()) if e in files]
    except OSError: todo = []
    seen, miss = set(), set()
    while todo:
        pj = todo.pop()
        if pj in seen: continue
        seen.add(pj)
        try:
            with open(os.path.join(repo, pj), encoding='utf-8', errors='replace') as fh: text = fh.read()
        except OSError: continue
        for m in MSBUILD_LINK.finditer(text):
            for ref in (m.group(1) or m.group(2)).split(';'):
                ref, base = ref.strip().replace('\\', '/'), os.path.dirname(pj)
                if ref.startswith('$(RepoRoot)'): ref, base = ref[len('$(RepoRoot)'):], ''   # 各工程的 RepoRoot 都定义成仓库根
                elif ref.startswith('$(MSBuildThisFileDirectory)'): ref = ref[len('$(MSBuildThisFileDirectory)'):]
                if not ref or any(c in ref for c in '*?') or any(t in ref for t in ('$(', '@(', '%(')): continue
                f = os.path.normpath(os.path.join(base, ref)).replace(os.sep, '/')
                if f not in files: continue
                if f.endswith(('.csproj', '.props', '.targets')): todo.append(f)
                if not covered(f, rows): miss.add(f)
    return sorted(miss)


def suggest(repo, seen, frac=0.8):
    files = tracked(repo); seen = set(seen)
    total, hit = {}, {}
    for f in files:
        d = os.path.dirname(f)
        while d:
            total[d] = total.get(d, 0) + 1
            if f in seen: hit[d] = hit.get(d, 0) + 1
            d = os.path.dirname(d)
    out, done = [], set()
    for f in sorted(seen):   # 从最浅的目录起：够比例就整目录一行
        parts = f.split('/'); row = f
        for k in range(1, len(parts)):
            d = '/'.join(parts[:k])
            if total.get(d, 0) >= 2 and hit.get(d, 0) >= frac * total[d]: row = d; break
        if row not in done: done.add(row); out.append(row)
    return sorted(set(out))


def main(a):
    if not a or a[0] not in ('mark', 'observed', 'check', 'suggest', 'pyimports', 'csiblings', 'cincludes', 'mkwild'): print(__doc__, file=sys.stderr); return 2
    repo = os.path.abspath(a[1]) if len(a) > 1 else R0
    if a[0] == 'csiblings':
        repo = a[1] if len(a) > 1 else '.'
        miss = c_siblings(repo)
        for f in miss: print(f'【红】{f}：和表里逐文件登记的源码同目录，却没登记（编进壳记「入」，只读不影响产物记「外」，不编进壳记「不」）')
        print(f"壳输入表同目录 C 系核对：{'漏登记 ' + str(len(miss)) + ' 个' if miss else '0 个漏登记'}")
        return 1 if miss else 0
    if a[0] == 'cincludes':
        miss = c_includes(repo, table(repo))
        for f, by in sorted(miss.items()):
            print(f'【红】{f}：被「入」的 {by} #include 到（出壳会读），输入表 {TABLE} 却没登记（编进壳记「入」，只读不影响产物记「外」；和加 include 的改动同一笔登记）')
        print(f"壳输入表 C include 闭包核对：{'漏登记 ' + str(len(miss)) + ' 个' if miss else '0 个漏登记'}")
        return 1 if miss else 0
    if a[0] == 'mkwild':
        miss = mk_wild(repo, table(repo))
        for f, (mk, pat) in sorted(miss.items()):
            print(f'【红】{f}：被「入」的 {mk} 里 $(wildcard {pat}) 收进来（这条通配已收了登记过的壳源码，出壳会读），输入表 {TABLE} 却没登记'
                  '（编进壳记「入」，只读不影响产物记「外」，不编进壳记「不」；和加文件的改动同一笔登记）')
        print(f"壳输入表 make 通配核对：{'漏登记 ' + str(len(miss)) + ' 个' if miss else '0 个漏登记'}")
        return 1 if miss else 0
    if a[0] == 'pyimports':   # 列车上的静态核对（不出壳）：Python 顶层 import 闭包 + MSBuild 隐式读的 Directory.Build.* 两类漏登记
        rows = table(repo); miss = py_imports(repo, rows); implicit = msbuild_implicit(repo, rows); links = msbuild_links(repo, rows)
        if miss:
            print(f'【红】壳输入表 {TABLE} 里「入」的 Python 会 import 到 {len(miss)} 个没登记的仓库文件（出壳会读，壳编号算不到）：' + ' '.join(miss), file=sys.stderr)
            print('  影响壳内容的记「入」，只读不影响产物的记「外」；和 import 它的改动同一笔登记', file=sys.stderr)
        if implicit:
            print(f'【红】壳输入表 {TABLE} 里「入」的 .NET 工程会被 MSBuild 隐式读到 {len(implicit)} 个没登记的文件（出壳会读，壳编号算不到）：' + ' '.join(implicit), file=sys.stderr)
            print('  记「入」（改它会改编译参数）；和加这份文件的改动同一笔登记', file=sys.stderr)
        if links:
            print(f'【红】壳输入表 {TABLE} 里「入」的 .NET 工程按路径点名了 {len(links)} 个没登记的仓库文件（Compile / ProjectReference / Import 等，出壳会读，壳编号算不到）：' + ' '.join(links), file=sys.stderr)
            print('  编进壳的记「入」；和加这条引用的改动同一笔登记', file=sys.stderr)
        if miss or implicit or links: return 1
        print('壳输入表 Python import 闭包、MSBuild 隐式文件与工程点名文件：全在表里'); return 0
    if a[0] == 'mark':
        lf = os.path.abspath(a[a.index('--list-from') + 1]) if '--list-from' in a else None
        print(f'壳输入闭包：{mark(repo, lf)} 个仓库文件访问时间已设旧'); return 0
    seen = observed(repo)
    if a[0] == 'observed': sys.stdout.write(''.join(f + '\n' for f in seen)); return 0
    if a[0] == 'suggest': sys.stdout.write(''.join(f'入\t{p}\n' for p in suggest(repo, seen))); return 0
    try:
        with open(listing(repo), encoding='utf-8') as f: total = sum(1 for x in f.read().splitlines() if countable(x))
    except OSError: total = 0
    if total and len(seen) >= 0.9 * total:   # 外部进程全量重读（多半是 git status：设旧访问时间改了文件状态时间，git 会把全部文件重读核对）
        print(f'【黄】壳输入闭包核不了：出壳期间仓库 {len(seen)}/{total} 个文件都被读过（有别的进程全量读了这棵树，多半是 git status / 编辑器监视），本次不判；'
              '出壳请在没有别的进程盯着的树里跑', file=sys.stderr)
        return 0
    rows = table(repo); miss = [f for f in seen if not covered(f, rows)]
    if miss:
        print(f'【红】出壳读到了输入表 {TABLE} 没登记的 {len(miss)} 个文件（壳编号算不到它们，改了会用错旧壳）：' + ' '.join(miss[:30]) + (' …' if len(miss) > 30 else ''), file=sys.stderr)
        print('  按用途归类加进表里：影响壳内容的记「入」，只读不影响产物的记「外」', file=sys.stderr)
        return 1
    print(f'壳输入闭包：出壳读到 {len(seen)} 个仓库文件，全在输入表里')
    return 0


if __name__ == '__main__':
    if hasattr(sys.stdout, 'reconfigure'): sys.stdout.reconfigure(encoding='utf-8', newline='\n')
    sys.exit(main(sys.argv[1:]))
