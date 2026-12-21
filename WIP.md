# HERMES work-in-progress backlog

These items were deliberately deferred because they are **not needed for the core goal** (a reprogrammable engine that runs UART, SPI and I2C in both roles).

**When to review this file:** at every milestone (end of each schedule week in [`docs/plan/03_project_plan.md`](docs/plan/03_project_plan.md)), before any ISA freeze, and before the final write-up. When an item is done or dropped, move it to the *Closed* section with one line explaining why.

Priority: **P1** = needed for a stretch protocol we plan to demo. **P2** = improves margin or ergonomics. **P3** = nice to have.

| ID | Pri | Item | Why it matters | Candidate options | Evidence / status |
|---|---|---|---|---|---|
| W1 | P1 | **Stuffing in multi-instruction bit periods** (CAN) | Replay semantics only work when one instruction is one bit. CAN needs `out` at the bit start and `in` at the sample point, so a stuffed `out` replays too early. | (a) On stuff, cancel SHIFT/CTR/CRC but let FLOW and PIN proceed, and count bits with a hardware bit counter instead of `dec c0`. (b) A small hardware bit-timing unit (sync, prop and phase segments) that triggers `out` and `in`. (c) A `stuff` condition the program branches on. | Found while evaluating v0.1 question 2. USB-LS and HDLC-style single-instruction loops already work. |
| W2 | P1 | **CAN / I2C multi-controller arbitration readback** | A transmitter must compare the bus at the sample point with the bit it sent. `xfer` samples before driving, so it can't. | `in` with an XCHK option: CERR ← (decoded bit ≠ last transmitted bit). This needs a `lastout` flip-flop. | An `xfer`-based XCHK was tried and rejected in v0.2. |
| W3 | P1 | **Trailing stuff bit before EOP** (USB) | If the CRC ends in six 1s, USB needs one more stuff bit before SE0. Today the stuff is only inserted before the *next* `out`, so it is lost. | (a) A pending-stuff flag that the next `out` with an empty SR (or a flush op) emits. (b) Auto-flush when the program changes the side pins / DOE. (c) A `stuffp` condition (but the COND space is full, see W7). | Test payloads avoid the case. The reference decoder in `test_v02.c` marks it. |
| W4 | P1 | **Unrolled-bit replay length** | A stuff replay of the unrolled last data bit (`out [2]`) lasts 3 ticks instead of 4. | Same fix as W1(a), or replay with a "bit length" register instead of DLY. | Rare. Test payloads avoid it. |
| W5 | P1 | **10BASE-T RX margin** | Microcode Manchester RX at 60 MHz (6 clk/bit) passes with 0–1 clk jitter but fails with 2 clk jitter, so there is no margin for real cables or ppm drift. | (a) A hardware edge-locked Manchester sampler in the coder (re-times on mid-bit edges, outputs one bit per bit time). (b) Close timing at ≥100 MHz with an external clock. (c) Accept 10BASE-T TX only. | `test_v02.c` margin probe: 0–1 clk 50/50 pass, 0–2 clk 0/50 pass. |
| W6 | P2 | **Spare FLOW code 7** | Free encoding space after the v0.2 re-encode. | Hardware loop `loop c0 T` (`if !c0z {c0--; PC←T}`), which frees the CTR field in tight loops. Or a "skip next if cond" op. | |
| W7 | P2 | **Condition space is full** (32 of 32) | New sources (stuff pending, OVF, bit counter, timer) have nowhere to go. | Move rarely used sources (`srlsb`, `fprev`/`fnext`) behind the LUTs only, or add a configurable "aux condition" mux slot. | |
| W8 | P2 | **Call-stack depth (2)** | Enough for every program so far. | Revisit after the I2C target and USB control-transfer programs exist. Each level costs 8 flip-flops per engine. | Kept at 2 in v0.2. |
| W9 | P2 | **Full-duplex UART in one engine** | A full-duplex UART takes two engines (TX + RX). With 3 engines (v0.4) that leaves one engine for anything else, and only one full-duplex UART fits. | (a) A second shift register + DOUT/DIN pair (about 40–60 flip-flops per engine). (b) Keep as is. | v0.4 dropped to 3 engines for routability, so this is worth more now; decide once the 3-engine layout routes and the leftover area is known. |
| W10 | P2 | **IMM slot sharing** | `ldi`/`ldc` can't share an instruction with a jump, which makes dispatch-table entries 2 instructions. | A 2-bit "IMM owner" field, or a separate 4-bit small-immediate field. | Ergonomics only. |
| W11 | P2 | **USB-LS electrical details** | Low-speed J is D+ low / D- high (the opposite of the test's abstract levels). It also needs a 1.5 kΩ pull-up on D-, keep-alive EOPs, and a turnaround ACK within 7.5 bit times. | Pin config INV on both lines. Document the Pmod. Write a device-side ACK/NAK state machine in microcode. | |
| W12 | P3 | **Single source of truth for ISA tables** | The assembler (Python), model (C header) and RTL (Verilog) each encode the fields. | Generate all three from one YAML/JSON table. | RTL now exists (`rtl/hermes_defs.vh`), so there are three copies. The lockstep harness catches any drift between model and RTL, but not assembler drift. |
| W14 | P2 | **SPI target speed** | The inter-byte reload (push, `txe` test, pull, first `out`) limits SCK to about clk/20 (3 MHz at 60 MHz), and the controller needs a gap of about 1 SCK period between bytes. | Autopull + autopush with split mode would remove most of the reload ticks. A "`txe` → `ldi 0xff`" fallback in hardware (pull default value). | `spi_target_mode0.hasm`, tested at H=10 clocks with a 2H byte gap. |
| W15 | P2 | **I2C extras** | Not needed for the 7-bit demo: 10-bit addressing, general call, multi-controller arbitration (W2), bus-stuck recovery (9 clocks), timeouts. | Microcode only, apart from arbitration. | |
| W16 | P2 | **SPI modes 1–3** | Not demonstrated yet. CPOL comes from the side-pin idle level and CPHA from the instruction order, so no ISA change is expected. | Add programs and tests. | |
| W17 | P3 | **Host link read cost** | Each read frame has a 32-clock header (cmd + addr + dummy). Polling STATUS then reading FIFOs takes 2 frames. | A combined "status + FIFO" read address, or the IRQ pin to avoid polling. | |
| W18 | P1 | **Standard-cell area** | v0.4 (3 engines): Yosys on IHP SG13CMOS5L 345k µm² of cells (20.8K cells, 2884 flip-flops) + 3 SRAM macros (149k µm²). v0.3.1 (4 engines) was 450k µm² + 4 macros and did not route (W22). Per engine ~85k µm² of logic + 21k µm² for its two FIFOs. | (a) Latch-based FIFO storage. (b) Narrower FIFOs (e.g. 16 bits; needs an ISA decision since W can be 32). (c) Shrink `isc`/stuff-run counters to 6 bits (model must change too). (d) Share one CRC/justify unit per engine pair. | Measured by `make synth`. Needed only if the 3-engine layout still fails to route or misses timing, or to make room for W9. |
| W19 | P1 | **Timing: confirm post-layout** | Pre-layout STA (Dec 20, `docs/timing.md`, `make sta`) meets 60 MHz in slow/typ/fast: slow corner +3.7 ns with no wire load, +0.7 ns with the pessimistic 30k wire load. The critical loop is SRAM clk→Q (5.3 ns slow) → decode → condition → stall → state enables / next PC. Hold on SRAM data-in (−0.7 ns slow) and fanout are left to the flow's post-CTS repair. | If the first TT hardening run misses: (a) clock at 50 MHz (only 10BASE-T needs 60); (b) register the condition bit for the next PC (ISA timing rule); (c) move CRC/counter updates one tick later. | Three RTL timing fixes already made (FIFO free-slot write, issue-independent push data, justify split). |
| W22 | P1 | **Routability on CMOS5L** | The TT CMOS5L tile routes signals on Metal2–Metal4 only (3 layers; TopMetal1 is the chip grid). With 4 engines, run 1 (Dec 20) placed at 67% utilisation but global routing needed 108% of capacity (Metal3 132%) and detailed routing failed; run 2 (`GRT_ADJUSTMENT` 0.1, top SRAMs moved 0.18 µm to fix pin access) still had Metal3 at 99% with 36k overflows. | Done: v0.4 has 3 engines (−23% cells, one macro fewer) and floorplan v2 puts the three SRAMs along the bottom edge. If it still fails: (a) tune density / `GRT_ADJUSTMENT`; (b) the W18 area cuts. | Waiting for the first 3-engine hardening run. |
| W13 | P3 | **`ldi` → `push` asymmetry** | `ldi` justifies for shifting *out*, and `push` extracts what was shifted *in*, so the two don't round-trip unless W=32. | Document only (by design), or add an `ldi` variant. | Found by `flow_test.hasm`. |

## Closed

| ID | Item | Resolution |
|---|---|---|
| Q1 | `wait !cond` IMM conflict | Fixed in v0.2 by re-encoding FLOW (see ISA §10). |
| Q4 | `FIFOCFG.TX_SRC` | Removed in v0.2. |
| — | Line-rate streaming had a 1-tick gap per word | Fixed in v0.2: autopull / autopush. |
| — | Stuff bit shorter than a data bit when DLY > 0 | Fixed in v0.2: a replay honours DLY. |
| — | I2C/SPI target need separate drive and sample edges with one SR | Fixed in v0.3: `SHIFT.SPLIT`. |
| — | Enabling an open-drain pin glitched the bus (S0 resets to 0) | Fixed in v0.3: PCCFG INIT_S0/S1/DOUT. |
| W21 | cocotb test in the TT template | Done Dec 20: `test/test.py` (SPI host, UART loopback with an independent decoder, IRQ pin). Passes on RTL with the IHP SRAM model and on the Yosys CMOS5L gate netlist. |
| W20 | Reset synchroniser | Done Dec 20: async assert / 2-FF sync release in `tt_um_hermes.v`; reset recovery meets timing. |
| — | Host-link bit counter was 32 bits (would re-decode the command after 2³² bits) | Fixed in v0.3.1: bounded counter (wraps 96 → 64), 7 bits in RTL. |

## Review log

| Date | Milestone | Outcome |
|---|---|---|
| 2026-12-21 | ISA v0.4: 3 engines (routability) | Two 4-engine hardening runs did not route (W22). Jaxon chose 3 engines over slimmer engines or flow tuning. Model, RTL, tests and docs updated together; `make test` passes in lockstep. W9 matters more now; W18 only needed if 3 engines still fail. |
| 2026-12-20 | Layout start (TT CMOS5L template) | Repo in TT form (RTL moved to `src/`). W21 closed. Added W22 (routability on 3 layers). STA re-run on CMOS5L libs: identical to SG13G2. W18/W19/W22 wait on the first hardening run. |
| 2026-12-20 | Timing check (pre-layout STA, 3 corners) | 60 MHz met everywhere. W20 closed. W19 updated with measured margins and fallbacks. W18 area now 450k µm² (area netlist) after the timing fixes. |
| 2026-12-20 | RTL complete (v0.3.1), lockstep-verified against the model | Added W18 (area), W19 (timing), W20 (reset sync), W21 (cocotb). W9 decided for now (keep two engines; area is tight). W18/W19 are the first things the TT hardening run must answer. |
| 2026-12-20 | Golden model complete (v0.3) | Added W14–W17. No item blocks UART/SPI/I2C. W1–W5 stay P1 for the CAN/USB/10BASE-T stretch goals. Next review: end of RTL week (Dec 28). |
