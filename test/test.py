# HERMES Tiny Tapeout test (cocotb), for RTL and gate-level simulation.
#
# The test acts as the RP2350 host: it boots the chip only through the SPI host link pins
# (ui_in[7]=SCK, ui_in[6]=CSn, ui_in[5]=MOSI, uo_out[7]=MISO), loads programs assembled from
# programs/*.hasm, and checks the protocol pins with its own decoder, independent of the C model.
# It mirrors test/rtl/tb_tt.v, which the top-level `make test` runs.

import os
import random
import subprocess
import sys
import tempfile

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import ClockCycles, FallingEdge, RisingEdge

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
HALF = 4          # clocks per SCK half period (SCK = clk / 8)
BIT = 16          # UART bit time in clocks (uart_tx.hasm BAUD_DIV)
ID = 0x48524D03   # docs/hermes_isa.md section 7
TX_BYTES = [0x48, 0x45, 0x52, 0x4D, 0x00, 0xFF, 0xA5, 0x5A]


def assemble(name):
    """Assemble programs/<name>.hasm with tools/asm/hasm.py; returns [(kind, addr, value)]."""
    out = os.path.join(tempfile.mkdtemp(), name + ".img")
    subprocess.run([sys.executable, os.path.join(ROOT, "tools", "asm", "hasm.py"),
                    os.path.join(ROOT, "programs", name + ".hasm"), "-o", out], check=True)
    img = []
    with open(out) as fh:
        for line in fh:
            f = line.split()
            if len(f) == 3 and f[0] in ("cfg", "uc"):
                img.append((f[0], int(f[1], 16), int(f[2], 16)))
    return img


def bit(sig, i):
    return (sig.value.to_unsigned() >> i) & 1


class Host:
    """SPI host on the host link pins (mode 0, MSB first)."""

    def __init__(self, dut):
        self.dut = dut
        self.sck = 0
        self.csn = 1
        self.mosi = 0

    def _drive(self):
        v = self.dut.ui_in.value.to_unsigned() & 0x1F
        self.dut.ui_in.value = v | (self.sck << 7) | (self.csn << 6) | (self.mosi << 5)

    async def clocks(self, n):
        for _ in range(n):
            await FallingEdge(self.dut.clk)

    async def bits(self, value, n):
        got = 0
        for i in range(n - 1, -1, -1):
            self.mosi = (value >> i) & 1
            self._drive()
            await self.clocks(HALF)
            got = (got << 1) | bit(self.dut.uo_out, 7)   # sample MISO at the rising SCK edge
            self.sck = 1
            self._drive()
            await self.clocks(HALF)
            self.sck = 0
            self._drive()
        return got

    async def cs_low(self):
        self.csn = 0
        self._drive()
        await self.clocks(HALF)

    async def cs_high(self):
        await self.clocks(HALF)
        self.csn = 1
        self._drive()
        await self.clocks(4 * HALF)

    async def write(self, addr, *words):
        await self.cs_low()
        await self.bits(0x02, 8)
        await self.bits(addr, 16)
        for w in words:
            await self.bits(w, 32)
        await self.cs_high()

    async def read(self, addr, n=1):
        await self.cs_low()
        await self.bits(0x03, 8)
        await self.bits(addr, 16)
        await self.bits(0, 8)
        words = [await self.bits(0, 32) for _ in range(n)]
        await self.cs_high()
        return words if n > 1 else words[0]

    async def load(self, engine, img):
        for kind, a, v in img:
            base = 0x100 * (engine + 1) if kind == "cfg" else 0x1000 + 0x100 * engine
            await self.write(base + a, v)


def sram_handles(dut):
    """The behavioural model memories of the 4 SRAM macros (RTL or gate-level hierarchy)."""
    out = []
    for e in range(4):
        try:
            mem = dut.user_project.u_core.eng[e].u_e.u_uc.u_mem
        except AttributeError:
            mem = dut.user_project._id(f"u_core.eng[{e}].u_e.u_uc.u_mem", extended=False)
        out.append(mem.i_SRAM_1P_behavioral_bm_bist.memory)
    return out


async def start(dut):
    cocotb.start_soon(Clock(dut.clk, 16666, unit="ps").start())   # 60 MHz
    dut.ena.value = 1
    dut.ui_in.value = 0x40   # CSn high
    dut.uio_in.value = 0xFF  # pull-ups
    dut.loopback.value = 0
    dut.rst_n.value = 0
    # The SRAM macros power up with random contents, like silicon: unloaded words must never matter.
    random.seed(7)
    try:
        for mem in sram_handles(dut):
            for i in range(256):
                mem[i].value = random.getrandbits(32)
    except Exception as exc:   # the test still runs, with the model's X contents
        dut._log.warning(f"could not randomise the SRAM contents: {exc}")
    await ClockCycles(dut.clk, 5)
    dut.rst_n.value = 1
    await ClockCycles(dut.clk, 10)
    return Host(dut)


class UartDecoder:
    """Independent UART receiver on uo_out[0], sampled once per clock."""

    def __init__(self, dut):
        self.dut = dut
        self.bytes = []
        self.framing_errors = 0
        cocotb.start_soon(self.run())

    async def run(self):
        dut = self.dut
        prev = 0
        while True:
            await RisingEdge(dut.clk)
            line = bit(dut.uo_out, 0) if dut.uo_out.value.is_resolvable else 0
            if prev == 1 and line == 0:   # start bit
                await ClockCycles(dut.clk, BIT // 2)
                if bit(dut.uo_out, 0) == 0:
                    v = 0
                    for k in range(8):
                        await ClockCycles(dut.clk, BIT)
                        v |= bit(dut.uo_out, 0) << k
                    await ClockCycles(dut.clk, BIT)
                    if bit(dut.uo_out, 0) != 1:
                        self.framing_errors += 1
                    self.bytes.append(v)
                line = bit(dut.uo_out, 0)
            prev = line


@cocotb.test()
async def test_id_and_pin_config(dut):
    host = await start(dut)
    assert await host.read(0x0000) == ID, "ID register over SPI"
    await host.write(0x0010, 0x180)          # uo_out[0] = E0 DOUT, idle high
    assert await host.read(0x0010) == 0x180, "PINCFG read back"
    assert bit(dut.uo_out, 0) == 1, "UART line idles high once the pin is configured"


@cocotb.test()
async def test_uart_loopback(dut):
    host = await start(dut)
    uart = UartDecoder(dut)
    dut.loopback.value = 1                   # uo_out[0] -> ui_in[0]
    await host.write(0x0010, 0x180)
    await host.load(0, assemble("uart_tx"))
    await host.load(1, assemble("uart_rx"))
    await host.write(0x0001, 0x3)            # RUN E0, E1
    assert await host.read(0x0001) == 0x3, "CTRL read back"
    for rnd in range(2):
        tx = TX_BYTES[4 * rnd:4 * rnd + 4]
        base = len(uart.bytes)
        await host.write(0x013F, *tx)        # burst into E0's TX FIFO port
        for _ in range(20000):
            if len(uart.bytes) >= base + 4:
                break
            await ClockCycles(dut.clk, 1)
        assert uart.bytes[base:] == tx, f"decoded {uart.bytes[base:]}, sent {tx}"
        assert uart.framing_errors == 0
        await ClockCycles(dut.clk, 4 * BIT)
        assert (await host.read(0x0002) >> 9) & 1, "STATUS: E1 RX FIFO not empty"
        got = await host.read(0x023F, 4)     # burst out of E1's RX FIFO port
        assert got == tx, f"E1 RX FIFO gave {got}, sent {tx}"
        assert not (await host.read(0x0002) >> 9) & 1, "STATUS: E1 RX FIFO drained"


@cocotb.test()
async def test_irq_pin(dut):
    host = await start(dut)
    await host.write(0x1200, 0x20000018)     # E2: irq, jmp 0
    await host.write(0x0004, 0x3)            # IRQ on uo_out[1]
    assert bit(dut.uo_out, 1) == 0, "IRQ pin low before any interrupt"
    await host.write(0x0001, 0x4)            # start E2
    st = await host.read(0x0002)
    assert (st >> 2) & 1 and bit(dut.uo_out, 1) == 1, "IRQ raised by E2 on STATUS and uo_out[1]"
    await host.write(0x0001, 0x0)            # stop E2
    await host.write(0x0003, 0x4)            # clear its IRQ
    await ClockCycles(dut.clk, 4)
    assert bit(dut.uo_out, 1) == 0, "IRQ cleared through IRQCLR"
