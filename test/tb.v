`default_nettype none
`timescale 1ns / 1ps

// Tiny Tapeout cocotb testbench wrapper for tt_um_hermes (RTL and gate level).
// test.py drives it as the RP2350 host would, through the SPI host link pins only.
module tb ();

  initial begin
    $dumpfile("tb.fst");
    $dumpvars(0, tb);
    #1;
  end

  reg clk;
  reg rst_n;
  reg ena;
  reg [7:0] ui_in;
  reg [7:0] uio_in;
  reg loopback;        // 1: ui_in[0] follows uo_out[loop_src] (UART loopback), as a wire on the board would
  reg [2:0] loop_src;  // which uo_out pin is wired back (0..6)
  wire [7:0] uo_out;
  wire [7:0] uio_out;
  wire [7:0] uio_oe;
  wire [7:0] ui_pins = loopback ? {ui_in[7:1], uo_out[loop_src]} : ui_in;

  tt_um_hermes user_project (
      .ui_in  (ui_pins),
      .uo_out (uo_out),
      .uio_in (uio_in),
      .uio_out(uio_out),
      .uio_oe (uio_oe),
      .ena    (ena),
      .clk    (clk),
      .rst_n  (rst_n)
  );

endmodule
