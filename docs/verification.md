# HERMES verification plan and status

The C golden model (`model/hermes_model.c`) is the executable form of [`hermes_isa.md`](hermes_isa.md). Every protocol is proven on the model first. The RTL will later run in lockstep against it (Verilator) and under cocotb.

`make test` builds and runs every testbench below. It exits non-zero on any failure.

## Testbench map

| Level | File | What it checks | How |
|---|---|---|---|
| Unit | `test/model/test_units.c` | TX/RX FIFOs (depth, order, full/empty); shift unit (justify with prefix and fill, MSB/LSB order, `in`, `xfer`, split `in`, `ldi`, `push` extract); counters (load, reload, decrement, wrap); **CRC** against the published check values of 7 standard CRCs (CRC-5/USB, CRC-8/SMBUS, CRC-8/MAXIM, CRC-15/CAN, CRC-16/USB, CRC-16/CCITT, CRC-32) and against an independent reference CRC, including `crcl` and residue; **line coder** (NRZI both polarities, USB- and CAN-style stuffing against a reference stuffer, replay length with delay, Manchester, INV, RX destuff, stuff error); every **condition** source; **LUTs** (200 random truth tables); edge conditions; flow (call-stack ring, wrap, PC wrap, reserved code, jc/jnc); pin field and delay timing, pins applied while stalled; fractional **divider** accuracy; autopull/autopush and OVF; AUX ops; run control (ENTRY, microcode write protection, INIT pins) | Hand-encoded micro-programs, direct state inspection |
| Unit | `tools/asm/test_hasm.py` | Encoding of every operation and slot, shared-immediate rules, error cases, labels, `.define`, `.cfg`, `.init`, `.align`, `.wrap`, and that every example program assembles | Python `unittest` |
| Chip | `test/model/test_chip.c` | **Pin crossbar**: all 512 config words × 32 engine pin states on both a `uo` and a `uio` pin, compared with a truth table written separately from the spec; IRQ pin; **synchroniser latency** (pad at *k* → state at *k*+2); all 16 VP sources, open-drain readback; **host link** at bit level (ID, burst auto-increment, FIFO port, early-terminated FIFO read loses nothing, aborted write frame, CTRL); **engine link FIFOs** (4-engine chain, backpressure, ring wrap); neighbour-flag timing is symmetric | Bit-banged SPI host (RP2350 stand-in) |
| Protocol | `test/model/test_uart_spi.c` | UART TX→RX loopback (64 bytes, bit timing on a 16-clock grid by an independent decoder); SPI controller mode 0 vs a C target | Independent pin-level decoders |
| Protocol | `test/model/test_linecode.c` | Flow ops (`wait !`, `disp`, `call`/`ret`); 10 Mbit/s Manchester at 60 MHz with edge jitter (requirement plus margin probes); USB-LS line layer (NRZI + stuffing + CRC16) checked bit-for-bit by an independent decoder, plus EOP timing | Independent decoders |
| Protocol | `test/model/test_i2c.c` | **I2C controller** vs an independent EEPROM model at 100 kHz, 400 kHz, and with clock stretching (write + random read with repeated START); **I2C target** vs an independent bit-banged controller (address filter, writes, reads, stretching while TX is empty); **controller ↔ target on the same chip**. A bus monitor decodes every transfer and flags START/STOP inside a byte. | Wired-AND open-drain bus with pull-ups |
| System | `test/model/test_system.c` | **SPI target** vs a C controller (multi-byte frames, abort mid-byte, empty TX → 0xFF, MISO release); **boot over the host link only** (load images, configure pins, stream data, read results through SPI); **UART→SPI protocol bridge** through a link FIFO with no host in the data path; **all 4 engines at once** (UART TX + UART RX + SPI controller + SPI target) | Device models attached per clock |

## Testbench quality: mutation testing

`python3 tools/mutation_test.py` injects 22 known bugs into the model (FIFO ordering, justify, CRC, NRZI, stuffing, Manchester, LUT selects, edges, `wait !`, replay delay, OVF, split, open-drain, gate, host-link pop/auto-increment, cross-engine snapshot, call stack, divider, INIT pins, synchroniser latency, match mask) and checks that at least one testbench fails for each. **Current score: 22/22 caught.**

## Next

- Verilator lockstep harness: RTL against `hermes_model.c`, comparing architectural state every cycle
- cocotb tests in the Tiny Tapeout template (pin level, reusing these device models' behaviour)
- Gate-level simulation of the cocotb suite
