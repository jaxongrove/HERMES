// tb_tt.v - pin-level test of the Tiny Tapeout top (tt_um_hermes), independent of the C model.
// Runs in Icarus (RTL) and against the Yosys gate-level netlist (make gl-test).
//
// The testbench acts as the RP2350 host: it boots the chip only through the SPI host link
// pins (ui_in[7]=SCK, ui_in[6]=CSn, ui_in[5]=MOSI, uo_out[7]=MISO), loads assembled programs
// from build/*.img, and checks the chip with its own UART decoder:
//   1. ID register read over SPI
//   2. PINCFG write / read back
//   3. load uart_tx into E0 and uart_rx into E1, loop uo_out[0] -> ui_in[0]
//   4. burst-write bytes into E0's TX FIFO, decode the serial line independently,
//      then burst-read the bytes back from E1's RX FIFO
//   5. IRQ pin: a 1-instruction program on E2 raises IRQ, routed to uo_out[1], then cleared
`timescale 1ns / 1ps
`default_nettype none
module tb_tt;
  localparam HALF = 4;          // clocks per SCK half period (SCK = clk / 8)
  localparam BIT = 16;          // UART bit time in clocks (uart_tx.hasm BAUD_DIV)

  reg        clk = 1'b0, rst_n = 1'b0;
  reg        sck = 1'b0, csn = 1'b1, mosi = 1'b0;
  wire [7:0] uo_out, uio_out, uio_oe;
  wire [7:0] ui_in = {sck, csn, mosi, 4'b0000, uo_out[0]};  // UART loopback on ui_in[0]
  wire [7:0] uio_ext = 8'hff;                                   // pull-ups
  wire [7:0] uio_in = (uio_out & uio_oe) | (uio_ext & ~uio_oe);

  tt_um_hermes dut (.ui_in(ui_in), .uo_out(uo_out), .uio_in(uio_in), .uio_out(uio_out),
                    .uio_oe(uio_oe), .ena(1'b1), .clk(clk), .rst_n(rst_n));

  always #8.333 clk = ~clk;  // 60 MHz

`ifdef GL
  // Gate-level run: SRAM macros power up with random contents, like silicon (the RTL model
  // starts at 0). Unloaded words must never matter.
  integer m;
  initial begin
    for (m = 0; m < 256; m = m + 1) begin
      dut.\u_core.eng[0].u_e.u_uc.u_mem .i_SRAM_1P_behavioral_bm_bist.memory[m] = $random;
      dut.\u_core.eng[1].u_e.u_uc.u_mem .i_SRAM_1P_behavioral_bm_bist.memory[m] = $random;
      dut.\u_core.eng[2].u_e.u_uc.u_mem .i_SRAM_1P_behavioral_bm_bist.memory[m] = $random;
      dut.\u_core.eng[3].u_e.u_uc.u_mem .i_SRAM_1P_behavioral_bm_bist.memory[m] = $random;
    end
  end
`endif

  integer errors = 0;
  task check(input ok, input [8*64-1:0] what);
    begin
      if (ok !== 1'b1) begin   // X or Z counts as a failure
        errors = errors + 1;
        $display("FAIL: %0s", what);
      end else $display("ok:   %0s", what);
    end
  endtask

  task clocks(input integer n);
    begin
      repeat (n) @(negedge clk);
    end
  endtask

  // ---------------- SPI host (mode 0, MSB first) ----------------
  reg [31:0] spi_in;
  task spi_bits(input [31:0] v, input integer n);
    integer i;
    begin
      for (i = n - 1; i >= 0; i = i - 1) begin
        mosi = v[i];
        clocks(HALF);
        spi_in = {spi_in[30:0], uo_out[7]};  // sample MISO at the rising edge
        sck = 1'b1;
        clocks(HALF);
        sck = 1'b0;
      end
    end
  endtask
  task cs_low;  begin csn = 1'b0; clocks(HALF); end endtask
  task cs_high; begin clocks(HALF); csn = 1'b1; clocks(4 * HALF); end endtask

  task hl_write1(input [15:0] a, input [31:0] d);
    begin
      cs_low; spi_bits(8'h02, 8); spi_bits({16'd0, a}, 16); spi_bits(d, 32); cs_high;
    end
  endtask
  task hl_read1(input [15:0] a, output [31:0] d);
    begin
      cs_low; spi_bits(8'h03, 8); spi_bits({16'd0, a}, 16); spi_bits(0, 8); spi_bits(0, 32);
      d = spi_in; cs_high;
    end
  endtask

  // ---------------- image loader (hasm .img: "cfg RR VVVVVVVV" / "uc PP VVVVVVVV") ----------------
  task load_img(input [1:0] e, input [8*40-1:0] path);
    integer fd, r;
    reg [8*200-1:0] line;
    reg [8*8-1:0]   kind;
    reg [31:0]      a, v;
    begin
      fd = $fopen(path, "r");
      if (fd == 0) begin
        errors = errors + 1;
        $display("FAIL: cannot open %0s", path);
      end else begin
        while (!$feof(fd)) begin
          line = 0;
          r = $fgets(line, fd);
          if (r > 0) begin
            r = $sscanf(line, "%s %h %h", kind, a, v);
            if (r == 3 && kind == "cfg") hl_write1(16'h0100 * (e + 1) + a[15:0], v);
            else if (r == 3 && kind == "uc") hl_write1(16'h1000 + 16'h0100 * e + a[15:0], v);
          end
        end
        $fclose(fd);
      end
    end
  endtask

  // ---------------- independent UART decoder on uo_out[0] ----------------
  // Samples the pin synchronously (gate-level zero-delay sims can show delta glitches on
  // combinational outputs, which a real receiver never sees).
  reg [7:0] dec_bytes [0:15];
  integer   dec_n = 0, dec_ferr = 0;
  reg [7:0] sh;
  reg       prev_line = 1'b0;
  integer   k;
  initial begin
    @(posedge rst_n);
    forever begin
      prev_line = uo_out[0];
      @(posedge clk);
      if (prev_line == 1'b1 && uo_out[0] == 1'b0) begin  // 1 -> 0 between samples: start bit
        repeat (BIT / 2) @(posedge clk);
        if (uo_out[0] == 1'b0) begin
          for (k = 0; k < 8; k = k + 1) begin
            repeat (BIT) @(posedge clk);
            sh = {uo_out[0], sh[7:1]};
          end
          repeat (BIT) @(posedge clk);
          if (uo_out[0] != 1'b1) dec_ferr = dec_ferr + 1;
          dec_bytes[dec_n % 16] = sh;
          dec_n = dec_n + 1;
          prev_line = uo_out[0];
        end
      end
    end
  end

  // ---------------- test sequence ----------------
  reg [31:0] r, st;
  reg [7:0]  tx [0:7];
  integer    i, round, t, base, ok;
  initial begin
    if ($test$plusargs("vcd")) begin
      $dumpfile("build/rtl/tb_tt.vcd");
      $dumpvars(0, tb_tt);
    end
    tx[0] = 8'h48; tx[1] = 8'h45; tx[2] = 8'h52; tx[3] = 8'h4D;
    tx[4] = 8'h00; tx[5] = 8'hFF; tx[6] = 8'hA5; tx[7] = 8'h5A;
    clocks(5);
    rst_n = 1'b1;
    clocks(10);

    hl_read1(16'h0000, r);
    check(r == 32'h48524D03, "ID register over SPI");

    hl_write1(16'h0010, 32'h180);       // uo_out[0] = E0 DOUT, idle high
    hl_read1(16'h0010, r);
    check(r == 32'h180, "PINCFG write / read back");
    check(uo_out[0] == 1'b1, "UART line idles high once the pin is configured");

    load_img(0, "build/uart_tx.img");
    load_img(1, "build/uart_rx.img");
    hl_write1(16'h0001, 32'h3);         // RUN E0, E1
    hl_read1(16'h0001, r);
    check(r == 32'h3, "CTRL read back");

    for (round = 0; round < 2; round = round + 1) begin
      base = dec_n;
      // one burst frame: 4 words into the FIFO port (address does not auto-increment)
      cs_low; spi_bits(8'h02, 8); spi_bits(32'h0000013F, 16);
      for (i = 0; i < 4; i = i + 1) spi_bits({24'd0, tx[4 * round + i]}, 32);
      cs_high;
      t = 0;
      while (dec_n < base + 4 && t < 20000) begin clocks(1); t = t + 1; end
      ok = (dec_n == base + 4) && dec_ferr == 0;
      for (i = 0; i < 4; i = i + 1) ok = ok && dec_bytes[(base + i) % 16] == tx[4 * round + i];
      if (!ok) $display("  decoded %0d (base %0d) ferr %0d: %h %h %h %h", dec_n, base, dec_ferr, dec_bytes[base % 16], dec_bytes[(base + 1) % 16], dec_bytes[(base + 2) % 16], dec_bytes[(base + 3) % 16]);
      check(ok, "UART bytes on the pin match (independent decoder)");
      clocks(4 * BIT);
      hl_read1(16'h0002, st);
      check(st[9] == 1'b1, "STATUS: E1 RX FIFO not empty");
      // one burst frame: 4 words out of E1's RX FIFO
      cs_low; spi_bits(8'h03, 8); spi_bits(32'h0000023F, 16); spi_bits(0, 8);
      ok = 1;
      for (i = 0; i < 4; i = i + 1) begin
        spi_bits(0, 32);
        ok = ok && spi_in == {24'd0, tx[4 * round + i]};
      end
      cs_high;
      check(ok, "UART loopback bytes read back from E1 RX FIFO (burst read)");
      hl_read1(16'h0002, st);
      check(st[9] == 1'b0, "STATUS: E1 RX FIFO drained");
    end

    // IRQ pin
    hl_write1(16'h1200, 32'h20000018); // E2: irq, jmp 0
    hl_write1(16'h0004, 32'h3);        // IRQ on uo_out[1]
    check(uo_out[1] == 1'b0, "IRQ pin low before any interrupt");
    hl_write1(16'h0001, 32'h7);        // start E2 too
    hl_read1(16'h0002, st);
    check(st[2] == 1'b1 && uo_out[1] == 1'b1, "IRQ raised by E2 shows on STATUS and uo_out[1]");
    hl_write1(16'h0001, 32'h3);        // stop E2
    hl_write1(16'h0003, 32'h4);        // clear its IRQ
    clocks(4);
    check(uo_out[1] == 1'b0, "IRQ cleared through IRQCLR");

    if (errors == 0) $display("TB_TT PASS");
    else $display("TB_TT FAIL: %0d errors", errors);
    $finish;
  end

  initial begin
    #20000000;
    $display("TB_TT FAIL: timeout");
    $finish;
  end
endmodule
