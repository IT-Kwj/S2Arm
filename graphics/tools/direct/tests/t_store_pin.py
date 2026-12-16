#!/usr/bin/env python3
# 缓存仓本单留底（graphics/tools/direct/dsh/batch/Store.cs Pin，12-16）：手机上仓在 Library/Caches，存储紧时系统会整棵清掉；出库中途按「刚判过命中 /
#   刚写进仓」只记仓键、过后再读的条目，清掉后读不到会报红（翻译命中后读回记成翻译失败、iOS 库延迟取字节抛异常）。给了留底目录时本单用到 / 写入的条目
#   各留一个硬链接，仓里没了从留底读回、计数，收尾整棵删留底。
#   dsh_batch --store-pin 走真实的 Store：先不带留底写 OLD 条（上一单留在仓里的），再带留底判命中这些、新写 NEW 条，然后整棵删仓根，逐条读回核内容。
#   期望（按规则手算，不调被测实现）：OLD + NEW 条全部读回且内容对；从留底读回 = OLD + NEW 条（仓里一条都不剩）；没建成留底 0 条；
#   清后再写一条照常读得到；收尾后留底目录不在。
#   负对照（本脚本内置）：把 dsh/batch 拷一份、撤掉 Get 里「仓里没了从留底读」那一支（= 改前的读法），编出来跑同一例，必须读回 0 条。
import atexit, os, shutil, subprocess, sys, tempfile
HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '../../../../translator')); import dsh_batch
CMD, _ = dsh_batch.get()
fails = []
def check(cond, msg):
    print(('  ✓ ' if cond else '  ✗ ') + msg)
    if not cond: fails.append(msg)

OLD, NEW = 40, 60
def run(cmd):
    with tempfile.TemporaryDirectory() as t:
        root, pin = os.path.join(t, 'Caches', 'S2Arm', 'run', 'store', 'dshb'), os.path.join(t, 'AppSupport', 'job', 'cache_pin')
        p = subprocess.run(cmd + ['--store-pin', root, pin, str(OLD), str(NEW)], capture_output=True, text=True, timeout=120)
        line = (p.stdout.strip().splitlines() or [''])[-1]
        kv = dict(x.split('=', 1) for x in line.split() if '=' in x)
        return p.returncode, {k: int(v) for k, v in kv.items() if v.lstrip('-').isdigit()}, (p.stdout + p.stderr)[-400:]

rc, r, tail = run(CMD)
check(rc == 0, f'测试入口退 0（{tail if rc else "0"}）')
check(r.get('read_ok') == OLD + NEW, f'仓整棵被清后 {OLD} 条旧的 + {NEW} 条新写的全部读回且内容对（读到 {r.get("read_ok")}，期望 {OLD + NEW}）')
check(r.get('pin_reads') == OLD + NEW, f'从留底读回 {r.get("pin_reads")} 条（期望 {OLD + NEW}：仓里一条不剩）')
check(r.get('pin_fails') == 0, f'没建成留底 {r.get("pin_fails")} 条（期望 0）')
check(r.get('put_after') == 1, '清后再写一条照常读得到')
check(r.get('pin_left') == 0, '收尾后留底目录已删')

print('【负对照开始】', flush=True)
BATCH = os.path.join(dsh_batch.DSH, 'batch'); neg_src = os.path.join(dsh_batch.DSH, f'.neg_batch_{os.getpid()}'); neg_out = tempfile.mkdtemp(prefix='t_pin_neg_')
atexit.register(lambda: (shutil.rmtree(neg_src, True), shutil.rmtree(neg_out, True)))
shutil.copytree(BATCH, neg_src, ignore=shutil.ignore_patterns('bin', 'obj'))
sp = os.path.join(neg_src, 'Store.cs'); src = open(sp, encoding='utf-8').read()
o = '            if (Pin == null || !Pinned.ContainsKey(p)) return null;\n'
check(src.count(o) == 1, '负对照改写点（Get 里从留底读回那一支）命中 1 处')
open(sp, 'w', encoding='utf-8').write(src.replace(o, '            return null;   // 负对照：仓里没了就当没有（改前的读法）\n'))
dn = dsh_batch._dotnet()
with dsh_batch.xlock.held(os.path.join(dsh_batch.OUT, '.lock')):
    b = subprocess.run([dn, 'build', os.path.join(neg_src, 'dsh_batch.csproj'), '-c', 'Release', '-o', neg_out, '-nodeReuse:false', '-p:UseSharedCompilation=false', '-v', 'q', '-nologo'],
                       capture_output=True, text=True, timeout=1200)
check(b.returncode == 0, f'负对照编得出来（{(b.stdout + b.stderr).strip()[-300:] if b.returncode else "退出 0"}）')
if b.returncode == 0:
    rc, r, tail = run([dn, os.path.join(neg_out, 'dsh_batch.dll')])
    check(rc == 0 and r.get('read_ok') == 0, f'负对照：撤掉留底读回后整棵清仓读回 {r.get("read_ok")} 条（期望 0，即改前会报红的样子）')
print('【负对照结束】', flush=True)
print(f'{"✗" if fails else "✓"} t_store_pin：{len(fails)} 处不符')
sys.exit(1 if fails else 0)
