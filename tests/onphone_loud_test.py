#!/usr/bin/env python3
"""门禁覆盖：ios/onphone_verdict.m ios/onphone_verdict.h ios/onphone_pack.m pack/onphone/driver.py pack/onphone/shader_build.py tests/onphone_loud_test.py
手机出包「降级要响 + 每段结论行」单测：python3 tests/onphone_loud_test.py（Mac，约 5 秒）
  ① 段 7 走空库（抽取缺口）：driver.shader_build_summary 交回 degrade = runtime_only.txt 里真实原因原文首行；正常出库没有 degrade
  ② 完成页黄条文案（s2a_opp_degrade_note，ios/onphone_verdict.m）：按字符串表 zh-Hans 那条格式出「本次没有预编，首次游玩会卡顿，原因：<原因>」；原因空不出
  ③ 结论行（s2a_opp_verdict，全段共用这一个函数）：正常段列数量；主产物为 0 的段出【黄】具名行（段名 + 为什么是 0）
  ④ 总进度按时间（12-09）：段 7 出库计数器折段内比例（s2a_opp_s7_frac）；预计还要（s2a_opp_eta）有速度按速度、没速度按先验；
     场景回归：前 6 段 120 秒走完、段 7 刚开始（一款大型 3D 游戏 20733 支 × 0.07 秒），总进度应 < 10%（原先按固定权重显示 61%）
期望全部手写，不取自被测实现的输出。"""
import ctypes, json, os, pathlib, subprocess, sys, tempfile, unittest

H = pathlib.Path(__file__).resolve().parents[1]
sys.path.insert(0, str(H / 'pack/onphone'))
sys.path.insert(0, str(H))
import driver as D  # noqa: E402

GAP = '直连库失败：直连抽取 0 支着色器（认不出着色器容器 0x1f）'


def lib():
    if not hasattr(lib, 'L'):
        t = tempfile.mkdtemp()
        so = os.path.join(t, 'libv.dylib')
        subprocess.run(['clang', '-dynamiclib', '-O1', '-fobjc-arc', '-Wall', '-Wextra', '-Werror', str(H / 'ios/onphone_verdict.m'),
                        '-framework', 'Foundation', '-o', so], check=True)
        L = ctypes.CDLL(so)
        for f in (L.s2a_opp_verdict, L.s2a_opp_degrade_note):
            f.argtypes = [ctypes.c_char_p, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_size_t]
            f.restype = ctypes.c_int
        L.s2a_opp_s7_frac.argtypes = [ctypes.c_char_p, ctypes.c_long, ctypes.c_long, ctypes.POINTER(ctypes.c_long)]
        L.s2a_opp_s7_frac.restype = ctypes.c_double
        L.s2a_opp_eta.argtypes = [ctypes.c_int, ctypes.POINTER(ctypes.c_double), ctypes.POINTER(ctypes.c_int), ctypes.c_int, ctypes.c_double, ctypes.c_double, ctypes.POINTER(ctypes.c_int)]
        L.s2a_opp_eta.restype = ctypes.c_double
        lib.L = L
    return lib.L


def call(f, a, b):
    buf = ctypes.create_string_buffer(2048)
    n = f(a.encode(), b.encode(), buf, len(buf))
    return n, buf.value.decode()


class Summary(unittest.TestCase):
    def mk(self, t, runtime_only, stats=None, nfiles=3):
        w, out = pathlib.Path(t, 'root'), pathlib.Path(t)
        d = w / 'shaders/direct'
        (d / 'b-v1').mkdir(parents=True)
        for i in range(nfiles - (1 if runtime_only else 0)):
            (d / 'b-v1' / f'f{i}').write_text('x')
        if runtime_only:
            (d / 'runtime_only.txt').write_text('本款离线直连库为空（离线 0 支），运行时首遇现编\n' + GAP + '\n第二行细节\n', encoding='utf-8')
        if stats is not None:
            (out / 'shaderbuild').mkdir()
            (out / 'shaderbuild/stats.json').write_text(json.dumps(stats), encoding='utf-8')
        return w, out

    def test_gap_carries_reason(self):
        with tempfile.TemporaryDirectory() as t:
            r = D.shader_build_summary(*self.mk(t, True))
        self.assertEqual(r['degrade'], GAP)
        self.assertEqual(r['verdict'], {'items': [['基础管线进装完后台编清单', 0, 0], ['输出文件', 3]], 'flags': ['没到 dsx'], 'zero_why': GAP})

    def test_normal_no_reason(self):
        with tempfile.TemporaryDirectory() as t:
            r = D.shader_build_summary(*self.mk(t, False, {'base_ok': 7, 'base_n': 9, 'dsx': True, 'why0': ''}, nfiles=5))
        self.assertNotIn('degrade', r)
        self.assertEqual(r['verdict'], {'items': [['基础管线进装完后台编清单', 7, 9], ['输出文件', 5]], 'flags': ['到达 dsx'], 'zero_why': ''})


class Note(unittest.TestCase):
    FMT = next(l.split(' = "', 1)[1][:-2] for l in (H / 'ios/l10n/zh-Hans.lproj/S2ArmHost.strings').read_text(encoding='utf-8').splitlines()
               if l.startswith('"onphonePack.note.noPrecompile"'))

    def test_note_has_reason(self):
        n, s = call(lib().s2a_opp_degrade_note, self.FMT, GAP)
        self.assertEqual(s, '本次没有预编，首次游玩会卡顿，原因：' + GAP)
        self.assertEqual(n, len(s.encode()))

    def test_no_reason_no_note(self):
        self.assertEqual(call(lib().s2a_opp_degrade_note, self.FMT, ''), (0, ''))


class Verdict(unittest.TestCase):
    def test_counts(self):
        j = {'items': [['基础管线进装完后台编清单', 7, 9], ['输出文件', 5]], 'flags': ['到达 dsx'], 'zero_why': ''}
        self.assertEqual(call(lib().s2a_opp_verdict, 'shaderbuild', json.dumps(j))[1], '【结论】段 shaderbuild：基础管线进装完后台编清单 7/9、输出文件 5、到达 dsx')

    def test_zero_named(self):
        j = {'items': [['基础管线进装完后台编清单', 0, 0], ['输出文件', 3]], 'flags': ['没到 dsx'], 'zero_why': GAP}
        self.assertEqual(call(lib().s2a_opp_verdict, 'shaderbuild', json.dumps(j))[1], '【黄】段 shaderbuild 零产出：基础管线进装完后台编清单 0/0——' + GAP)

    def test_zero_without_why_still_named(self):
        j = {'items': [['解出文件', 0]]}
        self.assertEqual(call(lib().s2a_opp_verdict, 'unpack', json.dumps(j))[1], '【黄】段 unpack 零产出：解出文件 0——段没交代为什么是 0')

    def test_bad_json_named(self):
        self.assertEqual(call(lib().s2a_opp_verdict, 'kit', 'not json')[1], '【黄】段 kit 没交结论（结果里没有 verdict）')


def eta(prior, done, cur, frac, el):
    n = len(prior); r = ctypes.c_int(-1)
    v = lib().s2a_opp_eta(n, (ctypes.c_double * n)(*prior), (ctypes.c_int * n)(*done), cur, frac, el, ctypes.byref(r))
    return round(v, 6), r.value


class Progress(unittest.TestCase):
    def test_s7_frac(self):
        f = lambda p, d, t: round(lib().s2a_opp_s7_frac(p.encode(), d, t, None), 6)
        self.assertEqual(f('直连库·翻译与收尾', 10, 20), 0.17)        # 0.01 + 0.32 × 0.5
        self.assertEqual(f('直连库·编批库（MB）', 3614, 3614), 0.6)
        self.assertEqual(f('直连库·采样模拟变体', 0, 20732), 0.605)
        self.assertEqual(f('编译着色器库', 3, 5), -1)                 # 步序计数不进段 7 段内比例
        self.assertEqual(f('#dsh_activity', 0, 0), -1)
        k = ctypes.c_long(0)
        lib().s2a_opp_s7_frac('直连库·翻译与收尾'.encode(), 5, 20733, ctypes.byref(k)); self.assertEqual(k.value, 20733)   # 着色器数取翻译计数的总数
        k.value = 0; lib().s2a_opp_s7_frac('直连库·编批库（MB）'.encode(), 5, 3614, ctypes.byref(k)); self.assertEqual(k.value, 0)

    def test_eta_rate_and_prior(self):
        self.assertEqual(eta([10, 100, 5], [1, 0, 0], 1, 0.25, 40), (125.0, 1))   # 40 × 0.75 / 0.25 = 120，加后段 5
        self.assertEqual(eta([10, 100, 5], [1, 0, 0], 1, 0.01, 30), (75.0, 0))    # 没速度：100 − 30 = 70，加 5
        self.assertEqual(eta([10, 100, 5], [1, 0, 0], 1, 0.01, 95), (15.0, 0))    # 先验减已跑不足一成：留 10，加 5

    def test_big3d_stage7_start_not_61(self):
        prior = [1, 5, 30, 50, 3, 20, 20733 * 0.07, 1, 5, 5, 15]   # 段先验同 ios/onphone_pack.m ST，段 7 = 着色器数 × S7_PER_KEY_S
        rem, rated = eta(prior, [1] * 6 + [0] * 5, 6, 0.0, 0.0)
        self.assertEqual((round(rem, 2), rated), (1477.31, 0))      # 1451.31 + 1 + 5 + 5 + 15
        self.assertLess(120 / (120 + rem), 0.10)                    # 7.5%，不是 61%


if __name__ == '__main__':
    unittest.main(verbosity=2)
