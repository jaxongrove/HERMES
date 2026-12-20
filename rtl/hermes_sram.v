// hermes_sram.v - 256 x 32 single-port synchronous SRAM (microcode store).
// Behavioural model for simulation; `define IHP_SRAM to use the IHP SG13G2
// RM_IHPSG13_1P_256x32 macro instead (integration in the hardening flow).
// Read: dout shows mem[addr] from the previous clock edge. Write: dout undefined next cycle.
`default_nettype none
module hermes_sram (
    input  wire        clk,
    input  wire        we,
    input  wire [7:0]  addr,
    input  wire [31:0] din,
    output wire [31:0] dout
);
`ifdef IHP_SRAM
  RM_IHPSG13_1P_256x32_c2_bm_bist u_mem (
      .A_CLK(clk), .A_MEN(1'b1), .A_WEN(we), .A_REN(~we), .A_ADDR(addr),
      .A_DIN(din), .A_DLY(1'b1), .A_DOUT(dout), .A_BM(32'hFFFFFFFF),
      .A_BIST_CLK(1'b0), .A_BIST_EN(1'b0), .A_BIST_MEN(1'b0), .A_BIST_WEN(1'b0),
      .A_BIST_REN(1'b0), .A_BIST_ADDR(8'd0), .A_BIST_DIN(32'd0), .A_BIST_BM(32'd0));
`else
  reg [31:0] mem [0:255];
  reg [31:0] q;
  always @(posedge clk) begin
    if (we) mem[addr] <= din;
    else q <= mem[addr];
  end
  assign dout = q;
`ifndef SYNTHESIS
  integer i;
  initial for (i = 0; i < 256; i = i + 1) mem[i] = 32'd0; // model: microcode RAM starts at 0
`endif
`endif
endmodule
