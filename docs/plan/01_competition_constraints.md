# Competition constraints and assumptions

Source: [Jane Street Protocol Emulator ASIC Competition](https://blog.janestreet.com/protocol-emulator-asic-competition/) and its FAQ (read 2026-12-20). Numbers marked *(est.)* are my own estimates. Check them against the Tiny Tapeout template before relying on them.

## Hard constraints

| Item | Value | Design impact |
|---|---|---|
| Deadline | **2027-01-18 23:59 AoE** (about 4 weeks from today) | Schedule is the biggest risk. The architecture has to be specified, modelled, built in RTL, hardened, verified and documented in about 29 days. |
| Process | IHP SG13G2 130 nm (CMOS5L shuttle) via Tiny Tapeout | Open PDK, LibreLane flow, TT precheck must pass |
| Area | **8x4 tiles = 32 tiles, about 1.0 mm²** | About 31k µm² per tile *(est.)*. JS guidance is about 1K logic cells per tile, so roughly 32K cells nominal. Plan for at most about 24K cells plus macros to leave routing and timing margin. |
| I/O | 8 in (`ui_in`), 8 out (`uo_out`), 8 bidir (`uio`), plus `clk` and `rst_n` | Only the 8 `uio` pins can tri-state. Those are the only pins that can do open-drain (I2C, 1-Wire), bidirectional USB D+/D-, or turnaround buses. They are the scarcest resource. |
| Supply | 1.2 V core only, no analog pads | Analog blocks such as a PLL are allowed if they pass precheck, but that is out of scope for our schedule |
| Board I/O level | 3.3 V on the demo board | USB low-speed signalling (3.3 V) is OK electrically. Ethernet and CAN need an external transceiver or PHY-ish Pmod. |
| I/O speed | About 10 ns pad and mux round trip, about 66 MHz max output toggle *(TT est.)* | Limits SPI target mode and fast sampling. 2-FF input synchronisers add 2 cycles of latency. |
| Clock | No fixed target. 60 MHz from the RP2350 is confirmed OK. Clock accuracy is about crystal ppm (measured +92 ppm). | 60 MHz gives exactly 3 cycles per 10BASE-T half-bit and 40 cycles per USB-LS bit. Target 60–66 MHz at signoff, and try for about 100 MHz if it closes easily. |
| Reset | Flops don't power up to 0, and state is lost when the design is deselected | Every program and config must be reloaded by the host after selection. `rst_n` must initialise everything. |
| Flow | Must use the TT GitHub Actions flow, or a local run submitted via the TT custom-GDS action (`ttihp27a`) | Harden early and often, because a 6 h CI limit can bite with SRAM macros. |
| Memory | IHP SRAM macros are allowed (more than one is OK). The FAQ warns about power-stripe cutting (`ExtendPowerStripes`) and Magic DRC noise inside macros. | Dense storage for microcode and buffers, but integration is "not trivial". |

## Useful memory macro numbers (from the TT memory spec page)

| Macro (SP = single port) | Size (µm) | Area (µm²) | ≈ tiles of area |
|---|---|---|---|
| SP 256x32 | 416.6 x 118.8 | 49.5k | 1.6 |
| SP 512x32 | 416.6 x 191.3 | 79.7k | 2.6 |
| SP 1024x32 | 416.6 x 336.5 | 140.2k | 4.5 |
| SP 256x48 | 596.5 x 118.8 | 70.8k | 2.3 |
| DP 64x32 | 702.8 x 74.9 | 52.6k | 1.7 |
| DP 256x32 | 702.8 x 137.0 | 96.3k | 3.1 |

Flip-flop storage is about 320 bits per tile with no logic. Latch RAM reaches about 512 bits per tile. SRAM macros are about 10x denser, which matters a lot for program storage.

## What the judges want (from the FAQ)

1. **Flexibility first.** Can the chip be reprogrammed for protocols it was not designed for? This is explicitly the main criterion. Separate hard UART, SPI and I2C blocks score poorly.
2. Protocols demonstrated. UART, SPI and I2C are required. Low-speed USB and 10 Mbit Ethernet are stretch goals. For USB and Ethernet, "more protocol work done in hardware (line coding, CRC, clock recovery) is better". Concurrent protocols and both controller and target roles are a plus. Standard settings are good targets: common UART baud rates, SPI modes 0–3, I2C at 100 and 400 kHz.
3. Unique architecture and capabilities.
4. Design and verification quality. Gate-level sim is strongly recommended.
5. **Write-up, weighted heavily.** "Fewer protocols with a strong architecture and verification can still be competitive."

## Required submission contents

- Public repo containing RTL, tests, and a passing GDS and precheck from the TT flow
- Architecture doc and instruction-set doc
- Assembler or toolchain, plus example programs
- Verification write-up, including how AI tools were used
- Optional demo video

## Assumptions I am making (please correct any)

- One entry, and you are the main human designer. AI-assisted work is documented in the write-up.
- Languages: Verilog-2005/SystemVerilog-lite RTL (Yosys-compatible), a **C cycle-accurate golden model**, Markdown docs. I assume the assembler can be Python for speed of development unless you want it in C too.
- The RP2350 on the demo board is the host. It loads programs and exchanges data. Protocol targets (sensors, a USB host PC, and so on) connect through Pmods.
- External pull-ups, transceivers and level shifters on Pmods are acceptable, because the FAQ says so explicitly.
