#!/usr/bin/env python3
"""Byte-exact check of nxgal_spv_harden (graphics/metal/gal_spvx.c) through ctypes; see tests/spvx_lib_test.sh."""
import ctypes
import os
from pathlib import Path
import sys


def words(path):
    return [int(x, 16) for x in path.read_text().split()]


def harden(lib, spv):
    """New SPIR-V words, or None when nxgal_spv_harden leaves the module alone (returns NULL)."""
    src, onw = (ctypes.c_uint32 * len(spv))(*spv), ctypes.c_uint32(0)
    p = lib.nxgal_spv_harden(src, len(spv), ctypes.byref(onw))
    if not p:
        return None
    out = list(ctypes.cast(int(p), ctypes.POINTER(ctypes.c_uint32))[:onw.value])
    lib.nxgal_spv_free(p)
    return out


def static_ubo(lib, path):
    # 同一支原创片元，保留两处读取，只把第一处的动态下标换成已有的常量。
    spv = words(path)
    chains, capacity = [], None
    i = 5
    while i < len(spv):
        n, op = spv[i] >> 16, spv[i] & 65535
        if op == 65 and n == 6:  # OpAccessChain ..., fp_c4, 0, index
            chains.append(i + 5)
        if op == 43 and n == 4 and spv[i + 3] == 4096:  # OpConstant
            capacity = spv[i + 2]
        i += n
    assert len(chains) == 2 and capacity is not None
    spv[chains[0]] = spv[chains[1]]  # 两次均读 data[2]，没有活跃的界长表引用
    if harden(lib, spv) is not None:
        raise AssertionError("纯静态读取仍带未使用的界长表")
    spv[chains[0]] = capacity  # data[4096] 超过声明，即使是常量也必须保留钳位
    if not harden(lib, spv):
        raise AssertionError("超声明上界的常量读取漏掉钳位")


def main():
    os.environ.pop("NXGAL_BOUNDS_COUNT", None)   # 计数关（缺省、出包口径）；计数开会多插收尾，金样不含
    lib = ctypes.CDLL(sys.argv[1])
    if not hasattr(lib, "nxgal_spv_harden"):
        print(f"✗ SPIR-V 加固：{sys.argv[1]} 没有导出 nxgal_spv_harden")
        return 1
    lib.nxgal_spv_harden.argtypes = [ctypes.POINTER(ctypes.c_uint32), ctypes.c_uint32, ctypes.POINTER(ctypes.c_uint32)]
    lib.nxgal_spv_harden.restype = ctypes.c_void_p
    lib.nxgal_spv_free.argtypes = [ctypes.c_void_p]
    cases = sorted(Path(sys.argv[2]).glob("*.spv.hex"))
    bad, kinds = [], {"hardened": 0, "unchanged": 0}
    for case in cases:
        spv, want_text = words(case), case.with_name(case.name[:-len(".spv.hex")] + ".expected.hex").read_text()
        want = None if want_text.strip() == "unchanged" else words(case.with_name(case.name[:-len(".spv.hex")] + ".expected.hex"))
        got = harden(lib, spv)
        if got != want:
            bad.append(case.name)
        kinds["unchanged" if want is None else "hardened"] += 1
        if want is not None:
            if want == spv:
                raise AssertionError("expectation equals the input, so it proves nothing: " + case.name)
            flipped = list(want)
            flipped[len(flipped) // 2] ^= 1
            if flipped == got:
                raise AssertionError("negative control failed: a one-word-corrupted expectation still matched " + case.name)
    static_ubo(lib, Path(sys.argv[2]) / "frag_ubo.spv.hex")
    print("✓ 直连常量缓冲：声明内的纯静态读免去无用表，超声明的静态读保留钳位")
    ok = not bad and len(cases) == 5
    print(("✓" if ok else "✗") + f" SPIR-V 加固：期望 5 支 SPIR-V 与金样逐字节相同（加固 4 / 原样 1）、一字错的金样被拒 → 真结果 "
          f"{len(cases) - len(bad)}/{len(cases)} 相同（加固 {kinds['hardened']} / 原样 {kinds['unchanged']}）"
          + (f"，不同：{', '.join(bad)}" if bad else ""))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
