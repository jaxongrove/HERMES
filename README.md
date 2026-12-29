# HERMES

**A reprogrammable protocol-emulator ASIC** for the [Jane Street Protocol Emulator ASIC Competition](https://blog.janestreet.com/protocol-emulator-asic-competition/), targeting **IHP SG13CMOS5L 130 nm** through [Tiny Tapeout](https://tinytapeout.com) on an 8x4-tile die (about 1 mm²).

> *Hermes: quick-witted trickster, messenger of the gods, negotiator.* The chip moves bits at high frequency, adapts to whatever protocol it's given, and negotiates between them.

HERMES has no UART block, SPI block or I2C block. It has **three small VLIW protocol engines**. Each one has mechanisms instead of protocols: shift, count, match, line-code, CRC and boolean conditions, all driven by a 32-bit micro-instruction every cycle. A new protocol, including one invented after tape-out, is a short microprogram plus a few config registers.

> **Status (Dec 2026):** ISA v0.5 (3 engines, 2-clock instruction fetch). The v0.5 layout meets **60 MHz in every corner** post-route (slow 60.6, typical 96.5, fast 145 MHz), with LVS, the Tiny Tapeout precheck and the gate-level test passing. The C golden model is feature-complete and covered by unit, chip-level, protocol and system testbenches. **The Verilog RTL is complete** (`src/`) and runs **in lockstep with the model**: every model testbench re-runs against the Verilated RTL with the full chip state compared every clock, plus 2M+ clocks of random-program fuzzing, a pin-level Tiny Tapeout test, and a gate-level run on the IHP SG13CMOS5L netlist. All pass. Mutation testing: 22/22 model bugs and 41/41 RTL bugs caught. Synthesis: ~495k µm² including the 3 SRAM macros (345k µm² of cells), and pre-layout STA meets 60 MHz in all IHP corners ([timing report](docs/timing.md)). See the [roadmap](#roadmap).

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
     ┌───────────┐    ┌───────────┐    ┌───────────┐
     │ Engine 0  │───►│ Engine 1  │───►│ Engine 2  │───► (ring to E0)
     │ 256x32 µc │    │ 256x32 µc │    │ 256x32 µc │     link FIFOs
     └─────┬─────┘    └─────┬─────┘    └─────┬─────┘
           └──── pin crossbar (any engine signal → any pin) ────┘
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

Every ✅ below passes on the golden model **and** on the RTL in lockstep (same testbench, state compared every clock).

| Protocol | Status |
|---|---|
| UART 8N1 TX/RX (any baud via fractional divider) | ✅ passes on golden model |
| SPI controller, mode 0 | ✅ passes on golden model |
| SPI target, mode 0 (multi-byte frames, abort, MISO release) | ✅ passes on golden model |
| I2C controller, 100 / 400 kHz, repeated START, clock stretching | ✅ vs independent EEPROM model |
| I2C target, 7-bit address, read/write, stretches SCL when its FIFOs need the host | ✅ vs independent controller model, and against the on-chip controller |
| Protocol bridging (e.g. UART → SPI) through engine link FIFOs | ✅ no host in the data path |
| Manchester (10BASE-T line coding): TX up to 10 Mbit/s, microcode RX 5 Mbit/s | ✅ on model at 60 MHz with ≤2 clk jitter. 10 Mbit/s RX needs a 1-clock tick, which v0.5 gave up for timing ([WIP W5](WIP.md)) |
| USB low-speed line layer (NRZI + bit stuffing + CRC16) | ✅ TX/RX loopback on model, checked by an independent decoder |
| Up to 3 protocols at once (e.g. full-duplex UART on 2 engines + one SPI/I2C engine) | ✅ concurrent system test |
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
| [`src/`](src/) | Verilog RTL: `tt_um_hermes.v` (Tiny Tapeout top), `hermes_core.v` (registers, crossbar, link ring), `hermes_engine.v`, `hermes_hostlink.v`, `hermes_fifo.v`, `hermes_sram.v` (IHP `RM_IHPSG13_1P_256x32` macro or behavioural model) |
| [`info.yaml`](info.yaml), [`src/config.json`](src/config.json) | Tiny Tapeout project info (8x4 tiles, 60 MHz) and the LibreLane config: 3 SRAM macros placed, PDN stripes on the macros' power columns |
| `librelane_plugin_sram_pdn.py`, `odb_stripes.py`, `src/pdn_cfg.tcl`, `src/sram_bb.v` | SRAM power hookup step and macro black box, from TinyTapeout/ttihp-cmos5l-sram-example (Apache-2.0) |
| `test/test.py`, `test/tb.v`, `test/Makefile` | cocotb pin-level test that TT's GitHub Actions run on the RTL and on the hardened gate-level netlist |
| `test/rtl/` | RTL verification: `lockstep.cpp` (model vs RTL every clock), `fuzz.c` (random programs), `tb_tt.v` (pin-level, Icarus and gate-level) |
| `synth/` | Yosys scripts (area and timing-driven) for IHP SG13CMOS5L, OpenSTA scripts, PDK fetch, gate-level helpers |
| `tools/asm/hasm.py` | Assembler: `.hasm` source to `.img` load image |
| `programs/` | Example microprograms |
| `test/model/` | Golden-model testbenches (unit, chip, protocol, system). See [`docs/verification.md`](docs/verification.md) |
| `tools/mutation_test.py`, `tools/rtl_mutation_test.py` | Inject bugs into the model / the RTL to check that the testbenches catch them |

## Quick start

You need `gcc`, `g++`, `make`, `python3`, and for the RTL Verilator (5.x), Icarus Verilog (12) and Yosys (0.33+). On Ubuntu: `apt install verilator iverilog yosys`.

```sh
make test          # model testbenches, then RTL: lint, lockstep re-run of every testbench, fuzz, pin-level test
make test-model    # golden model only (gcc + python3)
make test-rtl      # RTL only
make synth         # Yosys -> IHP SG13CMOS5L cells (downloads the needed PDK views), area in build/synth/stat.txt
make gl-test       # pin-level test on the gate-level netlist
make sta           # static timing at 60 MHz, 3 corners (needs OpenSTA: synth/build_opensta.sh)
cd test && make    # cocotb pin-level test (TT layout; pip install -r test/requirements.txt)
python3 tools/mutation_test.py      # checks the model testbenches catch 22 injected bugs
python3 tools/rtl_mutation_test.py  # checks the RTL suite catches injected RTL bugs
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

## Layout (Tiny Tapeout flow)

The repository follows the [TT IHP template](https://github.com/TinyTapeout/ttihp-verilog-template): every push runs the `gds` workflow (LibreLane hardening on `ihp-sg13cmos5l`, then TT precheck, gate-level cocotb test and the GDS viewer), `test` (cocotb on the RTL), `docs` (datasheet from [`docs/info.md`](docs/info.md)) and `hermes` (`make test`). Floorplan v2: the 1724 × 710 µm die with the three SRAMs along the bottom edge (pins facing up, ~210 µm channels between them) and the logic above; signals route on Metal2–Metal4 only. With 4 engines the first two runs placed fine but overflowed routing (Metal3 at 99–132% of capacity), which is why v0.4 has 3 engines ([WIP W22](WIP.md)).

## Roadmap

Deadline: **18 Jan 2027, 23:59 AoE**.

| Week | Goal |
|---|---|
| Dec 20–21 | ✅ Architecture choice, ISA v0.1 → v0.2, golden model, assembler |
| Dec 20 | ✅ Golden model complete (host link, split duplex, init pins), unit/chip/protocol/system testbenches, I2C + SPI target |
| Dec 20 | ✅ Full RTL (engines, host link, crossbar, TT top), Verilator lockstep vs the model, fuzzing, pin-level and gate-level tests, first Yosys area |
| Dec 20 | ✅ TT template layout, SRAM macro config, cocotb test, CMOS5L synthesis/STA |
| Dec 21 | ✅ Hardening runs 1–2 (4 engines) placed but did not route; ISA v0.4 cuts to 3 engines |
| Dec 22–28 | Route the 3-engine design on the 8x4 tile: timing at 60 MHz, LVS, precheck ([WIP W18/W19/W22](WIP.md)) |
| Dec 29–Jan 4 | Area/timing fixes from hardening. More protocols (SPI modes 1–3, 1-Wire, WS2812) |
| Jan 5–11 | Stretch protocols, random and formal tests, timing closure at ≥60 MHz |
| Jan 12–18 | RTL freeze (Jan 13), gate-level sim, precheck, write-up |

## Verification approach

1. **The golden model is the spec.** The C model implements `docs/hermes_isa.md` cycle for cycle, and every program is proven on it first.
2. **Layered testbenches.** Unit tests per engine block, chip-level tests for the connections (crossbar, synchronisers, host link, link FIFOs), protocol tests against independent device models (EEPROM, SPI, UART, USB-LS and Manchester decoders, an I2C bus monitor), and system tests (boot over the host link only, protocol bridge, all four engines at once). Details are in [`docs/verification.md`](docs/verification.md).
3. **Independent checkers.** Protocol tests check the pins with reference decoders written separately from the model, so a model bug can't hide itself. Mutation testing confirms the testbenches catch injected bugs.
4. **Lockstep co-simulation.** The Verilated RTL runs beside the C model; every testbench above drives both, and the pins plus all architectural state are compared after every clock and bus access. Random-program fuzzing uses the same harness.
5. **Pin-level and gate-level.** A model-free Verilog testbench boots `tt_um_hermes` over its SPI pins and checks UART traffic and IRQs with its own decoder, on the RTL and on the Yosys netlist mapped to IHP cells. A cocotb port for the TT template is next.

## AI usage

This project is developed with AI assistance (Claude), as the competition allows. The write-up will describe how it was used.

## License

GPL-3.0. See [`LICENSE`](LICENSE).
