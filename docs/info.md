<!---
Tiny Tapeout datasheet page for HERMES. The full specification is docs/hermes_isa.md.
-->

## How it works

HERMES is a reprogrammable protocol emulator. Instead of fixed UART, SPI and I2C blocks it has
three small VLIW protocol engines. Each engine runs one 32-bit micro-instruction per clock from its
own 256-word SRAM (an IHP RM_IHPSG13_1P_256x32 macro). One instruction can drive pins, shift data,
count, test conditions, line-code, update a CRC and branch, all in the same cycle. A protocol is a
short microprogram plus a few config registers, so new protocols can be loaded after tape-out.

Each engine has a 32-bit shift register with autopull/autopush, 2 counters, a match register,
2 LUT4 condition units, a line coder (NRZ/NRZI/Manchester plus bit stuffing), a programmable
CRC/LFSR up to 32 bits, 4-deep TX and RX FIFOs, a fractional clock divider and a 2-deep call
stack. Engines are chained by FIFO links into a ring, so they can bridge protocols. A pin
crossbar routes any engine signal to any output or bidirectional pin, with native open-drain.

Programs in the repository (`programs/`): UART TX/RX, SPI controller and target (mode 0), I2C
controller and target, Manchester (10BASE-T style) TX/RX, USB low-speed TX/RX.

The chip is controlled over an SPI target port (mode 0, MSB first, SCK at most clk/8):

* `CSn` low, command byte (`0x02` write, `0x03` read), 16-bit address, then 32-bit words.
  Reads have 8 dummy clocks after the address.
* `0x0000`: ID, reads `0x48524D04`.
* `0x0001`: CTRL (`[2:0]` RUN, one bit per engine). `0x0002`: STATUS. `0x0003`: IRQ clear. `0x0004`: IRQ pin.
* `0x0010`-`0x001E`: output pin config (`uo_out[0..6]`, `uio[0..7]`).
* `0x0100*(e+1)+r`: engine *e* config register *r*. `0x1000+0x100*e+pc`: engine *e* microcode.

## How to test

1. Assemble a program: `python3 tools/asm/hasm.py programs/uart_tx.hasm -o uart_tx.img`.
2. Over the SPI port, write each `cfg RR VVVVVVVV` line of the image to `0x0100*(e+1)+RR` and
   each `uc PP VVVVVVVV` line to `0x1000+0x100*e+PP`.
3. Route the engine's output to a pin, e.g. write `0x180` to `0x0010` (`uo_out[0]` = E0 data out,
   idle high).
4. Write the engine's RUN bit to CTRL (`0x0001`), then write bytes to its TX FIFO port.
   `uo_out[0]` then sends them as UART frames.

The cocotb test in `test/test.py` does exactly this, with an independent UART decoder.

## External hardware

None required. Any SPI host (the Tiny Tapeout RP2350 works) drives `ui_in[7:5]` / `uo_out[7]`.
A logic analyser or a USB-UART adapter helps to see the protocol pins.
