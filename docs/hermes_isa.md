# HERMES: ISA and architecture spec v0.5 (draft)

Status: **draft v0.5**. Everything here can change until the ISA freeze. The C golden model in `model/` implements exactly this document, and the RTL in `src/` is checked against the model cycle by cycle (`docs/verification.md`). If any two disagree, that is a bug. Deferred items live in [`WIP.md`](../WIP.md).

## 1. Chip overview

```
            +--------------------------- chip (8x4 tiles) ----------------------------+
 ui_in[7:5] |  Host link (SPI target) --> regs / microcode write / FIFO access       |
 uo_out[7]  |        |                                                                |
            |  +-----------+     +-----------+     +-----------+                      |
            |  | Engine 0  |---->| Engine 1  |---->| Engine 2  |----> (to E0)         |
            |  | 256x32 uc |     | 256x32 uc |     | 256x32 uc |      link FIFOs      |
            |  +-----------+     +-----------+     +-----------+                      |
            |        \  DOUT/DOE/S0/S1/FLAG    |         VP0..VP7 inputs              |
            |         +---------- Pin crossbar (out cfg x15, in select x32) --------+   |
            +-----------------------------------------------------------------------+
               uo_out[6:0] (7 out), uio[7:0] (8 bidir), ui_in[7:0] readable by engines
```

- **3 engines**, each with a private 256 x 32-bit microcode SRAM (IHP SP 256x32 macro). (v0.3 had 4; the fourth did not route on the 8x4 CMOS5L tile, see section 10a.) Engines form a ring: E0 → E1 → E2 → E0, so "previous" and "next" wrap modulo 3.
- An engine executes **one 32-bit VLIW micro-instruction per tick**. A tick comes from a per-engine fractional clock divider: `tick period = DIV_INT + DIV_FRAC/256` clocks, **minimum 2** (v0.5; at a 60 MHz clock an engine runs at most 30 M instructions/s). The first tick after RUN is on the second clock. A tick never falls on the clock right after another tick (that clock fetches the next instruction); if a DIV write while running makes one due there, it waits one clock.
- Every instruction takes exactly `1 + DELAY` ticks, except when it stalls on a `WAIT` or a blocking FIFO op, or replays because of a stuff bit (section 5). Timing is fully deterministic and statically countable.

## 2. Engine architectural state

| State | Width | Notes |
|---|---|---|
| `PC` | 8 | Program counter |
| `STK[2]` | 2 x 8 | Call stack. Overflow wraps, and the oldest entry is lost. |
| `SR` | 32 | Shift register |
| `C0`, `C1` | 16 each | Down-counters. `DEC` wraps 0 to 0xFFFF. |
| `DOUT`, `DOE` | 1 each | Data pin value (after the line coder) and data output enable |
| `S0`, `S1` | 1 each | Side pins (clock, chip-select, gate, and so on) |
| `FLAG` | 1 | Visible to neighbouring engines and routable to a pin |
| `CRC` | 32 | CRC/LFSR state, plus `CRC_EN` |
| Coder state | | NRZI level, stuff run counter, last bit, Manchester half, `CERR` sticky |
| `DLY` | 2 | Remaining delay ticks |
| `VPPREV` | 8 | Input values at the previous tick (for edge conditions) |

### Configuration registers (written by the host while the engine is stopped)

| Reg | Offset | Fields |
|---|---|---|
| `DIV` | 0x00 | `[23:8]` INT, `[7:0]` FRAC; a period below 2.0 clocks (INT 0 or 1) is treated as 2.0 |
| `SHIFT` | 0x01 | `[0]` DIR (0 = MSB-first, 1 = LSB-first), `[5:1]` W-1 (word width 1..32), `[6]` FILL, `[8:7]` PLEN (prefix length 0..3), `[11:9]` PVAL (prefix bits, bit0 sent first), `[12]` AUTOPULL, `[13]` AUTOPUSH, `[14]` SPLIT (split duplex: `in` fills the slot vacated by the last `out` instead of shifting) |
| `CODER` | 0x02 | `[1:0]` MODE (0 NRZ, 1 NRZI, 2 MAN), `[2]` NRZI_T (data value that causes a transition: 0 for USB), `[3]` IDLE (NRZI line level after `CSYNC`), `[5:4]` STUFF (0 off, 1 "N ones, insert 0" as in USB, 2 "N identical, insert complement" as in CAN), `[9:6]` N, `[10]` INV (invert DOUT) |
| `CRCPOLY` | 0x03 | Polynomial (normal form without the top bit, or reflected form if REFL) |
| `CRCINIT` | 0x04 | Initial value |
| `CRCXOR` | 0x05 | XOR applied when the CRC is loaded into SR (`CRCL`) |
| `CRCRES` | 0x06 | Residue for the `CRCOK` condition (compared to raw state) |
| `CRCCFG` | 0x07 | `[4:0]` WIDTH-1 (width 1..32), `[6]` REFL (right-shifting LFSR). Bit 5 is reserved. |
| `MATCH` | 0x08 | Match value |
| `MMASK` | 0x09 | Match mask (1 = compare this bit) |
| `R0`, `R1` | 0x0A, 0x0B | 16-bit counter reload values |
| `LUT0`, `LUT1` | 0x0C, 0x0D | `[15:0]` truth table, `[20:16]` sel0, `[25:21]` sel1, `[30:26]` sel2. sel3 is in `LUTX`. |
| `LUTX` | 0x0E | `[4:0]` LUT0 sel3, `[9:5]` LUT1 sel3 |
| `PCCFG` | 0x0F | `[7:0]` ENTRY, `[15:8]` WRAP_BOTTOM, `[23:16]` WRAP_TOP, `[24]` WRAP_EN, `[25]` INIT_S0, `[26]` INIT_S1, `[27]` INIT_DOUT. The INIT bits load S0/S1/DOUT when PCCFG is written while the engine is stopped and again at RUN, so pins can be enabled without glitching a bus. Assembler: `.init s0=1 s1=1 dout=1`. |
| `FIFOCFG` | 0x10 | `[1]` RX_DST (0 host, 1 link: `push` and autopush go to the next engine's TXF). Bit 0 is reserved. While engine *e* links into engine *e*+1's TXF, host writes to that TXF are ignored (one writer per FIFO). |
| `VPSEL` | 0x11 | 8 x 4-bit physical input select. VP*k* = `[4k+3:4k]`, where 0..7 = `ui_in[0..7]` and 8..15 = `uio[0..7]`. |
| `FIFO` | 0x3F | Data port. A write pushes TXF (ignored if TXF is full, or linked as above). A read pops RXF (a read of an empty RXF returns 0). |

Implemented widths: every register keeps only the bits listed above, and unimplemented bits read as 0 (`DIV` 24, `SHIFT` 15, `CODER` 11, `CRCCFG` bits 0–4 and 6, `R0`/`R1` 16, `LUT0`/`LUT1` 31, `LUTX` 10, `PCCFG` 28, `FIFOCFG` bit 1; the other registers are 32 bits). Offsets 0x12–0x3E read as 0 and ignore writes. The model's table is `pe_cfg_mask[]`.

LUT truth-table index = `{in3,in2,in1,in0}`. A LUT input selector uses the condition numbering in section 4. Selecting `LUT0` or `LUT1` as a LUT input reads 0.

FIFOs: TXF (into the engine) and RXF (out of the engine) are each **4 entries x 32 bits**. Only the low W bits are meaningful.

## 3. Instruction format

```
 31   29 28    24 23        16 15   11 10   8 7    5 4    2 1   0
+-------+--------+------------+-------+------+------+------+-----+
| FLOW  |  COND  |    IMM     |  PIN  |SHIFT | CTR  | AUX  | DLY |
+-------+--------+------------+-------+------+------+------+-----+
   3        5          8          5      3      3      3      2
```

`IMM` is shared by the jump target, `LDI` and `LDC`. The assembler rejects an instruction that needs two different IMM values.

### FLOW

| Code | Mnemonic | Next PC |
|---|---|---|
| 0 | (none) | sequential: `PC+1`, or `WRAP_BOTTOM` if `WRAP_EN && PC==WRAP_TOP` |
| 1 | `jmp T` | `T` |
| 2 | `jmp COND T` | `T` if cond, else sequential |
| 3 | `jmp !COND T` | `T` if !cond, else sequential |
| 4 | `wait COND` | stall until COND holds, then sequential |
| 5 | `wait !COND` | stall until COND is false, then sequential |
| 6 | `call T` (COND=0) / `ret` (COND≠0) | push sequential PC then `T` / pop |
| 7 | reserved | executes as sequential (candidate: hardware loop, see WIP.md) |

FLOW=1 with COND≠0 is **`disp T`**: `PC ← T | {LUT1, LUT0}`, a 4-way dispatch (T must be 4-aligned; the assembler's `.align 4` helps). Unconditional `jmp` and `call` never need a condition, so v0.2 reuses their COND field instead of spending FLOW codes, which freed a code for `wait !COND`. In v0.1 the inverted wait borrowed IMM[0] and could not share an instruction with `ldi` or `ldc`.

### PIN (5 bits: `[4] SE`, `[3] S1`, `[2] S0`, `[1:0] DCTL`)

- `SE=1` sets the side pins `S1`, `S0` to the given values. `SE=0` leaves them unchanged.
- `DCTL`: 0 = hold, 1 = `drive` (DOE←1), 2 = `release` (DOE←0), 3 = reserved.
- The PIN field takes effect **every time the instruction issues**, including stalled `WAIT` ticks.

Assembler syntax: `side S1S0` with a 2-bit binary value (for example `side 01`), and `drive` / `release`.

### SHIFT

| Code | Mnemonic | Effect |
|---|---|---|
| 0 | | none |
| 1 | `out` | Shift SR by 1 in the configured direction. The bit shifted out goes through the line coder into DOUT. It updates CRC if enabled. |
| 2 | `in` | Shift VP0 (through the decoder) into SR (at bit 0 for MSB-first, bit 31 for LSB-first). Updates CRC if enabled. With SPLIT=1 the bit is written into that same position **without shifting**, so it lands in the slot the previous `out` vacated. That gives PIO-style separate OSR/ISR timing (drive on one edge, sample on the other) with one shift register, as I2C, SPI target and JTAG need. |
| 3 | `xfer` | `out` and `in` in the same shift (full duplex). The CRC is updated with the **output** bit. |
| 4 | `pull` | `SR ← justify(TXF.pop)`. Stalls while TXF is empty. |
| 5 | `push` | `RXF.push(extract(SR))`. Stalls while RXF is full. Resets the autopush bit count. |
| 6 | `ldi` | `SR ← justify(IMM)` with width 8 and no prefix |
| 7 | `crcl` | `SR ← justify(CRC ^ CRCXOR)` with width = CRC width and no prefix |

**justify(d)** for width W, prefix length P and prefix value PV:

- MSB-first: `SR[31 : 32-P] = PV` (in send order), `SR[31-P : 32-P-W] = d`, and the remaining bits are FILL.
- LSB-first: `SR[P-1:0] = PV`, `SR[P+W-1 : P] = d`, and the remaining bits are FILL.

**extract** (used by `push`): MSB-first takes `SR[W-1:0]`. LSB-first takes `SR[31:32-W]` (shifted down).

### CTR

| Code | Mnemonic | | Code | Mnemonic |
|---|---|---|---|---|
| 0 | | | 4 | `rld c0` (C0←R0) |
| 1 | `dec c0` | | 5 | `rld c1` (C1←R1) |
| 2 | `dec c1` | | 6 | `ldc c0 IMM` |
| 3 | `dec c0 c1` | | 7 | `ldc c1 IMM` |

### AUX

| Code | Mnemonic | Effect |
|---|---|---|
| 0 | | none |
| 1 | `crcinit` | `CRC ← CRCINIT`, `CRC_EN←1` |
| 2 | `crcoff` | `CRC_EN←0` (the CRC freezes, for example while sending the CRC itself) |
| 3 | `csync` | Start of frame: NRZI level ← IDLE, stuff run ← 0, Manchester half ← 1, CERR ← 0, autopush bit count ← 0 |
| 4 | `fset` | `FLAG←1` |
| 5 | `fclr` | `FLAG←0` |
| 6 | `irq` | Set this engine's sticky IRQ status bit (and the host IRQ pin if routed) |
| 7 | `movm` | `MATCH ← SR` (runtime match value, for example a received address) |

### DLY

0–3 extra ticks after the instruction completes. DOUT, DOE and the side pins hold during delay ticks, except for the Manchester second half (section 5).

## 4. Conditions (COND field, also LUT inputs)

| # | Name | # | Name |
|---|---|---|---|
| 0 | `1` (always) | 8 | `crcok` (CRC == CRCRES) |
| 1 | `lut0` | 9 | `cerr` (coder error, sticky) |
| 2 | `lut1` | 10 | `flag` (own) |
| 3 | `c0z` | 11 | `fprev` (flag of engine n-1) |
| 4 | `c1z` | 12 | `fnext` (flag of engine n+1) |
| 5 | `match` (`(SR ^ MATCH) & MMASK == 0`) | 13 | `go` (host-set GO bit) |
| 6 | `txe` (TXF empty) | 14 | `srmsb` (SR[31]) |
| 7 | `rxf` (RXF full) | 15 | `srlsb` (SR[0]) |
| 16–23 | `p0`..`p7`: input VP*k* level | 24–31 | `e0`..`e7`: VP*k* changed since the previous tick |

All conditions are evaluated on **state at the start of the tick**. For example, `dec c0, jmp !c0z loop` tests C0 before decrementing, so a loop with `C0 = n` runs n+1 times.

## 5. Execution semantics (one tick)

1. If `DLY > 0`: decrement `DLY`, apply the Manchester half (below), and do nothing else.
2. Apply the PIN field.
3. Evaluate `c = COND` (inverted for `wait !`).
4. **Stall** if (a `wait` is unsatisfied), or (`pull` and TXF empty), or (`push` and RXF full), or (an `out`/`xfer` needs an autopull and TXF is empty). PC is unchanged and no other field takes effect.
5. **Autopull:** if AUTOPULL is set and SR has no bits left (`OREM == 0`), an `out`/`xfer` first loads `SR ← justify(TXF.pop)` and then shifts in the same tick, so streaming has no gaps. `OREM` is set to W+PLEN by `pull` and autopull, 8 by `ldi`, the CRC width by `crcl`, and 0 when RUN starts.
6. **Replay** if the coder must insert (TX) or drop (RX) a stuff bit on this `out`/`in`/`xfer`. The coder emits or drops that bit. SR, counters, CRC, AUX and FLOW have no effect, and PC is unchanged, so the same instruction runs again. **DLY still applies**, so the stuff bit lasts as long as a data bit in a one-instruction-per-bit loop.
7. **Autopush:** if AUTOPUSH is set, after every accepted `in`/`xfer` bit the input count increments. When it reaches W, `extract(SR)` is pushed without stalling. If RXF is full the word is dropped and the sticky `OVF` status bit is set.
8. Otherwise apply SHIFT, CTR and AUX, compute the next PC, and set `DLY ← DLY field`.
9. Update `VPPREV ← VP`.

All conditions, stall checks and cross-engine inputs (neighbour FLAGs, the next engine's TXF level for linked pushes, the TXF level for `TXE`) use start-of-clock state, so the three engines and the host link act as one synchronous clock edge and their order does not matter.

**Line coder, TX** (on each non-replayed output bit *b*):

- NRZ: `DOUT = b ^ INV`.
- NRZI: if `b == NRZI_T` the level toggles. `DOUT = level ^ INV`.
- MAN: `DOUT = b ^ INV`, `half ← 0`. On each later tick in MAN mode with no output bit, if `half == 0` then `DOUT ← !DOUT`, `half ← 1`. So `out [1]` with tick = half-bit sends one Manchester bit.
- Stuffing (checked before emitting *b*). STUFF=1: if the run of consecutive 1s equals N, emit 0 and replay. STUFF=2: if the run of identical bits equals N, emit the complement of the last bit and replay.

**Line coder, RX** (on each `in` sample *s* of VP0):

- NRZ: `b = s`. NRZI: `b = (s != level) ? NRZI_T : !NRZI_T`, then `level ← s`. MAN: `b = s` (Manchester RX is done in microcode, see `programs/man5_rx.hasm`; a hardware sampler is on the WIP list).
- Destuffing mirrors TX. A bit at run == N is dropped, and the instruction replays. If that bit does not break the run, CERR is set.

**CRC** (when `CRC_EN`, for each non-replayed data bit): normal form uses `fb = b ^ CRC[W-1]`, `CRC = (CRC<<1) & mask`, and `CRC ^= POLY` if fb. Reflected form uses `fb = b ^ CRC[0]`, `CRC >>= 1`, and `CRC ^= POLY` if fb.

## 6. Pin crossbar

There are 15 output pin config registers. Global addresses 0x10–0x16 are `uo_out[0..6]` and 0x17–0x1E are `uio[0..7]`.

| Bits | Field |
|---|---|
| `[1:0]` | engine (0–2). 3 selects no engine: the pin behaves as unused (EN=0), though the register keeps the written value |
| `[3:2]` | role: 0 DOUT, 1 S0, 2 S1, 3 FLAG |
| `[4]` | INV (invert value) |
| `[5]` | GATE: value ← value & S1 of the same engine (for example USB SE0: D+ = DOUT&S1, D- = !DOUT&S1) |
| `[6]` | OD (uio only): drive low when value=0, hi-Z when value=1 |
| `[7]` | IDLE: value when the role is DOUT and DOE=0 (push-pull pins) |
| `[8]` | EN: 0 means the pin is unused (outputs 0 on `uo_out`, hi-Z on `uio`) |

Output enable for `uio` pins: OD mode gives `OE = !value`, or 0 if role DOUT and DOE=0. Otherwise role DOUT gives `OE = DOE`, and the other roles give `OE = 1`.

All inputs pass through a 2-FF synchroniser before reaching any engine or the host link. **Timing:** a pad value sampled at clock edge *k* is first used by engine logic at edge *k*+2, so state changes at *k*+2. An output changed at edge *k* is sampled back at edge *k*+1. A `uio` pin reads back its own pad value, so open-drain lines see themselves.

## 7. Host link (SPI target, mode 0, MSB-first)

Pins: `ui_in[7]` SCK, `ui_in[6]` CSn, `ui_in[5]` MOSI, `uo_out[7]` MISO. The SCK frequency must be at most clk/8.

Transaction: `CSn↓`, `cmd[7:0]`, `addr[15:0]`, then 32-bit words MSB-first, then `CSn↑`. The address auto-increments after each word, except for FIFO ports.

- `cmd 0x02` writes. Each word takes effect when its 32nd bit is received, and an incomplete word is discarded when CSn rises.
- `cmd 0x03` reads, with 8 dummy clocks after the address. Reads have no side effects except on FIFO ports. A word is *peeked* when its first bit goes onto MISO (on the SCK falling edge), and a FIFO pop is *committed* only when the host samples that first bit. Ending a read early (raising CSn) therefore never loses FIFO data.

| Address | Contents |
|---|---|
| 0x0000 | ID (RO) = `0x48524D05` |
| 0x0001 | CTRL: `[2:0]` RUN, `[6:4]` GO (one bit per engine; bits 3 and 7 read 0). Writing RUN 0→1 loads PC←ENTRY and resets DLY and the coder. |
| 0x0002 | STATUS (RO): `[3:0]` IRQ sticky, `[7:4]` TXF empty, `[11:8]` RXF non-empty, `[15:12]` TXF full, `[19:16]` OVF (autopush overflow, sticky). Bit *e* of each nibble is engine *e*; bit 3 of each nibble reads 0. |
| 0x0003 | IRQ clear: write 1s. `[3:0]` IRQ, `[19:16]` OVF |
| 0x0004 | IRQPIN (R/W): `[0]` enable, `[4:1]` physical output pin index (0–14) that carries OR(IRQ). On a `uio` pin it forces OE=1. Index 15 selects no pin. |
| 0x0010–0x001E | Pin output config |
| 0x0100 * (e+1) + r | Engine *e* config register *r* (section 2), e = 0–2 (0x0100–0x03FF) |
| 0x1000 + 0x100*e + pc | Engine *e* microcode word, e = 0–2 (0x1000–0x12FF) |

Microcode is **write-only**, and written only while that engine is stopped (writes while running are ignored), because its single-port SRAM is busy fetching. Microcode reads return 0. The SRAM powers up with random contents, so the host must load every word a program can reach. Unused addresses (including the former engine 3 ranges 0x0400–0x04FF and 0x1300–0x13FF) ignore writes and read as 0.

**Bit-level rules.** The link samples SCK/CSn/MOSI after the 2-FF synchroniser and acts on one clock edge with start-of-clock state, like the engines: a write lands on the same edge as the engines' tick, and a FIFO port write is checked against the TXF level at the start of that clock. The frame bit counter is bounded (after 95 bits it wraps back to 64), so bursts of any length work.

## 8. Microarchitecture notes (for RTL)

- **Fetch (v0.5).** The SRAM read is synchronous and the word is latched into an instruction register one clock later; the engine executes from that register. The next-PC mux drives the SRAM address in the tick clock, the following clock (the fetch clock, `FHOLD`) reads the word into the register, and the next tick can execute it, hence the 2-clock minimum period. **Critical paths:** (1) instruction register → decode, COND mux, LUT, next-PC mux → SRAM address setup; (2) instruction register → execute → state registers; (3) SRAM clk→Q → instruction register. v0.4 executed straight from the SRAM output (1 instruction per clock): post-route the SRAM's 5.6 ns slow-corner access time plus execute missed 60 MHz by 3.2 ns at 1.08 V / 125 °C, see [`timing.md`](timing.md).
- When the engine is stalled or there is no tick, the SRAM re-reads the current PC.
- **Measured (Yosys, IHP SG13CMOS5L typical lib, v0.4 RTL):** about 920 flip-flops and 6K cells per engine (about 106k µm² including its two FIFOs); the whole chip is about 20.8K cells and 345k µm² of standard cells plus 3 × 49.5k µm² SRAM macros, so about 495k µm² before routing. With 4 engines (v0.3.1, 450k µm² of cells) the first Tiny Tapeout hardening runs did not route: the CMOS5L tile has only Metal2–Metal4 for signals, and Metal3 demand reached 99–132% of capacity. `make synth` reproduces it; area reductions are tracked in `WIP.md`.

## 9. Example programs

### UART TX, 8N1 (tick = baud)

Config: LSB-first, W=8, FILL=1, PLEN=1, PVAL=0 (start bit), NRZ. Out pin: DOUT, IDLE=1.

```
.wrap_target
idle: pull, ldc c0 8, release              ; stalls while TXF empty; line idles high (=stop bit)
bit:  out, drive, dec c0, jmp !c0z bit     ; start bit + 8 data bits
.wrap
```

### UART RX, 8N1 (tick = 4 x baud)

Config: LSB-first, W=8, NRZ. VP0 = RX pin.

```
start: wait !p0                    ; start-bit edge (tick t0)
       ldc c0 7 [1]                ; t0+1..t0+2
       jmp p0 start                ; t0+3: glitch check
       nop [1]                     ; t0+4..t0+5
bit:   in, dec c0, jmp !c0z bit [3] ; samples at t0+6, +10, ... (bit centres)
       jmp !p0 start               ; stop bit low -> framing error, drop
       push, jmp start
```

### SPI controller, mode 0 (tick = SCK/2)

Config: MSB-first, W=8. S0 = SCK, S1 = CSn, DOUT = MOSI, VP0 = MISO.

```
.wrap_target
idle: pull, ldc c0 7, side 10               ; stalls while TXF empty; CS high, SCK low
      out, drive, side 00                   ; CS low, first bit on MOSI
bit:  side 01                               ; SCK rising
      xfer, side 00, dec c0, jmp !c0z bit   ; SCK falling: sample MISO, next bit
      push, side 10
.wrap
```

## 10. Changes in v0.5 (2-clock fetch, no instruction encoding changes)

| Change | Why |
|---|---|
| Minimum tick period 2 clocks (DIV below 2.0 is treated as 2.0); the first tick after RUN is on the second clock | The microcode SRAM output is registered before it executes. Post-route, 332 of the 342 slow-corner setup violations of v0.4 started at the SRAM output (5.6 ns access at 1.08 V / 125 °C). |
| No tick on the clock right after a tick (`FHOLD`, compared in lockstep) | Keeps the instruction register valid if DIV is rewritten while an engine runs. With a constant DIV it never delays a tick. |
| Manchester RX example now 5 Mbit/s (`programs/man5_rx.hasm`, 6 ticks per bit at tick = 2 clocks); TX still reaches 10 Mbit/s (tick = half-bit = 3 clocks) | 10 Mbit/s RX needed a tick every clock. |
| ID = `0x48524D05` | Host software can tell v0.5 apart. |

Peak engine rate halves (30 M instructions/s at 60 MHz): SPI controller SCK up to 15 MHz (tick = SCK/2), UART RX at 4x oversampling up to 7.5 Mbaud. Every other example program already ran at a tick of several clocks and is unchanged.

## 10a. Changes in v0.4 (3 engines, no instruction encoding changes)

| Change | Why |
|---|---|
| 3 engines instead of 4; the link/flag ring is E0 → E1 → E2 → E0 | Routability: with 4 engines the first two LibreLane runs on the 8x4 CMOS5L tile overflowed global routing (Metal3 at 132%, then 99% with less derating) and failed detailed routing. 3 engines cut the standard-cell area by 23% and free one SRAM macro. |
| CTRL/STATUS/IRQCLR keep their nibble layout; engine 3's bits read 0 and ignore writes | Host software and field positions stay the same. |
| Engine 3 address ranges (0x0400–0x04FF, 0x1300–0x13FF) are unmapped | No engine there. |
| Pin config ENG = 3 selects no engine (pin unused) | The 2-bit field is kept. |
| ID = `0x48524D04` | Host software can tell the 3-engine chip apart. |

Protocol coverage is unchanged (every program runs on any engine), but at most three run at once: for example a full-duplex UART (2 engines) plus one SPI or I2C engine.

## 10b. Changes in v0.3.1 (RTL bring-up, no encoding changes)

| Change | Why |
|---|---|
| Microcode is write-only (reads return 0) | The single-port SRAM fetches every clock; a read port would need a second port or a stall. |
| Host writes to a TXF are ignored while the previous engine links into it | One writer per FIFO; a shared write port would need arbitration. |
| Register widths fixed (`pe_cfg_mask[]`), `CRCCFG` width field is 5 bits, IRQPIN is readable | Unimplemented bits cost flip-flops; the RTL keeps only what the spec uses. |
| Host link and engines act on one clock edge with start-of-clock state (model split into `hostlink_pre`/`hostlink_post`) | Matches single-edge RTL; checked in lockstep. |
| Host link bit counter bounded (wraps 96 → 64) | The model's 32-bit counter would wrap after 2³² bits and re-decode the command; the RTL needs 7 bits instead of 32. |

## 10c. Changes in v0.3

| Change | Why | Evidence |
|---|---|---|
| `SHIFT.SPLIT` split-duplex `in` | I2C (drive SDA while SCL is low, sample while it is high) and SPI target mode both need output and input on different edges. With one SR, `out`+`in` shifted twice per bit. | `programs/i2c_ctrl.hasm`, `i2c_target.hasm`, `spi_target_mode0.hasm`, tested in `test_i2c.c` and `test_system.c` |
| `PCCFG` INIT_S0/S1/DOUT | At reset S0=0, so enabling an open-drain SCL pin pulled the bus low until the first instruction ran, which the bus monitor flagged as a protocol violation. | `test_i2c.c` monitor, `test_units.c` |
| Host link defined at bit level | Read peek/commit, aborted frames, synchroniser timing | `test_chip.c` host link tests |
| Synchroniser timing pinned to RTL behaviour (pad at *k* → state at *k*+2) | The model previously used the new value one clock early | `test_chip.c` sync test |

## 11. v0.1 open questions: how they were resolved

Each option was tried on the golden model (`test/model/test_v02.c`). Anything not needed for core functionality is tracked in [`WIP.md`](../WIP.md).

| # | Question | Options tried | Result |
|---|---|---|---|
| 1 | `wait !cond` borrowed IMM[0] | (a) keep IMM[0]; (b) spend a COND code; (c) re-use the unused COND field of `jmp`/`call` for `disp`/`ret` | **(c) adopted.** It frees FLOW=5 for `wait !`, so no IMM conflict, and FLOW=7 is spare. Tested: `waitn`, 4-way `disp`, 2-level `call`/`ret`. |
| 2 | `xfer` + stuffing / CAN arbitration | (a) readback-compare flag on `xfer`; (b) replay semantics as-is | (a) **rejected**. `xfer` samples *before* the new bit reaches the bus, so it can't see arbitration loss. The fix is part of a bigger stuffing-semantics question for multi-instruction bit periods, which moved to WIP (it isn't needed for UART/SPI/I2C). |
| 3 | Manchester RX in microcode vs hardware | Microcode receiver at 10 Mbit/s, 60 MHz (6 clk/bit), with random edge jitter | Microcode **works with 0–1 clk jitter (50/50 frames)** but **fails at 2 clk (0/50)**, so it has no margin. It also showed that line-rate streaming needs **autopull/autopush (added)**. A hardware edge-locked sampler or a faster clock is on the WIP list for 10BASE-T. |
| 4 | `FIFOCFG.TX_SRC` unused | remove / implement | **Removed** (bit reserved). |
| 5 | Call stack depth | keep 2 / grow | **Kept at 2.** Every program so far needs at most 2 levels. Re-evaluate after the I2C target (WIP). |
| 6 | Full-duplex UART in one engine | two engines / second shift register / time-multiplexing | **Two engines for now** (it works today). A second SR costs about 40 flip-flops per engine; decide after area numbers (WIP). |

Extra fix found while testing: a replayed (stuffed) instruction now honours its delay field, so stuff bits have the right length. Proven by a USB-LS-style NRZI + bit-stuffing + CRC16 loopback that an independent pin-level decoder checks.
