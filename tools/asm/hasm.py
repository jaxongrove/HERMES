#!/usr/bin/env python3
"""hasm - assembler for the HERMES VLIW protocol engine (docs/hermes_isa.md).

Usage: hasm.py input.hasm -o output.img [-D NAME=VALUE ...]

Source syntax (one instruction per line, items separated by commas):
    label:  wait !txe, pull, ldc c0 8, release
            out, drive, dec c0, jmp !c0z bit [2]     ; [N] = delay ticks (0..3)
Directives:
    .define NAME value        constant (usable wherever a number is expected)
    .align N                  pad with nops to a multiple of N (for disp tables)
    .entry                    next instruction is the entry point (default: address 0)
    .wrap_target / .wrap      wrap bottom / wrap top (sequential flow at .wrap goes to .wrap_target)
    .cfg REG field=value ...  set engine config register fields (see CFG_FIELDS)
    .init s0=1 s1=1 dout=1    pin state before the first instruction (PCCFG[27:25])
Output (.img): text lines "cfg RR VVVVVVVV" and "uc PP VVVVVVVV" (hex), loaded per engine.
"""
import argparse
import re
import sys

FLOW = {"jmp": 1, "jc": 2, "jnc": 3, "wait": 4, "waitn": 5, "call": 6}
# disp = jmp with COND!=0 (encoded COND=1); ret = call with COND!=0 (encoded COND=1)
SHIFT = {"out": 1, "in": 2, "xfer": 3, "pull": 4, "push": 5, "ldi": 6, "crcl": 7}
AUX = {"crcinit": 1, "crcoff": 2, "csync": 3, "fset": 4, "fclr": 5, "irq": 6, "movm": 7}
COND = {"1": 0, "always": 0, "lut0": 1, "lut1": 2, "c0z": 3, "c1z": 4, "match": 5,
        "txe": 6, "rxf": 7, "crcok": 8, "cerr": 9, "flag": 10, "fprev": 11,
        "fnext": 12, "go": 13, "srmsb": 14, "srlsb": 15}
COND.update({f"p{k}": 16 + k for k in range(8)})
COND.update({f"e{k}": 24 + k for k in range(8)})

# register -> (offset, {field: (lsb, width)})
CFG_FIELDS = {
    "div": (0x00, {"int": (8, 16), "frac": (0, 8)}),
    "shift": (0x01, {"dir": (0, 1), "w": (1, 5), "fill": (6, 1), "plen": (7, 2), "pval": (9, 3),
                     "autopull": (12, 1), "autopush": (13, 1), "split": (14, 1)}),
    "coder": (0x02, {"mode": (0, 2), "nrzi_t": (2, 1), "idle": (3, 1), "stuff": (4, 2),
                     "n": (6, 4), "inv": (10, 1)}),
    "crcpoly": (0x03, {"v": (0, 32)}),
    "crcinit": (0x04, {"v": (0, 32)}),
    "crcxor": (0x05, {"v": (0, 32)}),
    "crcres": (0x06, {"v": (0, 32)}),
    "crccfg": (0x07, {"width": (0, 5), "refl": (6, 1)}),
    "match": (0x08, {"v": (0, 32)}),
    "mmask": (0x09, {"v": (0, 32)}),
    "r0": (0x0A, {"v": (0, 16)}),
    "r1": (0x0B, {"v": (0, 16)}),
    "lut0": (0x0C, {"tt": (0, 16), "sel0": (16, 5), "sel1": (21, 5), "sel2": (26, 5)}),
    "lut1": (0x0D, {"tt": (0, 16), "sel0": (16, 5), "sel1": (21, 5), "sel2": (26, 5)}),
    "lutx": (0x0E, {"lut0_sel3": (0, 5), "lut1_sel3": (5, 5)}),
    "fifocfg": (0x10, {"rx_dst": (1, 1)}),
    "vpsel": (0x11, {f"vp{k}": (4 * k, 4) for k in range(8)}),
}
# Friendly value aliases for .cfg
VALUE_ALIASES = {
    ("shift", "dir"): {"msb": 0, "lsb": 1},
    ("coder", "mode"): {"nrz": 0, "nrzi": 1, "man": 2},
    ("coder", "stuff"): {"off": 0, "ones": 1, "usb": 1, "identical": 2, "can": 2},
}
# Field values written as "value - 1" in hardware
MINUS_ONE = {("shift", "w"), ("crccfg", "width")}


class AsmError(Exception):
    pass


class Assembler:
    def __init__(self, defines=None):
        self.defines = dict(defines or {})
        self.labels = {}
        self.cfg = {}
        self.entry = 0
        self.wrap_bottom = None
        self.wrap_top = None
        self.init_pins = 0

    def num(self, tok, line):
        tok = tok.strip()
        if tok in self.defines:
            return self.num(str(self.defines[tok]), line)
        if tok in self.labels:
            return self.labels[tok]
        try:
            if tok.lower().startswith("0b"):
                return int(tok[2:], 2)
            return int(tok, 0)
        except ValueError:
            raise AsmError(f"line {line}: bad number or unknown symbol '{tok}'")

    def cond(self, tok, line):
        neg = tok.startswith("!")
        name = tok[1:] if neg else tok
        name = self.defines.get(name, name)
        if name not in COND:
            raise AsmError(f"line {line}: unknown condition '{name}'")
        return neg, COND[name]

    def parse(self, text):
        """Pass 1: strip comments, collect labels/directives. Returns list of (lineno, items)."""
        insts = []
        pending_entry = False
        for lineno, raw in enumerate(text.splitlines(), 1):
            line = re.split(r"[;#]", raw, maxsplit=1)[0].strip()
            if not line:
                continue
            m = re.match(r"^([A-Za-z_]\w*):\s*(.*)$", line)
            if m:
                self.labels[m.group(1)] = len(insts)
                line = m.group(2).strip()
                if not line:
                    continue
            if line.startswith("."):
                parts = line.split()
                d = parts[0].lower()
                if d == ".define":
                    self.defines[parts[1]] = parts[2]
                elif d == ".align":
                    n = int(parts[1], 0)
                    while len(insts) % n:
                        insts.append((lineno, "nop"))
                elif d == ".entry":
                    pending_entry = True
                elif d == ".wrap_target":
                    self.wrap_bottom = len(insts)
                elif d == ".wrap":
                    if not insts:
                        raise AsmError(f"line {lineno}: .wrap before any instruction")
                    self.wrap_top = len(insts) - 1
                elif d == ".init":
                    for a in parts[1:]:
                        k, v = a.split("=", 1)
                        bit = {"s0": 25, "s1": 26, "dout": 27}.get(k.lower())
                        if bit is None or v not in ("0", "1"):
                            raise AsmError(f"line {lineno}: .init takes s0=, s1=, dout= with 0 or 1")
                        self.init_pins = (self.init_pins & ~(1 << bit)) | (int(v) << bit)
                elif d == ".cfg":
                    self.cfg_directive(parts[1:], lineno)
                else:
                    raise AsmError(f"line {lineno}: unknown directive {d}")
                continue
            if pending_entry:
                self.entry = len(insts)
                pending_entry = False
            insts.append((lineno, line))
        if len(insts) > 256:
            raise AsmError(f"program has {len(insts)} instructions (max 256)")
        return insts

    def cfg_directive(self, args, lineno):
        if not args or args[0].lower() not in CFG_FIELDS:
            raise AsmError(f"line {lineno}: .cfg needs a register name ({', '.join(CFG_FIELDS)})")
        reg = args[0].lower()
        off, fields = CFG_FIELDS[reg]
        val = self.cfg.get(off, 0)
        for a in args[1:]:
            if "=" not in a:
                raise AsmError(f"line {lineno}: expected field=value, got '{a}'")
            f, v = a.split("=", 1)
            f = f.lower()
            if f not in fields:
                raise AsmError(f"line {lineno}: register {reg} has no field '{f}'")
            alias = VALUE_ALIASES.get((reg, f), {})
            if v.lower() in alias:
                n = alias[v.lower()]
            elif v in COND and reg.startswith("lut"):
                n = COND[v]
            else:
                n = self.num(v, lineno)
            if (reg, f) in MINUS_ONE:
                n -= 1
            lsb, w = fields[f]
            if n < 0 or n >= (1 << w):
                raise AsmError(f"line {lineno}: value {v} out of range for {reg}.{f}")
            mask = ((1 << w) - 1) << lsb
            val = (val & ~mask) | (n << lsb)
        self.cfg[off] = val

    def encode(self, lineno, line):
        delay = 0
        m = re.search(r"\[(\w+)\]\s*$", line)
        if m:
            delay = self.num(m.group(1), lineno)
            if not 0 <= delay <= 3:
                raise AsmError(f"line {lineno}: delay must be 0..3")
            line = line[: m.start()].strip()
        f = dict(flow=0, cond=0, imm=None, pin=0, shift=0, ctr=0, aux=0)

        def set_field(name, val):
            if f[name] not in (0, None) and f[name] != val:
                raise AsmError(f"line {lineno}: two operations use the {name} slot")
            f[name] = val

        def set_imm(val):
            if not 0 <= val <= 255:
                raise AsmError(f"line {lineno}: immediate {val} out of range 0..255")
            if f["imm"] is not None and f["imm"] != val:
                raise AsmError(f"line {lineno}: conflicting immediates ({f['imm']} vs {val})")
            f["imm"] = val

        side = None
        dctl = 0
        for item in [i.strip() for i in line.split(",") if i.strip()]:
            t = item.split()
            op = t[0].lower()
            if op == "nop":
                continue
            if op == "jmp":
                if len(t) == 2:
                    set_field("flow", FLOW["jmp"])
                else:
                    neg, c = self.cond(t[1], lineno)
                    set_field("flow", FLOW["jnc"] if neg else FLOW["jc"])
                    f["cond"] = c
                set_imm(self.num(t[-1], lineno))
            elif op == "wait":
                neg, c = self.cond(t[1], lineno)
                set_field("flow", FLOW["waitn"] if neg else FLOW["wait"])
                f["cond"] = c
            elif op == "call":
                set_field("flow", FLOW["call"])
                set_imm(self.num(t[1], lineno))
            elif op == "disp":
                set_field("flow", FLOW["jmp"])
                f["cond"] = 1
                target = self.num(t[1], lineno)
                if target & 3:
                    raise AsmError(f"line {lineno}: disp target must be 4-aligned (use .align 4)")
                set_imm(target)
            elif op == "ret":
                set_field("flow", FLOW["call"])
                f["cond"] = 1
            elif op in SHIFT:
                set_field("shift", SHIFT[op])
                if op == "ldi":
                    set_imm(self.num(t[1], lineno))
            elif op == "dec":
                regs = sorted(x.lower() for x in t[1:])
                code = {("c0",): 1, ("c1",): 2, ("c0", "c1"): 3}.get(tuple(regs))
                if code is None:
                    raise AsmError(f"line {lineno}: dec takes c0, c1 or c0 c1")
                set_field("ctr", code)
            elif op == "rld":
                set_field("ctr", {"c0": 4, "c1": 5}[t[1].lower()])
            elif op == "ldc":
                set_field("ctr", {"c0": 6, "c1": 7}[t[1].lower()])
                set_imm(self.num(t[2], lineno))
            elif op in AUX:
                set_field("aux", AUX[op])
            elif op == "side":
                v = t[1]
                if not re.fullmatch(r"[01]{2}", v):
                    raise AsmError(f"line {lineno}: side takes two binary digits S1S0, e.g. side 10")
                side = int(v, 2)
            elif op in ("drive", "release"):
                new = 1 if op == "drive" else 2
                if dctl and dctl != new:
                    raise AsmError(f"line {lineno}: both drive and release")
                dctl = new
            else:
                raise AsmError(f"line {lineno}: unknown operation '{op}'")
        pin = dctl | ((0x10 | (side << 2)) if side is not None else 0)
        imm = f["imm"] or 0
        return ((f["flow"] << 29) | (f["cond"] << 24) | (imm << 16) | (pin << 11) |
                (f["shift"] << 8) | (f["ctr"] << 5) | (f["aux"] << 2) | delay)

    def assemble(self, text):
        insts = self.parse(text)
        words = [self.encode(ln, line) for ln, line in insts]
        pccfg = self.entry & 0xFF
        if self.wrap_top is not None:
            bottom = self.wrap_bottom if self.wrap_bottom is not None else 0
            pccfg |= (bottom << 8) | (self.wrap_top << 16) | (1 << 24)
        self.cfg[0x0F] = pccfg | self.init_pins
        return words


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("src")
    ap.add_argument("-o", "--out", required=True)
    ap.add_argument("-D", action="append", default=[], help="NAME=VALUE define")
    ap.add_argument("-l", "--listing", action="store_true", help="print a listing")
    args = ap.parse_args()
    defines = dict(d.split("=", 1) for d in args.D)
    a = Assembler(defines)
    try:
        words = a.assemble(open(args.src).read())
    except AsmError as e:
        print(f"{args.src}: error: {e}", file=sys.stderr)
        sys.exit(1)
    with open(args.out, "w") as f:
        f.write(f"# hasm image of {args.src}: {len(words)} words\n")
        for off in sorted(a.cfg):
            f.write(f"cfg {off:02x} {a.cfg[off]:08x}\n")
        for pc, w in enumerate(words):
            f.write(f"uc {pc:02x} {w:08x}\n")
    if args.listing:
        inv = {v: k for k, v in a.labels.items()}
        for pc, w in enumerate(words):
            print(f"{pc:3d} {w:08x}  {inv.get(pc, '')}")


if __name__ == "__main__":
    main()
