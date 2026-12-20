// tt_um_hermes.v - Tiny Tapeout top level for HERMES (8x4 tiles, IHP SG13CMOS5L).
// ui_in[7]=SCK, ui_in[6]=CSn, ui_in[5]=MOSI, uo_out[7]=MISO (host link); all other pins are
// routed by the engines' VPSEL inputs and the PINCFG crossbar (docs/hermes_isa.md section 6).
`default_nettype none
module tt_um_hermes (
    input  wire [7:0] ui_in,
    output wire [7:0] uo_out,
    input  wire [7:0] uio_in,
    output wire [7:0] uio_out,
    output wire [7:0] uio_oe,
    input  wire       ena,
    input  wire       clk,
    input  wire       rst_n
);
  // Reset: asserted asynchronously, released synchronously (2-FF), so every flop leaves reset
  // on the same clock edge even though rst_n from the RP2350 is asynchronous to clk.
  reg [1:0] rst_sync;
  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) rst_sync <= 2'b00;
    else rst_sync <= {rst_sync[0], 1'b1};
  end

  wire [31:0] unused_rdata;
  hermes_core u_core (
      .clk(clk), .rst_n(rst_sync[1]), .ui_in(ui_in), .uo_out(uo_out), .uio_in(uio_in),
      .uio_out(uio_out), .uio_oe(uio_oe),
      .tb_frz(1'b0), .tb_we(1'b0), .tb_re(1'b0), .tb_addr(16'd0), .tb_wdata(32'd0),
      .tb_rdata(unused_rdata));
  wire _unused = &{ena, unused_rdata, 1'b0};
endmodule
