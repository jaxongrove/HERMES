// hermes_fifo.v - 4 x 32 FIFO, one push and one pop per clock (both may happen together).
// head reads 0 when empty. Pushing when full is dropped; popping when empty is ignored.
// Timing: the free slot mem[wr] is written with din on every clock while not full, so the
// late push strobe (it comes from the engine's stall/replay logic) only steers the 3-bit
// count, not 128 storage enables. The free slot is invisible until a push makes it valid.
`default_nettype none
module hermes_fifo (
    input  wire        clk,
    input  wire        rst_n,
    input  wire        push,
    input  wire [31:0] din,
    input  wire        pop,
    output wire [31:0] head,
    output wire [2:0]  count
);
  reg [31:0] mem [0:3];
  reg [1:0]  rd;
  reg [2:0]  n;
  wire do_pop  = pop && n != 3'd0;
  wire do_push = push && n != 3'd4;
  wire [1:0] wr = rd + n[1:0];
  assign head  = (n == 3'd0) ? 32'd0 : mem[rd];
  assign count = n;
  always @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      rd <= 2'd0;
      n  <= 3'd0;
    end else begin
      if (do_pop) rd <= rd + 2'd1;
      n <= n + {2'd0, do_push} - {2'd0, do_pop};
    end
  end
  always @(posedge clk) if (n != 3'd4) mem[wr] <= din;
endmodule
