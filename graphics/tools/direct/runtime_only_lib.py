#!/usr/bin/env python3
"""运行时现编空直连库（runtime_only_lib.sh 的实现；抽取缺口时用）：一个进程里做完，不再起子进程。
  runtime_only_lib.py <输出目录> <链号> <程序号> <inputs 标签> <缺口原因文件> [配置档 game.tsv] [--gap-from <抽取日志>] [--swap-to <正式输出目录> --logs-from <工作目录>… --logs-to <缓存目录>]
  --gap-from：缺口原因从抽取日志里取（最后一行「直连库失败：…」），写进缺口原因文件
出：<输出目录>/b-<链号>/lib.idx 空容器（48 字节头、0 条 0 分片，graphics/nvn/lib_pack.inc）+ b-<链号>/inputs.tsv 戳 + 空 shader_map.tsv / keys.tsv + 空答案表 / 配对表
  + game.tsv（给了配置档才拷）+ runtime_only.txt（原因）。标签写 auto：按缺口原因文件内容算（x + sha256 前 11 位）。
--swap-to：输出目录先清空重建，做完换进正式输出目录（同 direct_lib.py swap_out：没有就改名；有就三步改名，换下的旧版本落在输出目录名）、
  各 --logs-from 目录第一层的 *.log 拷进 <缓存目录>/logs（同名先给的为准）。
为什么不用 bash（v0.3.0 Windows 8 GB 机：直连抽取 MemoryError 后走这条兜底，bash 起 rm 时 cygwin fork 失败 Win32 299，兜底一起倒、整单失败）：
  兜底必须在内存吃紧时也做得完，只起这一个进程"""
import hashlib, os, shutil, stat, struct, sys


def rmtree(p):
    def unlock(fn, q, _):
        os.chmod(q, stat.S_IWRITE | stat.S_IREAD); fn(q)
    if os.path.isdir(p) and not os.path.islink(p): shutil.rmtree(p, onerror=unlock)
    elif os.path.lexists(p): os.unlink(p)


def build(d, cv, tid, tag, why, gt):
    c = cv.encode()
    if not 0 < len(c) <= 12: sys.exit(f'链号长度不对：{cv!r}')
    os.makedirs(os.path.join(d, f'b-{cv}'), exist_ok=True)
    with open(os.path.join(d, f'b-{cv}', 'lib.idx'), 'wb') as f: f.write(b'S2ALIB\0\0' + struct.pack('<IIII', 1, 0, 0, 0) + c.ljust(12, b'\0') + bytes(12))
    def put(rel, text):
        with open(os.path.join(d, rel), 'w', encoding='utf-8', newline='\n') as f: f.write(text)
    put(os.path.join(f'b-{cv}', 'inputs.tsv'), f'game\t{tid}\ninputs\truntime-only-{tag}\n')
    put('shader_map.tsv', ''); put('keys.tsv', '')
    put('shader_facts.tsv', '# 运行时现编空库：空答案表 = 全部按缺省答（graphics/tools/direct/dsh/Tables.cs）\n')
    put('shader_pairs.tsv', '# 运行时现编空库：空配对表\n')
    if gt and os.path.isfile(gt): shutil.copyfile(gt, os.path.join(d, 'game.tsv'))
    with open(why, encoding='utf-8', errors='replace') as f: reason = f.read()
    put('runtime_only.txt', '本款离线直连库为空（离线 0 支），运行时首遇现编\n' + reason)


def swap(a, b):
    if not os.path.lexists(b): os.rename(a, b); return
    os.rename(b, a + '.old'); os.rename(a, b); os.rename(a + '.old', a)   # 换下的旧版本落在输出目录名，由调用方的退出钩子删


# 工作目录的 *.log 拷进 <缓存目录>/logs：日志只供诊断，拷不成不能让出包失败（main 里接住 OSError）。
#   旧 logs 先改名挪开（<logs>.old.<进程号>）、新的改名上位、旧的尽力删：不靠「删完立刻没了」。诊断 D-DCSC（windows/0.6.13，一款走抽取缺口兜底的体育游戏）：
#   原先 rmtree(logs) 后立刻 os.rename(new, logs)，Windows 上刚删的文件还有别的进程拿着句柄（杀毒 / 索引扫刚拷进来的日志）时目录项要等句柄放掉才消失，
#   rmtree 报 WinError 145「目录不是空的」或改名报 WinError 183「文件已存在」，空库已出好却整单失败
def copy_logs(srcs, dst_dir):
    """各 src 第一层的 *.log 拷进 dst_dir/logs/（整份替换上次的）；同名先给的那份为准"""
    new, logs = os.path.join(dst_dir, 'logs.new'), os.path.join(dst_dir, 'logs')
    for n in os.listdir(dst_dir) if os.path.isdir(dst_dir) else []:   # 上次没删掉的旧日志：尽力删
        if n.startswith('logs.old.'):
            try: rmtree(os.path.join(dst_dir, n))
            except OSError: pass
    rmtree(new); os.makedirs(new)
    for src in srcs:
        for n in os.listdir(src) if os.path.isdir(src) else []:
            p, q = os.path.join(src, n), os.path.join(new, n)
            if n.endswith('.log') and os.path.isfile(p) and not os.path.lexists(q): shutil.copyfile(p, q)
    old = None
    if os.path.lexists(logs): old = f'{logs}.old.{os.getpid()}'; os.rename(logs, old)
    os.rename(new, logs)
    if old:
        try: rmtree(old)
        except OSError: pass   # 删不掉就留着，下次进来再删


def main(argv):
    opts = {'--logs-from': []}
    while '--logs-from' in argv: i = argv.index('--logs-from'); opts['--logs-from'].append(argv[i + 1]); del argv[i:i + 2]   # 可给多个（direct_lib 抽取退 3 / 4：工作目录 + 抽取目录）
    for k in ('--gap-from', '--swap-to', '--logs-to'):
        if k in argv: i = argv.index(k); opts[k] = argv[i + 1]; del argv[i:i + 2]
    if len(argv) not in (5, 6): sys.exit(__doc__)
    d, cv, tid, tag, why = argv[:5]; gt = argv[5] if len(argv) == 6 else ''
    if '--gap-from' in opts:   # 缺口原因：抽取日志里最后一行「直连库失败：…」从这几个字起、最多 260 字（原 grep | tail | sed | cut）
        try:
            with open(opts['--gap-from'], encoding='utf-8', errors='replace') as f: hits = [l for l in f if '直连库失败：' in l]
        except OSError: hits = []
        gap = hits[-1][hits[-1].index('直连库失败：'):].rstrip('\n')[:260] if hits else '直连库失败：extract.py 退 3 没写原因'
        with open(why, 'w', encoding='utf-8', newline='\n') as f: f.write(gap + '\n')
    if tag == 'auto':
        with open(why, 'rb') as f: tag = 'x' + hashlib.sha256(f.read()).hexdigest()[:11]
    if '--swap-to' in opts: rmtree(d)
    build(d, cv, tid, tag, why, gt)
    if '--swap-to' in opts:
        swap(d, opts['--swap-to'])
        if opts['--logs-from'] and '--logs-to' in opts:
            try: copy_logs(opts['--logs-from'], opts['--logs-to'])
            except OSError as e: print(f'【黄】运行时现编空直连库已出好，工作目录的日志没拷进缓存目录（{e}），不影响出包', file=sys.stderr)


if __name__ == '__main__':
    main(sys.argv[1:])
