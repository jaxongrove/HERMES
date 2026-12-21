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
`ifdef FORMAL
  // Formal properties (formal/run.sh; Yosys `sat -tempinduct`). A reference queue tracks what
  // the FIFO must hold; proved for every input sequence after reset.
  reg [31:0] f_ref0 = 0, f_ref1 = 0, f_ref2 = 0, f_ref3 = 0;   // f_ref0 = oldest
  reg [2:0]  f_n = 0;
  reg        f_past_rst = 1'b0;
  wire f_pop  = pop && f_n != 0;
  wire f_push = push && f_n != 4;
  wire [2:0] f_mid = f_n - {2'd0, f_pop};
  always @(posedge clk) begin
    f_past_rst <= rst_n;
    if (!rst_n) f_n <= 0;
    else begin
      if (f_pop) begin f_ref0 <= f_ref1; f_ref1 <= f_ref2; f_ref2 <= f_ref3; end
      if (f_push) begin
        if (f_mid == 0) f_ref0 <= din;
        if (f_mid == 1) f_ref1 <= din;
        if (f_mid == 2) f_ref2 <= din;
        if (f_mid == 3) f_ref3 <= din;
      end
      f_n <= f_mid + {2'd0, f_push};
    end
  end
  always @* if (rst_n && f_past_rst) begin
    assert (n <= 3'd4);                                  // never over-full
    assert (n == f_n);                                   // count is exact
    assert (head == (f_n == 0 ? 32'd0 : f_ref0));        // head = oldest word, 0 when empty
    assert (f_n < 1 || mem[rd] == f_ref0);               // every valid entry, in order
    assert (f_n < 2 || mem[rd + 2'd1] == f_ref1);
    assert (f_n < 3 || mem[rd + 2'd2] == f_ref2);
    assert (f_n < 4 || mem[rd + 2'd3] == f_ref3);
  end
`endif
endmodule
