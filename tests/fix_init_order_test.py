"""Synthetic ARM64 replay. Run with REW=<s2a-rewrite> and capstone, unicorn."""
import os
from pathlib import Path
import shlex
import struct
import subprocess
import tempfile
import unittest

from fn_match_test import fm, nso, REPO, RET, NOP
from unicorn import Uc, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE
from unicorn.arm64_const import UC_ARM64_REG_PC, UC_ARM64_REG_SP, UC_ARM64_REG_X0, UC_ARM64_REG_X29, UC_ARM64_REG_X30

ID = '0100A8E016236000'
BID = '82af4e16bbc0bec8df70cd03e99bfc8c'
RULE = Path('runtime/fix/match') / (ID + '.tsv')
METHOD = b'InitializeBaseSystem'
CLASS = b'Scn.Step.Modules'


class InitOrder(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.root = Path(tmp.name)
        # Add clobbers x0. Wait must still receive the original VM context.
        funcs = [('add', 0x100, lambda *_: [0xd10203ff, 0x910203ff, 0xd2800000, RET] + [NOP]*58),
                 ('wait', 0x300, lambda *_: [0xa9bd7bfd, 0xa8c37bfd, RET] + [NOP]*49),
                 ('runner', 0x500, lambda *_: [RET] + [NOP]*167)]
        self.main = self.root / 'main'
        self.main.write_bytes(nso(funcs, BID)[0])
        img = fm.Image(*fm.load_nso(self.main)[:2])
        prints = fm._nxn_match().NxnPrints(img)
        text = (REPO / RULE).read_text()
        for rule, (name, addr, _) in zip(fm.parse(text)['groups'][0]['rules'], funcs, strict=True):
            self.assertEqual(rule['name'], name)
            self.assertEqual(rule['size'], img.functions[addr])
            digest, = rule['prints']
            text = text.replace(digest, 'nxn:' + prints.fingerprint(addr))
        (self.root / RULE).parent.mkdir(parents=True)
        (self.root / RULE).write_text(text)
        self.fix = fm.tables(ID, self.main, self.root / 'out', self.root)[0]
        self.assertIsNotNone(self.fix)

    def test_identity_and_runner(self):
        self.assertIsNone(fm.tables('0100000000000000', self.main, self.root, self.root)[0])
        data = bytearray(self.main.read_bytes())
        for offset in [0x40, 0x200, 0x400, 0x600]:
            data[offset] ^= 1
            self.main.write_bytes(data)
            self.assertIsNone(fm.tables(ID, self.main, self.root, self.root)[0])
            data[offset] ^= 1

    def test_adverse_schedule(self):
        """Info runs first whenever BaseSystem and Info are in the same batch."""
        cmd = shlex.split(os.environ['REW']) + [self.main, self.root, 'main']
        subprocess.run(cmd, env=dict(os.environ, S2A_TARGET='android', S2A_FIX_TSV=str(self.fix)), check=True)
        image = (self.root / 'main.patched.bin').read_bytes()
        for patched in (False, True):
            with self.subTest(patched=patched):
                vm = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
                base, ctx, stop, sp = 0x400000, 0x100000, 0x110000, 0x120000
                vm.mem_map(base, (len(image)+4095) & ~4095)
                vm.mem_write(base, image)
                if not patched:
                    vm.mem_write(base+0x100, bytes.fromhex('ff0302d1'))
                vm.mem_map(ctx, 0x20000)
                for slot, ptr in [(0, 0x100), (0x188, 0x200), (0x210, 0x300), (0x208, 0x400),
                                  (0x3f8, 0x500), (0x508, 0x600)]:
                    vm.mem_write(ctx+slot, struct.pack('<Q', ctx+ptr))
                vm.mem_write(ctx+0x600, CLASS+b'\0')
                pending, done, ready_at_info = [], [], []
                from unicorn import arm64_const as arm
                saved = {getattr(arm, f'UC_ARM64_REG_X{i}'): 100+i for i in range(19, 30)}

                def trace(cpu, pc, size, arg):
                    if pc-base not in (0x104, 0x300):
                        return
                    self.assertEqual(cpu.reg_read(UC_ARM64_REG_X0), ctx)
                    self.assertEqual(cpu.reg_read(UC_ARM64_REG_SP) % 16, 0)
                    if pc-base == 0x104:
                        pending.append(bytes(cpu.mem_read(ctx+0x300, 64)).split(b'\0')[0])
                    else:
                        for job in sorted(pending, key=lambda name: name != b'InitializeInfo'):
                            if job == b'InitializeInfo':
                                ready_at_info.append(METHOD in done)
                            done.append(job)
                        pending.clear()

                def call(off):
                    for reg, value in saved.items():
                        vm.reg_write(reg, value)
                    vm.reg_write(UC_ARM64_REG_X0, ctx)
                    vm.reg_write(UC_ARM64_REG_SP, sp)
                    vm.reg_write(UC_ARM64_REG_X30, stop)
                    vm.emu_start(base+off, stop, count=1500)
                    self.assertEqual(vm.reg_read(UC_ARM64_REG_PC), stop)
                    self.assertEqual(vm.reg_read(UC_ARM64_REG_SP), sp)
                    self.assertEqual([vm.reg_read(r) for r in saved], list(saved.values()))

                vm.hook_add(UC_HOOK_CODE, trace)
                jobs = [METHOD, b'InitializeInfo', b'InitializeDecor']
                for task in jobs:
                    vm.mem_write(ctx+0x300, task+b'\0')
                    call(0x100)
                self.assertEqual(pending, jobs[1:] if patched else jobs)
                call(0x300)
                self.assertEqual(ready_at_info, [patched])
                self.assertCountEqual(done, jobs)
                self.assertEqual(pending, [])

    def test_order(self):
        cmd = shlex.split(os.environ['REW']) + [self.main, self.root, 'main']
        subprocess.run(cmd, env=dict(os.environ, S2A_TARGET='android', S2A_FIX_TSV=str(self.fix)), check=True)
        image = (self.root / 'main.patched.bin').read_bytes()
        cases = [(METHOD, CLASS, True), (b'InitializeInfo', CLASS, False),
                 (b'InitializeDecor', CLASS, False), (METHOD+b'X', CLASS, False),
                 (METHOD, CLASS+b'X', False), (None, CLASS, False), (METHOD, None, False),
                 (b'InitializeBase', CLASS, False), (METHOD, b'Scn.Step', False)]
        for method, cls, wait, missing in ([(m, c, w, None) for m, c, w in cases] +
                                          [(METHOD, CLASS, False, s) for s in (0, 0x188, 0x3f8, 0x508)]):
            with self.subTest(method=method, cls=cls, missing=missing):
                vm = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
                base, ctx, end, sp = 0x400000, 0x100000, 0x110000, 0x120000
                vm.mem_map(base, (len(image)+4095) & ~4095)
                vm.mem_write(base, image)
                vm.mem_map(ctx, 0x20000)
                for slot, ptr in [(0, 0x100), (0x188, 0x200), (0x210, 0x300 if method else None),
                                  (0x208, 0x400 if cls else None), (0x3f8, 0x500), (0x508, 0x600)]:
                    vm.mem_write(ctx+slot, struct.pack('<Q', ctx+ptr if ptr and slot != missing else 0))
                vm.mem_write(ctx+0x300, (method or b'')+b'\0')
                vm.mem_write(ctx+0x600, (cls or b'')+b'\0')
                for reg, value in [(UC_ARM64_REG_SP, sp), (UC_ARM64_REG_X0, ctx),
                                   (UC_ARM64_REG_X29, 123), (UC_ARM64_REG_X30, end)]:
                    vm.reg_write(reg, value)
                seen = []

                def trace(cpu, pc, size, arg):
                    if pc-base in (0x104, 0x300):
                        seen.append((pc-base, cpu.reg_read(UC_ARM64_REG_X0)))

                vm.hook_add(UC_HOOK_CODE, trace)
                vm.emu_start(base+0x100, end, count=1000)
                self.assertEqual(vm.reg_read(UC_ARM64_REG_PC), end)
                self.assertEqual(seen, [(0x104, ctx)] + ([(0x300, ctx)] if wait else []))
                self.assertEqual(vm.reg_read(UC_ARM64_REG_X0), ctx if wait else 0)
                self.assertEqual(vm.reg_read(UC_ARM64_REG_SP), sp)
                self.assertEqual(vm.reg_read(UC_ARM64_REG_X29), 123)
                self.assertEqual(vm.reg_read(UC_ARM64_REG_X30), end)


if __name__ == '__main__':
    unittest.main()
