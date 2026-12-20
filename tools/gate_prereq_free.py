#!/usr/bin/env python3
"""从 make -pn 的数据库算出「不用 NVN 共用前置」的单测组（12-20 门禁提速）。

runtime/gate.sh 原先先串行建完共用前置（native-test-prereq：宿主目标文件 / libnvn / 宽屏核心，约 30–40 秒），
再放任何一组：前置在建时其余核全空。这些组里约一半根本不碰前置产物，可以和前置同时跑。

判法（静态、只看 make 自己的依赖表，不按分片文件名猜）：
  从 native-test-<组> 起沿依赖往下走，走到的任何目标
    - 是前置的产物（native-test-prereq 的依赖），或
    - 菜谱里提到前置的变量（NVN_TEST_LIB / NVN_TEST_HOST_OBJS / NVN_TEST_WIDEN / NVN_MTL_VIEW_LIB / NVN_TEST_DIR /
      NVN_MTL_VIEW_DIR）、前置目录的路径，或再调 make（$(MAKE) / make：依赖看不全）
  就算「用前置」；一个都没碰到的才算「不用」。拿不准一律算用（照旧等前置建完再跑）。

输入：标准输入是 make -pn 的输出。输出：一行，空格分隔的「不用前置」的组名。
算不出（找不到 native-test-prereq 等）退出码非 0、不打组名：钩子退回原先「前置建完再放组」。
"""
import re
import sys

PRE_VARS = ('NVN_TEST_LIB', 'NVN_TEST_HOST_OBJS', 'NVN_TEST_WIDEN', 'NVN_MTL_VIEW_LIB', 'NVN_TEST_DIR', 'NVN_MTL_VIEW_DIR')


def parse(lines):
    deps, rec, var = {}, {}, {}
    cur, skip = None, False
    for l in lines:
        if l.startswith('# Not a target'):
            skip = True
            continue
        if l.startswith('\t'):
            if cur and not skip:
                rec.setdefault(cur, []).append(l)
            continue
        if not l:
            cur, skip = None, False
            continue
        if l.startswith('#'):
            continue
        m = re.match(r'^([A-Za-z0-9_.]+) :?= (.*)$', l)
        if m:
            var.setdefault(m.group(1), m.group(2))
            continue
        m = re.match(r'^([^:\s=][^:=]*?):(?!=)\s*(.*)$', l)
        if m and not skip:
            d = m.group(2).split('|')[0].split()
            for t in m.group(1).split():
                deps.setdefault(t, []).extend(d)
                cur = t
    return deps, rec, var


def main():
    deps, rec, var = parse(sys.stdin.read().split('\n'))
    prod = set(deps.get('native-test-prereq', []))
    if not prod or 'NVN_TEST_DIR' not in var:
        sys.exit(1)
    paths = [re.escape(var[v]) for v in ('NVN_TEST_DIR', 'NVN_MTL_VIEW_DIR') if var.get(v)]
    pat = re.compile(r'\$[({](?:%s|MAKE)[)}]|\bmake\b|%s' % ('|'.join(PRE_VARS), '|'.join(paths)))
    free = []
    for t in sorted(deps):
        g = t[len('native-test-'):] if t.startswith('native-test-') else ''
        if not re.fullmatch(r'[a-z_0-9]+', g) or g == 'prereq':
            continue
        seen, st, hit = set(), [t], False
        while st and not hit:
            x = st.pop()
            if x in seen:
                continue
            seen.add(x)
            hit = x in prod or any(pat.search(r) for r in rec.get(x, ()))
            st.extend(deps.get(x, ()))
        if not hit:
            free.append(g)
    print(' '.join(free))


if __name__ == '__main__':
    main()
