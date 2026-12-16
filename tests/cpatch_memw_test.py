#!/usr/bin/env python3
"""金手指把「读内存」换成「写内存」（D-EJ4N：玩家分享的「心心上限最大」「装备耐久不减」）：pack/cpatch.py cheat_memw 认哪几条。
夹具是那份分享文件里的原文（代码字、跳转、代码洞）与游戏原指令，期望按 AArch64 编码手算，不跑被测实现推导：
  0x698ff4 原 B9400008 = ldr w8,[x0]（读）→ 1437D3FC = b +0xDF4FF0 = 0x148DFE4；洞 529D4C08 mov w8,#60000 / B9000008 str w8,[x0]（写）/ 17C82C03 b 0x698FF8 → 标
  0xbb3f64 原 BD40A400 = ldr s0,[x0,#0xa4] → BD40A800 = ldr s0,[x0,#0xa8]：读换读 → 不标
  0xbb1990 原 B90002B9 = str w25,[x21] → D503201F nop：原指令是写 → 不标
  0xbb3c88 原 2A0103F3 = mov w19,w1 → 52800F13 mov w19,#120：不访存 → 不标
  0x100   原 B9400008 = ldr w8,[x0] → B9000008 = str w8,[x0]：就地读换写 → 标"""
import os
import sys
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "pack"))
import cpatch  # noqa: E402

TEXT_END = 0x148d964
ORIG = {0x698ff4: 0xB9400008, 0xbb3f64: 0xBD40A400, 0xbb1990: 0xB90002B9, 0xbb3c88: 0x2A0103F3, 0x100: 0xB9400008}


def image():
    im = bytearray(0x148e000)   # 代码段末页尾巴（0x148d964 起）全 0 = 填充，金手指的代码洞写在这里
    for o, w in ORIG.items(): im[o:o + 4] = w.to_bytes(4, "little")
    return bytes(im)


def words(pairs):
    return {o: bytearray(w.to_bytes(4, "little")) for o, w in pairs}


class MemwTest(unittest.TestCase):
    def setUp(self): self.im = image()

    def test_durability_cave_store(self):   # №6 裝備耐久不減
        w = words([(0x698ff4, 0x1437D3FC), (0x148DFE4, 0x529D4C08), (0x148DFE8, 0xB9000008), (0x148DFEC, 0x17C82C03)])
        self.assertEqual(cpatch.cheat_memw(self.im, TEXT_END, w), 0x698ff4)

    def test_read_to_read(self):   # №5 耐力不減
        self.assertIsNone(cpatch.cheat_memw(self.im, TEXT_END, words([(0xbb3f64, 0xBD40A800)])))

    def test_store_to_nop(self):   # №2 紅心不減
        self.assertIsNone(cpatch.cheat_memw(self.im, TEXT_END, words([(0xbb1990, 0xD503201F)])))

    def test_not_memory(self):   # №4 自動回心心
        self.assertIsNone(cpatch.cheat_memw(self.im, TEXT_END, words([(0xbb3c88, 0x52800F13)])))

    def test_in_place_load_to_store(self):
        self.assertEqual(cpatch.cheat_memw(self.im, TEXT_END, words([(0x100, 0xB9000008)])), 0x100)


if __name__ == "__main__":
    unittest.main()
