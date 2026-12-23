#!/usr/bin/env python3
# direct_lib.py vk_fail_notes 单测（12-23 D-784W：安卓 Vulkan 库一款全部键翻译失败，诊断里只有总数，没有原因、没有原件，定不了因）。
# 期望在本文件里手写（不调被测实现算期望）：
#   ① 失败原因按类计数：地址（0x…）、16 位键、记录序号（#…）抹成占位，同一原因不因地址不同拆开；按次数从多到少，只列前 top 类
#   ② 第一支失败（vk_build.tsv 里第一个 failed）：容器取 shader_map.tsv 来源列「#<容器>@」，机器码字节数 + 前 32 字节十六进制（夹具里机器码前 32 字节手写）
#   ③ 来源列认不出容器 → 写「没认出」，照样给字节；表里没有这个键 → 写明「shader_map.tsv 里没有这个键」
#   ④ 包文件不在 → 机器码写「读不了（…）」，不抛异常；全部 ok → 不出行
import atexit, os, shutil, struct, sys, tempfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..'))
import direct_lib  # noqa: E402

fails = []
def check(cond, msg):
    print(('  ✓ ' if cond else '  ✗ ') + msg)
    if not cond: fails.append(msg)

def rec(code, ctl):   # 直连包记录：'BTCDBTCD' + 0x30 字节头（+0x28 控制段长、+0x2c 机器码长）+ 机器码 + 控制段
    r = bytearray(b'BTCDBTCD' + bytes(0x30)); struct.pack_into('<2I', r, 0x28, len(ctl), len(code)); return bytes(r) + code + ctl

t = tempfile.mkdtemp(prefix='t_vkfail_'); atexit.register(shutil.rmtree, t, True)
pkg = os.path.join(t, 'pkg'); os.makedirs(pkg)
HEAD = bytes(range(0x40, 0x60))            # 第一支失败那条的机器码前 32 字节：40 41 … 5f
code1 = HEAD + bytes(0x60)                # 共 0x80 = 128 字节
open(os.path.join(pkg, 'ps_effect.bin'), 'wb').write(rec(b'\x01' * 16, b'\x02' * 8) + rec(code1, b'\x03' * 8))
open(os.path.join(pkg, 'vs_x.bin'), 'wb').write(rec(bytes(range(32)) + b'\xff' * 8, b''))
smap = os.path.join(t, 'shader_map.tsv')
open(smap, 'w', encoding='utf-8').write('package\tindex\tstage\tdm_ctl_sha16\tsource\n'
    'ps_effect.bin\t0\tpixel\taaaaaaaaaaaaaaaa\t/Effect/a.sesetlist#BNSH@0x2000#var0\n'
    'ps_effect.bin\t1\tpixel\tbbbbbbbbbbbbbbbb\t/Shader/b.bin#BAHS@0x7c00\n'
    'vs_x.bin\t0\tvertex\tcccccccccccccccc\t/Main/odd.dat\n')
def tsv(rows):
    p = os.path.join(t, 'vk_build.tsv'); open(p, 'w', encoding='utf-8').write(''.join('\t'.join(r) + '\n' for r in rows)); return p

AMP = 'translation failed: NotSupportedException: Ampere instruction at 0x{:x}'
rows = [('aaaaaaaaaaaaaaaa', 'ps', 'ok', ''),
        ('bbbbbbbbbbbbbbbb', 'ps', 'failed', AMP.format(0)),
        ('cccccccccccccccc', 'vs', 'failed', AMP.format(0x1a0)),
        ('dddddddddddddddd', 'vs', 'failed', 'record vs_x.bin#7 missing or truncated'),
        ('eeeeeeeeeeeeeeee', 'ps', 'failed', 'MISSING_FACT: key 0123456789abcdef has no answer')]
n = direct_lib.vk_fail_notes(tsv(rows), pkg, smap, top=2)
print('\n'.join(n))
check(len(n) == 3, f'① top=2：两行原因 + 一行第一支失败（实 {len(n)} 行）')
check(n[:1] == ['Vulkan 失败原因 ×2：translation failed: NotSupportedException: Ampere instruction at 0x…'], '① 地址不同的同一原因并成一类、计 2、排第一')
check(len(n) > 1 and n[1] in ('Vulkan 失败原因 ×1：record vs_x.bin#… missing or truncated', 'Vulkan 失败原因 ×1：MISSING_FACT: key <键> has no answer'), '① 第二类计 1，序号 / 键抹成占位')
check(len(n) > 2 and n[2] == 'Vulkan 第一支失败 bbbbbbbbbbbbbbbb（pixel，ps_effect.bin#1）：容器 BAHS，来源 /Shader/b.bin#BAHS@0x7c00；机器码 128 字节，前 32 字节 '
      + ''.join(f'{b:02x}' for b in range(0x40, 0x60)), '② 第一支失败：容器 BAHS、128 字节、前 32 字节 40…5f')

n = direct_lib.vk_fail_notes(tsv([('cccccccccccccccc', 'vs', 'failed', 'x'), ('ffffffffffffffff', 'vs', 'failed', 'x')]), pkg, smap)
check(n[-1] == 'Vulkan 第一支失败 cccccccccccccccc（vertex，vs_x.bin#0）：容器 没认出，来源 /Main/odd.dat；机器码 40 字节，前 32 字节 '
      + ''.join(f'{b:02x}' for b in range(32)), f'③ 来源没有容器标记 → 「没认出」、照样给字节（实 {n[-1]}）')
n = direct_lib.vk_fail_notes(tsv([('ffffffffffffffff', 'vs', 'failed', 'x')]), pkg, smap)
check(n[-1] == 'Vulkan 第一支失败 ffffffffffffffff：shader_map.tsv 里没有这个键', f'③ 表里没有这个键（实 {n[-1]}）')

os.rename(os.path.join(pkg, 'vs_x.bin'), os.path.join(pkg, 'vs_x.gone'))
n = direct_lib.vk_fail_notes(tsv([('cccccccccccccccc', 'vs', 'failed', 'x')]), pkg, smap)
check(n[-1].startswith('Vulkan 第一支失败 cccccccccccccccc（vertex，vs_x.bin#0）：容器 没认出，来源 /Main/odd.dat；机器码 读不了（FileNotFoundError'), f'④ 包文件不在 → 读不了、不抛（实 {n[-1][:120]}）')
check(direct_lib.vk_fail_notes(tsv(rows[:1]), pkg, smap) == [], '④ 全部 ok → 不出行')

print('vk_fail_notes 单测：' + ('全通' if not fails else f'{len(fails)} 项不通'))
sys.exit(1 if fails else 0)
