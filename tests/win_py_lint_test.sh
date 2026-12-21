#!/bin/bash
# 门禁覆盖：tools/win_py_lint.py tools/win_py_ok.tsv
# 随包 Python 不用 Windows 上没有的 os 接口单测（约 2 秒）：bash tests/win_py_lint_test.sh
# 12-21：同一个坑第三次（11-06 nro_to_nso、12-10 merge_extract、12-21 pack/img.py / pack/jobs/build.py 的 os.pread），Windows 玩家出包整单 AttributeError。
# 期望（按规则手写，不跑被测实现推）：
#   ① 全仓（发版快照的 .py）干净：0 行
#   ② 负对照：12-21 改前的三处写法（img.py _same_std、build.py _same_bytes / restore_romfs 的 os.pread；调用链外层只有 except Exception 报错收尾）都报
#   ③ 按平台分开的写法不报：if os.name / sys.platform 分支、前面 if <平台>: return / sys.exit 挡掉、try … except AttributeError / ImportError、
#      hasattr(os, …) and …、getattr(os, …, 缺省)、只在平台分支里被调的本文件函数
#   ④ except Exception / 裸 except 不算分开；from os import pread、import fcntl 照报
#   ⑤ 行尾「# win-ok：<理由>」豁免这一行；没写理由不豁免
#   ⑥ 豁免表：条目没写理由、条目对应文件已没有命中（过期）都报
set -u; H=$(cd "$(dirname "$0")/.." && pwd); cd "$H" || exit 1
fail=0
out=$(python3 tools/win_py_lint.py "$H" 2>&1); rc=$?
if [ "$rc" = 0 ] && [ -z "$out" ]; then echo "① 全仓干净：通过"; else echo "① 全仓干净：期望 rc=0 无输出，读到 rc=${rc}：${out}"; fail=1; fi
python3 - "$H" <<'PY' || fail=1
import sys, tempfile
from pathlib import Path
sys.path.insert(0, sys.argv[1] + '/tools')
import win_py_lint as w
bad = 0
def expect(name, src, want):
    global bad
    got = [x[1] for x in w.scan('t.py', src)]
    if got == want: print(f'{name}：通过')
    else: print(f'{name}：期望 {want}，读到 {got}'); bad = 1

print('【负对照开始】改前写法必须被拦：读到的命中是按设计的')
expect('② 负对照 img.py _same_std', '''
import os
def _same_std(a, b, size):
    with open(a, 'rb') as fa, open(b, 'rb') as fb:
        for at in (0, size // 2):
            if os.pread(fa.fileno(), 9, at) != os.pread(fb.fileno(), 9, at): return False
    return True
def main():
    try:
        _same_std('a', 'b', 9)
    except Exception as e:
        print(e); return 1
''', ['os.pread'])   # 同一行两处同名按一行报
expect('② 负对照 build.py restore_romfs', '''
import os
def restore_romfs(src, at, left, block):
    while left:
        b = os.pread(src.fileno(), min(block, left), at)
        left -= len(b)
''', ['os.pread'])
print('【负对照结束】')
expect('③ if os.name 分支', 'import os\nif os.name != "nt":\n    os.fork()\n', [])
expect('③ 前面 return 挡掉', 'import os, sys\ndef f():\n    if sys.platform == "win32":\n        return 0\n    return os.getuid()\n', [])
expect('③ 前面 sys.exit 挡掉', 'import os, sys\nif sys.platform == "win32":\n    sys.exit(0)\nos.setsid()\n', [])
expect('③ except AttributeError', 'import os\ntry:\n    x = os.O_NOFOLLOW\nexcept AttributeError:\n    x = 0\n', [])
expect('③ except ImportError', 'try:\n    import fcntl\nexcept ImportError:\n    fcntl = None\n', [])
expect('③ hasattr and', 'import os\nok = hasattr(os, "fork") and os.fork()\n', [])
expect('③ getattr 缺省', 'import os\nx = getattr(os, "O_NOFOLLOW", 0)\n', [])
expect('③ 平台分派函数', '''
import os, sys
def linux_part():
    return helper()
def helper():
    return os.statvfs('/')
if sys.platform == 'win32':
    pass
else:
    linux_part()
''', [])
expect('③ 平台分派函数另有一处没分开的调用 → 照报', '''
import os, sys
def helper():
    return os.statvfs('/')
if sys.platform != 'win32':
    helper()
helper()
''', ['os.statvfs'])
expect('④ 裸 except 不算', 'import os\ntry:\n    os.fork()\nexcept:\n    pass\n', ['os.fork'])
expect('④ from os import', 'from os import pread\n', ['from os import pread'])
expect('④ import fcntl', 'import fcntl\n', ['import fcntl'])
expect('⑤ 行尾理由豁免', 'import os\nos.fork()   # win-ok：只在 Linux 门禁跑\n', [])
expect('⑤ 没写理由不豁免', 'import os\nos.fork()   # win-ok：\n', ['os.fork'])

with tempfile.TemporaryDirectory() as d:   # ⑥ 豁免表
    root = Path(d); (root / 'tools').mkdir()
    (root / 'a.py').write_text('import fcntl\n', encoding='utf-8')
    (root / 'b.py').write_text('import os\n', encoding='utf-8')
    (root / 'c.py').write_text('import os\nos.getuid()\n', encoding='utf-8')
    (root / w.TABLE).write_text('a.py\t只在 Linux 跑\nb.py\t已没有命中\nc.py\t\n', encoding='utf-8')
    got = w.problems(root, ['a.py', 'b.py', 'c.py'])
    if len(got) == 2 and '没写理由：c.py' in got[0] and got[1].endswith('过期条目（文件不在发版快照里或已没有命中）：b.py'):
        print('⑥ 豁免表：通过')
    else:
        print(f'⑥ 豁免表：期望 2 行（c.py 没写理由、b.py 过期），读到 {got}'); bad = 1
sys.exit(bad)
PY
[ "$fail" = 0 ] && echo "全部通过" || { echo "有失败"; exit 1; }
