#!/usr/bin/env python3
"""安卓 stderr 接 logcat 单测（android/native/stderr_logcat.c）：纯 POSIX（管道、pthread），Mac / Linux 都能跑。
正例 12 项（故意 fprintf(stderr) 的行进 logcat 写入口、【红】记 ERROR、拆行 / 拼行 / 超长分条、会话日志顶掉 fd 2 后补半行并退出）
+ 接线 3 项（进单库源码表、构造优先级晚于 os.c logfd_init、安卓构造里装到 fd 2）
+ 变异负对照 3 个（不 dup2 / 不补半行 / 【红】不升 ERROR），变异必须红在对应断言。
用法：python3 android/core-link/runtime-tests/stderr-logcat/run.py --out <仓库外新目录>"""
import argparse, pathlib, re, signal, subprocess, sys
ROOT = pathlib.Path(__file__).resolve().parents[4]
ap = argparse.ArgumentParser(); ap.add_argument('--out', type=pathlib.Path, required=True); ap.add_argument('--cc', default='cc'); a = ap.parse_args()
out = a.out.resolve(); out.mkdir(parents=True, exist_ok=True)
test = ROOT/'android/core-link/runtime-tests/stderr-logcat/stderr_logcat_test.c'
prod_path = ROOT/'android/native/stderr_logcat.c'
flags = [a.cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-pthread', '-DS2A_UNIT_TEST']
def why(p):
    rc = f'被信号 {signal.Signals(-p.returncode).name} 杀掉' if p.returncode < 0 else f'退出码 {p.returncode}'
    return f'{rc}；stderr：\n{p.stderr}' if p.stderr else rc
def run(src, exe):
    subprocess.run(flags + [str(src), '-o', str(exe)], check=True)
    return subprocess.run([str(exe)], capture_output=True, text=True, timeout=60)

# 接线：这三条错一条，单测全绿也等于手机上没接
prod = prod_path.read_text()
links = (ROOT/'android/core-link/LinkSources.cmake').read_text()
os_c = (ROOT/'runtime/src/os.c').read_text()
mine = re.search(r'constructor\((\d+)\)\)\) static void stderr_logcat_init', prod)
theirs = re.search(r'constructor\((\d+)\)\)\) static void logfd_init', os_c)
wiring = [
    ('进单库源码表', 'native/stderr_logcat.c' in links),
    ('构造优先级晚于 os.c logfd_init（否则 g_s2a_logfd 指到管道，每行 LOG 在 logcat 出两遍）',
     bool(mine and theirs and int(mine.group(1)) > int(theirs.group(1)))),
    ('安卓构造里装到 fd 2', 's2a_stderr_logcat_install(STDERR_FILENO)' in prod),
]
bad = [n for n, ok in wiring if not ok]
if bad: sys.exit('【红】接线：' + '；'.join(bad))
print('接线 3 项 ok')

r = run(test, out/'stderr_logcat_test'); print(r.stdout, end='')
if r.returncode: sys.exit(f'【红】stderr_logcat_test {why(r)}')
print('【负对照开始】', flush=True)
mutants = [
    ('no-dup2', 'if (dup2(p[1], target_fd) < 0) err = errno;', '(void)target_fd;', '故意 fprintf(stderr) 的【红】行进 logcat'),
    ('no-tail-flush', 'if (n) emit(buf, n);', '', '顶掉写端时补出没换行的半行'),
    ('red-not-error', 'strstr(line, "【红】") ? ANDROID_LOG_ERROR : ANDROID_LOG_WARN', 'ANDROID_LOG_WARN', '故意 fprintf(stderr) 的【红】行进 logcat'),
]
for name, old, new, expect in mutants:
    assert prod.count(old) == 1, (name, 'mutation anchor')
    d = out/name; d.mkdir(exist_ok=True)
    (d/'stderr_logcat.c').write_text(prod.replace(old, new))
    src = d/'t.c'; src.write_text(test.read_text().replace('#include "../../../native/stderr_logcat.c"', f'#include "{d/"stderr_logcat.c"}"'))
    m = run(src, d/'t')
    if m.returncode == 0 or f'【红】{expect}' not in m.stdout:
        sys.exit(f'【红】负对照 {name} 没变红（期望红在「{expect}」；{why(m)}）：\n{m.stdout}')
    print(f'{name}：已拦住（红在「{expect}」）')
print('【负对照结束】')
print('PASS stderr-logcat：12 项正例 + 接线 3 项 + 3 个变异负对照')
