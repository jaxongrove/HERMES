#!/usr/bin/env python3
"""Unit tests for the HERMES assembler (run: python3 tools/asm/test_hasm.py)."""
import glob
import os
import sys
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from hasm import Assembler, AsmError, COND  # noqa: E402


def enc(flow=0, cond=0, imm=0, pin=0, sh=0, ct=0, ax=0, dly=0):
    return flow << 29 | cond << 24 | imm << 16 | pin << 11 | sh << 8 | ct << 5 | ax << 2 | dly


def asm1(line):
    return Assembler().assemble(line)[0]


class Encoding(unittest.TestCase):
    def test_fields(self):
        self.assertEqual(asm1("nop"), 0)
        self.assertEqual(asm1("jmp 5"), enc(flow=1, imm=5))
        self.assertEqual(asm1("jmp c0z 7"), enc(flow=2, cond=3, imm=7))
        self.assertEqual(asm1("jmp !p3 9"), enc(flow=3, cond=19, imm=9))
        self.assertEqual(asm1("wait e2"), enc(flow=4, cond=26))
        self.assertEqual(asm1("wait !txe"), enc(flow=5, cond=6))
        self.assertEqual(asm1("call 12"), enc(flow=6, imm=12))
        self.assertEqual(asm1("ret"), enc(flow=6, cond=1))
        self.assertEqual(asm1("disp 8"), enc(flow=1, cond=1, imm=8))

    def test_slots(self):
        self.assertEqual(asm1("out, drive, dec c0, jmp !c0z 1 [3]"),
                         enc(flow=3, cond=3, imm=1, pin=1, sh=1, ct=1, dly=3))
        self.assertEqual(asm1("in, side 10, dec c0 c1"), enc(pin=0x10 | 2 << 2, sh=2, ct=3))
        self.assertEqual(asm1("pull, ldc c1 200, release"), enc(imm=200, pin=2, sh=4, ct=7))
        self.assertEqual(asm1("crcl, crcoff"), enc(sh=7, ax=2))
        for name, code in [("crcinit", 1), ("crcoff", 2), ("csync", 3), ("fset", 4), ("fclr", 5), ("irq", 6), ("movm", 7)]:
            self.assertEqual(asm1(name), enc(ax=code), name)
        for name, code in [("out", 1), ("in", 2), ("xfer", 3), ("pull", 4), ("push", 5), ("crcl", 7)]:
            self.assertEqual(asm1(name), enc(sh=code), name)
        self.assertEqual(asm1("ldi 0xA5"), enc(sh=6, imm=0xA5))
        self.assertEqual(asm1("rld c0, side 01"), enc(ct=4, pin=0x10 | 1 << 2))

    def test_shared_immediate(self):
        self.assertEqual(asm1("ldc c0 4, jmp 4"), enc(flow=1, imm=4, ct=6))  # same value is fine
        with self.assertRaises(AsmError):
            asm1("ldc c0 4, jmp 5")
        with self.assertRaises(AsmError):
            asm1("ldi 1, call 2")

    def test_errors(self):
        for bad in ["out, in", "dec c0, rld c1", "drive, release", "side 2", "nop [4]",
                    "frobnicate", "jmp nowhere", "wait !bogus", "ldi 256"]:
            with self.assertRaises(AsmError, msg=bad):
                asm1(bad)


class Program(unittest.TestCase):
    def test_labels_and_directives(self):
        a = Assembler()
        words = a.assemble("""
            .define N 3
            .cfg shift dir=lsb w=8 fill=1 autopull=1 split=1
            .cfg coder mode=nrzi stuff=usb n=6
            .cfg lut0 tt=0x8000 sel0=e0 sel1=p1
            .init s0=1 dout=1
            start: jmp fwd          ; forward reference
            .wrap_target
            loop:  ldc c0 N
            .wrap
            fwd:   disp tbl
            .align 4
            tbl:   jmp loop
        """)
        self.assertEqual(words[0], enc(flow=1, imm=2))       # fwd = 2
        self.assertEqual(words[1], enc(ct=6, imm=3))         # N
        self.assertEqual(words[2], enc(flow=1, cond=1, imm=4))
        self.assertEqual(words[3], 0)                        # .align padding
        self.assertEqual(len(words), 5)
        self.assertEqual(a.cfg[0x01], 1 | 7 << 1 | 1 << 6 | 1 << 12 | 1 << 14)
        self.assertEqual(a.cfg[0x02], 1 | 1 << 4 | 6 << 6)
        self.assertEqual(a.cfg[0x0C], 0x8000 | COND["e0"] << 16 | COND["p1"] << 21)
        self.assertEqual(a.cfg[0x0F], 1 << 8 | 1 << 16 | 1 << 24 | 1 << 25 | 1 << 27)

    def test_disp_alignment(self):
        with self.assertRaises(AsmError):
            Assembler().assemble("disp t\nnop\nt: nop")

    def test_too_long(self):
        with self.assertRaises(AsmError):
            Assembler().assemble("nop\n" * 257)

    def test_all_example_programs_assemble(self):
        root = os.path.join(os.path.dirname(__file__), "..", "..", "programs")
        files = glob.glob(os.path.join(root, "*.hasm"))
        self.assertGreater(len(files), 5)
        for f in files:
            with open(f) as fh:
                Assembler().assemble(fh.read())


if __name__ == "__main__":
    unittest.main(verbosity=1)
