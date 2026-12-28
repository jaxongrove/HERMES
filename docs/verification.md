# HERMES verification plan and status

The C golden model (`model/hermes_model.c`) is the executable form of [`hermes_isa.md`](hermes_isa.md). Every protocol is proven on the model first. The RTL (`src/`) then runs in lockstep against the model, cycle by cycle.

`make test` builds and runs every testbench below (model, then RTL). It exits non-zero on any failure. `make test-model` and `make test-rtl` run the halves; `make synth` and `make gl-test` run synthesis and the gate-level test.

## Model testbench map

| Level | File | What it checks | How |
|---|---|---|---|
| Unit | `test/model/test_units.c` | TX/RX FIFOs (depth, order, full/empty); shift unit (justify with prefix and fill, MSB/LSB order, `in`, `xfer`, split `in`, `ldi`, `push` extract); counters (load, reload, decrement, wrap); **CRC** against the published check values of 7 standard CRCs (CRC-5/USB, CRC-8/SMBUS, CRC-8/MAXIM, CRC-15/CAN, CRC-16/USB, CRC-16/CCITT, CRC-32) and against an independent reference CRC, including `crcl` and residue; **line coder** (NRZI both polarities, USB- and CAN-style stuffing against a reference stuffer, replay length with delay, Manchester, INV, RX destuff, stuff error); every **condition** source; **LUTs** (200 random truth tables); edge conditions; flow (call-stack ring, wrap, PC wrap, reserved code, jc/jnc); pin field and delay timing, pins applied while stalled; fractional **divider** accuracy; autopull/autopush and OVF; AUX ops; run control (ENTRY, microcode write protection, INIT pins) | Hand-encoded micro-programs, direct state inspection |
| Unit | `tools/asm/test_hasm.py` | Encoding of every operation and slot, shared-immediate rules, error cases, labels, `.define`, `.cfg`, `.init`, `.align`, `.wrap`, and that every example program assembles | Python `unittest` |
| Chip | `test/model/test_chip.c` | **Pin crossbar**: all 512 config words × 32 engine pin states on both a `uo` and a `uio` pin, compared with a truth table written separately from the spec; IRQ pin; **synchroniser latency** (pad at *k* → state at *k*+2); all 16 VP sources, open-drain readback; **host link** at bit level (ID, burst auto-increment, FIFO port, early-terminated FIFO read loses nothing, aborted write frame, CTRL); **engine link FIFOs** (4-engine chain, backpressure, ring wrap); neighbour-flag timing is symmetric | Bit-banged SPI host (RP2350 stand-in) |
| Protocol | `test/model/test_uart_spi.c` | UART TX→RX loopback (64 bytes, bit timing on a 16-clock grid by an independent decoder); SPI controller mode 0 vs a C target | Independent pin-level decoders |
| Protocol | `test/model/test_linecode.c` | Flow ops (`wait !`, `disp`, `call`/`ret`); 5 Mbit/s Manchester at 60 MHz (v0.5 2-clock tick) with edge jitter (requirement plus margin probes); USB-LS line layer (NRZI + stuffing + CRC16) checked bit-for-bit by an independent decoder, plus EOP timing | Independent decoders |
| Protocol | `test/model/test_i2c.c` | **I2C controller** vs an independent EEPROM model at 100 kHz, 400 kHz, and with clock stretching (write + random read with repeated START); **I2C target** vs an independent bit-banged controller (address filter, writes, reads, stretching while TX is empty); **controller ↔ target on the same chip**. A bus monitor decodes every transfer and flags START/STOP inside a byte. | Wired-AND open-drain bus with pull-ups |
| System | `test/model/test_system.c` | **SPI target** vs a C controller (multi-byte frames, abort mid-byte, empty TX → 0xFF, MISO release); **boot over the host link only** (load images, configure pins, stream data, read results through SPI); **UART→SPI protocol bridge** through a link FIFO with no host in the data path; **all 3 engines at once** (UART TX looped into UART RX + SPI target) | Device models attached per clock |
| Constrained random | `test/model/test_random.c` | Seeded scenarios with every parameter drawn inside legal ranges: **UART** (random TX/RX engines, baud divisor, output pin on `uo` or `uio`, loopback path, data, host polling gaps), **SPI controller** (random engine, SCK half period, all four pins, data; reference target checks MOSI bytes, SCK period and MISO replies), **link chain** E0→E1→E2 (random fractional tick rates and host timing, order checked), **host link** (random register/pin traffic over SPI, single and burst, plus writes to the absent engine 3, read back against a shadow map). `make test` runs 12 scenarios each; `build/test_random N SEED` runs more (1000 each pass) | Independent reference decoders; re-runs in lockstep on the RTL |

## Testbench quality: mutation testing

`python3 tools/mutation_test.py` injects 22 known bugs into the model (FIFO ordering, justify, CRC, NRZI, stuffing, Manchester, LUT selects, edges, `wait !`, replay delay, OVF, split, open-drain, gate, host-link pop/auto-increment, cross-engine snapshot, call stack, divider, INIT pins, synchroniser latency, match mask) and checks that at least one testbench fails for each. **Current score: 22/22 caught.**

## RTL verification

| Level | File | What it checks | How |
|---|---|---|---|
| Lint | `make rtl-lint` | `verilator -Wall` on the whole Tiny Tapeout top: no warnings | Verilator 5.020 |
| Lockstep | `test/rtl/lockstep.cpp` | **Every model testbench above re-runs against the RTL** (`build/rtl/ls_*`). Each `pe_reset`/`pe_write`/`pe_read`/`pe_clock` drives both the model and the Verilated `hermes_core`. After every clock and bus op it compares the pins (`uo_out`, `uio_out`, `uio_oe`), every bus read value, and the full architectural state: all 18 config registers per engine, PC, call stack, SR, counters, pins, FLAG, CRC, coder state, DLY, OREM, input count, OVF, IRQ, divider accumulator, both FIFOs (level and contents), the instruction register (`uc[pc]`), synchronisers, host-link state and global registers. Tests that poke model state directly (unit tests, the 512×32 crossbar sweep) have the poke mirrored into the RTL registers; a poke the harness cannot mirror aborts the run. | Verilator, `--public-flat-rw` |
| Fuzz | `test/rtl/fuzz.c` | Random chip setups (random microcode biased to live code, random config, crossbar, IRQ pin, DIV with fractions) with random pin stimulus and random bus traffic during execution: FIFO writes and reads, config/CTRL/IRQCLR/PINCFG writes while running, microcode writes; ui_in[7:5] carry random host-link traffic so random SPI frames hit the bus through the real host link. `make test` runs 400 seeds × 5000 clocks (2M clocks); a 2000 × 5000 run (10M clocks, 13.7M engine ticks, 130k stuff-bit replays) also shows 0 mismatches. | Lockstep harness |
| Pin level | `test/rtl/tb_tt.v` | `tt_um_hermes` driven only through its pins, with no model: an SPI host boots the chip from `build/*.img`, reads ID, writes/reads PINCFG and CTRL, streams bytes into E0's TX FIFO (burst write), decodes UART TX on `uo_out[0]` with its own decoder, reads the looped-back bytes from E1's RX FIFO (burst read), and checks the IRQ pin and IRQCLR. Also passes with the real IHP SRAM behavioural model (`-DIHP_SRAM`). | Icarus Verilog 12 |
| cocotb (TT) | `test/test.py` | The Tiny Tapeout test, run by TT's GitHub Actions on the RTL and on the hardened gate-level netlist: SPI boot, ID, PINCFG, UART loopback with its own decoder, IRQ pin, **random register read/write** (all config registers of all engines, single and burst, absent engine 3), **constrained-random UART** (random engine pair, divisor, output pin, data). SRAMs start with random contents | cocotb 2.1 + Icarus |
| Gate level | `make gl-test` | The same `tb_tt.v` on the Yosys netlist mapped to IHP SG13CMOS5L cells, simulated with the PDK's cell and SRAM models, with the SRAMs powered up to random contents | Yosys 0.33 + Icarus |

## Formal

`make formal` (part of `make test`) proves properties with Yosys' built-in SAT solver by k-induction, for every input sequence after reset (no simulation, no external tools). The properties sit in the RTL under `ifdef FORMAL`:

| Block | Properties proved |
|---|---|
| `hermes_fifo` | Count never above 4 and always exact; head is the oldest word (0 when empty); every valid entry holds the right word in order, checked against a reference queue (no loss, duplication or reordering) |
| `hermes_hostlink` | Frame bit counter stays ≤ 95; never a write and a pop together; bus strobes only inside a frame (CSn low); a write only for command 0x02; a pop only for command 0x03 on a FIFO port |

Each property was checked for sensitivity: removing the FIFO's full check, or the zero head when empty, makes the proof fail.

## Bugs found by the new random tests

| Date | Found by | Bug | Fix |
|---|---|---|---|
| 2026-12-21 | `test_random.c` host-link scenario in lockstep | After the 3-engine change the RTL host link still treated 0x043F (engine 3's former FIFO port) as a FIFO, so a burst there did not auto-increment the address; the model did. No effect on real registers, but a spec mismatch | `hermes_hostlink.v` FIFO range 1–3; new RTL mutant `hl_fifo_range` |

### RTL testbench quality: mutation testing

`python3 tools/rtl_mutation_test.py` injects 41 known bugs into the Verilog (FIFO order, empty-read value and free-slot write, justify prefix and MSB overflow, CRC, NRZI, CAN stuffing, Manchester, LUT select, edges, `wait !`, replay delay, OVF, split, autopull bit count, call stack, divider, INIT pins, match mask, MOVM, wrap, open-drain, gate, IRQ pin, the absent-engine pin guard, the host-link FIFO address range, the v0.5 fetch hold and minimum tick period, the registered read decode (stale address, wrong select), link write block, neighbour flags, STATUS, synchroniser latency, host-link auto-increment, pop timing and counter wrap, and the timing-driven push-data path: split, NRZI readback, autopull) and checks that the RTL suite catches each. **Current score: 41/41 caught.** Seven (justify prefix, MOVM, link write block, empty FIFO read, and the three push-data mutants) are caught only by the fuzzer and one (host-link counter wrap) only by the chip test, and the host-link FIFO range mutant only by the constrained-random test, which is why both layers run. Removing the FIFO's own full check was tried too and survives, as expected: it is an equivalent mutant, because every writer (host, link, autopush) checks the level first.

## Next

- Hardening in the Tiny Tapeout IHP flow: route the 3-engine design, post-layout timing, LVS and precheck, then the gate-level cocotb run on the hardened netlist. Pre-layout timing: [`timing.md`](timing.md)
- The 3-engine change (ISA v0.4) is covered by the same suites: absent engine 3 is checked in `test_chip.c` (CTRL bits, config space, pin ENG=3) and the fuzzer also writes to it
