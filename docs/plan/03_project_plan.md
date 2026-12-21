# Project plan

Architecture: option C, built as **HERMES**: 3 VLIW protocol engines (ISA v0.4), each with a 256x32 IHP SRAM, on the 8x4 IHP SG13CMOS5L tile. It started with 4 engines; the fourth was dropped on Dec 21 because the 4-engine layout did not route on the tile's three signal layers (Metal2–Metal4). Progress and the live roadmap are in `README.md`.

Deadline: **2027-01-18 23:59 AoE**. Internal RTL freeze: **Jan 13**. Docs freeze: **Jan 17**.

## Repository layout (based on the TT IHP Verilog template)

```
src/                 Verilog RTL (tt_um_hermes.v top), LibreLane config.json, SRAM power-hookup files
model/               C golden model: cycle-accurate engine ISS + pin-level device models
tools/asm/           Assembler (source -> load image), disassembler
fw/host/             RP2350 loader (MicroPython or C SDK) and demo scripts
programs/            Example protocol microprograms (uart_tx, uart_rx, spi_*, i2c_*, ...)
test/                cocotb tests (TT standard) + Verilator lockstep vs C model
docs/                Architecture, ISA reference, verification write-up, AI-usage notes
info.yaml            8x4 tiles, pinout
```

## Verification strategy

1. **The golden model is the spec.** The C ISS defines cycle-exact behaviour for every instruction. Each protocol program is first proven on the C model against C device models (a UART terminal, SPI flash, I2C EEPROM, CAN node, USB host stub).
2. **Lockstep co-simulation.** Verilator runs the RTL and the C model with the same stimulus and compares pin outputs and architectural state every cycle.
3. **cocotb protocol tests.** These are end-to-end at the pin level and use the TT template's test harness so judges can rerun them.
4. **Constrained-random instruction streams.** Random programs run through both the C model and the RTL, which shakes out decoder and corner-case bugs.
5. **Formal (light).** SymbiYosys properties on FIFOs, the host link and the crossbar (no X-propagation, no overflow).
6. **Gate-level simulation.** Run the cocotb suite on the post-PnR netlist (strongly recommended by the FAQ).

## Schedule

| Week | Dates | Deliverables |
|---|---|---|
| 0 | Dec 20–21 | Choose architecture, freeze ISA v0.1 spec (markdown) |
| 1 | Dec 22–28 | C golden model plus assembler. UART, SPI and I2C programs passing on the C model. Skeleton RTL **hardened once through the TT flow with SRAM macro(s)**, to retire integration risk early. |
| 2 | Dec 29–Jan 4 | Full engine RTL, host link, crossbar. Lockstep and cocotb green for UART, SPI and I2C in both roles. Area and timing report. |
| 3 | Jan 5–11 | Stretch protocols (1-Wire, WS2812, CAN, USB-LS, then 10BASE-T). Random and formal tests. Timing closure at ≥60 MHz. Decision point for the option D supervisor on **Jan 8**. |
| 4 | Jan 12–18 | RTL freeze Jan 13. Gate-level sim, precheck, write-up, ISA doc, example programs, optional demo video. Submit by Jan 17, keeping a 1-day buffer. |

## Top risks

| Risk | Mitigation |
|---|---|
| SRAM macro integration (power stripes, LVS) | Harden a skeleton with macros in week 1. Keep a latch-store fallback behind a `define`. |
| Routability on 3 signal layers (CMOS5L: Metal2–Metal4) | Hit on Dec 21: 4 engines did not route. Mitigated by going to 3 engines and putting the SRAMs along one edge; next fallbacks are the area cuts in `WIP.md` W18. |
| Timing at 60+ MHz on SG13CMOS5L at 1.2 V | Register condition and LUT outputs, and keep the micro-instruction decode shallow. Get timing numbers in week 1. |
| ISA churn breaks model, RTL and assembler together | Generate instruction field tables from one source (a YAML or C header) for the model, assembler and RTL decoder. |
| 10BASE-T clock accuracy (±100 ppm) | Stretch only. Document a dedicated oscillator on a Pmod. |
| CI 6 h limit | Use a local LibreLane run plus the TT custom-GDS action if needed. |
