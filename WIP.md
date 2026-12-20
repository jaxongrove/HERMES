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
| W9 | P2 | **Full-duplex UART in one engine** | Today a full-duplex UART takes two engines (TX + RX), so only two UARTs fit at once. | (a) A second shift register + DOUT/DIN pair (about 40–60 flip-flops per engine). (b) 5–6 smaller engines. (c) Keep as is. | Decide after the first synthesis area numbers. |
| W10 | P2 | **IMM slot sharing** | `ldi`/`ldc` can't share an instruction with a jump, which makes dispatch-table entries 2 instructions. | A 2-bit "IMM owner" field, or a separate 4-bit small-immediate field. | Ergonomics only. |
| W11 | P2 | **USB-LS electrical details** | Low-speed J is D+ low / D- high (the opposite of the test's abstract levels). It also needs a 1.5 kΩ pull-up on D-, keep-alive EOPs, and a turnaround ACK within 7.5 bit times. | Pin config INV on both lines. Document the Pmod. Write a device-side ACK/NAK state machine in microcode. | |
| W12 | P3 | **Single source of truth for ISA tables** | The assembler (Python), model (C header) and RTL (Verilog) each encode the fields. | Generate all three from one YAML/JSON table. | Do this before RTL churn starts. |
| W13 | P3 | **`ldi` → `push` asymmetry** | `ldi` justifies for shifting *out*, and `push` extracts what was shifted *in*, so the two don't round-trip unless W=32. | Document only (by design), or add an `ldi` variant. | Found by `flow_test.hasm`. |

## Closed

| ID | Item | Resolution |
|---|---|---|
| Q1 | `wait !cond` IMM conflict | Fixed in v0.2 by re-encoding FLOW (see ISA §10). |
| Q4 | `FIFOCFG.TX_SRC` | Removed in v0.2. |
| — | Line-rate streaming had a 1-tick gap per word | Fixed in v0.2: autopull / autopush. |
| — | Stuff bit shorter than a data bit when DLY > 0 | Fixed in v0.2: a replay honours DLY. |
