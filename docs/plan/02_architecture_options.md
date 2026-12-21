# Architecture options

Goal: a reprogrammable protocol emulator on 32 IHP SG13G2 tiles. It must run at least UART, SPI and I2C, should run as many other protocols as possible, and must be able to take on **protocols nobody designed it for**, within its timing and I/O limits.

All area numbers are rough planning estimates in "tile-equivalents" (1 tile ≈ 1K std cells ≈ 31k µm²). I'll replace them with real numbers after the first synthesis run. The budget is about 24 tile-equivalents of logic plus macros, which leaves about 25% for routing and timing slack.

---

## 0. Lessons from the reference designs

| | RP2040/RP2350 PIO | TI PRU (Sitara) | What I'd do differently |
|---|---|---|---|
| Model | 4 tiny SMs per block, 9 instructions, side-set plus delay | 32-bit RISC at 200 MHz with direct GPIO registers (R30/R31) | Keep PIO's determinism and tiny size, but make each cycle do more work |
| Program store | **32 instructions shared by 4 SMs** | 8–12 KB IRAM | Hundreds of words per engine, from an SRAM macro |
| Arithmetic and compare | Decrement X/Y, compare X≠Y only | Full ALU | Counters, an immediate compare/match register, and programmable boolean conditions |
| Branch conditions | One condition per JMP, one pin | Any (in software, costs cycles) | **LUT4 condition unit**: any boolean of 4 selected signals in one cycle (for example SE0 = !D+ & !D-, or I2C START = SDA↓ while SCL high) |
| Line coding / CRC | None (Pico-PIO-USB leans on the CPU for CRC and bit-stuffing) | Software | **Hardware NRZI, Manchester, bit-stuff and programmable CRC** per engine, all configurable rather than protocol-specific |
| Open-drain | Emulated through pindirs | Software | Native OD pin mode, plus "wait until released" for clock stretching |
| Engine-to-engine | IRQ flags only | Shared RAM | FIFO links between engines so they can be chained into protocol pipelines and bridges |
| Ops per cycle | 1 op plus side-set plus delay | 1 | **VLIW**: drive pins, shift, count, test and branch in the same cycle |

These "what I'd do differently" points are the thread that runs through options C and D, and they are the core of the write-up story.

---

## Shared infrastructure (all options)

- **Host link.** An SPI-target port to the RP2350 on `ui_in[7:5]` (SCK, CSn, MOSI) and `uo_out[7]` (MISO), with an optional IRQ line assignable through the pin crossbar. It handles program load, config registers and FIFO data streaming. It is always on, so the host can reprogram at any time. That leaves **5 inputs, 7 outputs and 8 bidirectional pins (20 pins)** for protocols.
- **Pin crossbar.** Any engine signal can go to any protocol pin, with per-pin modes: push-pull, open-drain (uio only), input with 2-FF synchroniser, optional glitch filter or majority vote. Estimated 1.5–2 tiles.
- **Tick generators.** A fractional 16.8 clock divider per engine, so UART baud rates are exact enough.
- **Golden model in C.** A cycle-accurate ISS of whatever engines we choose, plus C pin-level device models (a UART terminal, an SPI flash, an I2C EEPROM, a USB host stub). The RTL is checked in lockstep against it.
- **Toolchain.** An assembler (Python or C) that emits a load image the RP2350 (MicroPython or C SDK) pushes over the host link.

---

## Option A: "PIO-X". An enhanced PIO array (lowest risk)

**Idea:** Start from the PIO model that everyone understands and fix its well-known limits.

- 4 state machines (scalable to 6–8), each with X/Y, ISR/OSR, fractional divider and 4-deep FIFOs.
- 64 shared instructions × 16–20 bits, held in flip-flops or latches with 4 read ports, or in a small DP SRAM.
- ISA extensions beyond PIO: add/sub immediate, compare-immediate, wait-for-edge, more JMP conditions (edge, timer, FIFO level, other SM flag), open-drain OUT, a CRC-step op into a shared CRC unit, and inter-SM FIFO links.

| Block | Tile-eq. |
|---|---|
| 4 SMs | 7–8 |
| Instruction store (64×20, 4 read ports) | 3–5 |
| Shared CRC and line-coder assist | 1 |
| Crossbar, host link, registers | 2.5–3 |
| **Total** | **≈14–17** (room for 6–8 SMs) |

- **Flexibility:** good, and familiar to judges. Programs are still one op per cycle, and 64 shared words limits how many protocols can be resident at once.
- **Protocols:** UART, SPI (both roles, modes 0–3), I2C (both roles), 1-Wire, WS2812, I2S, DMX, JTAG/SWD, PS/2, quadrature. CAN and USB-LS are possible with the assist unit, but packet handling falls to the RP2350. 10BASE-T TX only.
- **Novelty:** low to medium, because "PIO with more instructions" is the obvious entry.
- **Risk:** lowest. No SRAM macro is required.

---

## Option B: "Micro-PRU". Two deterministic RISC-V cores with bit-I/O extensions

**Idea:** Software-defined everything. Use two RV32E cores with fixed-latency pipelines (no caches, deterministic), memory-mapped pins with single-cycle access, plus custom instructions: wait-pin/edge, bit insert/extract, CRC step, and cycle timer compare.

| Block | Tile-eq. |
|---|---|
| 2 × RV32E core (latch regfile) | 11–14 |
| 2 × SP 512x32 SRAM (2 KB each) | 5.2 |
| Timers, crossbar, host link, loader | 3–4 |
| **Total** | **≈20–23** |

- **Flexibility:** the highest in principle. It is C-programmable with stock GCC, which gives a great toolchain story, and it can run full protocol stacks (USB descriptors, I2C register-map targets, ARP).
- **Protocols:** UART, SPI and I2C in software. USB-LS by bit-banging is proven feasible (V-USB does it on a 12 MHz AVR, and we have 40 cycles per bit). 10BASE-T is **not** feasible, at 6 cycles per bit.
- **Weaknesses:** bit-banging spends software cycles per bit, only 2 hard-real-time protocols can run at once, and SPI target mode is slow. It does the opposite of the FAQ's "do more protocol work in hardware". Novelty is low, since "it's a microcontroller".
- **Risk:** medium. Core verification is a big job, but RISC-V compliance tests exist.

---

## Option C: "Bit-sliced VLIW protocol engines" (recommended core)

**Idea:** Each engine is a programmable Mealy machine with a small, protocol-agnostic datapath. One **32-bit VLIW micro-instruction per cycle** controls every unit at once:

```
[ pin op | shift op | ctr op | crc/coder op | cond select | flow op | target/imm | delay ]
```

Per-engine datapath (all generic, nothing UART- or I2C-specific):

- 32-bit shift register with configurable length and direction. It shifts from a pin or condition and outputs to a pin.
- 2 × 16-bit counters (load, decrement, zero flag) plus a **match register** (I2C address compare, sync-word detect, CAN arbitration).
- **LUT4 condition unit**: 2 programmable 16-bit truth tables over 4 selectable signals (pins, edges, counter zero, FIFO flags, other-engine events). Branch on any one of them, or dispatch 4-way on 2 bits.
- **Line coder**: NRZ, NRZI, Manchester encode and decode, bit-stuff insert and remove with a programmable run length (5 for CAN and USB, off for others).
- **Programmable CRC/LFSR** with up to 32-bit polynomial, init and reflect settings. It covers CRC5 and CRC16 (USB), CRC15 (CAN), CRC32 (Ethernet) and CRC8 (SMBus PEC, 1-Wire).
- TX and RX FIFOs (4 × 8–32 bit) to the host link and to the neighbouring engine.
- Fractional tick divider, a 2-deep call stack, and a delay field.

Program store: **one SP 256x32 SRAM per engine**, with 256 micro-instructions each. Several protocols can be resident at once and switched by jumping to a different entry point with no reload. If macro integration fails, the fallback is a 32-entry latch store (with fewer engines).

| Block | Tile-eq. |
|---|---|
| 4 engine datapaths | 8–9 |
| 4 × SP 256x32 SRAM microcode | 6.4 |
| Crossbar, host link, inter-engine links | 2.5–3 |
| **Total** | **≈17–19** (headroom for a 5th engine or option D) |

> **As built (Dec 21, ISA v0.4): 3 engines.** The estimate above was low. With 4 engines the standard cells came to 450k µm² (Yosys) and, more importantly, the CMOS5L tile only routes signals on Metal2–Metal4, so the first two hardening runs overflowed routing (Metal3 at 99–132% of capacity). HERMES now has 3 engines and 3 SRAM macros: 345k µm² of cells plus 149k µm² of SRAM. See `docs/hermes_isa.md` section 10 and `WIP.md` W22.

- **Flexibility:** high, and easy to argue in the write-up. The engine has *mechanisms* (shift, count, match, code, CRC, boolean conditions), never *protocols*. A brand-new protocol is "pick a line code, a CRC polynomial, and write a 10–40 word microprogram". The demo can show a protocol written after tape-out, for example a made-up one or SENT or LIN.
- **Protocols (est.):** UART (any baud, parity, 9-bit), SPI controller and target in modes 0–3, I2C controller and target at 100/400k/1M with clock stretching, 1-Wire, WS2812, I2S, JTAG/SWD, PS/2, DMX512, LIN, Manchester/IR. CAN 2.0 with an external transceiver (hardware stuffing, CRC15, arbitration via the match register). **USB-LS device** with hardware NRZI, stuffing, CRC and SE0 detect, and autonomous ACK/NAK within the 7.5-bit turnaround while the RP2350 pre-loads IN data. **10BASE-T** TX and RX: exactly 3 cycles per half-bit at 60 MHz, Manchester decode by 6x oversampling in the coder, with an external magnetics and comparator Pmod. This one is a stretch, and its ±100 ppm clock requirement is marginal on the demo board crystal.
- **Novelty:** high. VLIW microcode plus LUT conditions plus protocol-agnostic coding hardware is a clear answer to "what would you do differently than PIO and PRU".
- **Risk:** medium. ISA design must be right in week 1, and 4 SRAM macros must be integrated. The assembler is simple, with field-based syntax.

---

## Option D: "Hybrid". Option C engines plus a tiny supervisor core

**Idea:** Option C engines handle the bit and line layers. A **SERV-class bit-serial RV32** (about 2K cells, about 1–2 MIPS at 60 MHz) handles slow upper layers and runs the chip standalone: protocol bridging (UART↔I2C), I2C EEPROM or register-map target emulation, USB descriptors, ARP/ping replies, and reloading engine microcode by itself.

| Block | Tile-eq. |
|---|---|
| Option C (3–4 engines) | 15–19 |
| SERV-class core plus bus/arbiter | 3–3.5 |
| SP 1024x32 SRAM (4 KB code, data and packet buffers) | 4.5 |
| **Total** | **≈23–27** (tight; drop to 3 engines if needed) |

- **Flexibility:** the highest of all options. Both layers are programmable, and the supervisor's C code is compiled with stock GCC.
- **Risk:** the highest for a 4-week schedule, with a third macro and a CPU to verify. Recommended only as a **stretch phase** built on C. I'd design C's internal bus so that the supervisor can be dropped in later without rework.

---

## Option E: Mini-eFPGA plus hard SERDES (considered, not recommended)

A LUT4 fabric needs about 100–150 configuration bits per logic cell for routing. Even 64 LUTs would eat most of the die, and a UART alone takes 50–80 LUTs, so UART, SPI and I2C can't run at the same time. It would also need a custom place-and-route and bitstream toolchain. **Rejected.** Its best idea, small programmable truth tables, lives on in option C's LUT4 condition unit.

---

## Comparison

| | A: PIO-X | B: Micro-PRU | **C: VLIW engines** | D: C + supervisor |
|---|---|---|---|---|
| Area (tile-eq. of ~24 budget) | 14–17 | 20–23 | **17–19** | 23–27 |
| Flexibility for new protocols | ●●●○ | ●●●● (slow) | **●●●●** | ●●●●● |
| Hardware protocol work (judges want it) | ●●○○ | ●○○○ | **●●●●** | ●●●● |
| Concurrent protocols | 4 | 2 | **4 (5)** → 3 as built | 3–4 plus upper layers |
| UART, SPI, I2C (both roles) | ✓ | ✓ | **✓** | ✓ |
| 1-Wire, WS2812, I2S, JTAG, PS/2, DMX | ✓ | ✓ | **✓** | ✓ |
| CAN | ◐ | ◐ | **✓** | ✓ |
| USB low-speed | ◐ (host does packets) | ◐ (software) | **✓ (HW coding)** | ✓✓ (standalone) |
| 10BASE-T | TX only | ✗ | **◐ stretch** | ◐ stretch |
| Novelty | low-med | low | **high** | high |
| Schedule risk in 4 weeks | low | medium | **medium** | high |
| Toolchain effort | assembler | GCC (free) | **assembler** | assembler + GCC |

## Recommendation

> **Decision:** option C was chosen on Dec 20 and built as HERMES. On Dec 21 it was cut from 4 to 3 engines for routability (see the note under option C).

**Option C, with D's supervisor as an optional stretch if hardening goes well by about Jan 8.** It gives the strongest flexibility story ("mechanisms, not protocols"), it does the hardware line coding and CRC work the FAQ explicitly rewards, it fits with margin, and it is achievable in 4 weeks. Option A is the fallback if we decide SRAM macros are too risky, because the C model, assembler and test infrastructure carry over almost unchanged.
