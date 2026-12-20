# HERMES

**A reprogrammable protocol-emulator ASIC** for the [Jane Street Protocol Emulator ASIC Competition](https://blog.janestreet.com/protocol-emulator-asic-competition/), targeting **IHP SG13G2 130 nm (CMOS5L)** through [Tiny Tapeout](https://tinytapeout.com) on an 8x4-tile die (about 1 mm²).

> *Hermes: quick-witted trickster, messenger of the gods, negotiator.* The chip moves bits at high frequency, adapts to whatever protocol it's given, and negotiates between them.

HERMES has no UART block, SPI block or I2C block. It has **four small VLIW protocol engines**. Each one has mechanisms instead of protocols: shift, count, match, line-code, CRC and boolean conditions, all driven by a 32-bit micro-instruction every cycle. A new protocol, including one invented after tape-out, is a short microprogram plus a few config registers.

> **Status (Dec 2026):** ISA v0.3. The C golden model is feature-complete, including the bit-level SPI host link. It is covered by unit, chip-level, protocol and system testbenches (all passing; 22/22 injected bugs caught). RTL is next. See the [roadmap](#roadmap).

---

## Why it is different from PIO and PRU

| | RP2040 PIO | TI PRU | **HERMES engine** |
|---|---|---|---|
| Work per cycle | 1 op + side-set + delay | 1 RISC op | **Pins + shift + counter + CRC/coder + branch, all in one instruction** |
| Program store | 32 instructions shared by 4 SMs | 8–12 KB | **256 words per engine** (several protocols resident at once) |
| Branch conditions | 1 pin or X/Y test | software | **32 sources plus 2 programmable LUT4s** (e.g. "SDA falling while SCL high" in one cycle) |
| Line coding / CRC | none | software | **Hardware NRZI, Manchester, bit-stuffing, and a CRC with any polynomial up to 32 bits** |
| Open-drain | via pindirs | software | **Native open-drain, release, and gated pins** (USB SE0, I2C clock stretching) |
| Engine to engine | IRQ flags | shared RAM | **FIFO links and flags**, so engines chain into protocol bridges |

Every instruction takes exactly `1 + delay` ticks unless it waits, so protocol timing can be counted statically.

## Architecture at a glance

```
 RP2350 host ──SPI──► host link ──► config regs, microcode, FIFOs
                                   │
     ┌───────────┐  ┌───────────┐  ┌───────────┐  ┌───────────┐
     │ Engine 0  │─►│ Engine 1  │─►│ Engine 2  │─►│ Engine 3  │─► (ring)
     │ 256x32 µc │  │ 256x32 µc │  │ 256x32 µc │  │ 256x32 µc │   link FIFOs
     └─────┬─────┘  └─────┬─────┘  └─────┬─────┘  └─────┬─────┘
           └────── pin crossbar (any engine signal → any pin) ─────┘
                 uo_out[6:0] · uio[7:0] (open-drain capable) · ui_in[7:0]
```

Each engine contains a 32-bit shift register with autopull/autopush, 2 counters with reload registers, a match register, 2 LUT4 condition units, a line coder (NRZ/NRZI/Manchester plus bit stuffing), a programmable CRC/LFSR, 4-deep TX/RX FIFOs, a fractional clock divider, and a 2-deep call stack.

The micro-instruction format:

```
 31   29 28    24 23        16 15   11 10   8 7    5 4    2 1   0
+-------+--------+------------+-------+------+------+------+-----+
| FLOW  |  COND  |    IMM     |  PIN  |SHIFT | CTR  | AUX  | DLY |
+-------+--------+------------+-------+------+------+------+-----+
```

The full spec is in [`docs/hermes_isa.md`](docs/hermes_isa.md).

## Protocol status

| Protocol | Status |
|---|---|
| UART 8N1 TX/RX (any baud via fractional divider) | ✅ passes on golden model |
| SPI controller, mode 0 | ✅ passes on golden model |
| SPI target, mode 0 (multi-byte frames, abort, MISO release) | ✅ passes on golden model |
| I2C controller, 100 / 400 kHz, repeated START, clock stretching | ✅ vs independent EEPROM model |
| I2C target, 7-bit address, read/write, stretches SCL when its FIFOs need the host | ✅ vs independent controller model, and against the on-chip controller |
| Protocol bridging (e.g. UART → SPI) through engine link FIFOs | ✅ no host in the data path |
| 10 Mbit/s Manchester (10BASE-T line coding) TX + microcode RX | ✅ on model at 60 MHz with ≤1 clk jitter. Margin work in [WIP W5](WIP.md) |
| USB low-speed line layer (NRZI + bit stuffing + CRC16) | ✅ TX/RX loopback on model, checked by an independent decoder |
| SPI modes 1–3 | 🔜 (same engine, different instruction order) |
| 1-Wire, WS2812, I2S, JTAG/SWD, PS/2, DMX512, LIN | planned |
| CAN 2.0 | planned (needs [WIP W1/W2](WIP.md)) |

## Repository layout

| Path | Contents |
|---|---|
| [`docs/hermes_isa.md`](docs/hermes_isa.md) | Architecture and ISA specification |
| [`docs/plan/`](docs/plan/) | Competition constraints, architecture trade study, schedule |
| [`WIP.md`](WIP.md) | Deferred work items, reviewed at every milestone |
| `model/` | C cycle-accurate golden model (`hermes_model.c`) |
| `tools/asm/hasm.py` | Assembler: `.hasm` source to `.img` load image |
| `programs/` | Example microprograms |
| `test/model/` | Golden-model testbenches (unit, chip, protocol, system). See [`docs/verification.md`](docs/verification.md) |
| `tools/mutation_test.py` | Injects bugs into the model to check that the testbenches catch them |
| `src/`, `test/` (cocotb) | Tiny Tapeout RTL and tests *(coming)* |

## Quick start

You need `gcc`, `make` and `python3`.

```sh
make test                       # assembles programs/*.hasm, builds the model, runs every testbench
python3 tools/mutation_test.py  # optional: checks the testbenches catch 22 injected model bugs
```

Assemble a single program and see a listing:

```sh
python3 tools/asm/hasm.py programs/uart_tx.hasm -o uart_tx.img -l
```

### Example: a complete UART transmitter

```asm
; UART TX, 8N1, LSB-first. Tick = 1 bit time.
.cfg div int=16                                  ; clk / 16 per bit
.cfg shift dir=lsb w=8 fill=1 plen=1 pval=0      ; a 0 prefix bit is the start bit
.wrap_target
idle: pull, ldc c0 8, release                    ; wait for a byte; line idles high = stop bit
bit:  out, drive, dec c0, jmp !c0z bit           ; start + 8 data bits, one per tick
.wrap
```

### The `.img` load format

The `.img` file is plain text with one register write per line: `cfg RR VVVVVVVV` for engine config registers and `uc PP VVVVVVVV` for microcode words. The RP2350 host (or the model's `pe_load_image()`) writes these through the host link.

## Roadmap

Deadline: **18 Jan 2027, 23:59 AoE**.

| Week | Goal |
|---|---|
| Dec 20–21 | ✅ Architecture choice, ISA v0.1 → v0.2, golden model, assembler |
| Dec 20 | ✅ Golden model complete (host link, split duplex, init pins), unit/chip/protocol/system testbenches, I2C + SPI target |
| Dec 22–28 | Skeleton RTL hardened once with the SRAM macros. Verilator lockstep harness |
| Dec 29–Jan 4 | Full engine RTL, host link, crossbar. Verilator lockstep against the C model and cocotb tests |
| Jan 5–11 | Stretch protocols, random and formal tests, timing closure at ≥60 MHz |
| Jan 12–18 | RTL freeze (Jan 13), gate-level sim, precheck, write-up |

## Verification approach

1. **The golden model is the spec.** The C model implements `docs/hermes_isa.md` cycle for cycle, and every program is proven on it first.
2. **Layered testbenches.** Unit tests per engine block, chip-level tests for the connections (crossbar, synchronisers, host link, link FIFOs), protocol tests against independent device models (EEPROM, SPI, UART, USB-LS and Manchester decoders, an I2C bus monitor), and system tests (boot over the host link only, protocol bridge, all four engines at once). Details are in [`docs/verification.md`](docs/verification.md).
3. **Independent checkers.** Protocol tests check the pins with reference decoders written separately from the model, so a model bug can't hide itself. Mutation testing confirms the testbenches catch injected bugs.
4. **Lockstep co-simulation** (planned): Verilator RTL against the C model, comparing state every cycle.
5. **cocotb** pin-level tests in the Tiny Tapeout harness, plus gate-level simulation.

## AI usage

This project is developed with AI assistance (Claude), as the competition allows. The write-up will describe how it was used.

## License

GPL-3.0. See [`LICENSE`](LICENSE).
