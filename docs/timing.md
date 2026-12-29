# HERMES timing report (pre-layout, 60 MHz)

**Result: every timing check is met at 60 MHz in all three IHP SG13CMOS5L corners (the Tiny Tapeout shuttle PDK)**, with the SRAM macros' own timing models. The worst case (slow corner) leaves 3.7 ns of a 16.7 ns cycle with no wire load. With pessimistic statistical wire loads it leaves 0.7–1.3 ns. The remaining hold and fanout items are what the Tiny Tapeout / LibreLane flow repairs automatically after clock-tree synthesis. These are pre-layout numbers; the real check is the post-route STA from the first TT hardening run ([WIP W19](../WIP.md)).

**v0.5 post-route result (Dec 29): 60 MHz met in every corner.** Run on commit 3366188 (split CI workflow): slow 1.08 V 125 °C **60.61 MHz** (no setup or hold violations), typical **96.53 MHz**, fast **145.42 MHz**. LVS clean, routing DRC clean, Tiny Tapeout precheck and the gate-level test pass. The slow corner went 49.6 MHz (v0.4) → 57.7 MHz (v0.5 instruction register) → 60.6 MHz (registered config-read address). The margin there is small (about +0.17 ns at 16.667 ns), so any RTL change near the host-link read path should be re-hardened before the freeze. Max-slew and max-cap warnings remain in all corners (reported by LibreLane, not sign-off failures); antennas: 110 nets / 121 pins (WIP W23).

**v0.5 (2-clock fetch, Dec 26):** post-route STA of the v0.4 layout (LibreLane, Metal1 routing allowed, RCX parasitics) met 60 MHz at typical (+4.6 ns, 82 MHz) and fast (+8.3 ns) but missed the slow corner (1.08 V, 125 °C) by 3.2 ns (49.6 MHz). 332 of the 342 failing endpoints started at an SRAM output: the macro's access time is 5.6 ns there, and decode, condition, next PC and state update had to follow in the same cycle over long, weakly driven wires. v0.5 latches the SRAM word into an instruction register and executes from it (ISA section 8), so the SRAM access and the execute logic each get a full cycle; the price is a 2-clock minimum tick. The other 10 violators run from the host-link address register through the global config read mux (−3.2 ns worst); see W19.

**v0.4 (3 engines, Dec 21):** re-run on the 3-engine netlist; the engine paths are unchanged, so the slack barely moves. Slow corner reg→reg: +3.78 ns (no wire load), +1.30 ns (10k), +0.79 ns (30k); to SRAM: +4.77 / +2.25 / +1.72 ns. Typ and fast are within 0.1 ns of the table below. Hold on SRAM data-in is −0.31 to −0.72 ns, left to the flow's post-CTS repair as before. The tables below are the v0.3.1 (4-engine) run.

Reproduce with `make sta` (it needs OpenSTA; `synth/build_opensta.sh` builds it). The summary goes to `build/synth/sta_summary.txt`.

## Method

| Item | Setting |
|---|---|
| Netlist | `synth/synth_timing.ys`: Yosys, ABC mapped to the **slow** IHP library with a 16.667 ns delay target, then buffered and resized (`synth/abc_timing.script`) |
| Libraries | `sg13cmos5l_stdcell` (re-run Dec 20 2026: identical numbers to `sg13g2_stdcell`, the cells and their characterisation are the same) slow 1.08 V 125 °C, typ 1.20 V 25 °C, fast 1.32 V −40 °C, plus `RM_IHPSG13_1P_256x32_c2_bm_bist` at matching corners (fast SRAM lib is −55 °C) |
| Analyser | OpenSTA (The-OpenROAD-Project), built from source |
| Clock | 60 MHz (16.667 ns), ideal (pre-CTS). Uncertainty: 0.5 ns setup, 0.25 ns hold; 0.15 ns clock transition |
| I/O | 4 ns input and output delay (TT mux + pad budget), `buf_2` input drive, 20 fF output load |
| High fanout | Yosys/ABC leave flop outputs and the reset net unbuffered, which no real flow does. `synth/sta_buffer.tcl` builds `buf_8` trees (≤12 loads per driver, 960 buffers) inside OpenSTA as a stand-in for the resizer |
| Wire load | none (best case), and the library's `10k` and `30k` models applied to every net (pessimistic: real local nets are shorter) |

## Results (slack in ns; positive = met)

| Check | slow, no wire | slow, 10k | slow, 30k | typ, no wire | typ, 30k | fast, no wire |
|---|---|---|---|---|---|---|
| Setup, register → register (incl. SRAM → flop) | **3.74** | 1.26 | 0.72 | 8.49 | 6.59 | 11.14 |
| Setup, → SRAM address/data/enable pins | 4.61 | 2.04 | 1.46 | 9.04 | 7.06 | 11.52 |
| Setup, input → register | 11.95 | 11.92 | 11.91 | 12.04 | 12.02 | 12.09 |
| Setup, register → output | 9.68 | 8.37 | 8.09 | 10.56 | 9.57 | 11.09 |
| Reset recovery (after the new reset synchroniser) | 11.95 | 11.92 | 11.91 | 12.04 | 12.02 | 12.09 |
| Hold, → flops | 0.07 | | | −0.03 | −0.02 | −0.10 |
| Hold, → SRAM pins | −0.68 | | | −0.48 | −0.31 | −0.43 |
| Hold, input → register | 3.92 | | | 3.85 | 3.88 | 3.81 |

Equivalent maximum clock (slow corner, no wire): about 77 MHz. Typical corner: about 120 MHz with no wire, about 99 MHz with the 30k wire load.

**Hold.** The small negative hold numbers are expected before clock-tree synthesis. Flop-to-flop paths such as shift registers have only clk→Q (~0.4 ns) against 0.25 ns of hold uncertainty. The SRAM data-in pins need 0.8 ns of hold in the slow corner. LibreLane's post-CTS hold repair inserts delay cells on exactly these paths. SRAM data-in is only used while the engine is stopped and the host writes microcode.

**Design rules.** Fanout above the library's default of 8, and slew on SRAM data-in under the 30k wire load, are reported. Both are what the flow's `repair_design` fixes. Neither is on a failing path.

## What limits the clock

Up to v0.4 the critical path was the instruction fetch loop, the old 1-instruction-per-clock contract (v0.5 splits it with an instruction register, see above):

SRAM clk→Q (**5.3 ns slow** / 3.1 ns typ) → instruction decode → condition mux (32 sources + LUTs, precomputed from registered state) → stall / replay decision → state-register enables (PC, counters, CRC, call stack, FIFO levels) and the next PC → SRAM address.

The SRAM access alone takes a third of the cycle in the slow corner.

## RTL changes made for timing (all re-verified in lockstep)

| Change | Effect |
|---|---|
| **FIFO storage writes the free slot every clock** (`hermes_fifo.v`). The late push strobe now steers only the 3-bit count, not 128 storage enables. The TXF data source is chosen by the previous engine's static `RX_DST` setting, not by the push strobe. | The worst path (SRAM → stall → neighbour TXF write) went from 1.1 to 1.4 ns slack |
| **Push data computed as if the instruction issues** (`hermes_engine.v`). `extract()` of the shifted SR no longer waits for the condition, stall or replay logic. It only matters when a push happens, which implies the instruction issued. | Slack 1.4 → 3.6 ns |
| **Justify units split.** The PULL/autopull unit depends only on registered state (TXF head and config). LDI folds to wiring and CRCL has its own small unit. | Takes the justify adder and barrel shifter off the SRAM path (its gain was hidden behind the FIFO path when measured) |
| **Registered config-read address** (`hermes_core.v`, `hermes_engine.v`, v0.5). The host link exports the address it will hold next clock; the core registers the config-register index (31 = none) and a one-hot engine select from it (8 flops), and the engines' config read mux uses those. They always equal the decode of the current address, so reads are unchanged; lockstep compares them every clock. A first version registered a full 76-bit one-hot decode, which met the same goal but grew wiring 10% and pushed detailed routing past the 6 h CI limit. | Removes the address decode and its chip-wide fan-out from the last v0.5 slow-corner violator (host-link `addr[4]` → cfg read mux → `shout`, −0.66 ns at 125 °C) |
| **Reset synchroniser** in `tt_um_hermes.v`: asynchronous assert, release on a clock edge through 2 flops (closes WIP W20) | Reset recovery met (was −27 ns with raw `rst_n`) |

None of these changes is visible at the ISA level. All model testbenches pass in lockstep, plus fuzzing, the pin-level test and gate-level runs on both netlists. Area cost: the area-optimised netlist grew from 432k to 450k µm².

## If post-layout timing misses

These are listed in WIP W19, cheapest first:

1. Clock at 50 MHz. UART, SPI and I2C don't care. Only 10BASE-T needs exactly 60 MHz.
2. Evaluate the condition one tick early: a registered `cbit` for the next PC, which needs an ISA timing rule.
3. Move the CRC and counter updates one tick later. Neither is read in the same tick it changes.
